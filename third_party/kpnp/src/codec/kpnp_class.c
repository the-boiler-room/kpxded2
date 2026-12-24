/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Classes compiled for records (kpnp/codec/class.h): the checks of a CLASSDEF that need the registry and the
   tables (7.2, 7.3, 7.4), the layout the record codecs read (kpnp_layout.h), and the bound on a record's size
   (9.1, 9.5). */

#include <string.h>

#include "base/kpnp_bytes.h"
#include "base/kpnp_f32.h"
#include "base/kpnp_names.h"
#include "codec/kpnp_class_args.h"
#include "codec/kpnp_layout.h"
#include "kpnp/registry.h"

/* 9.1: a value of form 1 is four bytes. */
#define FORM1_BYTES 4u

/* What compiling one class carries from field to field. */
typedef struct compile_ctx {
	const kpnp_classdef *def;
	const kpnp_table_env *env;
	kpnp_class *cls;
	kpnp_tabledef table; /* the table the field being compiled names (encoding 4); has_table says it is held */
	bool has_table;
} compile_ctx;

/* ---- names (6.1), the registry (7.4) ---- */

/* 6.1, 7.2: the name a declaration gives, checked against the grammar and copied; MALFORMED or RANGE as the name
   codec gives them (RFC 6.1). The caller has checked that the length is no more than a name's. */
static kpnp_result name_check(const kpnp_name *in, kpnp_name *out)
{
	return kpnp_name_parse(kpnp_name_span(in), out);
}

/* Whether the name is the C string s. */
static bool name_is(const kpnp_name *n, const char *s)
{
	return kpnp_types_text_eq(n->text, n->len, s, (uint8_t)strlen(s));
}

/* 7.4, REQ-FNAME-018, B.34: the registry's entry for a field name in a class of this kind. The field names of an
   event class are registered for every class of kind 3, not only for "kp.sound", so the class name is only a
   preference of kpnp_reg_name_find: the entry registered for that class comes first, else the kind's. A field name
   registered for another kind is not found: the field is unknown. */
static const kpnp_reg_name *reg_field(const compile_ctx *x, const kpnp_name *field)
{
	const kpnp_class *c = x->cls;

	if (!kpnp_kind_known(c->kind)) {
		return NULL;
	}
	return kpnp_reg_name_find(KPNP_NAME_FIELD, (kpnp_class_kind)c->kind, c->name.text, field->text);
}

/* ---- one field ---- */

/* 7.3, REQ-FNAME-005: the table an encoding 4 field names, as the caller's environment holds it. */
static kpnp_result table_lookup(compile_ctx *x, kpnp_lfield *f)
{
	kpnp_result r;

	kpnp_table_id id = kpnp_table_id_of((uint32_t)f->param);

	if (f->param > UINT32_MAX || !kpnp_arg_table(id)) {
		return KPNP_E_RANGE;
	}
	memset(&x->table, 0, sizeof x->table);
	x->table.size = (uint32_t)sizeof x->table;
	r = x->env->table_of(x->env->user, id, &x->table);
	if (r == KPNP_EMPTY) {
		return KPNP_E_RANGE;
	}
	if (r != KPNP_OK) {
		return r < 0 ? r : KPNP_E_INVALID;
	}
	x->has_table = true;
	f->table_entries = x->table.entries;
	return KPNP_OK;
}

/* 7.3, REQ-FORM-003 to -005: a form other than 0, 1 or 2; a param outside the range the encoding gives (the "bits"
   of encoding 3); a table number that was not declared. An encoding this document does not define is not checked:
   the field is one the client does not know (REQ-FORM-012, REQ-FORM-014). */
static kpnp_result check_encoding(compile_ctx *x, kpnp_lfield *f)
{
	const kpnp_reg_encoding *e;

	if (f->form > 2u) {
		return KPNP_E_RANGE;
	}
	e = kpnp_reg_encoding_find(f->form, f->enc);
	f->known = e != NULL;
	if (e == NULL) {
		return KPNP_OK;
	}
	if (e->has_param_range && (f->param < e->param_min || f->param > e->param_max)) {
		return KPNP_E_RANGE;
	}
	return e->param_kind == KPNP_EP_TABLE ? table_lookup(x, f) : KPNP_OK;
}

