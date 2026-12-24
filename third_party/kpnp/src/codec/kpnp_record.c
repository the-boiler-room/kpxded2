/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The records of snapshots, events, client events, commands and baselines (kpnp/codec/record.h; RFC 8.2, 8.5, 9.1,
   9.5, 10). A record is a head, what its shape puts before and after the head, and the values of the fields whose
   bits the head sets; each value is read and written by kpnp_fields.h against the field's start. */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_bytes.h"
#include "codec/kpnp_fields.h"
#include "codec/kpnp_layout.h"
#include "codec/kpnp_record.h"
#include "codec/kpnp_record_args.h"
#include "kpnp/codec/record.h"

/* ---- what a shape is ---- */

/* 7.2: the kind of class a shape's records are of. */
static uint64_t shape_kind(uint32_t shape)
{
	switch (shape) {
	case KPNP_SHAPE_ENTITY:
	case KPNP_SHAPE_BASELINE:
		return KPNP_KIND_ENTITY;
	case KPNP_SHAPE_PLAYER:
		return KPNP_KIND_PLAYER;
	case KPNP_SHAPE_EVENT:
		return KPNP_KIND_EVENT;
	case KPNP_SHAPE_CEVENT:
		return KPNP_KIND_CLIENT_EVENT;
	default:
		return KPNP_KIND_INPUT;
	}
}

/* 8.2, 9.1: whether a shape's head may have bit 1 ("ref" in an entity or player record, "cmd" in an event). */
static bool shape_has_ref_bit(uint32_t shape)
{
	return shape == KPNP_SHAPE_ENTITY || shape == KPNP_SHAPE_PLAYER || shape == KPNP_SHAPE_EVENT;
}

/* 8.2, 9.1, 9.5, 10: whether a head follows its shape's rules for a class of field_count fields: no bit beyond the
   fields; bit 0 only in an entity record, and then alone; bit 1 only where the shape has a "ref" or "cmd". */
static bool head_bits_ok(uint32_t shape, const kpnp_bits *head, size_t field_count)
{
	if (kpnp_bits_highest(head) > field_count + KPNP_REC_BIT_FIRST_FIELD) {
		return false;
	}
	if (kpnp_bits_test(head, KPNP_REC_BIT_REMOVE)) {
		return shape == KPNP_SHAPE_ENTITY && kpnp_bits_highest(head) == 1u;
	}
	return !kpnp_bits_test(head, KPNP_REC_BIT_REF) || shape_has_ref_bit(shape);
}

/* ---- reading ---- */

/* 7.2, 8.2: the class declared with number n, when it is of kind `kind`. */
static kpnp_result class_by_number(const kpnp_rec_ctx *ctx, uint64_t n, uint64_t kind, const kpnp_class **out)
{
	const kpnp_class *c = NULL;

	if (n >= 1u && n <= KPNP_CLASS_NUM_MAX) {
		c = ctx->class_of(ctx->user, kpnp_class_id_of((uint32_t)n));
	}
	if (c == NULL || c->kind != kind) {
		return KPNP_E_RANGE;
	}
	*out = c;
	return KPNP_OK;
}

/* 8.2, 9.1, 9.5, 8.5: a class number, then its class, for the shape of rec. */
static kpnp_result read_class(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, const kpnp_class **cls)
{
	uint64_t n = kpnp_read_varint(r);
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	res = class_by_number(ctx, n, shape_kind(rec->shape), cls);
	if (res == KPNP_OK) {
		rec->class_id = (*cls)->id;
	}
	return res;
}

/* 6.1: the head, into rec. */
static kpnp_result read_head(kpnp_reader *r, kpnp_record *rec)
{
	kpnp_read_bits(r, &rec->head);
	return kpnp_reader_result(r);
}

/* 8.2: "step": the entity number for the first record of a part (rec->entity is 0), else the difference from the
   record before; rec->entity becomes the record's number, which is under max_entities and fits 32 bits. */
