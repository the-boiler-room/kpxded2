/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The packed row (kpnp_rowpack.h). */

#include "codec/kpnp_rowpack.h"

#include <string.h>

#define FORM_INT 0u
#define FORM_F32 1u
#define SLOT_WIDE 8u    /* a form 0 value; a form 2 offset and length */
#define SLOT_NARROW 4u  /* a form 1 value */
#define OFFSET_MAX UINT32_MAX

static size_t slot_bytes(const kpnp_lfield *f)
{
	if (f->stateless) {
		return 0u;
	}
	return f->form == FORM_F32 ? SLOT_NARROW : SLOT_WIDE;
}

static bool is_bytes(const kpnp_lfield *f)
{
	return !f->stateless && f->form != FORM_INT && f->form != FORM_F32;
}

static size_t round_up(size_t n)
{
	return (n + (KPNP_ROWPACK_ALIGN - 1u)) & ~(size_t)(KPNP_ROWPACK_ALIGN - 1u);
}

bool kpnp_rowpack_has_slot(const kpnp_class *c, size_t i)
{
	const kpnp_lfield *f = c != NULL ? kpnp_class_lfield(c, i) : NULL;

	return f != NULL && !f->stateless;
}

size_t kpnp_rowpack_kept_out(const kpnp_class *c)
{
	size_t i;

	for (i = 0u; c != NULL && i < c->field_count; i++) {
		if (c->fields[i].stateless) {
			return i;
		}
	}
	return KPNP_ROWPACK_NONE;
}

size_t kpnp_rowpack_offset(const kpnp_class *c, size_t i)
{
	size_t at = 0u;
	size_t k;

	if (!kpnp_rowpack_has_slot(c, i)) {
		return KPNP_ROWPACK_NONE;
	}
	for (k = 0u; k < i; k++) {
		at += slot_bytes(&c->fields[k]);
	}
	return at;
}

size_t kpnp_rowpack_fixed(const kpnp_class *c)
{
	size_t at = 0u;
	size_t k;

	for (k = 0u; c != NULL && k < c->field_count; k++) {
		at += slot_bytes(&c->fields[k]);
	}
	return at;
}

kpnp_result kpnp_rowpack_size(const kpnp_class *c, const kpnp_wval *row, size_t *out)
{
	size_t n;
	size_t k;

	if (c == NULL || row == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	n = kpnp_rowpack_fixed(c);
	for (k = 0u; k < c->field_count; k++) {
		const kpnp_span *b = &row[k].bytes;

		if (!is_bytes(&c->fields[k])) {
			continue;
		}
		if (b->n != 0u && b->p == NULL) {
			return KPNP_E_INVALID;
		}
		if (b->n > OFFSET_MAX - n) {
			return KPNP_E_RANGE;
		}
		n += b->n;
	}
	if (n > OFFSET_MAX - KPNP_ROWPACK_ALIGN) {
		return KPNP_E_RANGE;
	}
	*out = round_up(n);
	return KPNP_OK;
}

static void put32(uint8_t *p, uint32_t v)
{
	memcpy(p, &v, sizeof v);
}

static void put64(uint8_t *p, uint64_t v)
{
	memcpy(p, &v, sizeof v);
}

static uint32_t get32(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v, p, sizeof v);
	return v;
}

static uint64_t get64(const uint8_t *p)
{
	uint64_t v;

	memcpy(&v, p, sizeof v);
	return v;
}

/* Writes field f's slot at *at and its bytes at *tail, advancing both. */
static void pack_field(const kpnp_lfield *f, const kpnp_wval *v, uint8_t *row, size_t *at, size_t *tail)
{
	if (f->stateless) {
		return;
	}
	if (f->form == FORM_INT) {
		put64(row + *at, v->v);
	} else if (f->form == FORM_F32) {
		put32(row + *at, (uint32_t)v->v);
	} else {
		put32(row + *at, (uint32_t)*tail);
		put32(row + *at + SLOT_NARROW, (uint32_t)v->bytes.n);
		if (v->bytes.n != 0u) {
			memcpy(row + *tail, v->bytes.p, v->bytes.n);
		}
		*tail += v->bytes.n;
	}
	*at += slot_bytes(f);
}

void kpnp_rowpack_write(const kpnp_class *c, const kpnp_wval *row, kpnp_mspan out)
{
	size_t at = 0u;
	size_t tail = kpnp_rowpack_fixed(c);
	size_t k;

	for (k = 0u; k < c->field_count; k++) {
		pack_field(&c->fields[k], &row[k], out.p, &at, &tail);
	}
	memset(out.p + tail, 0, out.n - tail);
}

kpnp_result kpnp_rowpack_pack(const kpnp_class *c, const kpnp_wval *row, kpnp_mspan out, size_t *len)
{
	size_t size;
	kpnp_result r;

	if (len == NULL || (out.p == NULL && out.n != 0u)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_rowpack_size(c, row, &size);
	if (r != KPNP_OK) {
		return r;
	}
	if (out.n < size || out.p == NULL) {
		return KPNP_E_BUFFER;
	}
	kpnp_rowpack_write(c, row, kpnp_mspan_of(out.p, size));
	*len = size;
	return KPNP_OK;
}

/* Reads field f's slot at *at into v; false when its bytes lie outside the row. */
static bool unpack_field(const kpnp_lfield *f, kpnp_span packed, size_t fixed, size_t *at, kpnp_wval *v)
{
	memset(v, 0, sizeof *v);
	if (f->stateless) {
		v->v = kpnp_lfield_start(f);
		return true;
	}
	if (f->form == FORM_INT) {
		v->v = get64(packed.p + *at);
	} else if (f->form == FORM_F32) {
		v->v = get32(packed.p + *at);
	} else {
		size_t off = get32(packed.p + *at);
		size_t n = get32(packed.p + *at + SLOT_NARROW);

		if (off < fixed || off > packed.n || n > packed.n - off) {
			return false;
		}
		v->bytes = kpnp_span_of(n != 0u ? packed.p + off : NULL, n);
	}
	*at += slot_bytes(f);
	return true;
}

kpnp_result kpnp_rowpack_unpack(const kpnp_class *c, kpnp_span packed, kpnp_wval *row)
{
	size_t fixed;
	size_t at = 0u;
	size_t k;

	if (c == NULL || row == NULL || (packed.p == NULL && packed.n != 0u)) {
		return KPNP_E_INVALID;
	}
	fixed = kpnp_rowpack_fixed(c);
	if (packed.n < fixed || (fixed != 0u && packed.p == NULL)) {
		return KPNP_E_INVALID;
	}
	for (k = 0u; k < c->field_count; k++) {
		if (!unpack_field(&c->fields[k], packed, fixed, &at, &row[k])) {
			return KPNP_E_INVALID;
		}
	}
	return KPNP_OK;
}

bool kpnp_rowpack_equal(kpnp_span a, kpnp_span b)
{
	if (a.n != b.n) {
		return false;
	}
	return a.n == 0u || a.p == b.p || memcmp(a.p, b.p, a.n) == 0;
}
