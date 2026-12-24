/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the sender chooses where the RFC leaves it to the sender (5.5: how a sender fills its datagrams, 6.3: which
   reserved type it sends, 5.6: what a keep-alive holds). Each choice is one function or constant here, and the
   direct queue it draws from.

   The fill order of a datagram (5.5: "how a sender divides its allowance between stream data and other messages is
   its own policy"): stream 0, lost bytes first, and at most half the room while direct messages wait; the direct
   messages, oldest first; the rest of stream 0; stream 1; the reserved type once. Stream 0 comes first and is
   limited so that neither the reliable bytes nor the direct messages can starve the other: a direct message larger
   than the half left to it (a snapshot part near the mtu) goes first in the next datagram. Two direct messages of
   one non-zero group (the parts of one snapshot, 8.4) never share a datagram: the second waits for the next. */

#include <stdbool.h>
#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "conn/kpnp_delivery_impl.h"

/* 6.3, REQ-UNKNOWN-006: the reserved types a sender may use are the even types 48 to 62; eight of them are
   chosen by the connection identifier. */
#define GREASE_FIRST 48u
#define GREASE_CHOICES 8u
/* The share of the room that stream 0's first stage takes: one over this. */
#define FIRST_STAGE_SHARE 2u
/* The least message: a type and a length of zero. */
#define LEAST_MESSAGE 2u

kpnp_msg_type kpnp_delivery_grease_type(kpnp_conn_id conn)
{
	return kpnp_msg_type_of(GREASE_FIRST + 2u * (conn.v % GREASE_CHOICES));
}

/* ---- the direct queue: entries of a header and the body, oldest first ---- */

typedef struct direct_hdr {
	uint64_t expires;
	uint64_t group;
	uint64_t type;
	uint64_t len;
} direct_hdr;

_Static_assert(sizeof(direct_hdr) == KPNP_DELIVERY_DIRECT_ENTRY, "the entry overhead kpnp_delivery.h states");

static direct_hdr hdr_at(const kpnp_delivery *d, size_t at)
{
	direct_hdr h;

	memcpy(&h, d->direct_buf + at, sizeof h);
	return h;
}

static size_t entry_size(const direct_hdr *h)
{
	return sizeof *h + (size_t)h->len;
}

/* The bytes of the message in a datagram: the type, the length, the body. */
static size_t framed_size(const direct_hdr *h)
{
	return kpnp_varint_size(h->type) + kpnp_varint_size(h->len) + (size_t)h->len;
}

size_t kpnp_delivery_body_max(const kpnp_delivery *d, kpnp_msg_type t)
{
	size_t mtu = kpnp_pacing_mtu(d->pacing);
	size_t room;
	size_t n;

	if (mtu <= KPNP_HEADER_WITH_ACK + kpnp_varint_size(t.v) + 1u) {
		return 0u;
	}
	room = mtu - KPNP_HEADER_WITH_ACK - kpnp_varint_size(t.v);
	n = room - 1u;
	while (n > 0u && kpnp_varint_size(n) + n > room) {
		n--;
	}
	return n;
}

/* Takes the `bytes` of the queue at `at` off. */
static void direct_drop(kpnp_delivery *d, size_t at, size_t bytes)
{
	memmove(d->direct_buf + at, d->direct_buf + at + bytes, d->direct_used - at - bytes);
	d->direct_used -= bytes;
}

/* The bytes the waiting messages of non-zero groups below `below` take in the queue. */
static size_t group_bytes(const kpnp_delivery *d, uint64_t below)
{
	size_t total = 0u;
	size_t at = 0u;

	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);

		total += h.group != 0u && h.group < below ? entry_size(&h) : 0u;
		at += entry_size(&h);
	}
	return total;
}

/* The group of the oldest waiting message of a non-zero group below `below`; zero when there is none. */
static uint64_t oldest_group(const kpnp_delivery *d, uint64_t below)
{
	size_t at = 0u;

	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);

		if (h.group != 0u && h.group < below) {
			return h.group;
		}
		at += entry_size(&h);
	}
	return 0u;
}

/* 8.4: every waiting part of the group is dropped and counted: a snapshot with a part missing is never used, so
   the rest would spend the rate for nothing. A head deferred for stream 0 (tx_direct_first) stays first unless it
   is dropped. */
static void drop_group(kpnp_delivery *d, uint64_t group)
{
	size_t at = 0u;

	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);

		if (h.group != group) {
			at += entry_size(&h);
			continue;
		}
		d->tx_direct_first = at == 0u ? 0u : d->tx_direct_first;
		direct_drop(d, at, entry_size(&h));
		KPNP_COUNT(d->counts.direct_dropped++);
		d->counts.parts_replaced++;
	}
}

