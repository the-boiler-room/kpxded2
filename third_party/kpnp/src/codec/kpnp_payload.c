/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The record-carrying bodies: SNAP, EVENT, INPUT and CEVENT (kpnp/codec/payload.h). A body is read as a head, then
   record by record with the one record reader of kpnp_record.h; it is written the same way with the one record
   writer. A reader that fails leaves the results of its call unspecified; a writer that refuses leaves the body
   writer as it was (a byte beyond its length may have been used as scratch). */

#include <stdbool.h>

#include "base/kpnp_bytes.h"
#include "codec/kpnp_record.h"
#include "codec/kpnp_record_args.h"
#include "kpnp/codec/payload.h"

/* A body being written: its size, and a position inside its room. */
static kpnp_result check_writer(const kpnp_body_writer *w)
{
	kpnp_result r = kpnp_check_size(w->size, sizeof *w, sizeof *w);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_mspan_valid(w->buf) || w->len > w->buf.n || w->pf_at > w->len) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* The checks of a walk's begin function: the body, the head to fill (its size) and the walk (size and pad). The
   head struct begins with its uint32_t size, as every versioned struct does. */
static kpnp_result check_begin(const kpnp_body_iter *it, const void *head, size_t head_size, kpnp_span body)
{
	kpnp_result r;

	if (it == NULL || head == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(kpnp_arg_size_of(head), head_size, head_size);
	return r != KPNP_OK ? r : kpnp_arg_in(it->size, sizeof *it, it->pad);
}

/* The checks of a walk's next function: the walk, the context and the record to fill (its size). */
static kpnp_result check_next(const kpnp_body_iter *it, const kpnp_rec_ctx *ctx, const kpnp_record *rec,
                              const kpnp_wval *row)
{
	kpnp_result r;

	if (it == NULL || ctx == NULL || rec == NULL || row == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r == KPNP_OK) {
		r = kpnp_args_rec_ctx(ctx);
	}
	return r != KPNP_OK ? r : kpnp_check_size(rec->size, sizeof *rec, sizeof *rec);
}

/* The checks of a record writer: the body, the record and its values; the record writer decides the rest (the class
   of a record, whether it can be a removal). */
static kpnp_result check_write_record(const kpnp_body_writer *w, const kpnp_record *rec, const kpnp_wval *row)
{
	kpnp_result r;

	if (w == NULL || rec == NULL || row == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_writer(w);
	return r != KPNP_OK ? r : kpnp_args_record(rec);
}

/* The checks of a head writer: the body and the head (its size and pad). */
static kpnp_result check_write_head(const kpnp_body_writer *w, const void *head, size_t head_size, uint32_t pad)
{
	kpnp_result r;

	if (w == NULL || head == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_writer(w);
	return r != KPNP_OK ? r : kpnp_arg_in(kpnp_arg_size_of(head), head_size, pad);
}

/* ---- reading ---- */

/* The varints at the front of a body; the walk starts after them. */
static kpnp_result read_head_varints(kpnp_body_iter *it, kpnp_span body, uint64_t *v, size_t count)
{
	kpnp_reader r;
	size_t i;
	kpnp_result res;

	kpnp_reader_init(&r, body);
	for (i = 0u; i < count; i++) {
		v[i] = kpnp_read_varint(&r);
	}
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		it->rest = kpnp_read_rest(&r);
		it->prev = kpnp_entity_of(0u);
		it->player_next = 0u;
		it->left = 0u;
		it->read = 0u;
	}
	return res;
}

/* 6.2, 8.3: the number and the base of a SNAP, which are read first: a SNAP whose base is not below its number, or
   whose base the client does not hold, is discarded and read no further, so a fault after them is not an error. */
kpnp_result kpnp_snap_base(kpnp_span body, kpnp_snap_num *number, kpnp_snap_num *base_back)
{
	kpnp_reader r;
	uint64_t n;
	uint64_t b;

	if (number == NULL || base_back == NULL || (body.p == NULL && body.n != 0u)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, body);
	(void)kpnp_read_varint(&r); /* the level */
	n = kpnp_read_varint(&r);
	b = kpnp_read_varint(&r);
	if (kpnp_reader_result(&r) != KPNP_OK) {
		return kpnp_reader_result(&r);
	}
	if (n == 0u) {
		return KPNP_E_RANGE;
	}
	*number = kpnp_snap_num_of(n);
	*base_back = kpnp_snap_num_of(b);
	return KPNP_OK;
}

/* 8.1: the head of a SNAP up to "pf". Snapshot number 0 does not exist. "base_back" is as sent: the number less the
   base's number. 7.6, 8.4: a part number at or above the client's "max_parts" is a protocol error. */
kpnp_result kpnp_snap_begin(kpnp_body_iter *it, kpnp_snap_head *h, kpnp_span body, uint64_t max_parts)
{
	uint64_t v[5];
	kpnp_result res = check_begin(it, h, sizeof *h, body);

	if (res == KPNP_OK && (max_parts < 1u || max_parts > KPNP_MAX_PARTS_MAX)) {
		res = KPNP_E_INVALID;
	}
	if (res == KPNP_OK) {
		res = read_head_varints(it, body, v, 5u);
	}
	if (res == KPNP_OK && (v[1] == 0u || (v[4] >> 1) >= max_parts)) {
		res = KPNP_E_RANGE;
	}
	if (res != KPNP_OK) {
		return res;
	}
	h->pad = 0u;
	h->level = kpnp_level_serial_of(v[0]);
	h->number = kpnp_snap_num_of(v[1]);
	h->base_back = kpnp_snap_num_of(v[2]);
	h->tick = kpnp_tick_of(v[3]);
	h->pf = v[4];
	h->input = kpnp_cmd_num_of(0u);
	h->vis = kpnp_span_of(NULL, 0u);
	it->player_next = (v[4] >> 1) == 0u ? 1u : 0u; /* part 0: the player record and "vis" come first */
	return KPNP_OK;
}

/* One record read as shape. */
static kpnp_result read_record(kpnp_reader *r, const kpnp_rec_ctx *ctx, uint32_t shape, kpnp_record *rec,
                               kpnp_wval *row)
{
	rec->shape = shape;
	return kpnp_rec_read(r, ctx, rec, row);
}

/* 8.1 part 0: "input", the player record, then "vis" (a run of bytes). */
kpnp_result kpnp_snap_player(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_snap_head *h, kpnp_record *rec,
                             kpnp_wval *row)
{
	kpnp_reader r;
	uint64_t input;
	kpnp_span vis;
	kpnp_result res;

	if (h == NULL) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(h->size, sizeof *h, sizeof *h);
	if (res == KPNP_OK) {
		res = check_next(it, ctx, rec, row);
	}
	if (res != KPNP_OK) {
		return res;
	}
	if (it->player_next != 1u) {
		return KPNP_E_INVALID; /* a part that is not part 0, or the player record already read */
	}
	kpnp_reader_init(&r, it->rest);
	input = kpnp_read_varint(&r);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		res = read_record(&r, ctx, KPNP_SHAPE_PLAYER, rec, row);
	}
	if (res == KPNP_OK && h->base_back.v == 0u && !kpnp_bits_test(&rec->head, 1u)) {
		res = KPNP_E_RANGE; /* 8.2: no head bit 1 (a "ref") in a snapshot with no base */
	}
	if (res != KPNP_OK) {
		return res;
	}
	vis = kpnp_read_run(&r);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		h->input = kpnp_cmd_num_of(input);
		h->vis = vis;
		it->rest = kpnp_read_rest(&r);
		it->player_next = 0u;
	}
	return res;
}

