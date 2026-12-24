/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The send path of one connection's datagrams (4.5, 5.1, 5.3, 5.5, 5.6, 6.4), declared in conn/kpnp_delivery.h.

   Messages come in through kpnp_delivery_stream and kpnp_delivery_direct; kpnp_delivery_poll turns what is waiting
   into one datagram at a time. What goes into a datagram, and in what order, is the sender's policy
   (kpnp_delivery_policy.c); this file decides whether a datagram goes at all (the rate, the credit of datagrams with
   no message, the acknowledgement and the keep-alive that are due), gives it its header, and keeps the
   connection's ending: CLOSE and its repeats, the giving up for silence, the giving up for 16384 datagrams.

   Nothing in a poll changes the connection unless it returns a datagram, except what time did: losses whose period
   ran out, direct messages that expired, a connection given up. kpnp_delivery_wake gives the time a poll next has
   work; after a poll that found nothing it comes from the timers, and after anything else it is the time of the last
   call, because the call may have made something ready. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "codec/kpnp_control.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_delivery_impl.h"
#include "kpnp/codec.h"

/* The bytes a STREAM message takes besides its data: type, length, stream and offset (a little over for a long
   offset). */
#define STREAM_OVERHEAD 4u
/* The least message: a PAD, a type and a length of zero. */
#define LEAST_MESSAGE 2u
/* 5.6, REQ-CLOSE-018: the repeats of CLOSE are all sent within five seconds of the first. */
#define CLOSE_WINDOW_US UINT64_C(5000000)

kpnp_stream_off kpnp_delivery_send_limit(const kpnp_delivery *d, kpnp_stream_id s)
{
	uint64_t u;

	if (d->peer_known == 0u) {
		return kpnp_stream_off_of(KPNP_PRE_HELLO_STREAM_OFFSET);
	}
	u = kpnp_stream_tx_unacked(d->tx[s.v]).v;
	return kpnp_stream_off_of(d->peer.window > UINT64_MAX - u ? UINT64_MAX : u + d->peer.window);
}

/* The bytes a message takes in a stream or a datagram: the type, the length, the body. */
static uint64_t framed_bytes(kpnp_msg_type t, size_t body)
{
	return (uint64_t)kpnp_varint_size(t.v) + kpnp_varint_size(body) + body;
}

/* 6.3, 6.5: whether this side may send a message of type t in place `in`: a core type of this side allowed there,
   or a type a receiver skips; never one with the lowest bit set that this document does not define, and never
   STREAM or CLOSE from the caller, which this layer writes itself. */
static bool may_send_in(const kpnp_delivery *d, kpnp_msg_type t, kpnp_reg_place in)
{
	uint32_t rule = 0u;

	if (t.v == KPNP_MSG_STREAM || t.v == KPNP_MSG_CLOSE) {
		return false;
	}
	return kpnp_frame_rule(t, in, d->cfg.side, &rule) == KPNP_OK && rule != KPNP_MSG_REFUSE;
}

kpnp_result kpnp_delivery_stream(kpnp_delivery *d, kpnp_stream_id s, kpnp_msg_type t, kpnp_span body)
{
	kpnp_result res;

	if (d == NULL || !kpnp_span_valid(body) || s.v > 1u || d->tx[s.v] == NULL ||
		!may_send_in(d, t, s.v == 0u ? KPNP_PLACE_S0 : KPNP_PLACE_S1)) {
		return KPNP_E_INVALID;
	}
	if (d->state != KPNP_DSTATE_OPEN) {
		return KPNP_E_CLOSED;
	}
	res = kpnp_stream_tx_message(d->tx[s.v], t, body, d->peer.max_message, kpnp_delivery_send_limit(d, s));
	if (res != KPNP_OK) {
		return res;
	}
	if (s.v == 0u && d->tx_queued[0] == 0u) {
		d->tx_hello_end = framed_bytes(t, body.n);
	}
	d->tx_queued[s.v] += framed_bytes(t, body.n);
	d->tx_quiet = 0u;
	return KPNP_OK;
}