static kpnp_result read_step(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec)
{
	uint64_t step = kpnp_read_varint(r);
	uint64_t prev = rec->entity.v;
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	if (step == 0u || step > UINT32_MAX - prev || prev + step >= ctx->max_entities) {
		return KPNP_E_RANGE;
	}
	rec->step = step;
	rec->entity = kpnp_entity_of((uint32_t)(prev + step));
	return KPNP_OK;
}

/* 8.2: what the base holds for the entity of rec (0: the player record): its class and its row. KPNP_E_RANGE when
   it holds none; another result of the callback is passed on. */
static kpnp_result base_row(const kpnp_rec_ctx *ctx, const kpnp_record *rec, kpnp_class_id *id, const kpnp_wval **row)
{
	kpnp_result res = ctx->start_of(ctx->user, KPNP_START_BASE, rec->entity, kpnp_class_id_of(0u), id, row);

	return res == KPNP_EMPTY ? KPNP_E_RANGE : res;
}

/* 8.2: a record with no "ref" starts from what the base holds, and keeps its class (an open reading for the player
   record). */
static kpnp_result read_from_base(const kpnp_rec_ctx *ctx, kpnp_record *rec, const kpnp_class **cls,
                                  const kpnp_wval **start)
{
	kpnp_class_id id;
	kpnp_result res = base_row(ctx, rec, &id, start);

	if (res == KPNP_OK) {
		res = class_by_number(ctx, id.v, shape_kind(rec->shape), cls);
	}
	if (res == KPNP_OK) {
		rec->class_id = id;
		rec->ref = 0u;
		rec->start = KPNP_START_BASE;
	}
	return res;
}

/* 8.2, 8.5: an odd "ref" starts from the entity's baseline of the class the "ref" names. */
static kpnp_result baseline_row(const kpnp_rec_ctx *ctx, kpnp_record *rec, const kpnp_wval **start)
{
	kpnp_class_id id;
	kpnp_result res = ctx->start_of(ctx->user, KPNP_START_BASELINE, rec->entity, rec->class_id, &id, start);

	if (res == KPNP_EMPTY || (res == KPNP_OK && !kpnp_class_id_eq(id, rec->class_id))) {
		return KPNP_E_RANGE;
	}
	if (res != KPNP_OK) {
		return res;
	}
	rec->start = KPNP_START_BASELINE;
	return KPNP_OK;
}

/* 8.2: "ref", twice the class number plus one for a start from the baseline; a player record's is even. */
static kpnp_result read_from_ref(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, const kpnp_class **cls,
                                 const kpnp_wval **start)
{
	uint64_t ref = kpnp_read_varint(r);
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	rec->ref = ref;
	if (rec->shape == KPNP_SHAPE_PLAYER && (ref & 1u) != 0u) {
		return KPNP_E_RANGE;
	}
	res = class_by_number(ctx, ref >> 1, shape_kind(rec->shape), cls);
	if (res != KPNP_OK) {
		return res;
	}
	rec->class_id = (*cls)->id;
	if ((ref & 1u) != 0u) {
		return baseline_row(ctx, rec, start);
	}
	rec->start = KPNP_START_ZERO;
	*start = NULL;
	return KPNP_OK;
}

/* 8.2, 16: the start of field i of a record that starts from the row start: start[i], or NULL for the field's own
   start (kpnp_lfield_start) when start is NULL or the field is not state ("event" of an entity class). Read, write,
   diff and sent take every field's start from here. */
static const kpnp_wval *field_start(const kpnp_lfield *f, const kpnp_wval *start, size_t i)
{
	return start != NULL && !f->stateless ? &start[i] : NULL;
}

/* The field's own start as a value: kpnp_lfield_start, with no bytes. */
static kpnp_wval own_start(const kpnp_lfield *f)
{
	kpnp_wval own;

	own.v = kpnp_lfield_start(f);
	own.bytes = kpnp_span_of(NULL, 0u);
	return own;
}

/* 8.2: the values of the record's fields: the start is copied into row (NULL: the class's own start row; a field
   that is not state takes its own start, 16) and each field whose bit is set replaces its entry. The head has been read into rec; the entries of row past field_count
   are not touched. */