/* The next record of a body whose records run to its end: KPNP_EMPTY at the end. The caller has set rec->entity and
   rec->start as the shape needs them. */
static kpnp_result next_record(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, uint32_t shape, kpnp_record *rec,
                               kpnp_wval *row)
{
	kpnp_reader r;
	kpnp_result res;

	if (it->rest.n == 0u) {
		return KPNP_EMPTY;
	}
	kpnp_reader_init(&r, it->rest);
	res = read_record(&r, ctx, shape, rec, row);
	if (res == KPNP_OK) {
		res = kpnp_reader_result(&r);
	}
	if (res == KPNP_OK) {
		it->rest = kpnp_read_rest(&r);
	}
	return res;
}

/* 8.2: the next entity record; its step is from the record before in this part. */
kpnp_result kpnp_snap_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	kpnp_result res = check_next(it, ctx, rec, row);

	if (res != KPNP_OK) {
		return res;
	}
	if (it->player_next != 0u) {
		return KPNP_E_INVALID; /* part 0 holds the player record first */
	}
	rec->entity = it->prev;
	res = next_record(it, ctx, KPNP_SHAPE_ENTITY, rec, row);
	if (res == KPNP_OK) {
		it->prev = rec->entity;
	}
	return res;
}

/* 9.1 */
kpnp_result kpnp_event_begin(kpnp_body_iter *it, kpnp_event_head *h, kpnp_span body)
{
	uint64_t v[2];
	kpnp_result res = check_begin(it, h, sizeof *h, body);

	if (res == KPNP_OK) {
		res = read_head_varints(it, body, v, 2u);
	}
	if (res == KPNP_OK) {
		h->pad = 0u;
		h->level = kpnp_level_serial_of(v[0]);
		h->tick = kpnp_tick_of(v[1]);
	}
	return res;
}

