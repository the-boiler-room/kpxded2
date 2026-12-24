/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Movement commands (kpnp_input.h): a server's cursor over an INPUT, and a client's numbers, ring and writer. */

#include "sm/kpnp_input.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "codec/kpnp_layout.h"
#include "codec/kpnp_rowpack.h"
#include "kpnp/codec/prim.h"

/* ---- server: the cursor ---- */

kpnp_result kpnp_input_cursor_begin(kpnp_input_cursor *c, kpnp_span body)
{
	uint64_t v[3];
	kpnp_span at = body;
	size_t i;

	for (i = 0u; i < 3u; i++) {
		size_t used = 0u;
		kpnp_result r = kpnp_varint_decode(at, &v[i], &used);

		if (r != KPNP_OK) {
			return r;
		}
		at = kpnp_span_of(at.p + used, at.n - used);
	}
	/* v: snap, newest, count */
	if (v[2] > KPNP_INPUT_COUNT_MAX || v[2] > v[1]) {
		return KPNP_E_RANGE;
	}
	memset(c, 0, sizeof *c);
	c->it.size = (uint32_t)sizeof c->it;
	c->it.rest = at;
	c->it.left = (uint32_t)v[2];
	c->snap = kpnp_snap_num_of(v[0]);
	c->newest = kpnp_cmd_num_of(v[1]);
	c->count = (uint32_t)v[2];
	c->next = kpnp_cmd_num_of(v[1] - v[2] + 1u);
	return KPNP_OK;
}

kpnp_result kpnp_input_cursor_next(kpnp_input_cursor *c, const kpnp_rec_ctx *ctx, kpnp_wval *row, kpnp_cmd_num *num)
{
	kpnp_record rec;
	kpnp_result r;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_COMMAND;
	r = kpnp_input_next(&c->it, ctx, &rec, row);
	if (r != KPNP_OK) {
		return r;
	}
	*num = c->next;
	c->next = kpnp_cmd_num_of(c->next.v + 1u);
	return KPNP_OK;
}

kpnp_result kpnp_input_check(kpnp_input_cursor *c, kpnp_span body, const kpnp_rec_ctx *ctx, kpnp_wval *row)
{
	kpnp_cmd_num num;
	kpnp_result r = kpnp_input_cursor_begin(c, body);

	while (r == KPNP_OK) {
		r = kpnp_input_cursor_next(c, ctx, row, &num);
	}
	return r == KPNP_EMPTY ? KPNP_OK : r;
}

kpnp_result kpnp_input_alone(const kpnp_class *cls, const kpnp_wval *row, kpnp_mspan out, size_t *len)
{
	kpnp_record rec;
	kpnp_result r;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_COMMAND;
	rec.start = KPNP_START_ZERO;
	r = kpnp_record_diff(&rec, cls, NULL, row, &rec.head);
	return r == KPNP_OK ? kpnp_record_write(&rec, cls, NULL, row, out, len) : r;
}

/* ---- client: the numbers and the ring ---- */

/* The bytes of one slot of the class: its packed row at the largest. The form 2 values' bytes are counted in its
   largest record, so the fixed part, that and the padding hold any row. */
static size_t slot_of(const kpnp_class *cls)
{
	size_t max = kpnp_class_max_record(cls);
	size_t n = kpnp_size_add(kpnp_size_add(kpnp_rowpack_fixed(cls), max), KPNP_ROWPACK_ALIGN);

	if (max == SIZE_MAX || n == SIZE_MAX) {
		return SIZE_MAX;
	}
	return n - n % KPNP_ROWPACK_ALIGN;
}

/* The bytes of the writer's two rows. */
static size_t rows_of(const kpnp_class *cls)
{
	return kpnp_size_mul(kpnp_size_mul(2u, cls->field_count), sizeof(kpnp_wval));
}

size_t kpnp_input_ring_need(const kpnp_class *cls)
{
	size_t slot = slot_of(cls);

	if (slot == SIZE_MAX) {
		return SIZE_MAX;
	}
	return kpnp_size_add(rows_of(cls), kpnp_size_mul(KPNP_INPUT_REPEAT, slot));
}

void kpnp_input_ring_level(kpnp_input_ring *r, const kpnp_class *cls, void *mem)
{
	kpnp_cmd_num last = r->last;

	memset(r, 0, sizeof *r);
	r->last = last;
	if (cls == NULL || mem == NULL) {
		return;
	}
	r->cls = cls;
	r->rows = mem;
	r->slots = (uint8_t *)mem + rows_of(cls);
	r->slot = slot_of(cls);
}

kpnp_cmd_num kpnp_input_ring_next(const kpnp_input_ring *r)
{
	return kpnp_cmd_num_of(r->last.v + 1u);
}

/* Slot i of the ring (0 the oldest kept). */
static uint32_t slot_at(const kpnp_input_ring *r, uint32_t i)
{
	return (r->head + i) % KPNP_INPUT_REPEAT;
}