static kpnp_result read_values(kpnp_reader *r, const kpnp_rec_ctx *ctx, const kpnp_record *rec, const kpnp_class *cls,
                               const kpnp_wval *start, kpnp_wval *row)
{
	size_t i;
	kpnp_result res;

	if (!head_bits_ok(rec->shape, &rec->head, cls->field_count)) {
		return KPNP_E_RANGE;
	}
	if (rec->wire != NULL && rec->wire_len < cls->field_count) {
		return KPNP_E_INVALID;
	}
	if (start == NULL) {
		kpnp_class_start_row(cls, row);
	}
	for (i = 0u; start != NULL && i < cls->field_count; i++) {
		const kpnp_wval *from = field_start(&cls->fields[i], start, i);

		row[i] = from != NULL ? *from : own_start(&cls->fields[i]);
	}
	for (i = 0u; i < cls->field_count; i++) {
		if (kpnp_bits_test(&rec->head, KPNP_REC_BIT_FIRST_FIELD + i)) {
			res = kpnp_field_read(r, &cls->fields[i], ctx->max_entities, &row[i],
			                      rec->wire != NULL ? &rec->wire[i] : NULL);
			if (res != KPNP_OK) {
				return res;
			}
		}
	}
	return KPNP_OK;
}

/* 8.2: a removal: the head is bit 0 alone, and the base holds the entity. */
static kpnp_result read_removal(const kpnp_rec_ctx *ctx, kpnp_record *rec)
{
	kpnp_class_id id;
	const kpnp_wval *row;
	kpnp_result res;

	if (kpnp_bits_highest(&rec->head) != 1u) {
		return KPNP_E_RANGE;
	}
	res = base_row(ctx, rec, &id, &row);
	rec->class_id = kpnp_class_id_of(0u);
	rec->ref = 0u;
	rec->start = KPNP_START_BASE;
	return res;
}

/* 8.2: what follows the head of an entity or player record: the "ref" and its class and start, or the base's. */
static kpnp_result read_ref_or_base(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, const kpnp_class **cls,
                                    const kpnp_wval **start)
{
	if (kpnp_bits_test(&rec->head, KPNP_REC_BIT_REF)) {
		return read_from_ref(r, ctx, rec, cls, start);
	}
	return read_from_base(ctx, rec, cls, start);
}

/* 8.2: an entity record. */
static kpnp_result read_entity(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	const kpnp_class *cls = NULL;
	const kpnp_wval *start = NULL;
	kpnp_result res = read_step(r, ctx, rec);

	if (res == KPNP_OK) {
		res = read_head(r, rec);
	}
	if (res == KPNP_OK && kpnp_bits_test(&rec->head, KPNP_REC_BIT_REMOVE)) {
		return read_removal(ctx, rec);
	}
	if (res == KPNP_OK) {
		res = read_ref_or_base(r, ctx, rec, &cls, &start);
	}
	return res == KPNP_OK ? read_values(r, ctx, rec, cls, start, row) : res;
}

/* 8.2: a player record, as an entity record without a step. */
static kpnp_result read_player(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	const kpnp_class *cls = NULL;
	const kpnp_wval *start = NULL;
	kpnp_result res;

	rec->entity = kpnp_entity_of(0u);
	res = read_head(r, rec);
	if (res == KPNP_OK && kpnp_bits_test(&rec->head, KPNP_REC_BIT_REMOVE)) {
		return KPNP_E_RANGE;
	}
	if (res == KPNP_OK) {
		res = read_ref_or_base(r, ctx, rec, &cls, &start);
	}
	return res == KPNP_OK ? read_values(r, ctx, rec, cls, start, row) : res;
}

/* 9.1: an event record: class, head, "cmd" when bit 1 is set. It starts from the class's default row. */
static kpnp_result read_event(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	const kpnp_class *cls = NULL;
	kpnp_result res = read_class(r, ctx, rec, &cls);

	if (res == KPNP_OK) {
		res = read_head(r, rec);
	}
	if (res == KPNP_OK) {
		rec->ref = kpnp_bits_test(&rec->head, KPNP_REC_BIT_REF) ? kpnp_read_varint(r) : 0u;
		res = kpnp_reader_result(r);
	}
	if (res != KPNP_OK) {
		return res;
	}
	rec->start = KPNP_START_DEFAULT;
	return read_values(r, ctx, rec, cls, NULL, row);
}