/* 9.1: the next event record, from its class's default row. */
kpnp_result kpnp_event_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	kpnp_result res = check_next(it, ctx, rec, row);

	return res != KPNP_OK ? res : next_record(it, ctx, KPNP_SHAPE_EVENT, rec, row);
}

/* 10: "count" is at most 32 and at most "newest". */
kpnp_result kpnp_input_begin(kpnp_body_iter *it, kpnp_input_head *h, kpnp_span body)
{
	uint64_t v[4];
	kpnp_result res = check_begin(it, h, sizeof *h, body);

	if (res == KPNP_OK) {
		res = read_head_varints(it, body, v, 4u);
	}
	if (res == KPNP_OK && (v[3] > KPNP_INPUT_COUNT_MAX || v[3] > v[2])) {
		res = KPNP_E_RANGE;
	}
	if (res != KPNP_OK) {
		return res;
	}
	h->pad = 0u;
	h->level = kpnp_level_serial_of(v[0]);
	h->snap = kpnp_snap_num_of(v[1]);
	h->newest = kpnp_cmd_num_of(v[2]);
	h->count = v[3];
	it->left = (uint32_t)v[3];
	return KPNP_OK;
}

/* 10: the next command: the first from zero, a later one from the command before, which row holds on entry (what
   the call before filled, left as it was). KPNP_EMPTY after the last; a byte beyond it is KPNP_E_TRAILING. A server
   ignores the commands of an INPUT that arrives before ENTER: they are still read here, and checked (a bad one is a
   protocol error), and the caller drops them. */
kpnp_result kpnp_input_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	kpnp_result res = check_next(it, ctx, rec, row);

	if (res != KPNP_OK) {
		return res;
	}
	if (it->left == 0u) {
		return it->rest.n == 0u ? KPNP_EMPTY : KPNP_E_TRAILING;
	}
	rec->start = it->read == 0u ? KPNP_START_ZERO : KPNP_START_PREVIOUS;
	res = next_record(it, ctx, KPNP_SHAPE_COMMAND, rec, row);
	if (res == KPNP_EMPTY) {
		res = KPNP_E_SHORT; /* fewer commands than "count" */
	}
	if (res == KPNP_OK) {
		it->left--;
		it->read++;
	}
	return res;
}

/* 9.5 */
kpnp_result kpnp_cevent_begin(kpnp_body_iter *it, kpnp_cevent_head *h, kpnp_span body)
{
	uint64_t v[2];
	kpnp_result res = check_begin(it, h, sizeof *h, body);

	if (res == KPNP_OK) {
		res = read_head_varints(it, body, v, 2u);
	}
	if (res == KPNP_OK) {
		h->pad = 0u;
		h->level = kpnp_level_serial_of(v[0]);
		h->after = kpnp_cmd_num_of(v[1]);
	}
	return res;
}

/* 9.5: the next client event record, from zero. */
kpnp_result kpnp_cevent_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	kpnp_result res = check_next(it, ctx, rec, row);

	return res != KPNP_OK ? res : next_record(it, ctx, KPNP_SHAPE_CEVENT, rec, row);
}

/* ---- writing ---- */