/* 7.4, REQ-FNAME-014, REQ-FNAME-022, REQ-FNAME-023: the default of a registered field as it is added to the value:
   the integer default * d of a form 0 field, or the bits of a binary32. */
static uint64_t default_bits(const kpnp_reg_name *reg, const kpnp_lfield *f)
{
	uint32_t den = reg->default_den != 0u ? reg->default_den : 1u;

	if (f->form == 1u) {
		return kpnp_f32_bits((float)((double)reg->default_num / (double)den));
	}
	return kpnp_default_scaled(reg->default_num, den, kpnp_lfield_divisor(f));
}

/* 7.4, REQ-FNAME-014: the product of the numerator and d is formed in full (a 96-bit value in 32-bit limbs) and
   divided by den limb by limb, so that the result is exact whenever the quotient is whole and truncated toward zero
   otherwise. A negative default gives the two's complement of the quotient of its magnitude. */
uint64_t kpnp_default_scaled(int32_t num, uint32_t den, uint64_t d)
{
	uint64_t mag = num < 0 ? (uint64_t)0 - (uint64_t)(int64_t)num : (uint64_t)num;
	uint64_t p0 = mag * (d & UINT32_MAX);
	uint64_t p1 = mag * (d >> 32);
	uint64_t mid = (p0 >> 32) + (p1 & UINT32_MAX);
	uint64_t top = (mid >> 32) + (p1 >> 32);
	uint64_t limb[4];
	uint64_t rem = 0u;
	uint64_t q[4];
	size_t i;

	limb[0] = p0 & UINT32_MAX;
	limb[1] = mid & UINT32_MAX;
	limb[2] = top & UINT32_MAX;
	limb[3] = top >> 32;
	for (i = 4u; i-- > 0u;) {
		uint64_t cur = (rem << 32) | limb[i];

		q[i] = cur / den;
		rem = cur % den;
	}
	mag = (q[1] << 32) | q[0];
	return num < 0 ? (uint64_t)0 - mag : mag;
}

/* 7.4, REQ-FNAME-019 to -021: only the fields of an event class (kind 3) have a default, and a field of form 0 or 1. */
static void set_default(const compile_ctx *x, kpnp_lfield *f)
{
	if (x->cls->kind != KPNP_KIND_EVENT || !f->reg->has_default || f->form > 1u) {
		return;
	}
	f->has_default = true;
	f->default_add = default_bits(f->reg, f);
}

/* 7.4, REQ-FNAME-007: a registered name declared in a form and encoding this document defines but its type does not
   accept is a protocol error, and so is an index field whose table has another name. A name in a kind it is not
   registered for, and a field of an encoding that is not defined, are unknown fields. */
static kpnp_result bind_registry(compile_ctx *x, kpnp_lfield *f)
{
	const kpnp_reg_name *reg;

	if (!f->known) {
		return KPNP_OK;
	}
	reg = reg_field(x, &f->name);
	if (reg == NULL) {
		return KPNP_OK;
	}
	if (!kpnp_reg_type_accepts((kpnp_field_type)reg->type, f->form, f->enc, f->param)) {
		return KPNP_E_RANGE;
	}
	if (reg->type == KPNP_FT_INDEX && !(x->has_table && name_is(&x->table.name, reg->table))) {
		return KPNP_E_RANGE;
	}
	f->reg = reg;
	set_default(x, f);
	f->stateless = x->cls->kind == KPNP_KIND_ENTITY && strcmp(reg->name, "event") == 0; /* 16 */
	return KPNP_OK;
}

/* 7.4: every field of an input class is exact, and so is a field of a player class declared with flags bit 0. */
static bool field_exact(const kpnp_class *c, const kpnp_lfield *f)
{
	if (c->kind == KPNP_KIND_INPUT) {
		return true;
	}
	return c->kind == KPNP_KIND_PLAYER && (f->flags & KPNP_FIELD_EXACT) != 0u;
}