/* 9.5, 8.5: a client event record or a baseline: a class, a head whose bits 0 and 1 are zero, and values from zero
   (a baseline's entity number comes first). */
static kpnp_result read_from_zero(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	const kpnp_class *cls = NULL;
	kpnp_result res = KPNP_OK;

	if (rec->shape == KPNP_SHAPE_BASELINE) {
		uint64_t e = kpnp_read_varint(r);

		res = kpnp_reader_result(r);
		if (res == KPNP_OK && (e == 0u || e > UINT32_MAX || e >= ctx->max_entities)) {
			res = KPNP_E_RANGE;
		}
		rec->entity = kpnp_entity_of((uint32_t)e);
	}
	if (res == KPNP_OK) {
		res = read_class(r, ctx, rec, &cls);
	}
	if (res == KPNP_OK) {
		res = read_head(r, rec);
	}
	if (res != KPNP_OK) {
		return res;
	}
	rec->ref = 0u;
	rec->start = KPNP_START_ZERO;
	return read_values(r, ctx, rec, cls, NULL, row);
}

/* 10: a command of the input class: a head whose bits 0 and 1 are zero, and values from zero or from the row, which
   holds the command before. */
static kpnp_result read_command(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	const kpnp_class *cls = ctx->input_class;
	kpnp_result res;

	if (cls == NULL) {
		return KPNP_E_RANGE;
	}
	res = read_head(r, rec);
	if (res != KPNP_OK) {
		return res;
	}
	rec->class_id = cls->id;
	rec->ref = 0u;
	return read_values(r, ctx, rec, cls, rec->start == KPNP_START_PREVIOUS ? row : NULL, row);
}

kpnp_result kpnp_rec_read(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	if (rec->shape != KPNP_SHAPE_ENTITY) {
		rec->step = 0u; /* only an entity record has a "step" */
	}
	switch (rec->shape) {
	case KPNP_SHAPE_ENTITY:
		return read_entity(r, ctx, rec, row);
	case KPNP_SHAPE_PLAYER:
		return read_player(r, ctx, rec, row);
	case KPNP_SHAPE_EVENT:
		return read_event(r, ctx, rec, row);
	case KPNP_SHAPE_COMMAND:
		return read_command(r, ctx, rec, row);
	default:
		return read_from_zero(r, ctx, rec, row);
	}
}

/* 8.2, 8.3, 8.5, 9.1, 9.5, 10 */
kpnp_result kpnp_record_read(kpnp_span in, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row, size_t *used)
{
	kpnp_reader r;
	kpnp_result res;

	if (ctx == NULL || rec == NULL || row == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_args_rec_ctx(ctx);
	if (res == KPNP_OK) {
		res = kpnp_args_record(rec);
	}
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, in);
	res = kpnp_rec_read(&r, ctx, rec, row);
	*used = res == KPNP_OK ? kpnp_reader_pos(&r) : 0u;
	return res;
}

/* ---- writing ---- */

/* 8.2: whether the "ref" of a record with head bit 1 names the class cls. */
static bool ref_names_class(const kpnp_record *rec, const kpnp_class *cls)
{
	return !kpnp_bits_test(&rec->head, KPNP_REC_BIT_REF) || (rec->ref >> 1) == cls->id.v;
}

/* Whether the record is a removal: an entity record whose head is bit 0 alone. */
static bool is_removal(const kpnp_record *rec)
{
	return rec->shape == KPNP_SHAPE_ENTITY && kpnp_bits_test(&rec->head, KPNP_REC_BIT_REMOVE) &&
	       kpnp_bits_highest(&rec->head) == 1u;
}

/* Whether the record starts from a row the caller has to give: the base's (an entity or player record with no
   "ref"), a baseline (an odd "ref") or the command before. */
