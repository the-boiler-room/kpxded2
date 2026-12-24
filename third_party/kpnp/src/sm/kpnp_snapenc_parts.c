/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The parts of a snapshot (8.4) and the policy of what fits: records go in rising entity order, part after part,
   while the parts fit direct_max, the credit, the room and out, up to the cap; the first record that does not fit
   ends the snapshot, so that without a base the entities left out are the highest numbers, the same each time
   (no rotation). With a base, hold-back ranks: the budget the parts give, the selection of the candidates noted by
   the walk (in rising order while all fit, else by rank), and the ages the client's block keeps. */

#include <string.h>

#include "base/kpnp_bytes.h"
#include "sm/kpnp_snapenc_impl.h"

size_t kpnp_snapenc_parts_cap(const kpnp_snapenc_in *in, bool base)
{
	uint64_t cap = in->max_parts;

	if (cap > KPNP_MAX_PARTS_MAX) {
		cap = KPNP_MAX_PARTS_MAX;
	}
	if (base && cap > KPNP_SNAPENC_BASE_PARTS) {
		cap = KPNP_SNAPENC_BASE_PARTS;
	}
	return (size_t)cap;
}

/* The bytes of the head of part n (8.1): level, number, base, tick, pf, and in part 0 "input". */
static size_t head_bytes(const kpnp_snapenc_parts *p, size_t n)
{
	const kpnp_snap_head *h = &p->head;
	size_t len = kpnp_varint_size(h->level.v) + kpnp_varint_size(h->number.v) + kpnp_varint_size(h->base_back.v) +
	             kpnp_varint_size(h->tick.v) + kpnp_varint_size((uint64_t)n * 2u);

	return n == 0u ? len + kpnp_varint_size(h->input.v) : len;
}

/* Whether the current part, at len body bytes, fits out, and with the parts before it the credit and the room. */
static bool affordable(const kpnp_snapenc_parts *p, size_t len)
{
	size_t framed = kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_SNAP), len);
	uint64_t dgram;
	uint64_t queue;

	if (len > p->send.direct_max || len > p->out.n - p->at || framed == SIZE_MAX || p->credit_used > p->send.credit ||
	    p->room_used > p->send.room) {
		return false;
	}
	dgram = (uint64_t)p->send.header + framed;
	queue = (uint64_t)p->send.entry + len;
	return dgram <= p->send.credit - p->credit_used && queue <= p->send.room - p->room_used;
}

/* Begins part n at p->at with its head. */
static kpnp_result begin_part(kpnp_snapenc_parts *p, size_t n)
{
	size_t room = p->out.n - p->at;
	kpnp_result r;

	if (room > p->send.direct_max) {
		room = p->send.direct_max;
	}
	memset(&p->w, 0, sizeof p->w);
	p->w.size = (uint32_t)sizeof p->w;
	r = kpnp_body_writer_init(&p->w, kpnp_mspan_of(p->out.p + p->at, room));
	if (r != KPNP_OK) {
		return r;
	}
	p->head.pf = (uint64_t)n * 2u;
	p->head.input = n == 0u ? p->head.input : kpnp_cmd_num_of(0u);
	r = kpnp_snap_write_head(&p->w, &p->head);
	if (r == KPNP_OK) {
		p->count = n + 1u;
	}
	return r;
}

/* Appends bytes the caller has checked to fit. */
static void append(kpnp_snapenc_parts *p, kpnp_span s)
{
	if (s.n != 0u) {
		memcpy(p->w.buf.p + p->w.len, s.p, s.n);
		p->w.len += s.n;
	}
}

