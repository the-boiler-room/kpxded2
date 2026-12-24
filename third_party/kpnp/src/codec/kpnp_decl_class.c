/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The CLASSDEF, TABLEDEF, TABLESET and BASELINE bodies (kpnp/codec/decl.h). A reader fills what the caller gave only
   when the whole body is good, except BASELINE (the record and row of a failed read are unspecified) and CLASSDEF
   (whose arena is rewound to where it was). A writer gives *len 0 after any error. */

#include <string.h>

#include "base/kpnp_bytes.h"
#include "base/kpnp_names.h"
#include "codec/kpnp_class_args.h"
#include "codec/kpnp_decl_private.h"
#include "codec/kpnp_layout.h"
#include "codec/kpnp_record_args.h"
#include "kpnp/codec/decl.h"
#include "kpnp/registry.h"

/* 7.2: the fewest bytes of one field: a name of one byte (its length and the byte: 2), a form, an encoding, a
   parameter and the flags (4). */
#define FIELD_MIN 6u

/* 7.2: the class number, kind, name and rate that start a CLASSDEF. A number that does not fit the class number
   type is KPNP_E_RANGE at once, as one over 65535 is when the class is compiled. */
static kpnp_result take_class_head(kpnp_reader *r, kpnp_classdef *d)
{
	uint64_t id = kpnp_read_varint(r);
	kpnp_span name;

	d->kind = kpnp_read_varint(r);
	name = kpnp_read_run(r);
	d->rate = kpnp_read_varint(r);
	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	if (id > UINT32_MAX) {
		return KPNP_E_RANGE;
	}
	d->id = kpnp_class_id_of((uint32_t)id);
	return kpnp_name_parse(name, &d->name);
}

/* 7.2: one field: name, form, encoding, parameter and flags. */
static kpnp_result take_field(kpnp_reader *r, kpnp_fielddef *f)
{
	kpnp_span name = kpnp_read_run(r);

	f->form = kpnp_read_varint(r);
	f->enc = kpnp_read_varint(r);
	f->param = kpnp_read_varint(r);
	f->flags = kpnp_read_varint(r);
	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	return kpnp_name_parse(name, &f->name);
}

/* 7.2: the count and the fields it announces, into an array taken from a. The count is judged before anything is
   taken: above 255 is KPNP_E_RANGE, above what the rest of the body can hold KPNP_E_SHORT. */
static kpnp_result take_fields(kpnp_reader *r, kpnp_arena *a, kpnp_classdef *d)
{
	uint64_t count = kpnp_read_varint(r);
	kpnp_fielddef *fields = NULL;
	void *mem = NULL;
	size_t i;
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	if (count > KPNP_CLASS_MAX_FIELDS) {
		return KPNP_E_RANGE;
	}
	if (count > kpnp_reader_left(r) / FIELD_MIN) {
		return KPNP_E_SHORT;
	}
	if (count != 0u) {
		res = kpnp_arena_alloc_array(a, (size_t)count, sizeof *fields, _Alignof(kpnp_fielddef), &mem);
		if (res != KPNP_OK) {
			return res;
		}
		fields = (kpnp_fielddef *)mem;
	}
	for (i = 0u; i < count && res == KPNP_OK; i++) {
		fields[i].size = (uint32_t)sizeof fields[i];
		res = take_field(r, &fields[i]);
	}
	d->fields = fields;
	d->field_count = (size_t)count;
	return res;
}

