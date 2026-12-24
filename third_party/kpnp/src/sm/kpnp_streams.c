/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The two reliable streams (Sections 6.1, 6.4), declared in sm/kpnp_streams.h.

   The sender keeps the queued messages in a ring from U, and a table of segments that covers [U, first byte never
   sent) without a gap: each segment is in flight, lost or acknowledged. The segments are the ranges the
   acknowledgement window was given, so an acknowledgement or a loss finds its range as one segment; a range that
   falls inside one segment, or over several, splits and joins them. A table that has no room for a split marks the
   whole segment lost, and one that has no room to cut a lost segment for a smaller datagram folds its last two
   segments into one lost segment: bytes sent again that the peer holds already have no effect (REQ-STREAM-004).

   The receiver keeps three areas after its record: a bitmap and a ring of the window's size plus the bytes of the
   largest datagram, which hold the bytes from C (the first byte not yet moved to the message buffer) to C + W +
   KPNP_MTU_MAX, and the message buffer. D, the contiguous bytes received, never lags: bytes below D that did not fit
   the message buffer wait in the ring (D - C of them) until the caller takes the whole messages. A caller that
   takes them after each datagram leaves C = D, so the bytes of the next datagram never pass C + W + KPNP_MTU_MAX. */

#include "sm/kpnp_streams.h"

#include <stdbool.h>
#include <string.h>

#include "base/kpnp_arith.h"
#include "codec/kpnp_control.h"
#include "kpnp/diag.h"
#include "kpnp/types.h"

/* The type and the length of a message, a varint each, before its body. */
#define STREAM_TYPE_LENGTH_BYTES 20u

enum { SEG_SENT = 1, SEG_LOST = 2, SEG_ACKED = 3 };

typedef struct tx_seg {
	uint64_t off;
	uint64_t len;
	kpnp_dur_us backoff;
	uint32_t state;
	uint32_t pad;
} tx_seg;

struct kpnp_stream_tx {
	kpnp_stream_id id;
	size_t queue_bytes;
	size_t seg_cap;
	size_t seg_n;
	uint64_t unacked;    /* U */
	uint64_t queued_end; /* the offset after the last queued byte */
	uint64_t sent_hi;    /* the first offset never sent */
	tx_seg *segs;
	uint8_t *queue;
	kpnp_stream_counts counts;
};

struct kpnp_stream_rx {
	kpnp_stream_id id;
	uint64_t window;
	uint64_t ring_bytes; /* the window plus KPNP_MTU_MAX */
	uint64_t max_message;
	uint64_t consumed;  /* C: bytes below it have left the ring for the message buffer */
	uint64_t delivered; /* D */
	uint64_t held;      /* bytes received at offsets from D on */
	uint64_t scanned;   /* the offset of the first message kpnp_stream_rx_scan has not passed */
	size_t msg_cap;
	size_t msg_rd;
	size_t msg_wr;
	uint8_t *bitmap;
	uint8_t *ring;
	uint8_t *msg;
	kpnp_stream_counts counts;
};

static const kpnp_stream_counts no_counts = {0u, 0u, 0u, 0u};

/* A uint64_t as a size_t, SIZE_MAX when it does not fit. */
static size_t size_of_u64(uint64_t v)
{
	return v > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)v;
}

static uint64_t u64_min(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static uint64_t u64_max(uint64_t a, uint64_t b)
{
	return a > b ? a : b;
}

/* ---- the sender: the segment table ---- */

static uint64_t seg_end(const tx_seg *g)
{
	return g->off + g->len;
}

/* The index of the first segment that ends after off. */
static size_t seg_find(const kpnp_stream_tx *s, uint64_t off)
{
	size_t lo = 0u;
	size_t hi = s->seg_n;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2u;

		if (seg_end(&s->segs[mid]) > off) {
			hi = mid;
		} else {
			lo = mid + 1u;
		}
	}
	return lo;
}

/* Puts g before the segment at idx; false when the table is full. */
static bool seg_insert(kpnp_stream_tx *s, size_t idx, tx_seg g)
{
	if (s->seg_n == s->seg_cap) {
		return false;
	}
	memmove(&s->segs[idx + 1u], &s->segs[idx], (s->seg_n - idx) * sizeof s->segs[0]);
	s->segs[idx] = g;
	s->seg_n++;
	return true;
}