kpnp_result kpnp_snapenc_parts_open(kpnp_snapenc_parts *p, kpnp_span player, kpnp_span vis, size_t *need)
{
	size_t len = head_bytes(p, 0u) + player.n + kpnp_varint_size(vis.n) + vis.n;
	kpnp_result r;

	*need = len;
	if (len > p->send.direct_max) {
		return KPNP_E_LIMIT;
	}
	if (len > p->out.n || p->cap == 0u) {
		return KPNP_E_BUFFER;
	}
	r = begin_part(p, 0u);
	if (r != KPNP_OK) {
		return r;
	}
	append(p, player);
	return kpnp_snap_write_vis(&p->w, vis);
}

size_t kpnp_snapenc_parts_alone(const kpnp_snapenc_parts *p, kpnp_entity e, size_t len)
{
	return head_bytes(p, 1u) + kpnp_varint_size(e.v) + len;
}

/* Closes the current part: its end, and what it costs. */
static void end_part(kpnp_snapenc_parts *p)
{
	p->part_end[p->count - 1u] = p->at + p->w.len;
	p->credit_used += (uint64_t)p->send.header + kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_SNAP), p->w.len);
	p->room_used += (uint64_t)p->send.entry + p->w.len;
	p->at += p->w.len;
}

/* Writes "step" and the record into the current part. */
static void write_record(kpnp_snapenc_parts *p, kpnp_entity e, uint64_t step, kpnp_span rec)
{
	uint8_t v[KPNP_VARINT_MAX_BYTES];
	kpnp_writer t;
	size_t n = 0u;

	kpnp_writer_init(&t, kpnp_mspan_of(v, sizeof v));
	kpnp_write_varint(&t, step);
	(void)kpnp_writer_finish(&t, &n);
	append(p, kpnp_span_of(v, n));
	append(p, rec);
	p->w.prev = e;
}

bool kpnp_snapenc_parts_put(kpnp_snapenc_parts *p, kpnp_entity e, kpnp_span rec, size_t *copied)
{
	bool first = p->w.prev.v == 0u;
	uint64_t step = first ? e.v : (uint64_t)e.v - p->w.prev.v;
	size_t here = kpnp_varint_size(step) + rec.n;
	size_t alone = kpnp_varint_size(e.v) + rec.n;

	*copied = 0u;
	if (p->full) {
		return false;
	}
	if (here <= p->w.buf.n - p->w.len && affordable(p, p->w.len + here)) {
		write_record(p, e, step, rec);
		*copied = here;
		return true;
	}
	if (p->count < p->cap) {
		kpnp_snapenc_parts next = *p;

		end_part(&next);
		if (affordable(&next, head_bytes(&next, next.count) + alone) && begin_part(&next, next.count) == KPNP_OK &&
		    alone <= next.w.buf.n - next.w.len) {
			*p = next;
			write_record(p, e, e.v, rec);
			*copied = alone;
			return true;
		}
	}
	p->full = true;
	return false;
}

size_t kpnp_snapenc_parts_close(kpnp_snapenc_parts *p)
{
	if (p->count == 0u) {
		return 0u;
	}
	(void)kpnp_snap_mark_last(&p->w);
	p->part_end[p->count - 1u] = p->at + p->w.len;
	return p->count;
}

/* The largest body of a part that out, the room and the credit left afford (as affordable judges it), at most
   direct_max; 0 for none. */
static size_t body_max(const kpnp_snapenc_room *s, uint64_t credit, uint64_t room, size_t out)
{
	size_t len = s->direct_max < out ? s->direct_max : out;
	size_t framed = kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_SNAP), len);
	uint64_t over = (uint64_t)s->header + (framed - len); /* a shorter body costs no more */

	if (framed == SIZE_MAX || room < s->entry || credit < over) {
		return 0u;
	}
	len = room - s->entry < len ? (size_t)(room - s->entry) : len;
	return credit - over < len ? (size_t)(credit - over) : len;
}

/* What is left of a after cost (0 when it is all taken). */
static uint64_t less(uint64_t a, uint64_t cost)
{
	return a > cost ? a - cost : 0u;
}

