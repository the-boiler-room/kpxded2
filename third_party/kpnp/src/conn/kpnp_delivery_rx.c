/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The receive path of one connection's datagrams (5.1, 5.3, 5.6, 6.2 to 6.5), declared in conn/kpnp_delivery.h.

   A datagram is judged in this order, and each step is the only way to leave the datagram discarded at that point:
   the header (5.1), the identifier (5.1), the sequence (5.3), the framing of every message (6.2). A datagram that
   passes is received: its sequence is recorded, the credit of empty datagrams and the idle timer see it, and its
   acknowledgement fields are used. Only then are its messages read, in the order they stand. A discarded datagram
   changes nothing but its counters (REQ-HDR-010), and a datagram the sequence step discards is the one exception
   that reaches the window: the window counts the discard (it records nothing else).

   Reading stops at a protocol error and at a CLOSE (REQ-CLOSE-014, -016): the messages before it are acted on, those
   after it are not read. A message of a stream is read where the STREAM message that delivers its last byte stands
   (6.4: as soon as its bytes are delivered; 6.2: in the order of the stream's bytes), so the messages each STREAM
   message makes whole are judged there, before the next message of the datagram is read. A fault among them ends
   the reading at that STREAM message: the direct messages before it, and the stream messages before the faulty one,
   are handed up; nothing after it is. The datagram is read whole before kpnp_delivery_next hands anything up, so a
   fault anywhere in it is known first, and kpnp_delivery_next hands the messages up in the order they were read:
   each direct message where it stands, and the stream messages a STREAM message made whole where it stands (a step,
   kept in rx_steps).

   Once no direct message of the datagram is untaken, kpnp_delivery_next reads its bytes no further: the steps left
   are handed up in their order. A datagram given while stream messages of those before it wait
   (kpnp_delivery_can_carry: it will be received, no direct message waits, and it brings only stream bytes the
   streams can hold, PAD, CLOSE and skipped types) is carried: received and read as any other, the waiting steps
   kept in front of its own. Since it is received, it never leaves the bytes of the datagram before overwritten
   while they are still read (the endpoint copies each datagram it gives over the one before). 6.4 asks a receiver to accept stream bytes
   whatever its progress; a session slow to take a burst of declarations then leaves the burst acknowledged rather
   than discarded and sent again. */

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "base/kpnp_bytes.h"
#include "base/kpnp_registry.h"
#include "codec/kpnp_frame.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_delivery_impl.h"
#include "kpnp/codec.h"

/* 5.1, 5.3, 6.2: the side of the peer, which sent what arrives. */
static kpnp_reg_from peer_side(const kpnp_delivery *d)
{
	return kpnp_reg_peer_of(d->cfg.side);
}

/* 5.1, 5.3, 6.2: the datagram is discarded: no effect but its counters (REQ-HDR-010). */
static kpnp_result discard(kpnp_delivery *d, uint32_t diag, kpnp_result code)
{
	KPNP_COUNT(d->counts.datagrams_discarded++);
	kpnp_delivery_note_diag(d, diag, code, NULL);
	return code == KPNP_E_CLOSED ? KPNP_E_CLOSED : KPNP_DISCARDED;
}

/* 5.1, REQ-HDR-005 to -007: which rule of the header a datagram broke. Bits 6 and 7 are judged before bit 5, so a
   first byte whose bits 6 and 7 are as given has bit 5 set. */
static uint32_t header_diag(kpnp_span dg, kpnp_result res)
{
	if (res == KPNP_E_SHORT) {
		return KPNP_DIAG_SHORT_HEADER;
	}
	return (dg.p[0] & 0xC0u) == KPNP_HEADER_FIXED ? KPNP_DIAG_SEALED : KPNP_DIAG_BAD_FLAGS;
}

/* 5.1, REQ-HDR-005 to -008: the header and the identifier. */
static kpnp_result check_header(kpnp_delivery *d, kpnp_span dg, kpnp_header *h, size_t *header_len)
{
	kpnp_result res;

	memset(h, 0, sizeof *h);
	h->size = (uint32_t)sizeof *h;
	res = kpnp_header_decode(dg, false, h, header_len);
	if (res == KPNP_OK) {
		return kpnp_conn_id_eq(h->conn, d->cfg.conn) ? KPNP_OK : discard(d, KPNP_DIAG_WRONG_CONN, KPNP_DISCARDED);
	}
	if (kpnp_codec_outcome(res, KPNP_AT_DATAGRAM) != KPNP_DISCARDED) {
		return res;
	}
	return discard(d, header_diag(dg, res), KPNP_DISCARDED);
}

/* 5.3, REQ-ACK-002, REQ-ACK-007: a sequence received before, or too far below the highest, is discarded. The window
   counts the discard; it records no sequence for it. */
static kpnp_result check_sequence(kpnp_delivery *d, kpnp_seq16 seq, kpnp_time_us now, kpnp_rx_class *out_class)
{
	kpnp_rx_class c = kpnp_ackwin_classify(d->ack, seq);

	*out_class = c;
	if (c != KPNP_RX_DUPLICATE && c != KPNP_RX_TOO_OLD) {
		return KPNP_OK;
	}
	kpnp_ackwin_record(d->ack, seq, false, now);
	return discard(d, c == KPNP_RX_DUPLICATE ? KPNP_DIAG_DUPLICATE : KPNP_DIAG_TOO_OLD, KPNP_DISCARDED);
}

/* 5.3: whether the datagram holds a STREAM message, which asks for an acknowledgement. */
static bool holds_stream(kpnp_span msgs)
{
	kpnp_frame_iter it;
	kpnp_msg_view m;

	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	m.size = (uint32_t)sizeof m;
	if (kpnp_frame_begin(&it, msgs) != KPNP_OK) {
		return false;
	}
	while (kpnp_frame_next(&it, &m) == KPNP_OK) {
		if (m.type.v == KPNP_MSG_STREAM) {
			return true;
		}
	}
	return false;
}

/* 6.2, REQ-FRAME-002, REQ-HDR-009: the types and lengths of all the messages are read before any is acted on. */
static kpnp_result check_framing(kpnp_delivery *d, kpnp_span msgs, bool *asks_ack)
{
	size_t count = 0u;
	kpnp_result res = kpnp_frame_check(msgs, &count);

	if (res != KPNP_OK) {
		return kpnp_codec_outcome(res, KPNP_AT_DATAGRAM) == KPNP_DISCARDED
			? discard(d, KPNP_DIAG_BAD_FRAMING, KPNP_DISCARDED)
			: res;
	}
	*asks_ack = holds_stream(msgs);
	return KPNP_OK;
}

/* 5.3, 5.4: hands what the peer's acknowledgement fields reported to the streams that sent the bytes. */
void kpnp_delivery_route_report(kpnp_delivery *d, const kpnp_ack_report *rep)
{
	size_t i;

	for (i = 0u; i < rep->acked_n; i++) {
		kpnp_stream_tx *tx = rep->acked[i].stream.v < 2u ? d->tx[rep->acked[i].stream.v] : NULL;

		if (tx != NULL) {
			kpnp_stream_tx_acked(tx, &rep->acked[i]);
		}
	}
	for (i = 0u; i < rep->lost_n; i++) {
		kpnp_stream_tx *tx = rep->lost[i].range.stream.v < 2u ? d->tx[rep->lost[i].range.stream.v] : NULL;

		if (tx != NULL) {
			kpnp_stream_tx_lost(tx, &rep->lost[i].range, rep->lost[i].backoff);
		}
	}
}

/* 5.3: the peer's acknowledgement fields, called again while the window has more to report; an "ack" field the
   window refused, and one that named a datagram for the first time without a sample, are diagnostics. */
static void take_acks(kpnp_delivery *d, const kpnp_header *h, kpnp_time_us now)
{
	kpnp_ack_report rep;
	bool ignored = false;
	bool no_sample = false;

	do {
		if (kpnp_ackwin_on_ack(d->ack, h, now, &rep) != KPNP_OK) {
			return;
		}
		ignored = ignored || rep.ack_ignored;
		no_sample = no_sample || rep.rtt_no_sample;
		kpnp_delivery_route_report(d, &rep);
	} while (rep.more);
	if (ignored) {
		kpnp_delivery_note_diag(d, KPNP_DIAG_ACK_IGNORED, KPNP_OK, NULL);
	} else if (no_sample) {
		kpnp_delivery_note_diag(d, KPNP_DIAG_RTT_NO_SAMPLE, KPNP_OK, NULL);
	}
}

/* 5.1, 5.3, REQ-RATE-008: the datagram is received. Only a received datagram earns the credit of empty datagrams. */
static void receive(kpnp_delivery *d, const kpnp_header *h, bool asks_ack, kpnp_time_us now)
{
	d->rx_seq = kpnp_ackwin_extend(d->ack, h->seq); /* 5.3: before the window records it */
	d->rx_received++;
	KPNP_COUNT(d->counts.datagrams_received++);
	KPNP_COUNT(d->counts.bytes_received += d->rx_datagram.n);
	kpnp_ackwin_record(d->ack, h->seq, asks_ack, now);
	kpnp_pacing_received(d->pacing, now);
	take_acks(d, h, now);
}

/* A protocol error in a message read from the datagram (type NULL when its type could not be read), REQ-TERM-001,
   5.6: reason 1, the diagnostic and the CLOSE copies to send, and the reading ends. Only the first fault of a
   connection gets here: the reading stops at it, and a datagram that comes later is discarded. */
static kpnp_result protocol_error(kpnp_delivery *d, uint32_t diag, const kpnp_msg_type *type)
{
	kpnp_delivery_note_diag(d, diag, KPNP_E_PROTOCOL, type);
	kpnp_delivery_begin_close(d, KPNP_DCAUSE_PROTOCOL, kpnp_close_reason_of(KPNP_CLOSE_PROTOCOL), diag,
		kpnp_span_of(NULL, 0u));
	return KPNP_E_PROTOCOL;
}

/* 6.4, REQ-STREAM-010, -011, -013: a STREAM message the reader refuses for its range is for an unknown stream
   unless the stream is one the peer may send, and then its end is past 2^64 - 1. */
static uint32_t range_diag(kpnp_span body, kpnp_reg_from from)
{
	kpnp_reader r;
	uint64_t id;

	kpnp_reader_init(&r, body);
	id = kpnp_read_varint(&r);
	return id == 0u || (id == 1u && from == KPNP_FROM_SERVER) ? KPNP_DIAG_STREAM_END : KPNP_DIAG_STREAM_UNKNOWN;
}

/* The n messages of stream s that the STREAM message at byte at of the datagram made whole are read there. A
   datagram within the mtu rule of 5.5 never fills rx_steps; the messages of one that does are handed up after the
   rest, each stream in its order. */
static void add_step(kpnp_delivery *d, size_t at, uint32_t s, uint64_t n)
{
	if (n == 0u) {
		return;
	}
	if (d->rx_steps_n < KPNP_DELIVERY_STEPS) {
		d->rx_steps[d->rx_steps_n].at = at;
		d->rx_steps[d->rx_steps_n].stream = s;
		d->rx_steps[d->rx_steps_n].count = n;
		d->rx_steps[d->rx_steps_n].seq = d->rx_seq;
		d->rx_steps_n++;
		return;
	}
	d->rx_extra[s] += n;
}

/* 6.4, 6.5, REQ-MSG-004, -005, REQ-UNKNOWN-002, REQ-FRAME-004: the messages of stream s that the bytes delivered
   so far make whole, judged in their order; the STREAM message at byte at delivered their last bytes. A fault among
   them is a protocol error, and the messages before it are still handed up. */
static kpnp_result judge_stream(kpnp_delivery *d, size_t at, uint32_t s)
{
	kpnp_reg_place place = s == 0u ? KPNP_PLACE_S0 : KPNP_PLACE_S1;
	uint64_t n = 0u;
	kpnp_result res;

	for (;;) {
		kpnp_msg_type t = kpnp_msg_type_of(0u);
		uint32_t diag = 0u;
		uint32_t rule = 0u;

		res = kpnp_stream_rx_scan(d->rx[s], &t, &diag);
		if (res == KPNP_E_PROTOCOL) {
			res = protocol_error(d, diag, NULL);
		} else if (res == KPNP_OK && kpnp_frame_rule(t, place, peer_side(d), &rule) != KPNP_OK) {
			res = KPNP_E_INVALID;
		} else if (res == KPNP_OK && rule == KPNP_MSG_REFUSE) {
			res = protocol_error(d, kpnp_frame_refusal_diag(t, peer_side(d)), &t);
		}
		if (res != KPNP_OK) {
			break;
		}
		n++;
	}
	add_step(d, at, s, n);
	return res == KPNP_EMPTY ? KPNP_OK : res;
}

/* 6.4, REQ-STREAM-014: the bytes of a STREAM message go to their stream, in the order the messages stand. The stream
   refuses bytes for want of room (KPNP_E_BUFFER) only past C + W + KPNP_MTU_MAX. Without messages waiting C is D as
   the datagram found it; every byte the peer has seen acknowledged lies below that D, so U <= D and such a byte is at
   U + W or beyond: the peer broke 6.4's rule for senders, a protocol error. A datagram carried beside waiting
   messages brings no more than kpnp_stream_rx_spare allows, so no byte below D + W is refused for room there
   either. */
static kpnp_result stream_message(kpnp_delivery *d, size_t at, kpnp_span body)
{
	kpnp_stream sm;
	uint32_t diag = 0u;
	kpnp_result res;
	kpnp_msg_type type = kpnp_msg_type_of(KPNP_MSG_STREAM);

	memset(&sm, 0, sizeof sm);
	sm.size = (uint32_t)sizeof sm;
	res = kpnp_stream_read(body, peer_side(d), &sm);
	if (res != KPNP_OK) {
		return protocol_error(d, res == KPNP_E_RANGE ? range_diag(body, peer_side(d)) : KPNP_DIAG_STREAM_MALFORMED,
			&type);
	}
	if (sm.stream.v > 1u || d->rx[sm.stream.v] == NULL) {
		return protocol_error(d, KPNP_DIAG_STREAM_UNKNOWN, &type);
	}
	res = kpnp_stream_rx_bytes(d->rx[sm.stream.v], sm.offset, sm.data, &diag);
	if (res == KPNP_E_PROTOCOL) {
		return protocol_error(d, diag, &type);
	}
	if (res == KPNP_E_BUFFER) {
		return protocol_error(d, KPNP_DIAG_STREAM_WINDOW, &type);
	}
	return res == KPNP_OK ? judge_stream(d, at, (uint32_t)sm.stream.v) : res;
}

/* 5.6, REQ-CLOSE-009, -012, -015: a CLOSE takes effect where it stands. A body without a well-formed reason reads as
   reason 1 with no text, and a client reads a reason this document does not define as reason 1; the text kept is the
   text as it is shown. Returns KPNP_E_CLOSED, which ends the reading. */
static kpnp_result apply_close(kpnp_delivery *d, kpnp_span body)
{
	kpnp_close cl;
	kpnp_span shown;

	memset(&cl, 0, sizeof cl);
	cl.size = (uint32_t)sizeof cl;
	if (kpnp_close_read(body, &cl) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	if (d->cfg.side == KPNP_FROM_CLIENT && cl.reason.v > KPNP_CLOSE_CANNOT_HOLD && cl.reason.v < KPNP_CORE_SPACE) {
		cl.reason = kpnp_close_reason_of(KPNP_CLOSE_PROTOCOL); /* REQ-CLOSE-009: a client reads an unknown reason as 1 */
	}
	shown = kpnp_close_text_shown(cl.text); /* at most KPNP_CLOSE_TEXT_MAX bytes, which end_text holds */
	if (shown.n > 0u) {
		memcpy(d->end_text, shown.p, shown.n);
	}
	d->state = KPNP_DSTATE_ENDED;
	d->tx_close_left = 0u;
	d->end.cause = KPNP_DCAUSE_PEER;
	d->end.reason = cl.reason;
	d->end.text = kpnp_span_of(d->end_text, shown.n);
	d->end.diag = 0u;
	d->end.when = d->now;
	d->rx_peer_close = 1u;
	return KPNP_E_CLOSED;
}

/* 6.3, 6.5: one message of the datagram, at byte at, in place D. KPNP_OK: go on. Any other result ends the reading: a protocol
   error (recorded) or a CLOSE (applied). A message the rule skips and PAD need nothing here; a message for the
   session is counted, and kpnp_delivery_next hands it up. */
static kpnp_result read_message(kpnp_delivery *d, size_t at, const kpnp_msg_view *m)
{
	uint32_t rule = 0u;

	if (kpnp_frame_rule(m->type, KPNP_PLACE_D, peer_side(d), &rule) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	if (rule == KPNP_MSG_REFUSE) {
		return protocol_error(d, kpnp_frame_refusal_diag(m->type, peer_side(d)), &m->type);
	}
	if (rule == KPNP_MSG_SKIP || m->type.v == KPNP_MSG_PAD) {
		return KPNP_OK;
	}
	if (m->type.v == KPNP_MSG_STREAM) {
		return stream_message(d, at, m->body);
	}
	if (m->type.v == KPNP_MSG_CLOSE) {
		return apply_close(d, m->body);
	}
	d->rx_direct++;
	return KPNP_OK;
}

/* 6.2 to 6.5: the messages of the datagram, in the order they stand, from the byte start. rx_limit becomes where
   the reading stopped. */
static kpnp_result read_messages(kpnp_delivery *d, size_t start)
{
	kpnp_frame_iter it;
	kpnp_msg_view m;
	kpnp_result res = KPNP_OK;
	size_t total = d->rx_datagram.n;

	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	m.size = (uint32_t)sizeof m;
	if (kpnp_frame_begin(&it, kpnp_span_of(d->rx_datagram.p + start, total - start)) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	while (res == KPNP_OK) {
		size_t at = total - it.rest.n;

		if (kpnp_frame_next(&it, &m) != KPNP_OK) {
			break;
		}
		res = read_message(d, at, &m);
		if (res != KPNP_OK) {
			d->rx_limit = at;
		}
	}
	return res;
}

/* Whether messages of the datagrams received are still to be taken. */
static bool untaken(const kpnp_delivery *d)
{
	return d->rx_direct != 0u || d->rx_step < d->rx_steps_n || d->rx_run_left != 0u || d->rx_extra[0] != 0u ||
		d->rx_extra[1] != 0u;
}

/* 6.4: one message of a datagram to carry: the bytes its STREAM message brings to each stream added to bytes, and
   steps counted. False for a message for the session, one the rules refuse and a STREAM message that does not read:
   the datagram is not carried. */
static bool carry_one(const kpnp_delivery *d, const kpnp_msg_view *m, uint64_t bytes[2], size_t *steps)
{
	uint32_t rule = 0u;
	kpnp_stream sm;

	if (kpnp_frame_rule(m->type, KPNP_PLACE_D, peer_side(d), &rule) != KPNP_OK || rule == KPNP_MSG_REFUSE) {
		return false;
	}
	if (m->type.v != KPNP_MSG_STREAM) {
		return rule == KPNP_MSG_SKIP || m->type.v == KPNP_MSG_PAD || m->type.v == KPNP_MSG_CLOSE;
	}
	memset(&sm, 0, sizeof sm);
	sm.size = (uint32_t)sizeof sm;
	if (kpnp_stream_read(m->body, peer_side(d), &sm) != KPNP_OK || sm.stream.v > 1u || d->rx[sm.stream.v] == NULL) {
		return false;
	}
	bytes[sm.stream.v] += sm.data.n;
	(*steps)++;
	return true;
}

/* The messages msgs of a datagram to carry, framed as 6.2 requires, each judged by carry_one. */
static bool carry_scan(const kpnp_delivery *d, kpnp_span msgs, uint64_t bytes[2], size_t *steps)
{
	kpnp_frame_iter it;
	kpnp_msg_view m;
	size_t count = 0u;

	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	m.size = (uint32_t)sizeof m;
	if (kpnp_frame_check(msgs, &count) != KPNP_OK || kpnp_frame_begin(&it, msgs) != KPNP_OK) {
		return false;
	}
	while (kpnp_frame_next(&it, &m) == KPNP_OK) {
		if (!carry_one(d, &m, bytes, steps)) {
			return false;
		}
	}
	return true;
}

/* Whether what waits leaves room for a datagram carried beside it: the connection is open, no direct message waits
   (its bytes are the datagram before's) and no message waits beyond the record of steps. */
static bool waiting_carries(const kpnp_delivery *d)
{
	return d->state == KPNP_DSTATE_OPEN && d->rx_direct == 0u && d->rx_extra[0] == 0u && d->rx_extra[1] == 0u;
}

/* 5.3: whether a datagram of sequence seq would be received: not one received before, nor one too far below the
   highest. */
static bool received_seq(const kpnp_delivery *d, kpnp_seq16 seq)
{
	kpnp_rx_class c = kpnp_ackwin_classify(d->ack, seq);

	return c != KPNP_RX_DUPLICATE && c != KPNP_RX_TOO_OLD;
}

bool kpnp_delivery_can_carry(const kpnp_delivery *d, kpnp_span dg)
{
	kpnp_header h;
	size_t header_len = 0u;
	uint64_t bytes[2] = {0u, 0u};
	size_t steps = 0u;

	if (d == NULL || !kpnp_span_valid(dg) || !waiting_carries(d)) {
		return false;
	}
	memset(&h, 0, sizeof h);
	h.size = (uint32_t)sizeof h;
	if (kpnp_header_decode(dg, false, &h, &header_len) != KPNP_OK || !kpnp_conn_id_eq(h.conn, d->cfg.conn) ||
		!received_seq(d, h.seq)) {
		return false;
	}
	if (!carry_scan(d, kpnp_span_of(dg.p + header_len, dg.n - header_len), bytes, &steps)) {
		return false;
	}
	return steps <= KPNP_DELIVERY_STEPS - (d->rx_steps_n - d->rx_step) && bytes[0] <= kpnp_stream_rx_spare(d->rx[0]) &&
		bytes[1] <= kpnp_stream_rx_spare(d->rx[1]);
}

/* The steps still to hand up move to the front of the record, before those of the next datagram; none when every
   message was taken. No direct message waits beside them (kpnp_delivery_can_carry), so kpnp_delivery_next hands
   them up without reading the datagram they came in. */
static void keep_waiting_steps(kpnp_delivery *d)
{
	size_t n = d->rx_steps_n - d->rx_step;

	if (n != 0u && d->rx_step != 0u) {
		memmove(d->rx_steps, d->rx_steps + d->rx_step, n * sizeof d->rx_steps[0]);
	}
	d->rx_steps_n = n;
	d->rx_step = 0u;
}

kpnp_result kpnp_delivery_datagram(kpnp_delivery *d, kpnp_span dg, kpnp_time_us now)
{
	kpnp_header h;
	size_t header_len = 0u;
	bool asks_ack = false;
	kpnp_rx_class rx_class = KPNP_RX_DUPLICATE;
	kpnp_result res;

	if (d == NULL || !kpnp_span_valid(dg) || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	if (untaken(d) && !kpnp_delivery_can_carry(d, dg)) {
		return KPNP_E_STATE;
	}
	d->now = now;
	d->rx_was_newest = 0u;
	if (d->state != KPNP_DSTATE_OPEN) {
		return discard(d, KPNP_DIAG_AFTER_CLOSE, KPNP_E_CLOSED);
	}
	res = check_header(d, dg, &h, &header_len);
	if (res == KPNP_OK) {
		res = check_sequence(d, h.seq, now, &rx_class);
	}
	if (res == KPNP_OK) {
		res = check_framing(d, kpnp_span_of(dg.p + header_len, dg.n - header_len), &asks_ack);
	}
	if (res != KPNP_OK) {
		return res;
	}
	d->rx_was_newest = (rx_class == KPNP_RX_NEWER) ? 1u : 0u;
	d->rx_datagram = dg;
	receive(d, &h, asks_ack, now);
	d->rx_pos = header_len;
	d->rx_limit = dg.n;
	keep_waiting_steps(d);
	res = read_messages(d, header_len);
	return res == KPNP_E_CLOSED ? KPNP_OK : res;
}

bool kpnp_delivery_has_untaken(const kpnp_delivery *d)
{
	return d != NULL && untaken(d);
}

kpnp_result kpnp_delivery_cut(kpnp_delivery *d, kpnp_time_us now)
{
	if (d == NULL || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	d->now = now;
	d->rx_was_newest = 0u;
	KPNP_COUNT(d->counts.datagrams_discarded++);
	return d->state == KPNP_DSTATE_OPEN ? KPNP_DISCARDED : KPNP_E_CLOSED;
}

bool kpnp_delivery_rx_was_newest(const kpnp_delivery *d)
{
	return d != NULL && d->rx_was_newest != 0u;
}

/* 6.5: reads the message at rx_pos, which the reading of the datagram reached, and steps over it. KPNP_OK: a
   message for the session (not PAD, STREAM or CLOSE, and not one the rule skips). KPNP_EMPTY: any other. */
static kpnp_result next_direct(kpnp_delivery *d, kpnp_delivery_msg *m)
{
	kpnp_frame_iter it;
	kpnp_msg_view v;
	uint32_t rule = 0u;
	size_t left = d->rx_limit - d->rx_pos;

	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	v.size = (uint32_t)sizeof v;
	if (kpnp_frame_begin(&it, kpnp_span_of(d->rx_datagram.p + d->rx_pos, left)) != KPNP_OK ||
		kpnp_frame_next(&it, &v) != KPNP_OK) {
		d->rx_pos = d->rx_limit;
		return KPNP_EMPTY;
	}
	d->rx_pos += left - it.rest.n;
	if (kpnp_frame_rule(v.type, KPNP_PLACE_D, peer_side(d), &rule) != KPNP_OK || rule != KPNP_MSG_READ ||
		v.type.v == KPNP_MSG_PAD || v.type.v == KPNP_MSG_STREAM || v.type.v == KPNP_MSG_CLOSE) {
		return KPNP_EMPTY;
	}
	m->type = v.type;
	m->place = KPNP_PLACE_D;
	m->stream = kpnp_stream_id_of(0u);
	m->body = v.body;
	m->seq = d->rx_seq;
	d->rx_direct--;
	return KPNP_OK;
}

/* 6.4, 6.5: the next message of the run being handed up, from its stream, in place S0 or S1; one the rule skips is
   taken and not handed up. KPNP_EMPTY when the run is over. */
static kpnp_result next_of_run(kpnp_delivery *d, kpnp_delivery_msg *m)
{
	uint32_t s = d->rx_run_stream;
	kpnp_reg_place place = s == 0u ? KPNP_PLACE_S0 : KPNP_PLACE_S1;
	kpnp_msg_view v;

	v.size = (uint32_t)sizeof v;
	while (d->rx_run_left != 0u) {
		uint32_t rule = 0u;
		uint32_t diag = 0u;

		d->rx_run_left--;
		if (kpnp_stream_rx_next(d->rx[s], &v, &diag) != KPNP_OK) {
			d->rx_run_left = 0u;
			return KPNP_E_STATE;
		}
		if (kpnp_frame_rule(v.type, place, peer_side(d), &rule) == KPNP_OK && rule == KPNP_MSG_READ) {
			m->type = v.type;
			m->place = place;
			m->stream = kpnp_stream_id_of(s);
			m->body = v.body;
			m->seq = d->rx_run_seq;
			return KPNP_OK;
		}
	}
	return KPNP_EMPTY;
}

/* The next run of stream messages to hand up: the next step once the direct messages before it are handed up, then
   the messages a datagram with too many steps left over. False when there is none at this point. */
static bool next_run(kpnp_delivery *d)
{
	uint32_t s;

	if (d->rx_step < d->rx_steps_n && (d->rx_steps[d->rx_step].at <= d->rx_pos || d->rx_pos >= d->rx_limit)) {
		d->rx_run_stream = d->rx_steps[d->rx_step].stream;
		d->rx_run_left = d->rx_steps[d->rx_step].count;
		d->rx_run_seq = d->rx_steps[d->rx_step].seq;
		d->rx_step++;
		return true;
	}
	if (d->rx_pos < d->rx_limit) {
		return false;
	}
	for (s = 0u; s < 2u; s++) {
		if (d->rx_extra[s] != 0u) {
			d->rx_run_stream = s;
			d->rx_run_left = d->rx_extra[s];
			d->rx_run_seq = d->rx_seq;
			d->rx_extra[s] = 0u;
			return true;
		}
	}
	return false;
}

kpnp_result kpnp_delivery_next(kpnp_delivery *d, kpnp_delivery_msg *m)
{
	if (d == NULL || m == NULL) {
		return KPNP_E_INVALID;
	}
	while (untaken(d)) {
		kpnp_result res = KPNP_EMPTY;

		if (d->rx_direct == 0u) {
			d->rx_pos = d->rx_limit; /* the datagram is read no further: the steps left come in their order */
		}
		if (d->rx_run_left != 0u) {
			res = next_of_run(d, m);
		} else if (!next_run(d) && d->rx_pos < d->rx_limit) {
			res = next_direct(d, m);
		} else if (d->rx_pos >= d->rx_limit) {
			d->rx_direct = 0u;
		}
		if (res != KPNP_EMPTY) {
			return res;
		}
	}
	return KPNP_EMPTY;
}