/* 5.5, REQ-RATE-006: the types that go on stream 0 when a datagram of the peer's mtu cannot hold them. */
static bool may_use_stream(kpnp_msg_type t)
{
	return t.v == KPNP_MSG_EVENT || t.v == KPNP_MSG_LEGACY || t.v == KPNP_MSG_GAMEDATA || t.v == KPNP_MSG_CEVENT;
}

kpnp_result kpnp_delivery_direct(kpnp_delivery *d, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires)
{
	return kpnp_delivery_direct_part(d, t, body, expires, kpnp_snap_num_of(0u));
}

kpnp_result kpnp_delivery_direct_part(kpnp_delivery *d, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires,
	kpnp_snap_num group)
{
	kpnp_result res;

	if (d == NULL || !kpnp_span_valid(body) || !may_send_in(d, t, KPNP_PLACE_D)) {
		return KPNP_E_INVALID;
	}
	if (d->state != KPNP_DSTATE_OPEN) {
		return KPNP_E_CLOSED;
	}
	if (body.n > kpnp_delivery_body_max(d, t)) {
		if (!may_use_stream(t)) {
			return KPNP_E_INVALID;
		}
		res = kpnp_delivery_stream(d, kpnp_stream_id_of(0u), t, body);
		KPNP_COUNT(d->counts.direct_to_stream += res == KPNP_OK ? 1u : 0u);
		return res;
	}
	res = kpnp_delivery_direct_put(d, t, body, expires, group);
	d->tx_quiet = res == KPNP_OK ? 0u : d->tx_quiet;
	return res;
}

size_t kpnp_delivery_direct_max(const kpnp_delivery *d)
{
	return d == NULL ? 0u : kpnp_delivery_body_max(d, kpnp_msg_type_of(KPNP_MSG_SNAP));
}

size_t kpnp_delivery_credit(const kpnp_delivery *d, kpnp_time_us now)
{
	if (d == NULL || d->state != KPNP_DSTATE_OPEN) {
		return 0u;
	}
	return kpnp_pacing_allowance(d->pacing, kpnp_time_lt(now, d->now) ? d->now : now);
}

uint64_t kpnp_delivery_parts_replaced(const kpnp_delivery *d)
{
	return d == NULL ? 0u : d->counts.parts_replaced;
}