static bool starts_from_row(const kpnp_record *rec)
{
	bool ref = kpnp_bits_test(&rec->head, KPNP_REC_BIT_REF);

	if (kpnp_bits_test(&rec->head, KPNP_REC_BIT_REMOVE)) {
		return false;
	}
	if (rec->shape == KPNP_SHAPE_ENTITY) {
		return !ref || (rec->ref & 1u) != 0u;
	}
	if (rec->shape == KPNP_SHAPE_PLAYER) {
		return !ref;
	}
	return rec->shape == KPNP_SHAPE_COMMAND && rec->start == KPNP_START_PREVIOUS;
}

/* A start of NULL is the record's own, zero or an event's default row: it cannot be that of a record that starts
   from a row of the caller's. */
static bool start_fits(const kpnp_record *rec, const kpnp_wval *start)
{
	return start != NULL || !starts_from_row(rec);
}

/* Whether the record can be written: the class is of the shape's kind and every rule of the shape holds. A removal
   needs no class. */
static bool writable(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start)
{
	bool ref_odd = (rec->ref & 1u) != 0u && kpnp_bits_test(&rec->head, KPNP_REC_BIT_REF);

	if (!start_fits(rec, start)) {
		return false;
	}
	if (cls == NULL) {
		return is_removal(rec) && rec->step != 0u;
	}
	if (cls->kind != shape_kind(rec->shape) || !head_bits_ok(rec->shape, &rec->head, cls->field_count)) {
		return false;
	}
	switch (rec->shape) {
	case KPNP_SHAPE_ENTITY:
		return rec->step != 0u && ref_names_class(rec, cls);
	case KPNP_SHAPE_PLAYER:
		return !ref_odd && ref_names_class(rec, cls);
	case KPNP_SHAPE_BASELINE:
		return rec->entity.v != 0u;
	default:
		return true;
	}
}

/* What a shape writes before its head. */
static void write_before_head(kpnp_writer *w, const kpnp_record *rec, const kpnp_class *cls)
{
	switch (rec->shape) {
	case KPNP_SHAPE_ENTITY:
		kpnp_write_varint(w, rec->step);
		break;
	case KPNP_SHAPE_EVENT:
	case KPNP_SHAPE_CEVENT:
		kpnp_write_varint(w, cls->id.v);
		break;
	case KPNP_SHAPE_BASELINE:
		kpnp_write_varint(w, rec->entity.v);
		kpnp_write_varint(w, cls->id.v);
		break;
	default:
		break;
	}
}

/* The record's bytes into w, which the caller discards on an error. */
static void write_record(kpnp_writer *w, const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                         const kpnp_wval *row)
{
	size_t i;

	if (!writable(rec, cls, start)) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	write_before_head(w, rec, cls);
	kpnp_write_bits(w, &rec->head);
	if (kpnp_bits_test(&rec->head, KPNP_REC_BIT_REMOVE) || cls == NULL) {
		return;
	}
	if (kpnp_bits_test(&rec->head, KPNP_REC_BIT_REF)) {
		kpnp_write_varint(w, rec->ref);
	}
	for (i = 0u; i < cls->field_count; i++) {
		if (kpnp_bits_test(&rec->head, KPNP_REC_BIT_FIRST_FIELD + i)) {
			kpnp_field_write(w, &cls->fields[i], field_start(&cls->fields[i], start, i), &row[i]);
		}
	}
}

void kpnp_rec_write(kpnp_writer *w, const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                    const kpnp_wval *row)
{
	kpnp_writer t = *w;

	write_record(&t, rec, cls, start, row);
	if (t.err != KPNP_OK && w->err == KPNP_OK) {
		kpnp_writer_fail(w, t.err);
	} else if (t.err == KPNP_OK) {
		*w = t;
	}
}

