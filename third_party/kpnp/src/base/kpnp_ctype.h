/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The C types a member of the caller's row can have (KPNP_CT_*, kpnp/types.h): which are integers, how wide and how
   big one is. The one place the bindings, their argument checks and the tests ask. */

#ifndef KPNP_CTYPE_H
#define KPNP_CTYPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/types.h"

#define KPNP_CT_LENGTH_BYTES sizeof(uint32_t) /* a BYTES member starts with its length */

/* A KPNP_CT_* value. */
static inline bool kpnp_ct_known(uint32_t ctype)
{
	return ctype >= KPNP_CT_I8 && ctype <= KPNP_CT_BYTES;
}

/* An integer member: KPNP_CT_I8 to KPNP_CT_U64. */
static inline bool kpnp_ct_is_int(uint32_t ctype)
{
	return ctype >= KPNP_CT_I8 && ctype <= KPNP_CT_U64;
}

static inline bool kpnp_ct_is_float(uint32_t ctype)
{
	return ctype == KPNP_CT_F32 || ctype == KPNP_CT_F32_DEG;
}

static inline bool kpnp_ct_signed(uint32_t ctype)
{
	return ctype == KPNP_CT_I8 || ctype == KPNP_CT_I16 || ctype == KPNP_CT_I32 || ctype == KPNP_CT_I64;
}

/* The width of an integer member in bits; 0 for another C type. */
static inline unsigned kpnp_ct_bits(uint32_t ctype)
{
	switch (ctype) {
	case KPNP_CT_I8:
	case KPNP_CT_U8:
		return 8u;
	case KPNP_CT_I16:
	case KPNP_CT_U16:
		return 16u;
	case KPNP_CT_I32:
	case KPNP_CT_U32:
		return 32u;
	case KPNP_CT_I64:
	case KPNP_CT_U64:
		return 64u;
	default:
		return 0u;
	}
}

/* The bytes one element takes: the size of its C type, or for BYTES the length and its room. 0 for a C type this
   library does not know, and for a room so large that the sum does not fit a size_t. */
static inline size_t kpnp_ct_size(uint32_t ctype, size_t capacity)
{
	if (ctype == KPNP_CT_BYTES) {
		return capacity <= SIZE_MAX - KPNP_CT_LENGTH_BYTES ? KPNP_CT_LENGTH_BYTES + capacity : 0u;
	}
	if (kpnp_ct_is_float(ctype)) {
		return sizeof(uint32_t);
	}
	return kpnp_ct_bits(ctype) / 8u;
}

#endif /* KPNP_CTYPE_H */