kpnp_result kpnp_classdef_take(kpnp_span body, kpnp_arena *a, kpnp_classdef *d)
{
	kpnp_reader r;
	kpnp_arena_mark mark;
	kpnp_result res;

	if (a == NULL || d == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	mark = kpnp_arena_mark_now(a);
	memset(d, 0, sizeof *d);
	d->size = (uint32_t)sizeof *d;
	kpnp_reader_init(&r, body);
	res = take_class_head(&r, d);
	if (res == KPNP_OK) {
		res = take_fields(&r, a, d);
	}
	if (res != KPNP_OK) {
		(void)kpnp_arena_rewind(a, mark);
	}
	return res;
}

/* 7.2, 7.3, 7.4, REQ-CLASS-001: unknown flag bits of a field and the rate of a class that is not of kind 5 are read
   and not judged. kpnp_class_compile judges the class; on any error the arena is as it was before the call. */
kpnp_result kpnp_classdef_read(kpnp_span body, const kpnp_table_env *env, kpnp_arena *a, const kpnp_class **out)
{
	kpnp_classdef d;
	kpnp_arena_mark mark;
	kpnp_result res;

	if (env == NULL || a == NULL || out == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_args_table_env(env);
	if (res != KPNP_OK) {
		return res;
	}
	*out = NULL;
	mark = kpnp_arena_mark_now(a);
	res = kpnp_classdef_take(body, a, &d);
	if (res == KPNP_OK) {
		res = kpnp_class_compile(&d, env, a, out);
	}
	if (res != KPNP_OK) {
		*out = NULL;
		(void)kpnp_arena_rewind(a, mark);
	}
	return res;
}

/* 6.1: a name the caller gives to write: the reader would accept it. */
static bool name_valid(const kpnp_name *n)
{
	kpnp_name parsed;

	return n->len <= KPNP_NAME_MAX && kpnp_name_parse(kpnp_name_span(n), &parsed) == KPNP_OK;
}

/* 7.3, REQ-FORM-017: a form 2 field of an encoding this document defines whose param is outside the range the
   registry gives it (a greatest length above 4294967295): the reader would refuse it. */
static bool length_out_of_range(const kpnp_fielddef *f)
{
	const kpnp_reg_encoding *e = f->form == 2u ? kpnp_reg_encoding_find(f->form, f->enc) : NULL;

	return e != NULL && e->has_param_range && (f->param < e->param_min || f->param > e->param_max);
}

/* 7.2: a class the caller gives to write: what the reader would accept as numbers and names. */
static kpnp_result check_classdef_out(const kpnp_classdef *d)
{
	size_t i;
	kpnp_result res = kpnp_args_classdef(d);

	if (res != KPNP_OK) {
		return res;
	}
	if (!kpnp_arg_class(d->id) || !name_valid(&d->name)) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < d->field_count; i++) {
		const kpnp_fielddef *f = (const kpnp_fielddef *)kpnp_strided_at(d->fields, i);

		if (!name_valid(&f->name) || length_out_of_range(f)) {
			return KPNP_E_INVALID;
		}
	}
	return KPNP_OK;
}

/* 7.2: one field of a CLASSDEF body. */
static void write_field(kpnp_writer *w, const kpnp_name *name, uint64_t form, uint64_t enc, uint64_t param,
                        uint64_t flags)
{
	kpnp_write_string(w, kpnp_name_span(name));
	kpnp_write_varint(w, form);
	kpnp_write_varint(w, enc);
	kpnp_write_varint(w, param);
	kpnp_write_varint(w, flags);
}

/* 7.2: the values as given are written; the class is not compiled. A name that breaks 6.1 is KPNP_E_INVALID. */
kpnp_result kpnp_classdef_write(const kpnp_classdef *d, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;
	size_t i;

	if (d == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	res = check_classdef_out(d);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, d->id.v);
	kpnp_write_varint(&w, d->kind);
	kpnp_write_string(&w, kpnp_name_span(&d->name));
	kpnp_write_varint(&w, d->rate);
	kpnp_write_varint(&w, d->field_count);
	for (i = 0u; i < d->field_count; i++) {
		const kpnp_fielddef *f = (const kpnp_fielddef *)kpnp_strided_at(d->fields, i);

		write_field(&w, &f->name, f->form, f->enc, f->param, f->flags);
	}
	return kpnp_writer_finish(&w, len);
}

/* 7.2: a compiled class as the body it was read from: its head and its fields as declared. */
kpnp_result kpnp_class_write(const kpnp_class *c, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	size_t i;

	if (len == NULL) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (c == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, c->id.v);
	kpnp_write_varint(&w, c->kind);
	kpnp_write_string(&w, kpnp_name_span(&c->name));
	kpnp_write_varint(&w, c->rate);
	kpnp_write_varint(&w, c->field_count);
	for (i = 0u; i < c->field_count; i++) {
		const kpnp_lfield *f = kpnp_class_lfield(c, i);

		write_field(&w, &f->name, f->form, f->enc, f->param, f->flags);
	}
	return kpnp_writer_finish(&w, len);
}

/* 7.5, REQ-TABLE-009: the table number, name, entries and length. A number of 0 or over 65535 is KPNP_E_RANGE once
   the whole body has been read, and so are entries above the client's max_table_entries (7.6, REQ-LIMIT-003);
   length is any value. */
kpnp_result kpnp_tabledef_read(kpnp_span body, uint64_t max_table_entries, kpnp_tabledef *t)
{
	kpnp_reader r;
	kpnp_tabledef got;
	uint64_t id;
	kpnp_span name;
	kpnp_result res;

	if (t == NULL || !kpnp_span_valid(body) || max_table_entries < 1u || max_table_entries > KPNP_CLIENT_LIMIT_MAX) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(t->size, sizeof *t, sizeof *t);
	if (res != KPNP_OK) {
		return res;
	}
	memset(&got, 0, sizeof got);
	got.size = t->size;
	kpnp_reader_init(&r, body);
	id = kpnp_read_varint(&r);
	name = kpnp_read_run(&r);
	got.entries = kpnp_read_varint(&r);
	got.length = kpnp_read_varint(&r);
	if (kpnp_reader_result(&r) != KPNP_OK) {
		return kpnp_reader_result(&r);
	}
	if (id == 0u || id > KPNP_TABLE_NUM_MAX || got.entries > max_table_entries) {
		return KPNP_E_RANGE;
	}
	got.id = kpnp_table_id_of((uint32_t)id);
	res = kpnp_name_parse(name, &got.name);
	if (res == KPNP_OK) {
		*t = got;
	}
	return res;
}

/* 7.5: a table number is 1 to 65535 and the name follows 6.1, else KPNP_E_INVALID. */
kpnp_result kpnp_tabledef_write(const kpnp_tabledef *t, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;

	if (t == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	res = kpnp_check_size(t->size, sizeof *t, sizeof *t);
	if (res != KPNP_OK) {
		return res;
	}
	if (!kpnp_arg_table(t->id) || !kpnp_arg_pad_zero(t->pad, sizeof t->pad) || !name_valid(&t->name)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, t->id.v);
	kpnp_write_string(&w, kpnp_name_span(&t->name));
	kpnp_write_varint(&w, t->entries);
	kpnp_write_varint(&w, t->length);
	return kpnp_writer_finish(&w, len);
}

/* 7.5, REQ-TABLE-003 to REQ-TABLE-005: the table is declared, the index is below its entries and the value is no
   longer than its length (KPNP_E_RANGE each). */
static kpnp_result judge_tableset(const kpnp_table_env *env, uint64_t table, uint64_t index, kpnp_span value,
                                  kpnp_tableset *got)
{
	kpnp_tabledef def;
	kpnp_result res;

	if (table == 0u || table > KPNP_TABLE_NUM_MAX) {
		return KPNP_E_RANGE;
	}
	memset(&def, 0, sizeof def);
	def.size = (uint32_t)sizeof def;
	got->table = kpnp_table_id_of((uint32_t)table);
	res = env->table_of(env->user, got->table, &def);
	if (res == KPNP_EMPTY) {
		return KPNP_E_RANGE;
	}
	if (res != KPNP_OK) {
		return res < 0 ? res : KPNP_E_INVALID;
	}
	if (index >= def.entries || value.n > def.length) {
		return KPNP_E_RANGE;
	}
	got->index = index;
	got->value = value;
	return KPNP_OK;
}

/* 7.5, REQ-TABLE-003 to REQ-TABLE-006: table, index and the rest of the body as the value (empty clears the entry). A
   zero byte in the value is KPNP_E_MALFORMED, judged after the range rules. */
kpnp_result kpnp_tableset_read(kpnp_span body, const kpnp_table_env *env, kpnp_tableset *m)
{
	kpnp_reader r;
	kpnp_tableset got;
	uint64_t table;
	uint64_t index;
	kpnp_span value;
	kpnp_result res;

	if (env == NULL || m == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_args_table_env(env);
	res = res != KPNP_OK ? res : kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	table = kpnp_read_varint(&r);
	index = kpnp_read_varint(&r);
	value = kpnp_read_rest(&r);
	if (kpnp_reader_result(&r) != KPNP_OK) {
		return kpnp_reader_result(&r);
	}
	memset(&got, 0, sizeof got);
	got.size = m->size;
	res = judge_tableset(env, table, index, value, &got);
	if (res == KPNP_OK && kpnp_span_has_zero(value)) {
		res = KPNP_E_MALFORMED;
	}
	if (res == KPNP_OK) {
		*m = got;
	}
	return res;
}

/* 7.5: a table number is 1 to 65535, and a value holds no zero byte (KPNP_E_INVALID). */
kpnp_result kpnp_tableset_write(const kpnp_tableset *m, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	if (!kpnp_arg_table(m->table) || !kpnp_span_valid(m->value) || kpnp_span_has_zero(m->value)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, m->table.v);
	kpnp_write_varint(&w, m->index);
	kpnp_write_bytes(&w, m->value);
	return kpnp_writer_finish(&w, len);
}

/* 8.5, REQ-BASELINE-005 to REQ-BASELINE-007: the entity, the class and the values, read as a record of the baseline
   shape (the record reader judges entity, class and head); bytes after the values are KPNP_E_TRAILING. */
kpnp_result kpnp_baseline_read(kpnp_span body, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row)
{
	kpnp_record got;
	size_t used = 0u;
	kpnp_result res;

	if (ctx == NULL || rec == NULL || row == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_args_rec_ctx(ctx);
	res = res != KPNP_OK ? res : kpnp_check_size(rec->size, sizeof *rec, sizeof *rec);
	if (res != KPNP_OK) {
		return res;
	}
	memset(&got, 0, sizeof got);
	got.size = rec->size;
	got.shape = KPNP_SHAPE_BASELINE;
	got.wire = rec->wire;
	got.wire_len = rec->wire_len;
	res = kpnp_record_read(body, ctx, &got, row, &used);
	if (res == KPNP_OK && used != body.n) {
		res = KPNP_E_TRAILING;
	}
	if (res == KPNP_OK) {
		*rec = got;
	}
	return res;
}

/* 8.5: the baseline of rec->entity with the head and values of rec and row against a zero start. The shape and start
   of rec are not read. */
kpnp_result kpnp_baseline_write(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *row, kpnp_mspan out,
                                size_t *len)
{
	kpnp_record own;
	kpnp_result res;

	if (rec == NULL || cls == NULL || row == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_arg_in(rec->size, sizeof *rec, rec->pad);
	if (res != KPNP_OK) {
		return res;
	}
	own = *rec;
	own.shape = KPNP_SHAPE_BASELINE;
	own.start = KPNP_START_ZERO;
	return kpnp_record_write(&own, cls, NULL, row, out, len);
}