static void seg_remove(kpnp_stream_tx *s, size_t idx)
{
	memmove(&s->segs[idx], &s->segs[idx + 1u], (s->seg_n - idx - 1u) * sizeof s->segs[0]);
	s->seg_n--;
}

/* Cuts the segment at idx in two at the offset at, which lies inside it; false when the table is full. */
static bool seg_split(kpnp_stream_tx *s, size_t idx, uint64_t at)
{
	tx_seg right = s->segs[idx];

	if (!seg_insert(s, idx + 1u, right)) {
		return false;
	}
	s->segs[idx].len = at - s->segs[idx].off;
	s->segs[idx + 1u].off = at;
	s->segs[idx + 1u].len -= s->segs[idx].len;
	return true;
}

/* Whether marking a segment in this state as `to` changes it: an acknowledgement ends any state but its own, a
   loss only concerns bytes in flight. */
static bool seg_affected(uint32_t state, uint32_t to)
{
	return to == SEG_ACKED ? state != SEG_ACKED : state == SEG_SENT;
}

/* What a mark does: the bytes [a, b) become `to`, with the back-off of a lost segment. */
typedef struct seg_mark_op {
	uint64_t a;
	uint64_t b;
	uint32_t to;
	kpnp_dur_us backoff;
} seg_mark_op;

/* Cuts the segment at idx so that the part inside [op->a, op->b) is a segment of its own; returns whether it is
   (false when the table had no room, and idx is then the segment to treat whole). *idx is the part's index. */
static bool seg_isolate(kpnp_stream_tx *s, size_t *idx, const seg_mark_op *op)
{
	uint64_t lo = u64_max(op->a, s->segs[*idx].off);
	uint64_t hi = u64_min(op->b, seg_end(&s->segs[*idx]));

	if (lo > s->segs[*idx].off) {
		if (!seg_split(s, *idx, lo)) {
			return false;
		}
		(*idx)++;
	}
	return hi >= seg_end(&s->segs[*idx]) || seg_split(s, *idx, hi);
}

/* Marks the part of the segment at idx that lies in [op->a, op->b), splitting the segment where it must. Returns
   the index after the marked part. */
static size_t seg_mark_one(kpnp_stream_tx *s, size_t idx, const seg_mark_op *op)
{
	uint32_t to = op->to;
	kpnp_dur_us backoff = op->backoff;

	if (!seg_affected(s->segs[idx].state, to)) {
		return idx + 1u;
	}
	if (!seg_isolate(s, &idx, op)) {
		/* no room to split: the whole segment is sent again; a late acknowledgement leaves a lost one alone */
		if (to == SEG_ACKED && s->segs[idx].state == SEG_LOST) {
			return idx + 1u;
		}
		backoff = to == SEG_LOST ? backoff : kpnp_dur_of(0u);
		to = SEG_LOST;
	}
	s->segs[idx].state = to;
	s->segs[idx].backoff = backoff;
	return idx + 1u;
}

static void seg_mark(kpnp_stream_tx *s, uint64_t a, uint64_t b, uint32_t to, kpnp_dur_us backoff)
{
	seg_mark_op op;
	size_t idx = seg_find(s, a);

	op.a = a;
	op.b = b;
	op.to = to;
	op.backoff = backoff;
	while (idx < s->seg_n && s->segs[idx].off < b) {
		idx = seg_mark_one(s, idx, &op);
	}
}
/* Joins neighbours that are both in `state` with the same back-off, to free entries. */
static void seg_join(kpnp_stream_tx *s, uint32_t state)
{
	size_t out = 0u;
	size_t i;

	for (i = 0u; i < s->seg_n; i++) {
		bool join = out > 0u && s->segs[out - 1u].state == state && s->segs[i].state == state &&
		            kpnp_dur_eq(s->segs[out - 1u].backoff, s->segs[i].backoff);

		if (join) {
			s->segs[out - 1u].len += s->segs[i].len;
		} else {
			s->segs[out++] = s->segs[i];
		}
	}
	s->seg_n = out;
}

/* After acknowledgements: acknowledged neighbours join, and an acknowledged first segment moves U. */
static void seg_settle(kpnp_stream_tx *s)
{
	seg_join(s, SEG_ACKED);
	if (s->seg_n > 0u && s->segs[0].state == SEG_ACKED) {
		s->unacked += s->segs[0].len;
		seg_remove(s, 0u);
	}
}