/* 8.4: the snapshots of non-zero groups below `group` give way, oldest first and each with all its waiting parts,
   until need bytes are free; false, with nothing dropped, when all of them would not free enough. */
/* The bytes the queue takes for a message of group: its free bytes and, for a non-zero group, those of the waiting
   messages of non-zero groups below it, which give way (8.4); a message of no group has the free bytes only. */
static size_t queue_room(const kpnp_delivery *d, uint64_t group)
{
	return d->direct_cap - d->direct_used + (group != 0u ? group_bytes(d, group) : 0u);
}

static bool give_way(kpnp_delivery *d, uint64_t group, size_t need)
{
	if (queue_room(d, group) < need) {
		return false;
	}
	while (d->direct_cap - d->direct_used < need) {
		uint64_t oldest = oldest_group(d, group);

		if (oldest == 0u) {
			return false; /* not reached: the bytes were counted above */
		}
		drop_group(d, oldest);
	}
	return true;
}

kpnp_result kpnp_delivery_direct_put(kpnp_delivery *d, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires,
	kpnp_snap_num group)
{
	direct_hdr h;

	h.expires = expires.v;
	h.group = group.v;
	h.type = t.v;
	h.len = body.n;
	if (entry_size(&h) > d->direct_cap - d->direct_used &&
		(h.group == 0u || !give_way(d, h.group, entry_size(&h)))) {
		return KPNP_E_BUFFER;
	}
	memcpy(d->direct_buf + d->direct_used, &h, sizeof h);
	if (body.n > 0u) {
		memcpy(d->direct_buf + d->direct_used + sizeof h, body.p, body.n);
	}
	d->direct_used += sizeof h + body.n;
	return KPNP_OK;
}

size_t kpnp_delivery_direct_room(const kpnp_delivery *d)
{
	return kpnp_delivery_direct_room_for(d, kpnp_snap_num_of(UINT64_MAX));
}

size_t kpnp_delivery_direct_room_for(const kpnp_delivery *d, kpnp_snap_num group)
{
	if (d == NULL || d->state != KPNP_DSTATE_OPEN) {
		return 0u;
	}
	return queue_room(d, group.v);
}

size_t kpnp_delivery_direct_flush(kpnp_delivery *d)
{
	size_t n = 0u;
	size_t at = 0u;

	if (d == NULL) {
		return 0u;
	}
	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);

		at += entry_size(&h);
		n++;
	}
	KPNP_COUNT(d->counts.direct_dropped += n);
	d->direct_used = 0u;
	d->tx_direct_first = 0u;
	return n;
}

void kpnp_delivery_direct_expire(kpnp_delivery *d, kpnp_time_us now)
{
	size_t at = 0u;

	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);
		size_t size = entry_size(&h);

		if (now.v > h.expires) {
			kpnp_msg_type t = kpnp_msg_type_of(h.type);

			direct_drop(d, at, size);
			KPNP_COUNT(d->counts.direct_dropped++);
			kpnp_delivery_note_diag(d, KPNP_DIAG_DIRECT_EXPIRED, KPNP_OK, &t);
		} else {
			at += size;
		}
	}
}

kpnp_time_us kpnp_delivery_direct_wake(const kpnp_delivery *d)
{
	kpnp_time_us wake = kpnp_time_never();
	size_t at = 0u;

	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);

		if (h.expires < UINT64_MAX && h.expires + 1u < wake.v) {
			wake = kpnp_time_of(h.expires + 1u);
		}
		at += entry_size(&h);
	}
	return wake;
}

size_t kpnp_delivery_direct_bytes(const kpnp_delivery *d)
{
	size_t total = 0u;
	size_t at = 0u;

	while (at < d->direct_used) {
		direct_hdr h = hdr_at(d, at);

		total += framed_size(&h);
		at += entry_size(&h);
	}
	return total;
}

/* ---- the stages of a datagram ---- */

static kpnp_writer room_writer(kpnp_delivery_build *b, size_t cap)
{
	kpnp_writer w;
	size_t room = b->limit - b->pos;

	kpnp_writer_init(&w, kpnp_mspan_of(b->base + b->pos, room < cap ? room : cap));
	return w;
}

/* 5.3, section 7.2's reading of "sent its HELLO": the datagram that carries the last byte of the first message of
   stream 0 starts the own ack_delay. */
static void note_hello(kpnp_delivery *d, const kpnp_ack_range *r)
{
	if (d->tx_hello_done == 0u && d->tx_hello_end != 0u && r->off.v + r->len >= d->tx_hello_end) {
		d->tx_hello_done = 1u;
		kpnp_ackwin_own_ack_delay(d->ack, d->cfg.own.ack_delay);
	}
}