uint64_t kpnp_snapenc_parts_budget(const kpnp_snapenc_parts *p)
{
	uint64_t credit = p->send.credit;
	uint64_t room = p->send.room;
	size_t out = p->out.n;
	size_t len = body_max(&p->send, credit, room, out);
	uint64_t sum = len > p->w.len ? len - p->w.len : 0u;
	size_t had = len > p->w.len ? len : p->w.len; /* part 0 is written whatever it costs */
	size_t n;

	for (n = 1u; n < p->cap; n++) {
		size_t head = head_bytes(p, n);

		credit = less(credit, (uint64_t)p->send.header + kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_SNAP), had));
		room = less(room, (uint64_t)p->send.entry + had);
		out = out > had ? out - had : 0u;
		len = body_max(&p->send, credit, room, out);
		if (len <= head) {
			break;
		}
		sum += len - head;
		had = len;
	}
	return sum;
}

/* ---- hold-back with a base: the selection ---- */

/* Whether bounds of sum bytes, the largest most, fit the budget with the part ends' loss. */
static bool fits(const kpnp_snapenc_sel *s, uint64_t sum, size_t most)
{
	return sum + (uint64_t)(s->cap - 1u) * (most - 1u) <= s->budget;
}

/* Candidate t reached: its record staged unless it is already, then taken when it fits with those taken before. */
static kpnp_result take(kpnp_snapenc_sel *s, kpnp_snapenc_note *t, uint64_t *sum, size_t *most)
{
	size_t len = t->len;
	size_t bound;
	kpnp_result r;

	if (len == 0u) {
		r = s->stage_fn(s->user, t, kpnp_mspan_of(s->stage.p + s->used, s->stage.n - s->used), &len);
		if (r != KPNP_OK || t->what != KPNP_SNAPENC_NOTE_CAND) {
			return r == KPNP_E_BUFFER ? KPNP_OK : r; /* no room to stage it: not taken */
		}
		t->at = (uint16_t)s->used;
		t->len = (uint16_t)len;
		s->used += len;
		s->staged++;
	}
	bound = kpnp_varint_size(t->e.v) + len;
	if (fits(s, *sum + bound, bound > *most ? bound : *most)) {
		*sum += bound;
		*most = bound > *most ? bound : *most;
		t->what = KPNP_SNAPENC_NOTE_TAKEN;
	}
	return KPNP_OK;
}

/* The heap of the candidates' indices, in the notes' order slots 0 to len - 1: slot i moved down to its place. */
static void sift(kpnp_snapenc_note *n, size_t i, size_t len)
{
	size_t c;

	while ((c = 2u * i + 1u) < len) {
		uint32_t top = n[i].order;

		if (c + 1u < len && n[n[c + 1u].order].key > n[n[c].order].key) {
			c++;
		}
		if (n[n[c].order].key < n[top].key) {
			return;
		}
		n[i].order = n[c].order;
		n[c].order = top;
		i = c;
	}
}

/* The candidates, staged ones kept as they are, in a heap by key; their count. */
static size_t rank_heap(kpnp_snapenc_sel *s)
{
	size_t m = 0u;
	size_t i;

	for (i = 0u; i < s->count; i++) {
		kpnp_snapenc_note *t = &s->notes[i];

		if (t->what == KPNP_SNAPENC_NOTE_TAKEN || t->what == KPNP_SNAPENC_NOTE_CAND) {
			t->what = KPNP_SNAPENC_NOTE_CAND;
			s->notes[m++].order = (uint32_t)i;
		}
	}
	for (i = m / 2u; i > 0u; i--) {
		sift(s->notes, i - 1u, m);
	}
	return m;
}

