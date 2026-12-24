/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The arithmetic of the integer members of a binding (kpnp_wide.h). */

#include "base/kpnp_wide.h"

#include <string.h>

#include "base/kpnp_ctype.h"

#define LIMB_BITS 32u
#define LIMB_MASK UINT32_MAX
#define WORD_BITS 64u
#define DWORD_BITS 128u

void kpnp_mul_u64_wide(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
	uint64_t p0 = (a & LIMB_MASK) * (b & LIMB_MASK);
	uint64_t p1 = (a & LIMB_MASK) * (b >> LIMB_BITS);
	uint64_t p2 = (a >> LIMB_BITS) * (b & LIMB_MASK);
	uint64_t p3 = (a >> LIMB_BITS) * (b >> LIMB_BITS);
	uint64_t mid = (p0 >> LIMB_BITS) + (p1 & LIMB_MASK) + (p2 & LIMB_MASK);

	*lo = (p0 & LIMB_MASK) | (mid << LIMB_BITS);
	*hi = p3 + (p1 >> LIMB_BITS) + (p2 >> LIMB_BITS) + (mid >> LIMB_BITS);
}

/* (hi * 2^64 + lo) / d with hi below d, so that the quotient fits 64 bits: restoring division, one bit a step. */
static uint64_t div128(uint64_t hi, uint64_t lo, uint64_t d)
{
	uint64_t rem = hi;
	uint64_t q = 0u;
	unsigned i;

	for (i = WORD_BITS; i-- > 0u;) {
		bool carry = (rem >> (WORD_BITS - 1u)) != 0u;

		rem = (rem << 1) | ((lo >> i) & 1u);
		q <<= 1;
		if (carry || rem >= d) {
			rem -= d;
			q |= 1u;
		}
	}
	return q;
}

bool kpnp_mul_div_u64(uint64_t a, uint64_t b, uint64_t d, uint64_t *q)
{
	uint64_t hi;
	uint64_t lo;

	if (d == 0u) {
		return false;
	}
	kpnp_mul_u64_wide(a, b, &hi, &lo);
	if (hi == 0u) {
		*q = lo / d;
		return true;
	}
	if (hi >= d) {
		return false;
	}
	*q = div128(hi, lo, d);
	return true;
}

kpnp_sm kpnp_sm_of_pattern(uint64_t pattern)
{
	kpnp_sm s;

	s.neg = (pattern >> (WORD_BITS - 1u)) != 0u;
	s.mag = s.neg ? (uint64_t)0 - pattern : pattern;
	return s;
}

uint64_t kpnp_sm_pattern(kpnp_sm v)
{
	return v.neg ? (uint64_t)0 - v.mag : v.mag;
}

static kpnp_sm sm_of_i64(int64_t v)
{
	return kpnp_sm_of_pattern((uint64_t)v);
}

bool kpnp_sm_fits(kpnp_sm v, uint32_t ctype)
{
	unsigned bits = kpnp_ct_bits(ctype);

	if (kpnp_ct_signed(ctype)) {
		uint64_t limit = (uint64_t)1 << (bits - 1u);

		return v.neg ? v.mag <= limit : v.mag <= limit - 1u;
	}
	return !v.neg && v.mag <= kpnp_low_mask(bits);
}