/* One stream's bytes, as many ranges as the room and the datagram's table take, within cap bytes. */
static void stage_stream(kpnp_delivery *d, kpnp_delivery_build *b, uint32_t s, size_t cap)
{
	while (b->ranges_n < KPNP_ACKWIN_RANGES && cap > 0u) {
		kpnp_writer w = room_writer(b, cap);
		kpnp_ack_range r;
		kpnp_dur_us backoff;
		size_t n;

		if (kpnp_stream_tx_fill(d->tx[s], kpnp_delivery_send_limit(d, kpnp_stream_id_of(s)), &w, &r, &backoff) != KPNP_OK) {
			return;
		}
		n = kpnp_writer_written(&w).n;
		b->pos += n;
		cap -= n < cap ? n : cap;
		b->ranges[b->ranges_n++] = r;
		b->messages++;
		if (kpnp_dur_lt(b->period, backoff)) {
			b->period = backoff;
		}
		if (s == 0u) {
			note_hello(d, &r);
		}
	}
}

/* 8.4: whether a message of the non-zero group is among the first `taken` bytes of the queue (put in this
   datagram). */
static bool group_taken(const kpnp_delivery *d, size_t taken, uint64_t group)
{
	size_t at = 0u;

	while (group != 0u && at < taken) {
		direct_hdr h = hdr_at(d, at);

		if (h.group == group) {
			return true;
		}
		at += entry_size(&h);
	}
	return false;
}

/* The direct messages that fit, oldest first, stopping at the first that does not, or that is of a group the
   datagram already holds (they keep their order). */
static void stage_direct(kpnp_delivery *d, kpnp_delivery_build *b)
{
	size_t taken = 0u;

	while (taken < d->direct_used) {
		direct_hdr h = hdr_at(d, taken);
		kpnp_writer w;

		if (framed_size(&h) > b->limit - b->pos || group_taken(d, taken, h.group)) {
			break;
		}
		w = room_writer(b, framed_size(&h));
		kpnp_write_varint(&w, h.type);
		kpnp_write_run(&w, kpnp_span_of(d->direct_buf + taken + sizeof h, (size_t)h.len));
		b->pos += framed_size(&h);
		b->messages++;
		taken += entry_size(&h);
	}
	if (taken > 0u) {
		direct_drop(d, 0u, taken);
	}
}

/* 6.3, REQ-UNKNOWN-006: the reserved type goes once, after the bytes of the HELLO. */
static void stage_grease(kpnp_delivery *d, kpnp_delivery_build *b)
{
	kpnp_writer w;

	if (d->cfg.grease == 0u || d->tx_hello_done == 0u || d->tx_grease_sent != 0u ||
		b->limit - b->pos < LEAST_MESSAGE) {
		return;
	}
	w = room_writer(b, LEAST_MESSAGE);
	kpnp_write_varint(&w, kpnp_delivery_grease_type(d->cfg.conn).v);
	kpnp_write_varint(&w, 0u);
	b->pos += LEAST_MESSAGE;
	b->messages++;
	d->tx_grease_sent = 1u;
}

void kpnp_delivery_compose(kpnp_delivery *d, kpnp_delivery_build *b)
{
	size_t room = b->limit - b->pos;
	size_t waiting = d->direct_used;

	if (b->streams_ok != 0u && d->tx_direct_first == 0u) {
		/* with no direct message waiting, stream 0 takes the room in one STREAM message */
		stage_stream(d, b, 0u, waiting > 0u ? room / FIRST_STAGE_SHARE : room);
	}
	stage_direct(d, b);
	/* a direct message that did not fit beside stream 0's share goes first in the next datagram */
	d->tx_direct_first = d->direct_used > 0u && d->direct_used == waiting ? 1u : 0u;
	if (b->streams_ok != 0u) {
		stage_stream(d, b, 0u, b->limit - b->pos);
		if (d->tx[1] != NULL) {
			stage_stream(d, b, 1u, b->limit - b->pos);
		}
	}
	stage_grease(d, b);
}

bool kpnp_delivery_put_pad(kpnp_delivery_build *b)
{
	kpnp_writer w;

	if (b->limit - b->pos < LEAST_MESSAGE) {
		return false;
	}
	w = room_writer(b, LEAST_MESSAGE);
	kpnp_write_varint(&w, KPNP_MSG_PAD);
	kpnp_write_varint(&w, 0u);
	b->pos += LEAST_MESSAGE;
	b->messages++;
	return true;
}
