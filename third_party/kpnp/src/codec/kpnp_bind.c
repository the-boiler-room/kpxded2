/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bindings over compiled classes (kpnp_bind.h): the judgement of a declared field against the member that holds it
   (kpnp/kpnp.h, kpnp_field_bind: scale, angles, float members, narrow members) when the binding is compiled, and
   the conversion of a field's value between the wire row and the caller's row. The conversion from the caller's
   row is also the one judge of a value no client could be sent (kpnp_bind_from_row). The integer arithmetic is in
   kpnp_wide.h and the float members' in kpnp_conv.h. */

#include "codec/kpnp_bind.h"

#include <string.h>

#include "base/kpnp_ctype.h"
#include "base/kpnp_encoding.h"
#include "base/kpnp_f32.h"
#include "base/kpnp_wide.h"
#include "codec/kpnp_conv.h"
#include "codec/kpnp_layout.h"
#include "kpnp/registry.h"

#define F32_BYTES sizeof(uint32_t)
#define ANGLE_ENCODING 3u

/* How one held field converts. */
typedef enum bind_mode {
	MODE_NONE,      /* not held */
	MODE_BYTES,     /* form 2: a length and the bytes */
	MODE_FLOAT_INT, /* form 0 (encodings 0 to 2, and an angle in degrees) in a float member */
	MODE_FLOAT_RAW, /* form 1 in a float member: the bits as they are */
	MODE_SCALED,    /* form 0, encodings 0 to 2, in an integer member: the divisor and the scale */
	MODE_ANGLE,     /* form 0, encoding 3, in an integer member */
	MODE_PLAIN,     /* form 0, encodings 4 and 5: an index or an entity number */
	MODE_F32_INT    /* form 1 in an integer member: times the scale */
} bind_mode;

typedef struct bind_field {
	const kpnp_lfield *f;
	bind_mode mode;
	bool wire_signed; /* the value on the wire is a two's complement number (encodings 1 and 2) */
	uint32_t ctype;
	uint64_t scale;   /* MODE_SCALED, MODE_F32_INT: the scale the member holds the field at; MODE_ANGLE: its bits */
	uint64_t divisor; /* MODE_SCALED, MODE_ANGLE: the scale the field is declared at (an angle: its bits) */
	size_t offset;
	size_t capacity;
} bind_field;

struct kpnp_binding {
	size_t count;
	bind_field *fields;
};

/* ---- the members ---- */

/* kpnp/kpnp.h: the C type, the scale and the room of one member agree. */
static kpnp_result elem_check(const kpnp_bind_elem *e, size_t row_size)
{
	size_t size;

	if (!kpnp_ct_known(e->ctype) || (e->scale != 0u && !kpnp_ct_is_int(e->ctype)) ||
	    (e->ctype == KPNP_CT_BYTES) != (e->capacity != 0u) || (uint64_t)e->capacity > UINT32_MAX ||
	    e->name.len == 0u) {
		return KPNP_E_INVALID;
	}
	size = kpnp_ct_size(e->ctype, e->capacity);
	return size > row_size || e->offset > row_size - size ? KPNP_E_INVALID : KPNP_OK;
}

/* Whether two members share a byte. */
static bool elems_overlap(const kpnp_bind_elem *a, const kpnp_bind_elem *b)
{
	size_t sa = kpnp_ct_size(a->ctype, a->capacity);
	size_t sb = kpnp_ct_size(b->ctype, b->capacity);

	return a->offset < b->offset + sb && b->offset < a->offset + sa;
}

/* kpnp/kpnp.h, "Members": every member is well formed and lies in the row, and no two have one name or a byte in
   common. */
static kpnp_result elems_check(const kpnp_bind_src *src)
{
	size_t i;
	size_t j;

	for (i = 0u; i < src->count; i++) {
		kpnp_result r = elem_check(&src->elems[i], src->row_size);

		if (r != KPNP_OK) {
			return r;
		}
		for (j = 0u; j < i; j++) {
			if (kpnp_name_eq(&src->elems[i].name, &src->elems[j].name) ||
			    elems_overlap(&src->elems[i], &src->elems[j])) {
				return KPNP_E_INVALID;
			}
		}
	}
	return KPNP_OK;
}

