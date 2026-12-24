/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A class compiled for the record codecs (kpnp/codec/class.h): the definition of struct kpnp_class and of the field
   the codecs read. Private to the library: the fields, the records, the declarations and the bindings read a class
   through these structs, and nothing outside the library sees them. */

#ifndef KPNP_LAYOUT_H
#define KPNP_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/kpnp_wide.h"
#include "kpnp/codec/class.h"
#include "kpnp/registry.h"
#include "kpnp/types.h"

/* One field of a class, as declared (7.2) and as compiled (7.3, 7.4). */
typedef struct kpnp_lfield {
	uint64_t form;
	uint64_t enc;
	uint64_t param;
	uint64_t flags;
	uint64_t default_add;      /* event classes: default * d (form 0), the default's binary32 bits (form 1) */
	uint64_t table_entries;    /* encoding 4: the entries of its table, copied when the class was compiled */
	const kpnp_reg_name *reg;  /* the registry's entry for this name in this kind; NULL: unknown */
	bool known;                /* the form and encoding are ones this document defines (7.3) */
	bool exact;                /* 7.4: every field of kind 4, and a field of kind 2 with flags bit 0 */
	bool has_default;          /* default_add is meaningful (7.4: a registered default of an event field) */
	bool stateless;            /* 16: the registered field "event" of an entity class, which is not state: every
	                              record starts it from kpnp_lfield_start, whatever row it starts from */
	kpnp_name name;
} kpnp_lfield;

struct kpnp_class {
	kpnp_class_id id;
	uint64_t kind;
	uint64_t rate;
	size_t field_count;
	kpnp_lfield *fields;       /* field_count entries; NULL when there are none */
	size_t max_record;         /* kpnp_class_max_record */
	kpnp_name name;
};

/* 7.2: kind is one of 1 to 5, the kinds this document defines. */
static inline bool kpnp_kind_known(uint64_t kind)
{
	return kind >= KPNP_KIND_ENTITY && kind <= KPNP_KIND_CLIENT_EVENT;
}

/* Field i of the class; c is not NULL. NULL for an i past the last field. */
static inline const kpnp_lfield *kpnp_class_lfield(const kpnp_class *c, size_t i)
{
	return i < c->field_count ? &c->fields[i] : NULL;
}

/* 7.4, B.37: whether a value of the field is checked against a range: the registry entry states one. */
static inline bool kpnp_lfield_ranged(const kpnp_lfield *f)
{
	return f->reg != NULL && (f->reg->has_min || f->reg->has_max);
}

/* 7.3: whether the field holds an entity number (form 0, encoding 5). */
static inline bool kpnp_lfield_is_entity(const kpnp_lfield *f)
{
	return f->form == 0u && f->enc == 5u;
}

/* 7.6: the greatest value of an entity field in row, a row of the class (0 when it has none). */
static inline uint64_t kpnp_class_entity_most(const kpnp_class *c, const kpnp_wval *row)
{
	uint64_t most = 0u;
	size_t i;

	for (i = 0u; i < c->field_count; i++) {
		if (kpnp_lfield_is_entity(&c->fields[i]) && row[i].v > most) {
			most = row[i].v;
		}
	}
	return most;
}

/* 7.4: the divisor d of a form 0 field of encoding 0, 1 or 2 (its param, or 1 when that is 0); 1 for any other. */
static inline uint64_t kpnp_lfield_divisor(const kpnp_lfield *f)
{
	return f->form == 0u && f->enc <= 2u && f->param != 0u ? f->param : 1u;
}

/* 7.4: what a field holds when nothing is sent for it and nothing is known of it: its registered default (an event
   class's field), else 0. Form 2 holds no bytes. */
static inline uint64_t kpnp_lfield_start(const kpnp_lfield *f)
{
	return f->has_default ? f->default_add : 0u;
}

/* 9.1: the most bytes a value of the field takes: ten for form 0, four for form 1, and for form 2 of an encoding
   this document defines its greatest length and the varint of that length. SIZE_MAX for a form 2 field of any other
   encoding (REQ-EVENT-010). */
size_t kpnp_lfield_max_size(const kpnp_lfield *f);

/* 7.3 encoding 3: M - 1 for the field's M = 2^bits, the bits in param (all 64 for 64 or more). */
static inline uint64_t kpnp_lfield_turn_mask(const kpnp_lfield *f)
{
	return kpnp_low_mask(f->param >= 64u ? 64u : (unsigned)f->param);
}

/* 7.4, 8.3: the default row of the class: element i is kpnp_lfield_start of field i. row has at least
   field_count elements; no other element is written. A record of an event class starts from this row. */
void kpnp_class_start_row(const kpnp_class *c, kpnp_wval *row);

/* 7.4, REQ-FNAME-014: num / den times d, truncated toward zero, modulo 2^64 (the integer a registered default adds
   to a form 0 field). den is not 0. The product is formed in full before the division. */
uint64_t kpnp_default_scaled(int32_t num, uint32_t den, uint64_t d);

#endif /* KPNP_LAYOUT_H */