/* ---- the sender: the queue ---- */

/* Copies n bytes to the queue at the stream offset off, round the end of the ring when it must. */
static void queue_put(kpnp_stream_tx *s, uint64_t off, const uint8_t *src, size_t n)
{
	size_t at = (size_t)(off % s->queue_bytes);
	size_t first = s->queue_bytes - at;

	if (n == 0u) {
		return;
	}
	if (first > n) {
		first = n;
	}
	memcpy(&s->queue[at], src, first);
	if (n > first) {
		memcpy(s->queue, src + first, n - first);
	}
}

size_t kpnp_stream_tx_size(size_t queue_bytes, size_t segments)
{
	return kpnp_size_add(kpnp_size_add(sizeof(kpnp_stream_tx), queue_bytes),
		kpnp_size_mul(segments, sizeof(tx_seg)));
}

kpnp_result kpnp_stream_tx_init(kpnp_stream_tx *s, kpnp_stream_id id, size_t queue_bytes, size_t segments)
{
	if (s == NULL || queue_bytes == 0u || segments < KPNP_STREAM_TX_SEGMENTS_MIN) {
		return KPNP_E_INVALID;
	}
	if (kpnp_stream_tx_size(queue_bytes, segments) == SIZE_MAX) {
		return KPNP_E_NOMEM;
	}
	memset(s, 0, sizeof *s);
	s->id = id;
	s->queue_bytes = queue_bytes;
	s->seg_cap = segments;
	s->segs = (tx_seg *)(s + 1);
	s->queue = (uint8_t *)(s->segs + segments);
	return KPNP_OK;
}

size_t kpnp_stream_tx_room_under(const kpnp_stream_tx *s, kpnp_stream_off limit)
{
	uint64_t room;
	uint64_t window;

	if (s == NULL) {
		return 0u;
	}
	room = s->queue_bytes - (s->queued_end - s->unacked);
	if (room > UINT64_MAX - s->queued_end) {
		room = UINT64_MAX - s->queued_end;
	}
	window = s->queued_end < limit.v ? limit.v - s->queued_end : 0u;
	return (size_t)(s->id.v == 1u && window < room ? window : room);
}

/* Whether the queue has room for total more bytes: the room kpnp_stream_tx_room_under gives (REQ-STREAM-007). */
static bool queue_has_room(const kpnp_stream_tx *s, size_t total, kpnp_stream_off limit)
{
	return total <= kpnp_stream_tx_room_under(s, limit);
}

kpnp_result kpnp_stream_tx_message(kpnp_stream_tx *s, kpnp_msg_type t, kpnp_span body, uint64_t peer_max_message,
	kpnp_stream_off limit)
{
	uint8_t head[STREAM_TYPE_LENGTH_BYTES];
	kpnp_writer w;
	kpnp_span hb;
	size_t total;

	if (s == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	if (body.n > peer_max_message) {
		return KPNP_E_LIMIT;
	}
	total = kpnp_framed_size(t, body.n); /* what the queue takes: type, length, body */
	if (!queue_has_room(s, total, limit)) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, kpnp_mspan_of(head, sizeof head));
	kpnp_write_varint(&w, t.v);
	kpnp_write_varint(&w, body.n);
	hb = kpnp_writer_written(&w);
	queue_put(s, s->queued_end, hb.p, hb.n);
	queue_put(s, s->queued_end + hb.n, body.p, body.n);
	s->queued_end += total;
	return KPNP_OK;
}

/* ---- the sender: what goes into a datagram ---- */

/* The range fill sends next: the first lost segment below the limit, else the bytes never sent. */
typedef struct tx_pick {
	uint64_t off;
	uint64_t avail;
	size_t seg;     /* the lost segment, when lost */
	bool lost;
	kpnp_dur_us backoff;
} tx_pick;

static bool tx_pick_next(const kpnp_stream_tx *s, uint64_t limit, tx_pick *p)
{
	size_t i;

	for (i = 0u; i < s->seg_n; i++) {
		const tx_seg *g = &s->segs[i];

		if (g->state == SEG_LOST && g->off < limit) {
			p->off = g->off;
			p->avail = u64_min(g->len, limit - g->off);
			p->seg = i;
			p->lost = true;
			p->backoff = g->backoff;
			return true;
		}
	}
	if (s->sent_hi >= s->queued_end || s->sent_hi >= limit) {
		return false;
	}
	p->off = s->sent_hi;
	p->avail = u64_min(s->queued_end - s->sent_hi, limit - s->sent_hi);
	p->seg = 0u;
	p->lost = false;
	p->backoff = kpnp_dur_of(0u);
	return true;
}