/* 8.1, 9.1, 9.5, 10: a body starts empty, in the room the caller gives. */
kpnp_result kpnp_body_writer_init(kpnp_body_writer *w, kpnp_mspan buf)
{
	kpnp_result r;

	if (w == NULL || !kpnp_mspan_valid(buf)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(w->size, sizeof *w, sizeof *w);
	if (r == KPNP_OK) {
		w->prev = kpnp_entity_of(0u);
		w->buf = buf;
		w->len = 0u;
		w->pf_at = 0u;
		w->shape = 0u;
		w->left = 0u;
	}
	return r;
}

/* A byte writer over the room that is left in the body. */
static kpnp_writer open_writer(const kpnp_body_writer *w)
{
	kpnp_writer t;

	kpnp_writer_init(&t, kpnp_mspan_of(w->buf.p == NULL ? NULL : w->buf.p + w->len, w->buf.n - w->len));
	return t;
}

/* Keeps what t wrote, or gives its error and keeps nothing. */
static kpnp_result commit_writer(kpnp_body_writer *w, const kpnp_writer *t)
{
	size_t n = 0u;
	kpnp_result r = kpnp_writer_finish(t, &n);

	if (r == KPNP_OK) {
		w->len += n;
	}
	return r;
}

/* The varints of a head, one after the other. */
static kpnp_result write_head_varints(kpnp_body_writer *w, const uint64_t *v, size_t count)
{
	kpnp_writer t = open_writer(w);
	size_t i;

	for (i = 0u; i < count; i++) {
		kpnp_write_varint(&t, v[i]);
	}
	return commit_writer(w, &t);
}

/* 8.1: number 0 does not exist, and "input" belongs to part 0. In part 0 the head ends with "input"; the player
   record and "vis" follow. The position of "pf" is kept for kpnp_snap_mark_last. */
kpnp_result kpnp_snap_write_head(kpnp_body_writer *w, const kpnp_snap_head *h)
{
	uint64_t v[6];
	size_t pf_at;
	size_t count = 5u;
	kpnp_result r = check_write_head(w, h, sizeof *h, h != NULL ? h->pad : 0u);

	if (r != KPNP_OK) {
		return r;
	}
	if (h->number.v == 0u || ((h->pf >> 1) != 0u && h->input.v != 0u)) {
		return KPNP_E_INVALID;
	}
	v[0] = h->level.v;
	v[1] = h->number.v;
	v[2] = h->base_back.v;
	v[3] = h->tick.v;
	v[4] = h->pf;
	v[5] = h->input.v;
	count += (h->pf >> 1) == 0u ? 1u : 0u;
	pf_at = w->len + kpnp_varint_size(v[0]) + kpnp_varint_size(v[1]) + kpnp_varint_size(v[2]) + kpnp_varint_size(v[3]);
	r = write_head_varints(w, v, count);
	if (r == KPNP_OK) {
		w->pf_at = pf_at;
		w->shape = KPNP_SHAPE_ENTITY;
	}
	return r;
}

/* 8.1 part 0 only, after the head: the player record and "vis". */
static bool in_part_0(const kpnp_body_writer *w)
{
	return w->shape == KPNP_SHAPE_ENTITY && w->pf_at < w->len && w->buf.p[w->pf_at] <= 1u;
}

/* One record, of the shape rec says, from start. */
static kpnp_result write_record(kpnp_body_writer *w, const kpnp_record *rec, const kpnp_class *cls,
                                const kpnp_wval *start, const kpnp_wval *row)
{
	kpnp_writer t = open_writer(w);

	kpnp_rec_write(&t, rec, cls, start, row);
	return commit_writer(w, &t);
}

/* 8.1 part 0: the player record, against start (NULL: zero). */
kpnp_result kpnp_snap_write_player(kpnp_body_writer *w, const kpnp_record *rec, const kpnp_class *cls,
                                   const kpnp_wval *start, const kpnp_wval *row)
{
	kpnp_result r = check_write_record(w, rec, row);

	if (r == KPNP_OK && (rec->shape != KPNP_SHAPE_PLAYER || !in_part_0(w))) {
		r = KPNP_E_INVALID;
	}
	return r != KPNP_OK ? r : write_record(w, rec, cls, start, row);
}

/* 8.1 part 0 */
kpnp_result kpnp_snap_write_vis(kpnp_body_writer *w, kpnp_span vis)
{
	kpnp_writer t;
	kpnp_result r;

	if (w == NULL || !kpnp_span_valid(vis)) {
		return KPNP_E_INVALID;
	}
	r = check_writer(w);
	if (r == KPNP_OK && !in_part_0(w)) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	t = open_writer(w);
	kpnp_write_run(&t, vis);
	return commit_writer(w, &t);
}

/* 8.4: the low bit of "pf" says the part is the last; it lies in the first byte of the varint, whose length it does
   not change. There is a "pf" to mark only after kpnp_snap_write_head. */
kpnp_result kpnp_snap_mark_last(kpnp_body_writer *w)
{
	kpnp_result r;

	if (w == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_writer(w);
	if (r == KPNP_OK && (w->shape != KPNP_SHAPE_ENTITY || w->pf_at >= w->len)) {
		r = KPNP_E_INVALID;
	}
	if (r == KPNP_OK) {
		w->buf.p[w->pf_at] |= 1u;
	}
	return r;
}

/* 9.1 */
kpnp_result kpnp_event_write_head(kpnp_body_writer *w, const kpnp_event_head *h)
{
	uint64_t v[2];
	kpnp_result r = check_write_head(w, h, sizeof *h, h != NULL ? h->pad : 0u);

	if (r != KPNP_OK) {
		return r;
	}
	v[0] = h->level.v;
	v[1] = h->tick.v;
	r = write_head_varints(w, v, 2u);
	if (r == KPNP_OK) {
		w->shape = KPNP_SHAPE_EVENT;
	}
	return r;
}

/* 10: a count above 32 or above "newest" cannot be said; the body then takes that many commands. */
kpnp_result kpnp_input_write_head(kpnp_body_writer *w, const kpnp_input_head *h)
{
	uint64_t v[4];
	kpnp_result r = check_write_head(w, h, sizeof *h, h != NULL ? h->pad : 0u);

	if (r == KPNP_OK && (h->count > KPNP_INPUT_COUNT_MAX || h->count > h->newest.v)) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	v[0] = h->level.v;
	v[1] = h->snap.v;
	v[2] = h->newest.v;
	v[3] = h->count;
	r = write_head_varints(w, v, 4u);
	if (r == KPNP_OK) {
		w->shape = KPNP_SHAPE_COMMAND;
		w->left = (uint32_t)h->count;
	}
	return r;
}

/* 9.5 */
kpnp_result kpnp_cevent_write_head(kpnp_body_writer *w, const kpnp_cevent_head *h)
{
	uint64_t v[2];
	kpnp_result r = check_write_head(w, h, sizeof *h, h != NULL ? h->pad : 0u);

	if (r != KPNP_OK) {
		return r;
	}
	v[0] = h->level.v;
	v[1] = h->after.v;
	r = write_head_varints(w, v, 2u);
	if (r == KPNP_OK) {
		w->shape = KPNP_SHAPE_CEVENT;
	}
	return r;
}

/* 8.2: an entity record's "step" is its number less that of the record before, which must be lower. */
static kpnp_result with_step(const kpnp_body_writer *w, const kpnp_record *rec, kpnp_record *out)
{
	*out = *rec;
	if (rec->shape != KPNP_SHAPE_ENTITY) {
		return KPNP_OK;
	}
	if (rec->entity.v <= w->prev.v) {
		return KPNP_E_INVALID;
	}
	out->step = rec->entity.v - w->prev.v;
	return KPNP_OK;
}

/* 8.2, 9.1, 9.5, 10: an entity, event, client event or command record, of the shape the head said. */
kpnp_result kpnp_body_write_record(kpnp_body_writer *w, const kpnp_record *rec, const kpnp_class *cls,
                                   const kpnp_wval *start, const kpnp_wval *row)
{
	kpnp_record stepped;
	kpnp_result r = check_write_record(w, rec, row);

	if (r == KPNP_OK && (rec->shape != w->shape || (rec->shape == KPNP_SHAPE_COMMAND && w->left == 0u))) {
		r = KPNP_E_INVALID;
	}
	if (r == KPNP_OK) {
		r = with_step(w, rec, &stepped);
	}
	if (r == KPNP_OK) {
		r = write_record(w, &stepped, cls, start, row);
	}
	if (r == KPNP_OK && rec->shape == KPNP_SHAPE_ENTITY) {
		w->prev = rec->entity;
	}
	if (r == KPNP_OK && rec->shape == KPNP_SHAPE_COMMAND) {
		w->left--;
	}
	return r;
}
