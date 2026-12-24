/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Expands public kpnp_field_bind and kpnp_class_desc arrays into flat kpnp_bind_elem arrays for kpnp_bind_compile. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_ctype.h"
#include "base/kpnp_names.h"
#include "endpoint/kpnp_bind_expand.h"

static size_t decimal_digits(size_t v)
{
	size_t n = 1u;

	while (v >= 10u) {
		v /= 10u;
		n++;
	}
	return n;
}

static bool capacity_ok(const kpnp_field_bind *b)
{
	if (b->ctype == KPNP_CT_BYTES) {
		return b->capacity >= 1u && b->capacity <= UINT32_MAX;
	}
	return b->capacity == 0u;
}

static bool array_ok(const kpnp_field_bind *b, size_t elem_size)
{
	size_t len = strlen(b->name);

	if (b->count == 1u) {
		return true;
	}
	if (b->count > KPNP_CLASS_MAX_FIELDS || b->stride < elem_size || b->name[len - 1u] != '.') {
		return false;
	}
	return len + decimal_digits(b->count - 1u) <= KPNP_NAME_MAX;
}

static bool in_row(const kpnp_field_bind *b, size_t elem_size, size_t row_size)
{
	size_t room;

	if (elem_size > row_size || b->offset > row_size - elem_size) {
		return false;
	}
	room = row_size - elem_size - b->offset;
	return b->count == 1u || b->stride <= room / (b->count - 1u);
}

/* The binding's own checks, and its name (6.1) in *name: an array's name ends in "." and has room for the digits of
   its last index (array_ok), so every element's name is a name too. */
static kpnp_result check_one_bind(const kpnp_field_bind *b, size_t row_size, size_t *elem_size, kpnp_name *name)
{
	size_t sz = kpnp_ct_size(b->ctype, b->capacity);

	if (!kpnp_arg_pad_zero(&b->pad, sizeof b->pad) || sz == 0u || b->count == 0u) {
		return KPNP_E_INVALID;
	}
	if (!capacity_ok(b) || (b->scale != 0u && !kpnp_ct_is_int(b->ctype))) {
		return KPNP_E_INVALID;
	}
	if (!kpnp_arg_text(b->name, 1u, KPNP_NAME_MAX) || kpnp_name_from_cstr(b->name, name) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	if (!array_ok(b, sz) || !in_row(b, sz, row_size)) {
		return KPNP_E_INVALID;
	}
	*elem_size = sz;
	return KPNP_OK;
}

/* Element ix of an array: the array's name with the index in decimal after it, for which check_one_bind made room.
   The digits are written here, not by snprintf: the library takes nothing from <stdio.h>. */
static kpnp_name elem_name(const kpnp_name *base, size_t count, size_t ix)
{
	kpnp_name n = *base;
	size_t d;
	size_t k;

	if (count == 1u) {
		return n;
	}
	d = decimal_digits(ix);
	for (k = d; k > 0u; k--) {
		n.text[n.len + k - 1u] = (char)('0' + (int)(ix % 10u));
		ix /= 10u;
	}
	n.len = (uint8_t)(n.len + d);
	n.text[n.len] = '\0';
	return n;
}

static kpnp_result append_bind(const kpnp_field_bind *b, size_t row_size, kpnp_bind_elem *out, size_t *total)
{
	size_t elem_size = 0u;
	kpnp_name base;
	size_t i;
	kpnp_result r;

	memset(&base, 0, sizeof base); /* the parser writes len and text up to it; elem_name copies all */
	r = check_one_bind(b, row_size, &elem_size, &base);
	if (r != KPNP_OK) {
		return r;
	}
	if (b->count > KPNP_CLASS_MAX_FIELDS - *total) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < b->count; i++) {
		kpnp_bind_elem *dst = &out[*total];

		memset(dst, 0, sizeof *dst);
		dst->name = elem_name(&base, b->count, i);
		dst->ctype = b->ctype;
		dst->scale = b->scale;
		dst->offset = b->offset + i * b->stride;
		dst->capacity = b->capacity;
		(*total)++;
	}
	return KPNP_OK;
}

static bool elems_clash(const kpnp_bind_elem *a, const kpnp_bind_elem *b)
{
	size_t la = kpnp_ct_size(a->ctype, a->capacity);
	size_t lb = kpnp_ct_size(b->ctype, b->capacity);

	if (kpnp_name_eq(&a->name, &b->name)) {
		return true;
	}
	return a->offset < b->offset + lb && b->offset < a->offset + la;
}

static kpnp_result check_pairwise(const kpnp_bind_elem *elems, size_t total)
{
	size_t i;
	size_t j;

	for (i = 0u; i < total; i++) {
		for (j = i + 1u; j < total; j++) {
			if (elems_clash(&elems[i], &elems[j])) {
				return KPNP_E_INVALID;
			}
		}
	}
	return KPNP_OK;
}

/* The tail both expanders share: the elements, all appended (r), judged pair by pair; the count given only when
   they pass. */
static kpnp_result expand_end(kpnp_result r, const kpnp_bind_elem *out, size_t total, size_t *out_count)
{
	if (r == KPNP_OK) {
		r = check_pairwise(out, total);
	}
	if (r == KPNP_OK) {
		*out_count = total;
	}
	return r;
}

kpnp_result kpnp_bind_expand_binds(const kpnp_field_bind *binds, size_t bind_count, size_t row_size,
	kpnp_bind_elem *out, size_t *out_count)
{
	kpnp_result r;
	size_t total = 0u;
	size_t i;

	if (out == NULL || out_count == NULL) {
		return KPNP_E_INVALID;
	}
	*out_count = 0u;
	r = kpnp_arg_array(binds, bind_count, sizeof *binds, sizeof *binds);
	for (i = 0u; i < bind_count && r == KPNP_OK; i++) {
		kpnp_field_bind one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(binds, i));
		r = append_bind(&one, row_size, out, &total);
	}
	return expand_end(r, out, total, out_count);
}

static kpnp_result load_desc_bind(const kpnp_field_desc *fd, kpnp_field_bind *out)
{
	kpnp_result r;

	if (!kpnp_arg_pad_zero(&fd->pad, sizeof fd->pad) || !kpnp_arg_pad_zero(&fd->pad_end, sizeof fd->pad_end) ||
	    fd->bind == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(fd->bind->size, sizeof *out, sizeof *out);
	if (r == KPNP_OK) {
		kpnp_arg_load(out, sizeof *out, fd->bind);
	}
	return r;
}

kpnp_result kpnp_bind_expand_class(const kpnp_class_desc *desc, kpnp_bind_elem *out, size_t *out_count)
{
	kpnp_result r;
	size_t total = 0u;
	size_t i;

	if (desc == NULL || out == NULL || out_count == NULL) {
		return KPNP_E_INVALID;
	}
	*out_count = 0u;
	r = kpnp_arg_array(desc->fields, desc->field_count, sizeof *desc->fields, sizeof *desc->fields);
	for (i = 0u; i < desc->field_count && r == KPNP_OK; i++) {
		kpnp_field_desc fd;
		kpnp_field_bind fb;

		kpnp_arg_load(&fd, sizeof fd, kpnp_strided_at(desc->fields, i));
		r = load_desc_bind(&fd, &fb);
		if (r == KPNP_OK) {
			r = append_bind(&fb, desc->row_size, out, &total);
		}
	}
	return expand_end(r, out, total, out_count);
}