/* How many of the avail bytes at the stream offset off a STREAM message can carry in room bytes, and one ring run
   (the bytes of one memcpy); 0 when not even one byte fits. */
static size_t tx_fit(const kpnp_stream_tx *s, uint64_t off, uint64_t avail, size_t room)
{
	size_t fixed = kpnp_varint_size(s->id.v) + kpnp_varint_size(off);
	size_t run = s->queue_bytes - (size_t)(off % s->queue_bytes);
	size_t n = size_of_u64(avail);

	n = n < run ? n : run;
	n = n < room ? n : room;
	while (n > 0u) {
		size_t body = fixed + n;
		size_t total = kpnp_varint_size(KPNP_MSG_STREAM) + kpnp_varint_size(body) + body;

		if (total <= room) {
			return n;
		}
		n = n <= total - room ? 0u : n - (total - room);
	}
	return 0u;
}

static void tx_write_stream(const kpnp_stream_tx *s, uint64_t off, size_t n, kpnp_writer *w)
{
	kpnp_stream m;

	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	m.stream = s->id;
	m.offset = kpnp_stream_off_of(off);
	m.data = kpnp_span_of(&s->queue[off % s->queue_bytes], n);
	kpnp_write_varint(w, KPNP_MSG_STREAM);
	kpnp_write_varint(w, kpnp_varint_size(m.stream.v) + kpnp_varint_size(off) + n);
	kpnp_stream_put(w, &m);
}

/* The sent bytes join the table: a lost segment sent again, or a new one at the end. */
static void tx_commit(kpnp_stream_tx *s, const tx_pick *p, size_t n)
{
	if (p->lost) {
		if (n < s->segs[p->seg].len) {
			(void)seg_split(s, p->seg, p->off + n);
		}
		s->segs[p->seg].state = SEG_SENT;
		s->segs[p->seg].backoff = kpnp_dur_of(0u);
		s->counts.resent += n;
		return;
	}
	{
		tx_seg g;

		g.off = p->off;
		g.len = n;
		g.backoff = kpnp_dur_of(0u);
		g.state = SEG_SENT;
		g.pad = 0u;
		(void)seg_insert(s, s->seg_n, g);
		s->sent_hi += n;
		s->counts.sent += n;
	}
}

/* Folds the last two segments into one lost segment with the longer back-off, to free an entry: their bytes go
   again, and those the peer holds already have no effect. */
static void seg_fold_tail(kpnp_stream_tx *s)
{
	tx_seg *a = &s->segs[s->seg_n - 2u];
	const tx_seg *b = &s->segs[s->seg_n - 1u];

	a->len += b->len;
	a->state = SEG_LOST;
	if (kpnp_dur_lt(a->backoff, b->backoff)) {
		a->backoff = b->backoff;
	}
	s->seg_n--;
}

/* The range to send and how many of its bytes fit room; false when nothing may go. A full table sends new bytes
   only after a range in flight is resolved, but never stalls a lost segment that must be cut: it folds the tail. */
static bool tx_choose(kpnp_stream_tx *s, uint64_t limit, size_t room, tx_pick *p, size_t *n)
{
	if (!tx_pick_next(s, limit, p)) {
		return false;
	}
	*n = tx_fit(s, p->off, p->avail, room);
	if (*n == 0u || s->seg_n < s->seg_cap || (p->lost && *n == s->segs[p->seg].len)) {
		return *n > 0u;
	}
	if (!p->lost) {
		return false;
	}
	seg_fold_tail(s);
	if (!tx_pick_next(s, limit, p)) {
		return false;
	}
	*n = tx_fit(s, p->off, p->avail, room);
	return *n > 0u;
}

