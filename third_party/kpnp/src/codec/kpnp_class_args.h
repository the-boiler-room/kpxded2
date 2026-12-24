/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The argument checks of the class structs (kpnp/codec/class.h) that the functions of the class and declaration
   codecs share: the table lookup, a field and a class that the caller gives. Each returns a kpnp_result and writes
   nothing. */

#ifndef KPNP_CLASS_ARGS_H
#define KPNP_CLASS_ARGS_H

#include "base/kpnp_argcheck.h"
#include "kpnp/codec/class.h"

/* The lookup a function is given: its size and pad, and the callback it cannot read without. */
static inline kpnp_result kpnp_args_table_env(const kpnp_table_env *env)
{
	kpnp_result r = kpnp_arg_in(env->size, sizeof *env, env->pad);

	if (r != KPNP_OK) {
		return r;
	}
	return env->table_of == NULL ? KPNP_E_INVALID : KPNP_OK;
}

/* A field the caller gives: its size and its pads. */
static inline kpnp_result kpnp_args_fielddef(const kpnp_fielddef *f)
{
	kpnp_result r = kpnp_arg_in(f->size, sizeof *f, f->pad);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(f->pad_end, sizeof f->pad_end)) {
		return KPNP_E_INVALID;
	}
	return f->name.len > KPNP_NAME_MAX ? KPNP_E_INVALID : KPNP_OK;
}

/* A class the caller gives, without its fields: its size, its pad, and a name no longer than a name can be (a
   value built by hand can say more, and none of its bytes is then read). */
static inline kpnp_result kpnp_args_classdef_head(const kpnp_classdef *d)
{
	kpnp_result r = kpnp_check_size(d->size, sizeof *d, sizeof *d);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(d->pad, sizeof d->pad)) {
		return KPNP_E_INVALID;
	}
	return d->name.len > KPNP_NAME_MAX ? KPNP_E_INVALID : KPNP_OK;
}

/* The fields of a class the caller gives, strided by their own size, each with its pads. */
static inline kpnp_result kpnp_args_classdef_fields(const kpnp_classdef *d)
{
	kpnp_result r = kpnp_arg_array(d->fields, d->field_count, sizeof(kpnp_fielddef), sizeof(kpnp_fielddef));
	size_t i;

	for (i = 0u; i < d->field_count && r == KPNP_OK; i++) {
		r = kpnp_args_fielddef((const kpnp_fielddef *)kpnp_strided_at(d->fields, i));
	}
	return r;
}

/* A class the caller gives: its size, pad and name, no more than 255 fields (RANGE, 7.6, before any field is read),
   and the fields. */
static inline kpnp_result kpnp_args_classdef(const kpnp_classdef *d)
{
	kpnp_result r = kpnp_args_classdef_head(d);

	if (r == KPNP_OK && d->field_count > KPNP_CLASS_MAX_FIELDS) {
		return KPNP_E_RANGE;
	}
	return r != KPNP_OK ? r : kpnp_args_classdef_fields(d);
}

#endif /* KPNP_CLASS_ARGS_H */