static const kpnp_bind_elem *elem_named(const kpnp_bind_src *src, const kpnp_name *n)
{
	size_t i;

	for (i = 0u; i < src->count; i++) {
		if (kpnp_name_eq(&src->elems[i].name, n)) {
			return &src->elems[i];
		}
	}
	return NULL;
}

/* ---- the judgement of one field against its member (7.4, kpnp/kpnp.h) ---- */

/* The scale of an integer member: 0 and 1 both mean the plain integer. */
static uint64_t scale_of(const kpnp_bind_elem *e)
{
	return e->scale != 0u ? e->scale : 1u;
}

/* 7.4, kpnp/kpnp.h: a real or integer field of encoding 0, 1 or 2. */
static kpnp_result judge_scaled(const kpnp_lfield *f, const kpnp_bind_elem *e, bind_field *b)
{
	uint64_t s = scale_of(e);

	if (e->ctype == KPNP_CT_BYTES || (kpnp_ct_is_float(e->ctype) && f->exact)) {
		return KPNP_E_CANNOT_HOLD;
	}
	if (kpnp_ct_is_float(e->ctype)) {
		b->mode = MODE_FLOAT_INT;
		return KPNP_OK;
	}
	b->divisor = kpnp_lfield_divisor(f);
	if ((s != b->divisor && f->exact) || (f->reg != NULL && !kpnp_range_holds(f->reg, s, e->ctype))) {
		return KPNP_E_CANNOT_HOLD;
	}
	b->mode = MODE_SCALED;
	b->scale = s;
	b->wire_signed = kpnp_enc_signed(f->enc);
	return KPNP_OK;
}

/* kpnp/kpnp.h, "Angles in integer members": an angle in degrees, or in an integer member of 1 to its width bits. */
static kpnp_result judge_angle(const kpnp_lfield *f, const kpnp_bind_elem *e, bind_field *b)
{
	if (e->ctype == KPNP_CT_BYTES || e->ctype == KPNP_CT_F32 || (e->ctype == KPNP_CT_F32_DEG && f->exact)) {
		return KPNP_E_CANNOT_HOLD;
	}
	if (e->ctype == KPNP_CT_F32_DEG) {
		b->mode = MODE_FLOAT_INT;
		return KPNP_OK;
	}
	if (e->scale == 0u || e->scale > kpnp_ct_bits(e->ctype) || (f->exact && e->scale != f->param)) {
		return KPNP_E_CANNOT_HOLD;
	}
	b->mode = MODE_ANGLE;
	b->scale = e->scale;
	b->divisor = f->param;
	return KPNP_OK;
}

/* "Narrow members": the greatest number of an index or an entity field fits the member. Encodings 4 and 5 need an
   integer member of scale 0; greatest is judged only when `judged` says it is known. */
static kpnp_result judge_plain(const kpnp_bind_elem *e, uint64_t greatest, bool judged, bind_field *b)
{
	kpnp_sm v = {false, greatest};

	if (!kpnp_ct_is_int(e->ctype) || e->scale != 0u || (judged && !kpnp_sm_fits(v, e->ctype))) {
		return KPNP_E_CANNOT_HOLD;
	}
	b->mode = MODE_PLAIN;
	return KPNP_OK;
}

/* 7.3: form 0, by encoding. */
static kpnp_result judge_form0(const kpnp_lfield *f, const kpnp_bind_elem *e, const kpnp_bind_src *src, bind_field *b)
{
	switch (f->enc) {
	case 0u:
	case 1u:
	case 2u:
		return judge_scaled(f, e, b);
	case ANGLE_ENCODING:
		return judge_angle(f, e, b);
	case 4u:
		return judge_plain(e, f->table_entries - 1u, f->table_entries != 0u, b);
	default:
		return judge_plain(e, src->max_entities - 1u, src->client && src->max_entities != 0u, b);
	}
}