kpnp_result kpnp_snapenc_select(kpnp_snapenc_sel *s)
{
	uint64_t sum = 0u;
	size_t most = 0u;
	size_t m;
	size_t i;
	kpnp_result r = KPNP_OK;

	for (i = 0u; i < s->count && r == KPNP_OK; i++) {
		if (s->notes[i].what == KPNP_SNAPENC_NOTE_CAND) {
			r = take(s, &s->notes[i], &sum, &most);
			if (r == KPNP_OK && s->notes[i].what == KPNP_SNAPENC_NOTE_CAND) {
				break; /* the first that does not fit: rank */
			}
		}
	}
	if (r != KPNP_OK || i == s->count) {
		return r;
	}
	s->ranked = true;
	sum = 0u;
	most = 0u;
	for (m = rank_heap(s); m > 0u && r == KPNP_OK; m--) {
		kpnp_snapenc_note *t = &s->notes[s->notes[0].order];

		s->notes[0].order = s->notes[m - 1u].order;
		sift(s->notes, 0u, m - 1u);
		r = take(s, t, &sum, &most);
		if (t->what == KPNP_SNAPENC_NOTE_CAND) {
			break;
		}
	}
	return r;
}

/* The state after a snapshot: the run or the wait goes on by one (to KPNP_SNAPENC_STATE_MAX), a wait keeping its
   turn mark, or the other begins (no mark). */
static uint16_t next_state(uint16_t s, bool taken)
{
	uint16_t run = taken ? (uint16_t)KPNP_SNAPENC_RUN : 0u;
	bool on = (s & KPNP_SNAPENC_RUN) == run;
	uint16_t n = on ? (uint16_t)(s & KPNP_SNAPENC_STATE_MAX) : 0u;
	uint16_t mark = on && !taken ? (uint16_t)(s & KPNP_SNAPENC_TURN) : 0u;

	return (uint16_t)(run | mark | (n < KPNP_SNAPENC_STATE_MAX ? n + 1u : n));
}

/* The lowest key of a record the snapshot took by age (below KPNP_SNAPENC_KEY_RUN); UINT64_MAX: none. */
static uint64_t lowest_by_age(const kpnp_snapenc_note *notes, size_t count)
{
	uint64_t low = UINT64_MAX;
	size_t i;

	for (i = 0u; i < count; i++) {
		if (notes[i].what == KPNP_SNAPENC_NOTE_TAKEN && notes[i].key < KPNP_SNAPENC_KEY_RUN && notes[i].key < low) {
			low = notes[i].key;
		}
	}
	return low;
}

/* The state of an entity whose base holds its row: its run or its wait goes on (0 stays 0), and a wait that ranks
   above a record taken by age (low) is owed its turn. */
static uint16_t same_state(uint16_t s, uint64_t key, uint64_t low)
{
	bool run = (s & KPNP_SNAPENC_RUN) != 0u;

	if (s == 0u) {
		return 0u;
	}
	return (uint16_t)(next_state(s, run) | (!run && key > low ? KPNP_SNAPENC_TURN : 0u));
}

void kpnp_snapenc_ages_write(uint16_t *ages, size_t entities, const kpnp_snapenc_note *notes, size_t count)
{
	uint64_t low = lowest_by_age(notes, count);
	size_t next = 0u;
	size_t i;

	for (i = 0u; i < count && notes[i].e.v < entities; i++) {
		const kpnp_snapenc_note *t = &notes[i];

		memset(ages + next, 0, (t->e.v - next) * sizeof ages[0]);
		if (t->what == KPNP_SNAPENC_NOTE_TAKEN || t->what == KPNP_SNAPENC_NOTE_CAND) {
			ages[t->e.v] = next_state(ages[t->e.v], t->what == KPNP_SNAPENC_NOTE_TAKEN);
		} else if (t->what == KPNP_SNAPENC_NOTE_SAME) {
			ages[t->e.v] = same_state(ages[t->e.v], t->key, low);
		} else if (t->what != KPNP_SNAPENC_NOTE_HELD) {
			ages[t->e.v] = 0u;
		}
		next = (size_t)t->e.v + 1u;
	}
	memset(ages + next, 0, (entities - next) * sizeof ages[0]);
}
