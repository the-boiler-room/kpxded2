/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The argument checks of the record structs (kpnp/codec/record.h) that the functions of the record, payload and
   declaration codecs share: the context that reads records, and a record the caller gives. A record a function
   fills (a walk, a baseline) has its size checked with kpnp_check_size alone. Each returns a kpnp_result and writes
   nothing. */

#ifndef KPNP_RECORD_ARGS_H
#define KPNP_RECORD_ARGS_H

#include "base/kpnp_argcheck.h"
#include "codec/kpnp_layout.h"
#include "kpnp/codec/record.h"

/* The context a reader is given: its size and pad, and the two callbacks it cannot read without. */
static inline kpnp_result kpnp_args_rec_ctx(const kpnp_rec_ctx *c)
{
	kpnp_result r = kpnp_arg_in(c->size, sizeof *c, c->pad);

	if (r != KPNP_OK) {
		return r;
	}
	if (c->class_of == NULL || c->start_of == NULL) {
		return KPNP_E_INVALID;
	}
	/* no input class is a protocol error of a command (the record functions say so); one of another kind is misuse */
	return c->input_class != NULL && c->input_class->kind != KPNP_KIND_INPUT ? KPNP_E_INVALID : KPNP_OK;
}

/* A record the caller gives, with the shape to read or write: its size and pad, and a shape the table names; a
   command's start is its own to say (zero for the first command, the previous one after). */
static inline kpnp_result kpnp_args_record(const kpnp_record *rec)
{
	kpnp_result r = kpnp_arg_in(rec->size, sizeof *rec, rec->pad);

	if (r != KPNP_OK) {
		return r;
	}
	if (rec->shape < KPNP_SHAPE_ENTITY || rec->shape > KPNP_SHAPE_BASELINE) {
		return KPNP_E_INVALID;
	}
	if (rec->shape == KPNP_SHAPE_COMMAND && rec->start != KPNP_START_ZERO && rec->start != KPNP_START_PREVIOUS) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

#endif /* KPNP_RECORD_ARGS_H */