kpnp_sm kpnp_sm_load(const void *p, uint32_t ctype)
{
	switch (ctype) {
	case KPNP_CT_I8: {
		int8_t t;
		memcpy(&t, p, sizeof t);
		return sm_of_i64(t);
	}
	case KPNP_CT_I16: {
		int16_t t;
		memcpy(&t, p, sizeof t);
		return sm_of_i64(t);
	}
	case KPNP_CT_I32: {
		int32_t t;
		memcpy(&t, p, sizeof t);
		return sm_of_i64(t);
	}
	case KPNP_CT_I64: {
		int64_t t;
		memcpy(&t, p, sizeof t);
		return sm_of_i64(t);
	}
	case KPNP_CT_U8: {
		uint8_t t;
		memcpy(&t, p, sizeof t);
		return (kpnp_sm){false, t};
	}
	case KPNP_CT_U16: {
		uint16_t t;
		memcpy(&t, p, sizeof t);
		return (kpnp_sm){false, t};
	}
	case KPNP_CT_U32: {
		uint32_t t;
		memcpy(&t, p, sizeof t);
		return (kpnp_sm){false, t};
	}
	default: {
		uint64_t t;
		memcpy(&t, p, sizeof t);
		return (kpnp_sm){false, t};
	}
	}
}

void kpnp_sm_store(void *p, uint32_t ctype, uint64_t pattern)
{
	switch (kpnp_ct_bits(ctype)) {
	case 8u: {
		uint8_t t = (uint8_t)pattern;
		memcpy(p, &t, sizeof t);
		break;
	}
	case 16u: {
		uint16_t t = (uint16_t)pattern;
		memcpy(p, &t, sizeof t);
		break;
	}
	case 32u: {
		uint32_t t = (uint32_t)pattern;
		memcpy(p, &t, sizeof t);
		break;
	}
	default:
		memcpy(p, &pattern, sizeof pattern);
		break;
	}
}

bool kpnp_sm_scale(kpnp_sm v, uint64_t num, uint64_t den, kpnp_sm *out)
{
	uint64_t mag;

	if (!kpnp_mul_div_u64(v.mag, num, den, &mag)) {
		return false;
	}
	out->mag = mag;
	out->neg = v.neg && mag != 0u;
	return true;
}

bool kpnp_sm_mul(int64_t v, uint64_t s, kpnp_sm *out)
{
	kpnp_sm a = sm_of_i64(v);
	uint64_t hi;
	uint64_t lo;

	kpnp_mul_u64_wide(a.mag, s, &hi, &lo);
	if (hi != 0u) {
		return false;
	}
	out->mag = lo;
	out->neg = a.neg && lo != 0u;
	return true;
}

bool kpnp_range_holds(const kpnp_reg_name *r, uint64_t scale, uint32_t ctype)
{
	uint64_t s = scale != 0u ? scale : 1u;
	kpnp_sm v;

	if (r->has_min && !(kpnp_sm_mul(r->min, s, &v) && kpnp_sm_fits(v, ctype))) {
		return false;
	}
	return !r->has_max || (kpnp_sm_mul(r->max, s, &v) && kpnp_sm_fits(v, ctype));
}

uint64_t kpnp_angle_move(uint64_t m, unsigned from, unsigned to)
{
	m &= kpnp_low_mask(from);
	return to >= from ? m << (to - from) : m >> (from - to);
}

uint64_t kpnp_angle_member(uint64_t r, unsigned bits, uint32_t ctype)
{
	if (kpnp_ct_signed(ctype) && ((r >> (bits - 1u)) & 1u) != 0u) {
		return r | ~kpnp_low_mask(bits);
	}
	return r;
}

bool kpnp_shift_to_u64(uint64_t hi, uint64_t lo, int e, uint64_t *out)
{
	unsigned k;

	if (hi == 0u && lo == 0u) {
		*out = 0u;
		return true;
	}
	if (e >= 0) {
		if (hi != 0u || e >= (int)WORD_BITS || (e > 0 && (lo >> (WORD_BITS - (unsigned)e)) != 0u)) {
			return false;
		}
		*out = lo << e;
		return true;
	}
	k = (unsigned)-e;
	if (k >= DWORD_BITS) {
		*out = 0u;
	} else if (k >= WORD_BITS) {
		*out = hi >> (k - WORD_BITS);
	} else if ((hi >> k) != 0u) {
		return false;
	} else {
		*out = (lo >> k) | (hi << (WORD_BITS - k));
	}
	return true;
}