/* Whether one of the first upto fields of the class has the name n. */
static bool name_seen(const kpnp_class *c, size_t upto, const kpnp_name *n)
{
	size_t j;

	for (j = 0u; j < upto; j++) {
		if (kpnp_name_eq(&c->fields[j].name, n)) {
			return true;
		}
	}
	return false;
}

/* 7.2 to 7.4: field i of the declaration, checked and compiled. */
static kpnp_result compile_field(compile_ctx *x, size_t i)
{
	const kpnp_fielddef *fd = (const kpnp_fielddef *)kpnp_strided_at(x->def->fields, i);
	kpnp_lfield *f = &x->cls->fields[i];
	kpnp_result r = name_check(&fd->name, &f->name);

	if (r != KPNP_OK) {
		return r;
	}
	if (name_seen(x->cls, i, &f->name)) { /* REQ-CLASS-008: two fields of one class with one name */
		return KPNP_E_RANGE;
	}
	f->form = fd->form;
	f->enc = fd->enc;
	f->param = fd->param;
	f->flags = fd->flags;
	x->has_table = false;
	r = check_encoding(x, f);
	if (r != KPNP_OK) {
		return r;
	}
	f->exact = field_exact(x->cls, f);
	return bind_registry(x, f);
}

/* ---- the bound on a record (9.1, 9.5) ---- */

static size_t sat_add(size_t a, size_t b)
{
	return b > SIZE_MAX - a ? SIZE_MAX : a + b;
}

/* 9.1 (kpnp_layout.h) */
size_t kpnp_lfield_max_size(const kpnp_lfield *f)
{
	size_t len;

	if (f->form == 0u) {
		return KPNP_VARINT_MAX_BYTES;
	}
	if (f->form == 1u) {
		return FORM1_BYTES;
	}
	if (!f->known) {
		return SIZE_MAX;
	}
	len = f->param > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)f->param;
	return sat_add(len, kpnp_varint_size(f->param));
}

/* 9.1, 9.5, 8.2, 8.5, 10: what a record of the class carries besides its fields. The RFC states the sum for kinds 3
   and 5; kinds 1, 2 and 4 take the same sum with the parts their records have. SIZE_MAX for a kind this document does
   not define (7.2). */
static size_t record_frame(const kpnp_class *c)
{
	size_t varint = KPNP_VARINT_MAX_BYTES;
	size_t head = KPNP_BITSTR_MAX_BYTES;
	size_t number = kpnp_varint_size(KPNP_CLASS_NUM_MAX);

	switch (c->kind) {
	case KPNP_KIND_ENTITY: /* step, head, ref */
		return varint + head + varint;
	case KPNP_KIND_PLAYER: /* head, ref */
		return head + varint;
	case KPNP_KIND_EVENT: /* class number, head, cmd (REQ-EVENT-009) */
		return number + head + varint;
	case KPNP_KIND_INPUT: /* head */
		return head;
	case KPNP_KIND_CLIENT_EVENT: /* class number, head (REQ-CEVENT-010) */
		return number + head;
	default:
		return SIZE_MAX;
	}
}

/* 7.4: the start of every field of a record that has none to start from: the registered default of an event
   class's field, 0 for every other. */
void kpnp_class_start_row(const kpnp_class *c, kpnp_wval *row)
{
	size_t i;

	for (i = 0u; i < c->field_count; i++) {
		row[i].v = kpnp_lfield_start(&c->fields[i]);
		row[i].bytes = kpnp_span_of(NULL, 0u);
	}
}

/* 9.1, 9.5, REQ-EVENT-009, REQ-EVENT-010, REQ-CEVENT-010 */
static size_t max_record_of(const kpnp_class *c)
{
	size_t total = record_frame(c);
	size_t i;

	for (i = 0u; i < c->field_count; i++) {
		total = sat_add(total, kpnp_lfield_max_size(&c->fields[i]));
	}
	return total;
}

/* ---- the class ---- */

/* 7.2, REQ-CLASS-010, REQ-CLASS-011, REQ-CLASS-019: a class number of 0 or over 65535, a "rate" of zero in a class
   of kind 5 (RANGE). Any kind is accepted and stored. */