kpnp_result kpnp_stream_tx_fill(kpnp_stream_tx *s, kpnp_stream_off limit, kpnp_writer *w, kpnp_ack_range *r,
	kpnp_dur_us *backoff)
{
	tx_pick p;
	size_t n;

	if (s == NULL || w == NULL || r == NULL || backoff == NULL) {
		return KPNP_E_INVALID;
	}
	*backoff = kpnp_dur_of(0u);
	if (s->seg_n == s->seg_cap) {
		seg_join(s, SEG_LOST);
	}
	if (!tx_choose(s, limit.v, kpnp_writer_left(w), &p, &n)) {
		return KPNP_EMPTY;
	}
	tx_write_stream(s, p.off, n, w);
	tx_commit(s, &p, n);
	r->stream = s->id;
	r->off = kpnp_stream_off_of(p.off);
	r->len = n;
	*backoff = p.backoff;
	return KPNP_OK;
}

/* The part of r that lies in [U, first byte never sent); false when none does. */
static bool tx_clip(const kpnp_stream_tx *s, const kpnp_ack_range *r, uint64_t *a, uint64_t *b)
{
	if (r == NULL || r->stream.v != s->id.v || r->len == 0u || r->off.v >= s->sent_hi) {
		return false;
	}
	*a = u64_max(r->off.v, s->unacked);
	*b = r->len > s->sent_hi - r->off.v ? s->sent_hi : r->off.v + r->len;
	return *b > *a;
}

void kpnp_stream_tx_acked(kpnp_stream_tx *s, const kpnp_ack_range *r)
{
	uint64_t a;
	uint64_t b;

	if (s == NULL || !tx_clip(s, r, &a, &b)) {
		return;
	}
	seg_mark(s, a, b, SEG_ACKED, kpnp_dur_of(0u));
	seg_settle(s);
}

void kpnp_stream_tx_lost(kpnp_stream_tx *s, const kpnp_ack_range *r, kpnp_dur_us backoff)
{
	uint64_t a;
	uint64_t b;

	if (s == NULL || !tx_clip(s, r, &a, &b)) {
		return;
	}
	seg_mark(s, a, b, SEG_LOST, backoff);
}

kpnp_stream_off kpnp_stream_tx_unacked(const kpnp_stream_tx *s)
{
	return kpnp_stream_off_of(s == NULL ? 0u : s->unacked);
}

size_t kpnp_stream_tx_room(const kpnp_stream_tx *s)
{
	uint64_t held;

	if (s == NULL) {
		return 0u;
	}
	held = s->queued_end - s->unacked;
	return s->queue_bytes - (size_t)held;
}

const kpnp_stream_counts *kpnp_stream_tx_counts(const kpnp_stream_tx *s)
{
	return s == NULL ? &no_counts : &s->counts;
}

/* ---- the receiver ---- */

/* The ring of a window: the window and one datagram's bytes beyond it; 2^64 - 1 when that passes it. */
static uint64_t rx_ring_bytes(uint64_t window)
{
	return window > UINT64_MAX - KPNP_MTU_MAX ? UINT64_MAX : window + KPNP_MTU_MAX;
}

/* The bitmap of a ring of n bytes, in bytes. */
static size_t rx_bitmap_bytes(uint64_t n)
{
	return size_of_u64(n / 8u + (n % 8u != 0u ? 1u : 0u));
}

size_t kpnp_stream_rx_size(uint64_t window, uint64_t max_message)
{
	uint64_t ring = rx_ring_bytes(window);
	size_t buffers = kpnp_size_add(size_of_u64(ring), kpnp_size_add(size_of_u64(max_message), STREAM_TYPE_LENGTH_BYTES));

	return kpnp_size_add(kpnp_size_add(sizeof(kpnp_stream_rx), rx_bitmap_bytes(ring)), buffers);
}

kpnp_result kpnp_stream_rx_init(kpnp_stream_rx *s, kpnp_stream_id id, uint64_t window, uint64_t max_message)
{
	if (s == NULL || window == 0u) {
		return KPNP_E_INVALID;
	}
	if (kpnp_stream_rx_size(window, max_message) == SIZE_MAX) {
		return KPNP_E_NOMEM;
	}
	memset(s, 0, sizeof *s);
	s->id = id;
	s->window = window;
	s->ring_bytes = rx_ring_bytes(window);
	s->max_message = max_message;
	s->msg_cap = size_of_u64(max_message) + STREAM_TYPE_LENGTH_BYTES;
	s->bitmap = (uint8_t *)s + sizeof *s;
	s->ring = s->bitmap + rx_bitmap_bytes(s->ring_bytes);
	s->msg = s->ring + size_of_u64(s->ring_bytes);
	memset(s->bitmap, 0, rx_bitmap_bytes(s->ring_bytes));
	return KPNP_OK;
}

