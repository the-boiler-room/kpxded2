/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The bits of an IEEE 754 binary32 [IEEE754] and the few questions the codecs ask of them (RFC 7.3, 7.4). A value
   travels as its 32 bits (kpnp_wval, a binary32 form 1 field) and meets float arithmetic only here, by memcpy. */

#ifndef KPNP_F32_H
#define KPNP_F32_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_wide.h"

static inline float kpnp_f32_from_bits(uint32_t bits)
{
	float v;

	memcpy(&v, &bits, sizeof v);
	return v;
}

static inline uint32_t kpnp_f32_bits(float v)
{
	uint32_t bits;

	memcpy(&bits, &v, sizeof bits);
	return bits;
}

/* Whether the value is a number: neither an infinity nor a NaN (the exponent is not all ones). */
static inline bool kpnp_f32_finite(uint32_t bits)
{
	return (bits & UINT32_C(0x7F800000)) != UINT32_C(0x7F800000);
}

/* The next binary32 above (up) or below the value, as bits: -0 counts as +0 going up and +0 as -0 going down, an
   infinity stays where it is going outward, and a NaN stays. */
static inline uint32_t kpnp_f32_step(uint32_t bits, bool up)
{
	uint32_t sign = bits & UINT32_C(0x80000000);
	uint32_t mag = bits & UINT32_C(0x7FFFFFFF);

	if (mag > UINT32_C(0x7F800000) || (mag == UINT32_C(0x7F800000) && (sign != 0u) != up)) {
		return bits;
	}
	if (mag == 0u) {
		return up ? UINT32_C(1) : UINT32_C(0x80000001);
	}
	return (sign != 0u) == up ? sign | (mag - 1u) : sign | (mag + 1u);
}

/* A binary32 times an integer scale, rounded toward zero: the bits as an exact number times s, with the product
   formed in full (a value that is not finite is zero, as 7.3 reads it). False when the result does not fit 64 bits
   (*out is then zero). */
bool kpnp_f32_times(uint32_t bits, uint64_t s, kpnp_sm *out);

/* v / s as a binary32 (s is not 0), by binary64 and then binary32, as the library's rule for a float has it; the
   bits. A magnitude above 2^53 is rounded to binary64 first, so the result is the nearest binary32 of the rounded
   quotient, not always of the exact one. */
uint32_t kpnp_f32_over(kpnp_sm v, uint64_t s);

#endif /* KPNP_F32_H */