kpnp_result kpnp_delivery_peer_hello(kpnp_delivery *d, const kpnp_delivery_limits *peer, kpnp_time_us now)
{
	if (d == NULL || peer == NULL || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	d->now = now;
	if (d->state != KPNP_DSTATE_OPEN) {
		return KPNP_OK;
	}
	d->peer = *peer;
	d->peer_known = 1u;
	kpnp_pacing_peer_hello(d->pacing, peer->mtu, peer->rate, now);
	kpnp_ackwin_peer_ack_delay(d->ack, peer->ack_delay);
	d->tx_quiet = 0u;
	return KPNP_OK;
}

kpnp_result kpnp_delivery_peer_rate(kpnp_delivery *d, kpnp_rate r, kpnp_time_us now)
{
	if (d == NULL || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	d->now = now;
	if (d->state == KPNP_DSTATE_OPEN) {
		d->peer.rate = r;
		kpnp_pacing_peer_rate(d->pacing, r, now);
		d->tx_quiet = 0u;
	}
	return KPNP_OK;
}

/* ---- the end of a connection ---- */

/* 5.3, 5.6, REQ-ACK-004, REQ-CLOSE-002: the connection is given up with no CLOSE (section 7.2, reading 5). */
static void give_up(kpnp_delivery *d, uint32_t diag)
{
	kpnp_delivery_note_diag(d, diag, KPNP_E_CLOSED, NULL);
	d->state = KPNP_DSTATE_ENDED;
	d->tx_close_left = 0u;
	d->end.cause = KPNP_DCAUSE_TIMEOUT;
	d->end.reason = kpnp_close_reason_of(0u);
	d->end.text = kpnp_span_of(d->end_text, 0u);
	d->end.diag = diag;
	d->end.when = d->now;
}

kpnp_result kpnp_delivery_close(kpnp_delivery *d, kpnp_close_reason r, kpnp_span text, kpnp_time_us now)
{
	if (d == NULL || !kpnp_span_valid(text) || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	if (d->state != KPNP_DSTATE_OPEN) {
		return KPNP_E_CLOSED;
	}
	d->now = now;
	if (text.n > KPNP_CLOSE_TEXT_MAX) {
		text.n = KPNP_CLOSE_TEXT_MAX; /* 5.6: a sender sends at most 255 bytes */
	}
	kpnp_delivery_begin_close(d, KPNP_DCAUSE_CALLER, r, 0u, text);
	return KPNP_OK;
}

kpnp_result kpnp_delivery_protocol_error(kpnp_delivery *d, uint32_t diag, const kpnp_msg_type *type, kpnp_span text,
	kpnp_time_us now)
{
	if (d == NULL || !kpnp_span_valid(text) || kpnp_diag_info_of(diag) == NULL || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	/* REQ-CLOSE-016: a fault in a message before the peer's CLOSE ends the reading there, so that CLOSE is ignored
	   and this side closes with reason 1; the messages before a CLOSE are the only ones handed up after it */
	if (d->state != KPNP_DSTATE_OPEN && d->rx_peer_close == 0u) {
		return KPNP_E_CLOSED;
	}
	d->rx_peer_close = 0u;
	d->now = now;
	kpnp_delivery_note_diag(d, diag, KPNP_E_PROTOCOL, type);
	kpnp_delivery_begin_close(d, KPNP_DCAUSE_PROTOCOL, kpnp_close_reason_of(KPNP_CLOSE_PROTOCOL), diag,
		kpnp_close_text_shown(text));
	return KPNP_OK;
}

/* ---- one datagram ---- */

/* 5.1, 5.3: the header takes 14 bytes once a datagram was received (the acknowledgement fields are then in every
   datagram, REQ-ACK-001), else 7. */
static size_t header_len(const kpnp_delivery *d)
{
	return d->rx_received > 0u ? KPNP_HEADER_WITH_ACK : KPNP_HEADER_MIN;
}

/* The datagram found nothing to send; its wake comes from the timers. */
static kpnp_result quiet(kpnp_delivery *d, size_t *len)
{
	*len = 0u;
	d->tx_quiet = 1u;
	d->tx_quiet_at = d->now;
	d->tx_quiet_received = d->rx_received;
	return KPNP_EMPTY;
}

/* The datagram waits for time at (the rate, or the next CLOSE copy). */
static kpnp_result wait_until(kpnp_delivery *d, kpnp_time_us at, size_t *len)
{
	d->tx_blocked = 1u;
	d->tx_rate_at = at;
	return quiet(d, len);
}

/* 5.3, REQ-ACK-004: the datagram just sent was the 16384th since the newest acknowledged: the connection is lost.
   An open one is given up (no CLOSE); a closing one sends no further CLOSE copy. */
static void lost_unacknowledged(kpnp_delivery *d)
{
	if (d->state == KPNP_DSTATE_OPEN) {
		give_up(d, KPNP_DIAG_GIVEN_UP_ACKS);
	} else {
		d->state = KPNP_DSTATE_ENDED;
		d->tx_close_left = 0u;
	}
}

/* The datagram of b leaves: it is numbered, its header written (the acknowledgement fields with it), and the
   components told. When it is the 16384th datagram sent unacknowledged it still goes, and the connection is then
   lost. */
static kpnp_result emit(kpnp_delivery *d, kpnp_delivery_build *b, size_t hlen, kpnp_time_us now, size_t *len)
{
	kpnp_header h;
	kpnp_seq seq = kpnp_ackwin_next_seq(d->ack);
	size_t used = 0u;
	kpnp_result res = kpnp_ackwin_sent(d->ack, seq, now, b->ranges, b->ranges_n, b->period);

	if (res != KPNP_OK) {
		return res;
	}
	memset(&h, 0, sizeof h);
	h.size = (uint32_t)sizeof h;
	h.flags = KPNP_HEADER_FIXED;
	h.conn = d->cfg.conn;
	h.seq = kpnp_seq16_of((uint16_t)(seq.v & 0xFFFFu));
	kpnp_ackwin_ack_fields(d->ack, now, &h);
	if (kpnp_header_encode(&h, kpnp_mspan_of(b->base, hlen), &used) != KPNP_OK || used != hlen) {
		return KPNP_E_INVALID;
	}
	kpnp_pacing_sent(d->pacing, b->pos, b->messages > 0u, now);
	KPNP_COUNT(d->counts.datagrams_sent++);
	KPNP_COUNT(d->counts.bytes_sent += b->pos);
	d->tx_quiet = 0u;
	d->tx_blocked = 0u;
	*len = b->pos;
	if (kpnp_ackwin_lost(d->ack)) {
		lost_unacknowledged(d);
	}
	return KPNP_OK;
}

/* 5.5: the bytes of messages that wait for a datagram, as the rate is asked for them: the direct messages and the
   stream bytes never sent, and a whole datagram when bytes in flight may be lost. Capped at room. A datagram of
   what the rate allows now is sent when it can hold this much, so that the rate does not cut the stream into tiny
   datagrams. */
static size_t wanted_bytes(const kpnp_delivery *d, size_t room)
{
	uint64_t want = kpnp_delivery_direct_bytes(d);
	size_t s;

	for (s = 0u; s < 2u && d->tx[s] != NULL; s++) {
		const kpnp_stream_counts *c = kpnp_stream_tx_counts(d->tx[s]);

		if (d->tx_queued[s] > c->sent) {
			want += d->tx_queued[s] - c->sent + STREAM_OVERHEAD;
		}
		if (kpnp_stream_tx_unacked(d->tx[s]).v < c->sent) {
			want = room;
		}
	}
	want = want < LEAST_MESSAGE ? LEAST_MESSAGE : want;
	return want < room ? (size_t)want : room;
}

/* 5.5, REQ-RATE-001, -003: the most bytes a datagram with messages may take at now, from `least` bytes up to the mtu;
   zero when not even the least may go, and then *at is when it may. When less than the mtu is allowed the poll is
   held (tx_blocked) until the whole mtu is, so that no wake is lost. The rate is asked at most a few times: the
   limit between is found by halving. */
static size_t rate_room(kpnp_delivery *d, size_t least, kpnp_time_us now)
{
	size_t mtu = kpnp_pacing_mtu(d->pacing);
	size_t lo = least;
	size_t hi = mtu;
	kpnp_time_us at_full;
	kpnp_time_us at_least;

	if (kpnp_pacing_may_send(d->pacing, mtu, now, &at_full)) {
		return mtu;
	}
	d->tx_blocked = 1u;
	d->tx_rate_at = at_full;
	if (!kpnp_pacing_may_send(d->pacing, lo, now, &at_least)) {
		d->tx_rate_at = at_least;
		return 0u;
	}
	while (hi - lo > 1u) {
		size_t mid = lo + (hi - lo) / 2u;

		if (kpnp_pacing_may_send(d->pacing, mid, now, &at_least)) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	return lo;
}

/* 5.4: the losses whose period ran out by now go back to their streams. */
static void settle_losses(kpnp_delivery *d, kpnp_time_us now)
{
	kpnp_ack_report rep;

	do {
		if (kpnp_ackwin_on_time(d->ack, now, &rep) != KPNP_OK) {
			return;
		}
		kpnp_delivery_route_report(d, &rep);
	} while (rep.more);
}

/* Whether a stream may have bytes to send: some never sent, or some sent and not acknowledged (which may be lost). */
static bool streams_pending(const kpnp_delivery *d)
{
	size_t s;

	for (s = 0u; s < 2u && d->tx[s] != NULL; s++) {
		const kpnp_stream_counts *c = kpnp_stream_tx_counts(d->tx[s]);

		if (d->tx_queued[s] > c->sent || kpnp_stream_tx_unacked(d->tx[s]).v < c->sent) {
			return true;
		}
	}
	return false;
}

#ifndef KPNP_STATS_OFF
/* Whether a stream has unsent bytes that the peer's window (or the pre-HELLO limit) holds back. */
static bool window_blocked(const kpnp_delivery *d)
{
	size_t s;

	for (s = 0u; s < 2u && d->tx[s] != NULL; s++) {
		const kpnp_stream_counts *c = kpnp_stream_tx_counts(d->tx[s]);

		if (d->tx_queued[s] > c->sent && c->sent >= kpnp_delivery_send_limit(d, kpnp_stream_id_of((uint32_t)s)).v) {
			return true;
		}
	}
	return false;
}

/* Stream bytes wait for room in the history or the send window (the 4096 bytes before the peer's HELLO included),
   whatever the rate allows at the moment: a poll the rate holds neither starts nor ends a stall. */
static bool stalled_now(const kpnp_delivery *d, const kpnp_delivery_build *b, bool pending)
{
	return (b->streams_ok == 0u && pending) || window_blocked(d);
}

/* Stream bytes wait for room in the history or the send window: the time they wait is counted. */
static void note_stall(kpnp_delivery *d, bool stalled, kpnp_time_us now)
{
	if (stalled && d->tx_stalled == 0u) {
		d->tx_stalled = 1u;
		d->tx_stalled_since = now;
	} else if (!stalled && d->tx_stalled != 0u) {
		uint64_t add = kpnp_time_since(now, d->tx_stalled_since).v;

		d->counts.window_stalled.v = add > UINT64_MAX - d->counts.window_stalled.v
			? UINT64_MAX : d->counts.window_stalled.v + add;
		d->tx_stalled = 0u;
	}
}
#endif

/* 5.3, 5.6: an acknowledgement is due, or nothing has been sent for the keep-alive interval. */
static bool owes_datagram(const kpnp_delivery *d, kpnp_time_us now)
{
	return !kpnp_time_lt(now, kpnp_ackwin_ack_due(d->ack)) || kpnp_pacing_keepalive_due(d->pacing, now);
}

/* 5.5, REQ-RATE-004, -007: a datagram that carries no message, or the keep-alive's PAD when none may go. The
   datagram of b has no message yet. */
static kpnp_result send_without_messages(kpnp_delivery *d, kpnp_delivery_build *b, size_t hlen, kpnp_time_us now,
	size_t *len)
{
	if (!kpnp_pacing_may_send_empty(d->pacing)) {
		b->limit = rate_room(d, hlen + LEAST_MESSAGE, now);
		if (b->limit == 0u) {
			return wait_until(d, d->tx_rate_at, len);
		}
		if (!kpnp_delivery_put_pad(b)) {
			return quiet(d, len);
		}
	}
	return emit(d, b, hlen, now, len);
}

static kpnp_result poll_open(kpnp_delivery *d, kpnp_time_us now, kpnp_mspan out, size_t *len)
{
	kpnp_delivery_build b;
	size_t hlen = header_len(d);
	bool pending;

	settle_losses(d, now);
	kpnp_delivery_direct_expire(d, now);
	memset(&b, 0, sizeof b);
	b.base = out.p;
	b.pos = hlen;
	b.streams_ok = kpnp_ackwin_history_full(d->ack) ? 0u : 1u;
	pending = streams_pending(d);
	d->tx_blocked = 0u;
	b.limit = hlen;
	if (kpnp_delivery_direct_bytes(d) > 0u || (b.streams_ok != 0u && pending) ||
		(d->cfg.grease != 0u && d->tx_hello_done != 0u && d->tx_grease_sent == 0u)) {
		b.limit = rate_room(d, hlen + wanted_bytes(d, kpnp_pacing_mtu(d->pacing) - hlen), now);
		if (b.limit > hlen) {
			kpnp_delivery_compose(d, &b);
		}
	}
	KPNP_COUNT(note_stall(d, stalled_now(d, &b, pending), now));
	if (b.messages > 0u) {
		return emit(d, &b, hlen, now, len);
	}
	if (!owes_datagram(d, now)) {
		return d->tx_blocked != 0u ? wait_until(d, d->tx_rate_at, len) : quiet(d, len);
	}
	b.limit = hlen;
	return send_without_messages(d, &b, hlen, now, len);
}

/* 5.6, REQ-CLOSE-006, -018: the CLOSE copies, each a datagram that holds the CLOSE and no other message. */
static kpnp_result poll_close(kpnp_delivery *d, kpnp_time_us now, kpnp_mspan out, size_t *len)
{
	kpnp_delivery_build b;
	kpnp_writer w;
	kpnp_close cl;
	size_t hlen = header_len(d);
	uint32_t copy = KPNP_DELIVERY_CLOSE_COPIES - d->tx_close_left;
	kpnp_time_us due = copy == 0u ? now : kpnp_pacing_close_time(d->pacing, d->tx_close_first, copy);
	kpnp_time_us last;
	kpnp_time_us at;

	if (copy > 0u && kpnp_time_add(d->tx_close_first, kpnp_dur_of(CLOSE_WINDOW_US), &last) && kpnp_time_lt(last, now)) {
		d->state = KPNP_DSTATE_ENDED;
		d->tx_close_left = 0u;
		return quiet(d, len);
	}
	if (kpnp_time_lt(now, due)) {
		return wait_until(d, due, len);
	}
	memset(&b, 0, sizeof b);
	memset(&cl, 0, sizeof cl);
	cl.size = (uint32_t)sizeof cl;
	cl.reason = d->end.reason;
	cl.text = d->end.text;
	b.base = out.p;
	b.limit = kpnp_pacing_mtu(d->pacing);
	kpnp_writer_init(&w, kpnp_mspan_of(b.base + hlen, b.limit - hlen));
	kpnp_write_varint(&w, KPNP_MSG_CLOSE);
	kpnp_write_varint(&w, kpnp_varint_size(cl.reason.v) + cl.text.n);
	kpnp_close_put(&w, &cl);
	b.pos = hlen + kpnp_writer_written(&w).n;
	b.messages = 1u;
	if (!kpnp_pacing_may_send(d->pacing, b.pos, now, &at)) {
		return wait_until(d, at, len);
	}
	if (emit(d, &b, hlen, now, len) != KPNP_OK) {
		return quiet(d, len);
	}
	if (d->state == KPNP_DSTATE_ENDED) {
		return KPNP_OK; /* that copy was the 16384th datagram unacknowledged */
	}
	d->tx_close_first = copy == 0u ? now : d->tx_close_first;
	d->tx_close_left--;
	d->state = d->tx_close_left == 0u ? KPNP_DSTATE_ENDED : d->state;
	return KPNP_OK;
}

kpnp_result kpnp_delivery_poll(kpnp_delivery *d, kpnp_time_us now, kpnp_mspan out, size_t *len)
{
	if (d == NULL || len == NULL || (out.p == NULL && out.n != 0u) || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (out.n < kpnp_pacing_mtu(d->pacing)) {
		return KPNP_E_BUFFER;
	}
	d->now = now;
	d->tx_quiet = 0u;
	if (d->state == KPNP_DSTATE_CLOSING) {
		return poll_close(d, now, out, len);
	}
	if (d->state == KPNP_DSTATE_ENDED) {
		return KPNP_EMPTY;
	}
	if (kpnp_pacing_idle_expired(d->pacing, now)) {
		give_up(d, KPNP_DIAG_GIVEN_UP_SILENCE);
		return KPNP_EMPTY;
	}
	return poll_open(d, now, out, len);
}

/* Keeps t as the wake when it is later than `after` and earlier than the wake so far: a timer at or before the
   quiet poll was dealt with by it (acted on, or held by the rate, which has its own time). */
static void later_wake(kpnp_time_us *wake, kpnp_time_us t, kpnp_time_us after)
{
	if (kpnp_time_lt(after, t) && kpnp_time_lt(t, *wake)) {
		*wake = t;
	}
}

kpnp_time_us kpnp_delivery_wake(const kpnp_delivery *d)
{
	kpnp_time_us wake = kpnp_time_never();

	if (d == NULL || d->state == KPNP_DSTATE_ENDED) {
		return kpnp_time_never();
	}
	if (d->tx_quiet == 0u || d->tx_quiet_received != d->rx_received) {
		return d->now;
	}
	if (d->tx_blocked != 0u) {
		later_wake(&wake, d->tx_rate_at, d->tx_quiet_at);
	}
	if (d->state == KPNP_DSTATE_OPEN) {
		later_wake(&wake, kpnp_ackwin_wake(d->ack), d->tx_quiet_at);
		later_wake(&wake, kpnp_pacing_wake(d->pacing), d->tx_quiet_at);
		later_wake(&wake, kpnp_delivery_direct_wake(d), d->tx_quiet_at);
	}
	return wake;
}