/* 7.3: form 1, a binary32: held as it is by a float member, times the scale by an integer one. */
static kpnp_result judge_form1(const kpnp_lfield *f, const kpnp_bind_elem *e, bind_field *b)
{
	if (e->ctype == KPNP_CT_BYTES || (f->exact && !kpnp_ct_is_float(e->ctype))) {
		return KPNP_E_CANNOT_HOLD;
	}
	b->mode = kpnp_ct_is_float(e->ctype) ? MODE_FLOAT_RAW : MODE_F32_INT;
	b->scale = scale_of(e);
	return KPNP_OK;
}

/* 7.3: form 2, bytes whose greatest length is param. */
static kpnp_result judge_form2(const kpnp_lfield *f, const kpnp_bind_elem *e, bind_field *b)
{
	if (e->ctype != KPNP_CT_BYTES || f->param > e->capacity) {
		return KPNP_E_CANNOT_HOLD;
	}
	b->mode = MODE_BYTES;
	return KPNP_OK;
}

/* One field against the member of its name. */
static kpnp_result judge(const kpnp_lfield *f, const kpnp_bind_elem *e, const kpnp_bind_src *src, bind_field *b)
{
	b->f = f;
	b->ctype = e->ctype;
	b->offset = e->offset;
	b->capacity = e->capacity;
	if (f->form == 0u) {
		return judge_form0(f, e, src, b);
	}
	return f->form == 1u ? judge_form1(f, e, b) : judge_form2(f, e, b);
}

/* ---- compile ---- */

static kpnp_result fields_judge(const kpnp_class *c, const kpnp_bind_src *src, bind_field *out)
{
	size_t i;

	for (i = 0u; i < c->field_count; i++) {
		const kpnp_lfield *f = kpnp_class_lfield(c, i);
		const kpnp_bind_elem *e = f->known ? elem_named(src, &f->name) : NULL;
		kpnp_result r;

		if (e == NULL) {
			continue;
		}
		r = judge(f, e, src, &out[i]);
		if (r != KPNP_OK) {
			return r;
		}
	}
	return KPNP_OK;
}

/* The binding and its field array from the arena (zeroed: every field is not held until it is judged). A class
   with no fields has no array, and the arena is not asked for one. */
static kpnp_result binding_alloc(kpnp_arena *a, size_t field_count, kpnp_binding **out)
{
	void *p = NULL;
	kpnp_binding *b;
	kpnp_result r = kpnp_arena_alloc(a, sizeof *b, _Alignof(kpnp_binding), &p);

	if (r != KPNP_OK) {
		return r;
	}
	b = p;
	b->count = field_count;
	*out = b;
	if (field_count == 0u) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc_array(a, field_count, sizeof *b->fields, _Alignof(bind_field), &p);
	b->fields = p;
	return r;
}

kpnp_result kpnp_bind_compile(const kpnp_class *c, const kpnp_bind_src *src, kpnp_arena *a, const kpnp_binding **out)
{
	kpnp_arena_mark mark;
	kpnp_binding *b = NULL;
	kpnp_result r;

	if (c == NULL || src == NULL || a == NULL || out == NULL || src->count > KPNP_CLASS_MAX_FIELDS ||
	    (src->count != 0u && src->elems == NULL)) {
		return KPNP_E_INVALID;
	}
	r = elems_check(src);
	if (r != KPNP_OK) {
		return r;
	}
	mark = kpnp_arena_mark_now(a);
	r = binding_alloc(a, c->field_count, &b);
	if (r == KPNP_OK) {
		r = fields_judge(c, src, b->fields);
	}
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(a, mark);
		return r;
	}
	*out = b;
	return KPNP_OK;
}

bool kpnp_binding_holds(const kpnp_binding *b, size_t i)
{
	return b != NULL && i < b->count && b->fields[i].mode != MODE_NONE;
}

/* ---- a wire row into the caller's row ---- */

/* The wire value of an integer field as a number. */
static kpnp_sm wire_sm(const bind_field *b, uint64_t v)
{
	return b->wire_signed ? kpnp_sm_of_pattern(v) : (kpnp_sm){false, v};
}

/* The number in the member, which has to hold it. */
static kpnp_result put_sm(const bind_field *b, void *dst, kpnp_sm v)
{
	if (!kpnp_sm_fits(v, b->ctype)) {
		return KPNP_E_CANNOT_HOLD;
	}
	kpnp_sm_store(dst, b->ctype, kpnp_sm_pattern(v));
	return KPNP_OK;
}