static kpnp_result check_head(const kpnp_classdef *d)
{
	if (!kpnp_arg_class(d->id)) {
		return KPNP_E_RANGE;
	}
	if (d->kind == KPNP_KIND_CLIENT_EVENT && d->rate == 0u) {
		return KPNP_E_RANGE;
	}
	return KPNP_OK;
}

/* The class and its fields, from the arena; every byte is zero. */
static kpnp_result alloc_class(kpnp_arena *a, size_t field_count, kpnp_class **out)
{
	void *p;
	kpnp_class *c;
	kpnp_result r = kpnp_arena_alloc(a, sizeof *c, _Alignof(kpnp_class), &p);

	if (r != KPNP_OK) {
		return r;
	}
	c = (kpnp_class *)p;
	if (field_count != 0u) {
		r = kpnp_arena_alloc_array(a, field_count, sizeof *c->fields, _Alignof(kpnp_lfield), &p);
		if (r != KPNP_OK) {
			return r;
		}
		c->fields = (kpnp_lfield *)p;
	}
	*out = c;
	return KPNP_OK;
}

/* 7.2: the class as declared, then every field. */
static kpnp_result fill_class(compile_ctx *x)
{
	const kpnp_classdef *d = x->def;
	kpnp_class *c = x->cls;
	kpnp_result r = name_check(&d->name, &c->name);
	size_t i;

	if (r != KPNP_OK) {
		return r;
	}
	c->id = d->id;
	c->kind = d->kind;
	c->rate = d->rate;
	c->field_count = d->field_count;
	for (i = 0u; i < d->field_count && r == KPNP_OK; i++) {
		r = compile_field(x, i);
	}
	c->max_record = max_record_of(c);
	return r;
}

/* 7.2, 7.3, 7.4 */
kpnp_result kpnp_class_compile(const kpnp_classdef *d, const kpnp_table_env *env, kpnp_arena *a,
                               const kpnp_class **out)
{
	compile_ctx x;
	kpnp_arena_mark mark;
	kpnp_result r;

	if (d == NULL || env == NULL || a == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_table_env(env);
	r = r != KPNP_OK ? r : kpnp_args_classdef(d);
	r = r != KPNP_OK ? r : check_head(d);
	*out = NULL;
	if (r != KPNP_OK) {
		return r;
	}
	memset(&x, 0, sizeof x);
	x.def = d;
	x.env = env;
	mark = kpnp_arena_mark_now(a);
	r = alloc_class(a, d->field_count, &x.cls);
	if (r == KPNP_OK) {
		r = fill_class(&x);
	}
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(a, mark);
		return r;
	}
	*out = x.cls;
	return KPNP_OK;
}

/* An output struct the caller sized (its first member, a uint32_t size): every byte zero but the size. */
static void clear_out(void *out, size_t bytes)
{
	uint32_t size = kpnp_arg_size_of(out);

	memset(out, 0, bytes);
	memcpy(out, &size, sizeof size);
}

/* 7.2 */
kpnp_result kpnp_class_info(const kpnp_class *c, kpnp_classdef *out)
{
	kpnp_result r;

	if (c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(out->size, sizeof *out, sizeof *out);
	if (r != KPNP_OK) {
		return r;
	}
	clear_out(out, sizeof *out);
	out->id = c->id;
	out->kind = c->kind;
	out->rate = c->rate;
	out->field_count = c->field_count;
	out->name = c->name;
	return KPNP_OK;
}

/* 7.2 */
kpnp_result kpnp_class_field(const kpnp_class *c, size_t i, kpnp_fielddef *out)
{
	const kpnp_lfield *f;
	kpnp_result r;

	if (c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(out->size, sizeof *out, sizeof *out);
	if (r != KPNP_OK) {
		return r;
	}
	f = kpnp_class_lfield(c, i);
	if (f == NULL) {
		return KPNP_E_INVALID;
	}
	clear_out(out, sizeof *out);
	out->form = f->form;
	out->enc = f->enc;
	out->param = f->param;
	out->flags = f->flags;
	out->name = f->name;
	return KPNP_OK;
}

/* 9.1, 9.5 */
size_t kpnp_class_max_record(const kpnp_class *c)
{
	return c == NULL ? 0u : c->max_record;
}
