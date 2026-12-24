/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Float arithmetic on the bits of a binary32 (kpnp_f32.h). */

#include "base/kpnp_f32.h"

#define F32_EXP_SHIFT 23u
#define F32_EXP_MASK 0xFFu
#define F32_FRAC_MASK 0x7FFFFFu
#define F32_IMPLICIT 0x800000u
#define F32_BIAS_SHIFT 150 /* a normal value is (implicit + fraction) * 2^(exponent - 150) */
#define F32_SUBNORMAL_SHIFT (-149)
#define F32_SIGN_SHIFT 31u

bool kpnp_f32_times(uint32_t bits, uint64_t s, kpnp_sm *out)
{
	unsigned exp = (bits >> F32_EXP_SHIFT) & F32_EXP_MASK;
	uint64_t m = bits & F32_FRAC_MASK;
	uint64_t hi;
	uint64_t lo;
	uint64_t mag;
	int e;

	out->neg = false;
	out->mag = 0u;
	if (!kpnp_f32_finite(bits)) {
		return true;
	}
	if (exp == 0u) {
		e = F32_SUBNORMAL_SHIFT;
	} else {
		m |= F32_IMPLICIT;
		e = (int)exp - F32_BIAS_SHIFT;
	}
	kpnp_mul_u64_wide(m, s, &hi, &lo);
	if (!kpnp_shift_to_u64(hi, lo, e, &mag)) {
		return false;
	}
	out->mag = mag;
	out->neg = (bits >> F32_SIGN_SHIFT) != 0u && mag != 0u;
	return true;
}

uint32_t kpnp_f32_over(kpnp_sm v, uint64_t s)
{
	double x = (double)v.mag;

	if (v.neg) {
		x = -x;
	}
	return kpnp_f32_bits((float)(x / (double)s));
}