static kpnp_result put_scaled(const bind_field *b, void *dst, uint64_t v)
{
	kpnp_sm s = wire_sm(b, v);

	if (b->scale != b->divisor && !kpnp_sm_scale(s, b->scale, b->divisor, &s)) {
		return KPNP_E_CANNOT_HOLD;
	}
	return put_sm(b, dst, s);
}

static void put_angle(const bind_field *b, void *dst, uint64_t v)
{
	uint64_t r = kpnp_angle_move(v, (unsigned)b->divisor, (unsigned)b->scale);

	kpnp_sm_store(dst, b->ctype, kpnp_angle_member(r, (unsigned)b->scale, b->ctype));
}

static kpnp_result put_f32_int(const bind_field *b, void *dst, uint64_t v)
{
	kpnp_sm s;

	if (!kpnp_f32_times((uint32_t)v, b->scale, &s)) {
		return KPNP_E_CANNOT_HOLD;
	}
	return put_sm(b, dst, s);
}

static kpnp_result put_bytes(const bind_field *b, void *dst, kpnp_span in)
{
	uint32_t len = (uint32_t)in.n;

	if (in.n > b->capacity) {
		return KPNP_E_CANNOT_HOLD;
	}
	memcpy(dst, &len, sizeof len);
	if (in.n != 0u) {
		memcpy((uint8_t *)dst + sizeof len, in.p, in.n);
	}
	return KPNP_OK;
}

/* A float member: a form 1 value as its bits, a form 0 one through the conversion (an angle in degrees). */
static kpnp_result put_float(const bind_field *b, void *dst, const kpnp_wval *w)
{
	uint32_t bits = (uint32_t)w->v;
	float x;

	if (b->mode == MODE_FLOAT_INT) {
		kpnp_result r = kpnp_conv_to_f32(b->f, w->v, b->ctype, &x);

		if (r != KPNP_OK) {
			return r;
		}
		bits = kpnp_f32_bits(x);
	}
	memcpy(dst, &bits, F32_BYTES);
	return KPNP_OK;
}

static kpnp_result put_one(const bind_field *b, const kpnp_wval *w, uint8_t *row)
{
	uint8_t *dst = row + b->offset;

	switch (b->mode) {
	case MODE_BYTES:
		return put_bytes(b, dst, w->bytes);
	case MODE_FLOAT_INT:
	case MODE_FLOAT_RAW:
		return put_float(b, dst, w);
	case MODE_SCALED:
		return put_scaled(b, dst, w->v);
	case MODE_ANGLE:
		put_angle(b, dst, w->v);
		return KPNP_OK;
	case MODE_PLAIN:
		return put_sm(b, dst, (kpnp_sm){false, w->v});
	case MODE_F32_INT:
		return put_f32_int(b, dst, w->v);
	default:
		return KPNP_OK;
	}
}

kpnp_result kpnp_bind_to_row(const kpnp_binding *b, const kpnp_wval *wire, void *row)
{
	size_t i;

	if (b == NULL || wire == NULL || row == NULL) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < b->count; i++) {
		kpnp_result r = put_one(&b->fields[i], &wire[i], row);

		if (r != KPNP_OK) {
			return r;
		}
	}
	return KPNP_OK;
}

/* ---- the caller's row into a wire row ---- */

/* The number a field of the wire holds: the 64 bits of an unsigned field (encoding 0), or of a two's complement
   one; RANGE when the number does not fit them. */
static kpnp_result wire_of(const bind_field *b, kpnp_sm s, uint64_t *v)
{
	if (!kpnp_sm_fits(s, b->wire_signed ? KPNP_CT_I64 : KPNP_CT_U64)) {
		return KPNP_E_RANGE;
	}
	*v = kpnp_sm_pattern(s);
	return KPNP_OK;
}

static kpnp_result get_scaled(const bind_field *b, const void *src, uint64_t *v)
{
	kpnp_sm s = kpnp_sm_load(src, b->ctype);

	if (b->scale != b->divisor && !kpnp_sm_scale(s, b->divisor, b->scale, &s)) {
		return KPNP_E_RANGE;
	}
	return wire_of(b, s, v);
}