static kpnp_mspan slot_span(const kpnp_input_ring *r, uint32_t k)
{
	return kpnp_mspan_of(r->slots + (size_t)k * r->slot, r->slot);
}

kpnp_result kpnp_input_ring_put(kpnp_input_ring *r, const kpnp_wval *row)
{
	uint32_t k;
	size_t len = 0u;
	kpnp_result res;

	if (r->last.v == UINT64_MAX) {
		return KPNP_E_RANGE;
	}
	if (row == NULL || r->cls == NULL) {
		r->n = 0u; /* the rows kept are no longer the commands just before the next */
		r->last = kpnp_input_ring_next(r);
		return KPNP_OK;
	}
	k = r->n < KPNP_INPUT_REPEAT ? slot_at(r, r->n) : r->head;
	res = kpnp_rowpack_pack(r->cls, row, slot_span(r, k), &len);
	if (res != KPNP_OK) {
		return res == KPNP_E_BUFFER ? KPNP_E_RANGE : res; /* slot_of holds every row of the class */
	}
	r->len[k] = len;
	if (r->n < KPNP_INPUT_REPEAT) {
		r->n++;
	} else {
		r->head = (r->head + 1u) % KPNP_INPUT_REPEAT;
	}
	r->last = kpnp_input_ring_next(r);
	return KPNP_OK;
}

/* ---- client: the writer ---- */

/* One command into the body, from start (NULL: the first, from zero). */
static kpnp_result write_command(kpnp_body_writer *w, const kpnp_class *cls, const kpnp_wval *start,
	const kpnp_wval *row)
{
	kpnp_record rec;
	kpnp_result r;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_COMMAND;
	rec.start = start == NULL ? KPNP_START_ZERO : KPNP_START_PREVIOUS;
	r = kpnp_record_diff(&rec, cls, start, row, &rec.head);
	return r == KPNP_OK ? kpnp_body_write_record(w, &rec, cls, start, row) : r;
}

/* The body with the newest `before` kept commands and then row (NULL: no command at all). */
static kpnp_result write_body(const kpnp_input_ring *r, const kpnp_input_head *h, uint32_t before,
	const kpnp_wval *row, kpnp_mspan out, size_t *len)
{
	kpnp_body_writer w;
	const kpnp_wval *prev = NULL;
	uint32_t i;
	kpnp_result res;

	memset(&w, 0, sizeof w);
	w.size = (uint32_t)sizeof w;
	res = kpnp_body_writer_init(&w, out);
	if (res == KPNP_OK) {
		res = kpnp_input_write_head(&w, h);
	}
	for (i = r->n - before; res == KPNP_OK && i < r->n; i++) {
		uint32_t k = slot_at(r, i);
		kpnp_wval *cur = r->rows + (prev == r->rows ? r->cls->field_count : 0u);

		res = kpnp_rowpack_unpack(r->cls, kpnp_span_of(r->slots + (size_t)k * r->slot, r->len[k]), cur);
		if (res == KPNP_OK) {
			res = write_command(&w, r->cls, prev, cur);
		}
		prev = cur;
	}
	if (res == KPNP_OK && row != NULL) {
		res = write_command(&w, r->cls, prev, row);
	}
	if (res == KPNP_OK) {
		*len = w.len;
	}
	return res;
}

kpnp_result kpnp_input_write(const kpnp_input_ring *r, kpnp_level_serial level, kpnp_snap_num snap,
	const kpnp_wval *row, kpnp_mspan out, size_t *len)
{
	kpnp_input_head h;
	uint32_t before;
	kpnp_result res;

	if (row != NULL && r->cls == NULL) {
		return KPNP_E_INVALID;
	}
	if (r->last.v == UINT64_MAX) {
		return KPNP_E_RANGE;
	}
	before = row == NULL ? 0u : (r->n < KPNP_INPUT_REPEAT - 1u ? r->n : KPNP_INPUT_REPEAT - 1u);
	memset(&h, 0, sizeof h);
	h.size = (uint32_t)sizeof h;
	h.level = level;
	h.snap = snap;
	h.newest = kpnp_input_ring_next(r);
	for (;;) {
		h.count = row == NULL ? 0u : before + 1u;
		res = write_body(r, &h, before, row, out, len);
		if (res != KPNP_E_BUFFER || row == NULL) {
			return res;
		}
		if (before == 0u) {
			return KPNP_E_LIMIT; /* the new command alone does not fit */
		}
		before--; /* the oldest repeat goes */
	}
}

kpnp_result kpnp_input_write_ack(const kpnp_input_ring *r, kpnp_level_serial level, kpnp_snap_num snap,
	kpnp_mspan out, size_t *len)
{
	kpnp_input_head h;

	memset(&h, 0, sizeof h);
	h.size = (uint32_t)sizeof h;
	h.level = level;
	h.snap = snap;
	h.newest = r->last;
	return write_body(r, &h, 0u, NULL, out, len);
}
