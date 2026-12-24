/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The arithmetic of the integer members of a binding (kpnp_bind.h): products in 128 bits, a number as a sign and a
   magnitude, the integer members it is stored in, and the conversion of a value between two scales (a divisor, the
   bits of an angle). Every product is formed in full, so nothing overflows: a result that does not fit 64 bits is
   reported, never wrapped. Private to the library; it has no 128-bit type, so MSVC x86 builds it. */

#ifndef KPNP_WIDE_H
#define KPNP_WIDE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/registry.h"

/* The low `bits` bits set: 0 for 0 bits, all ones for 64 or more. */
static inline uint64_t kpnp_low_mask(unsigned bits)
{
	return bits >= 64u ? UINT64_MAX : (UINT64_C(1) << bits) - 1u;
}

/* A number as a sign and a magnitude: neg is false for zero. */
typedef struct kpnp_sm {
	bool neg;
	uint64_t mag;
} kpnp_sm;

/* a * b in full: the high and the low 64 bits. */
void kpnp_mul_u64_wide(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo);

/* (hi * 2^64 + lo) * 2^e as a 64-bit number, or false when it does not fit; a negative e drops bits (toward zero). */
bool kpnp_shift_to_u64(uint64_t hi, uint64_t lo, int e, uint64_t *out);

/* floor(a * b / d) with the product formed in 128 bits: true and *q, or false when d is 0 or the quotient does not
   fit 64 bits (*q is then unchanged). */
bool kpnp_mul_div_u64(uint64_t a, uint64_t b, uint64_t d, uint64_t *q);

/* The sign and magnitude of the two's complement pattern of 64 bits, and the pattern of a number (taken modulo
   2^64). */
kpnp_sm kpnp_sm_of_pattern(uint64_t pattern);
uint64_t kpnp_sm_pattern(kpnp_sm v);

/* Whether v lies in the range of the integer member of C type ctype (KPNP_CT_I8 to KPNP_CT_U64). */
bool kpnp_sm_fits(kpnp_sm v, uint32_t ctype);
/* The integer member of the row at p: its value. */
kpnp_sm kpnp_sm_load(const void *p, uint32_t ctype);
/* Writes the low bits of the pattern into the integer member at p (memcpy, so p needs no alignment). */
void kpnp_sm_store(void *p, uint32_t ctype, uint64_t pattern);

/* v * num / den, rounded toward zero: false when den is 0 or the result does not fit 64 bits. */
bool kpnp_sm_scale(kpnp_sm v, uint64_t num, uint64_t den, kpnp_sm *out);
/* v * s as a number: false when the product does not fit 64 bits. */
bool kpnp_sm_mul(int64_t v, uint64_t s, kpnp_sm *out);

/* 7.4, 16: whether the integer member of C type ctype holds the registered range of r, taken at its scale (0 read
   as 1): min * scale and max * scale, each end that the entry states, so that an entry with only a min or only a
   max binds that end. An entry with no range is held. */
bool kpnp_range_holds(const kpnp_reg_name *r, uint64_t scale, uint32_t ctype);

/* An angle: the low `from` bits of m (from is 1 to 64) as an angle of `to` bits (1 to 64), 0 to 2^to - 1; bits are
   dropped from the bottom when to is less, and zeros are added there when it is more. */
uint64_t kpnp_angle_move(uint64_t m, unsigned from, unsigned to);
/* The pattern of the angle r of `bits` bits (0 to 2^bits - 1) as an integer member of ctype holds it:
   sign-extended from `bits` for a signed member, as it is for an unsigned one. bits is at most the member's
   width. */
uint64_t kpnp_angle_member(uint64_t r, unsigned bits, uint32_t ctype);

#endif /* KPNP_WIDE_H */