static kpnp_result get_plain(const bind_field *b, const void *src, uint64_t *v)
{
	kpnp_sm s = kpnp_sm_load(src, b->ctype);

	*v = s.mag;
	return s.neg ? KPNP_E_RANGE : KPNP_OK;
}

static uint64_t get_angle(const bind_field *b, const void *src)
{
	uint64_t pattern = kpnp_sm_pattern(kpnp_sm_load(src, b->ctype));

	return kpnp_angle_move(pattern, (unsigned)b->scale, (unsigned)b->divisor);
}

static kpnp_result get_float(const bind_field *b, const void *src, uint64_t *v)
{
	uint32_t bits;

	memcpy(&bits, src, F32_BYTES);
	if (b->mode == MODE_FLOAT_INT) {
		return kpnp_conv_from_f32(b->f, kpnp_f32_from_bits(bits), b->ctype, v);
	}
	*v = bits;
	return kpnp_f32_finite(bits) ? KPNP_OK : KPNP_E_RANGE;
}

/* A length behind the room, or past the field's greatest length, is not a value of the field. */
static kpnp_result get_bytes(const bind_field *b, const uint8_t *src, kpnp_wval *w)
{
	uint32_t len;

	memcpy(&len, src, sizeof len);
	if (len > b->capacity || len > b->f->param) {
		return KPNP_E_RANGE;
	}
	w->bytes = kpnp_span_of(src + sizeof len, len);
	return KPNP_OK;
}

static kpnp_result get_value(const bind_field *b, const uint8_t *src, uint64_t *v)
{
	switch (b->mode) {
	case MODE_FLOAT_INT:
	case MODE_FLOAT_RAW:
		return get_float(b, src, v);
	case MODE_SCALED:
		return get_scaled(b, src, v);
	case MODE_ANGLE:
		*v = get_angle(b, src);
		return KPNP_OK;
	case MODE_PLAIN:
		return get_plain(b, src, v);
	case MODE_F32_INT:
		*v = kpnp_f32_over(kpnp_sm_load(src, b->ctype), b->scale);
		return KPNP_OK;
	default:
		return KPNP_OK;
	}
}

/* 7.3, 7.4: a value the field cannot carry to any client, judged as the record writer judges it: an index (0 is
   none) at or beyond its table's entries, and a value outside the range the registry states for the field (form 0
   as a whole number at its divisor, form 1 as a binary32). An entity number is judged per client, by the writer. */
static kpnp_result value_carried(const kpnp_lfield *f, uint64_t v)
{
	bool in_range = true;

	if (f->form == 0u && f->enc == 4u && v != 0u && v >= f->table_entries) {
		return KPNP_E_RANGE;
	}
	if (kpnp_lfield_ranged(f)) {
		in_range = f->form == 0u ? kpnp_reg_in_range_int(f->reg, f->enc, v, kpnp_lfield_divisor(f))
		                         : kpnp_reg_in_range_real(f->reg, kpnp_f32_from_bits((uint32_t)v));
	}
	return in_range ? KPNP_OK : KPNP_E_RANGE;
}

static kpnp_result get_one(const bind_field *b, const uint8_t *row, kpnp_wval *w)
{
	const uint8_t *src = row + b->offset;
	kpnp_result r;

	if (b->mode == MODE_NONE) {
		return KPNP_OK;
	}
	w->v = 0u;
	w->bytes = kpnp_span_of(NULL, 0u);
	if (b->mode == MODE_BYTES) {
		return get_bytes(b, src, w);
	}
	r = get_value(b, src, &w->v);
	return r == KPNP_OK ? value_carried(b->f, w->v) : r;
}

kpnp_result kpnp_bind_from_row(const kpnp_binding *b, const void *row, kpnp_wval *wire)
{
	size_t i;

	if (b == NULL || row == NULL || wire == NULL) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < b->count; i++) {
		kpnp_result r = get_one(&b->fields[i], row, &wire[i]);

		if (r != KPNP_OK) {
			return r;
		}
	}
	return KPNP_OK;
}