static bool bit_get(const kpnp_stream_rx *s, size_t slot)
{
	return (s->bitmap[slot / 8u] & (uint8_t)(1u << (slot % 8u))) != 0u;
}

static void bit_set(kpnp_stream_rx *s, size_t slot)
{
	s->bitmap[slot / 8u] = (uint8_t)(s->bitmap[slot / 8u] | (uint8_t)(1u << (slot % 8u)));
}

static void bit_clear(kpnp_stream_rx *s, size_t slot)
{
	s->bitmap[slot / 8u] = (uint8_t)(s->bitmap[slot / 8u] & (uint8_t)~(1u << (slot % 8u)));
}

static size_t rx_slot(const kpnp_stream_rx *s, uint64_t off)
{
	return (size_t)(off % s->ring_bytes);
}

/* The sum of a and b, 2^64 - 1 when it passes that. */
static uint64_t u64_sat_add(uint64_t a, uint64_t b)
{
	return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

/* Moves the contiguous bytes from C to the message buffer as far as it has room, taking back the room the messages
   already read left at the front. */
static void rx_pump(kpnp_stream_rx *s)
{
	uint64_t pending = s->delivered - s->consumed;
	size_t room;
	size_t n;
	size_t slot;
	size_t i;

	if (pending == 0u) {
		return;
	}
	room = s->msg_cap - s->msg_wr;
	if (s->msg_rd > 0u && room < pending) {
		memmove(s->msg, s->msg + s->msg_rd, s->msg_wr - s->msg_rd);
		s->msg_wr -= s->msg_rd;
		s->msg_rd = 0u;
		room = s->msg_cap - s->msg_wr;
	}
	n = pending < room ? (size_t)pending : room;
	slot = rx_slot(s, s->consumed);
	for (i = 0u; i < n; i++) {
		s->msg[s->msg_wr + i] = s->ring[slot];
		bit_clear(s, slot);
		slot = slot + 1u == s->ring_bytes ? 0u : slot + 1u;
	}
	s->msg_wr += n;
	s->consumed += n;
}

/* Holds the bytes of data at offsets from D on that are not held yet. */
static void rx_hold(kpnp_stream_rx *s, uint64_t off, kpnp_span data)
{
	uint64_t skip = s->delivered > off ? s->delivered - off : 0u;
	size_t i;

	for (i = skip < data.n ? (size_t)skip : data.n; i < data.n; i++) {
		size_t slot = rx_slot(s, off + i);

		if (!bit_get(s, slot)) {
			bit_set(s, slot);
			s->ring[slot] = data.p[i];
			s->held++;
		}
	}
}

/* D moves over the held bytes that now touch it. */
static void rx_advance(kpnp_stream_rx *s)
{
	uint64_t before = s->delivered;

	while (s->delivered - s->consumed < s->ring_bytes && bit_get(s, rx_slot(s, s->delivered))) {
		s->delivered++;
		s->held--;
	}
	s->counts.delivered += s->delivered - before;
	if (s->held > s->counts.held_max) {
		s->counts.held_max = s->held;
	}
}

kpnp_result kpnp_stream_rx_bytes(kpnp_stream_rx *s, kpnp_stream_off off, kpnp_span data, uint32_t *diag)
{
	uint64_t end;

	if (s == NULL || diag == NULL || !kpnp_span_valid(data)) {
		return KPNP_E_INVALID;
	}
	if (data.n == 0u) {
		return KPNP_OK;
	}
	if (off.v > UINT64_MAX - data.n) {
		*diag = KPNP_DIAG_STREAM_END;
		return KPNP_E_PROTOCOL;
	}
	end = off.v + data.n;
	if (end > u64_sat_add(s->delivered, s->window)) {
		*diag = KPNP_DIAG_STREAM_WINDOW;
		return KPNP_E_PROTOCOL;
	}
	rx_pump(s);
	if (end > u64_sat_add(s->consumed, s->ring_bytes)) {
		return KPNP_E_BUFFER;
	}
	rx_hold(s, off.v, data);
	rx_advance(s);
	rx_pump(s);
	return KPNP_OK;
}

/* The diagnostic of a fault kpnp_frame_stream_next found in a message's type or length. */
static uint32_t rx_fault_diag(kpnp_result res)
{
	return res == KPNP_E_LIMIT ? KPNP_DIAG_STREAM_MAX_MESSAGE : KPNP_DIAG_STREAM_MALFORMED;
}

/* The offset of the first byte not yet taken: the byte at the read position of the message buffer. */
static uint64_t rx_taken(const kpnp_stream_rx *s)
{
	return s->consumed - (uint64_t)(s->msg_wr - s->msg_rd);
}

/* A delivered byte not yet taken: in the message buffer below C, in the ring from C. */
static uint8_t rx_byte_at(const kpnp_stream_rx *s, uint64_t off)
{
	if (off < s->consumed) {
		return s->msg[s->msg_rd + (size_t)(off - rx_taken(s))];
	}
	return s->ring[rx_slot(s, off)];
}

kpnp_result kpnp_stream_rx_scan(kpnp_stream_rx *s, kpnp_msg_type *t, uint32_t *diag)
{
	uint8_t head[STREAM_TYPE_LENGTH_BYTES];
	kpnp_msg_view m;
	kpnp_reader r;
	size_t n;
	size_t i;
	size_t used = 0u;
	uint64_t type;
	uint64_t len;
	kpnp_result res;

	if (s == NULL || t == NULL || diag == NULL) {
		return KPNP_E_INVALID;
	}
	if (s->scanned < rx_taken(s)) {
		s->scanned = rx_taken(s);
	}
	n = (size_t)u64_min(s->delivered - s->scanned, sizeof head);
	for (i = 0u; i < n; i++) {
		head[i] = rx_byte_at(s, s->scanned + i);
	}
	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	res = kpnp_frame_stream_next(kpnp_span_of(head, n), s->max_message, &m, &used);
	if (res == KPNP_E_LIMIT || res == KPNP_E_MALFORMED) {
		*diag = rx_fault_diag(res);
		return KPNP_E_PROTOCOL;
	}
	if (res != KPNP_OK && res != KPNP_E_SHORT) {
		return res;
	}
	kpnp_reader_init(&r, kpnp_span_of(head, n));
	type = kpnp_read_varint(&r);
	len = kpnp_read_varint(&r);
	if (kpnp_reader_result(&r) != KPNP_OK || len > s->delivered - s->scanned - kpnp_reader_pos(&r)) {
		return KPNP_EMPTY;
	}
	*t = kpnp_msg_type_of(type);
	s->scanned += kpnp_reader_pos(&r) + len;
	return KPNP_OK;
}

kpnp_result kpnp_stream_rx_next(kpnp_stream_rx *s, kpnp_msg_view *m, uint32_t *diag)
{
	size_t used = 0u;
	kpnp_result res;

	if (s == NULL || m == NULL || diag == NULL) {
		return KPNP_E_INVALID;
	}
	rx_pump(s);
	memset(m, 0, sizeof *m);
	m->size = (uint32_t)sizeof *m;
	res = kpnp_frame_stream_next(kpnp_span_of(s->msg + s->msg_rd, s->msg_wr - s->msg_rd), s->max_message, m, &used);
	if (res == KPNP_OK) {
		s->msg_rd += used;
		return KPNP_OK;
	}
	if (res == KPNP_E_SHORT) {
		return KPNP_EMPTY;
	}
	*diag = rx_fault_diag(res);
	return KPNP_E_PROTOCOL;
}

uint64_t kpnp_stream_rx_spare(const kpnp_stream_rx *s)
{
	uint64_t room;
	uint64_t used;

	if (s == NULL) {
		return 0u;
	}
	/* the pump keeps min(msg_cap, D - taken) bytes in the message buffer, so D - C stays within one datagram's
	   bytes while D - taken stays within msg_cap + KPNP_MTU_MAX; D may also move over every byte held beyond it */
	room = (uint64_t)s->msg_cap + KPNP_MTU_MAX;
	used = (s->delivered - rx_taken(s)) + s->held;
	return used < room ? room - used : 0u;
}

kpnp_stream_off kpnp_stream_rx_delivered(const kpnp_stream_rx *s)
{
	return kpnp_stream_off_of(s == NULL ? 0u : s->delivered);
}

const kpnp_stream_counts *kpnp_stream_rx_counts(const kpnp_stream_rx *s)
{
	return s == NULL ? &no_counts : &s->counts;
}