/* 8.2, 8.3, 8.5, 9.1, 9.5, 10: start may be NULL; cls may be NULL for a removal. */
kpnp_result kpnp_record_write(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                              const kpnp_wval *row, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;

	if (rec == NULL || row == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_args_record(rec);
	if (res != KPNP_OK) {
		return res;
	}
	if (cls == NULL && !is_removal(rec)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_rec_write(&w, rec, cls, start, row);
	return kpnp_writer_finish(&w, len);
}

/* ---- the head and what is sent ---- */

/* 8.2, 9.1: the arguments of diff and sent that are about the record: the class is of the shape's kind, and a NULL
   start does not contradict a record that starts from a row of the caller's. */
static kpnp_result check_record_and_class(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start)
{
	kpnp_result res = kpnp_args_record(rec);

	if (res != KPNP_OK) {
		return res;
	}
	return cls->kind == shape_kind(rec->shape) && start_fits(rec, start) ? KPNP_OK : KPNP_E_INVALID;
}

/* 8.2, 9.1: start may be NULL. */
kpnp_result kpnp_record_diff(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                             const kpnp_wval *row, kpnp_bits *head)
{
	kpnp_bits found;
	kpnp_result res;
	size_t i;

	if (rec == NULL || cls == NULL || row == NULL || head == NULL) {
		return KPNP_E_INVALID;
	}
	res = check_record_and_class(rec, cls, start);
	if (res != KPNP_OK) {
		return res;
	}
	memset(&found, 0, sizeof found);
	for (i = 0u; i < cls->field_count; i++) {
		const kpnp_lfield *f = &cls->fields[i];
		const kpnp_wval *from = field_start(f, start, i);
		kpnp_wval own = own_start(f);

		if (!kpnp_field_equal(f, from != NULL ? from : &own, &row[i])) {
			kpnp_bits_set(&found, KPNP_REC_BIT_FIRST_FIELD + i);
		}
	}
	*head = found;
	return KPNP_OK;
}

/* 7.3, 7.4: start may be NULL. */
kpnp_result kpnp_record_sent(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                             const kpnp_wval *row, kpnp_wval *sent)
{
	kpnp_result res;
	size_t i;

	if (rec == NULL || cls == NULL || row == NULL || sent == NULL) {
		return KPNP_E_INVALID;
	}
	res = check_record_and_class(rec, cls, start);
	if (res != KPNP_OK) {
		return res;
	}
	for (i = 0u; i < cls->field_count; i++) {
		sent[i] = kpnp_field_sent(&cls->fields[i], field_start(&cls->fields[i], start, i), &row[i]);
	}
	return KPNP_OK;
}

kpnp_result kpnp_rec_start_row(const kpnp_rec_ctx *ctx, const kpnp_record *rec, const kpnp_wval *previous,
                               const kpnp_wval **row)
{
	kpnp_class_id id;
	kpnp_entity e = rec->shape == KPNP_SHAPE_PLAYER ? kpnp_entity_of(0u) : rec->entity;
	kpnp_result res;

	*row = NULL;
	switch (rec->start) {
	case KPNP_START_BASE:
		res = ctx->start_of(ctx->user, KPNP_START_BASE, e, kpnp_class_id_of(0u), &id, row);
		break;
	case KPNP_START_BASELINE:
		res = ctx->start_of(ctx->user, KPNP_START_BASELINE, e, rec->class_id, &id, row);
		break;
	case KPNP_START_PREVIOUS:
		*row = previous;
		return KPNP_OK;
	default:
		return KPNP_OK;
	}
	if (res != KPNP_OK) {
		*row = NULL;
		return res == KPNP_EMPTY ? KPNP_E_RANGE : res;
	}
	return KPNP_OK;
}

/* 8.2, 8.3, 9.1, 10 */
kpnp_result kpnp_record_start_row(const kpnp_rec_ctx *ctx, const kpnp_record *rec, const kpnp_wval *previous,
                                  const kpnp_wval **row)
{
	kpnp_result res;

	if (row == NULL) {
		return KPNP_E_INVALID;
	}
	*row = NULL;
	if (ctx == NULL || rec == NULL) {
		return KPNP_E_INVALID;
	}
	res = kpnp_args_rec_ctx(ctx);
	if (res == KPNP_OK) {
		res = kpnp_args_record(rec);
	}
	if (res != KPNP_OK) {
		return res;
	}
	if (rec->start < KPNP_START_ZERO || rec->start > KPNP_START_DEFAULT ||
	    (rec->start == KPNP_START_PREVIOUS && previous == NULL)) {
		return KPNP_E_INVALID;
	}
	return kpnp_rec_start_row(ctx, rec, previous, row);
}
