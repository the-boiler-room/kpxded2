/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Float conversions of the bindings (kpnp_conv.h): the library's rule of kpnp/kpnp.h, 14.3. A float to an integer is
   exact (kpnp_f32_times); an integer to a float is a binary64 quotient rounded to binary32 (kpnp_f32_over), which
   assumes the default floating-point environment: rounding to nearest, subnormals kept (no flush-to-zero, no
   denormals-are-zero), as kpnp_f32.c does. */

#include "codec/kpnp_conv.h"

#include "base/kpnp_ctype.h"
#include "base/kpnp_encoding.h"
#include "base/kpnp_f32.h"
#include "base/kpnp_wide.h"

#define ANGLE_ENCODING 3u
#define MIN_ANGLE_BITS 8u /* 7.3: an angle of a turn has 8 to 32 bits */
#define MAX_ANGLE_BITS 32u
#define TURN_DEGREES 360u

static bool is_angle(const kpnp_lfield *f)
{
	return f->enc == ANGLE_ENCODING;
}

/* Form 0 of encoding 0 to 3 and a float member; an angle of a turn has 8 to 32 bits and a degree member. */
static bool args_ok(const kpnp_lfield *f, uint32_t ctype)
{
	if (f->form != 0u || f->enc > ANGLE_ENCODING || !kpnp_ct_is_float(ctype) ||
	    (is_angle(f) && ctype != KPNP_CT_F32_DEG)) {
		return false;
	}
	return !is_angle(f) || (f->param >= MIN_ANGLE_BITS && f->param <= MAX_ANGLE_BITS);
}

/* 14.3 */
kpnp_result kpnp_conv_to_f32(const kpnp_lfield *f, uint64_t wire, uint32_t ctype, float *out)
{
	kpnp_sm v;
	uint64_t scale;

	if (f == NULL || out == NULL || !args_ok(f, ctype)) {
		return KPNP_E_INVALID;
	}
	if (is_angle(f)) {
		v.neg = false;
		v.mag = (wire & kpnp_lfield_turn_mask(f)) * TURN_DEGREES;
		scale = UINT64_C(1) << f->param;
	} else {
		v = kpnp_enc_signed(f->enc) ? kpnp_sm_of_pattern(wire) : (kpnp_sm){false, wire};
		scale = kpnp_lfield_divisor(f);
	}
	*out = kpnp_f32_from_bits(kpnp_f32_over(v, scale));
	return KPNP_OK;
}

/* The integer of the product, in the 64 bits of the field: signed for encodings 1 and 2, unsigned for encoding 0
   (where a truncated integer below zero is out of range). */
static kpnp_result fit(const kpnp_lfield *f, kpnp_sm v, uint64_t *wire)
{
	if (kpnp_enc_signed(f->enc) ? !kpnp_sm_fits(v, KPNP_CT_I64) : v.neg) {
		return KPNP_E_RANGE;
	}
	*wire = kpnp_sm_pattern(v);
	return KPNP_OK;
}

/* 14.3 */
kpnp_result kpnp_conv_from_f32(const kpnp_lfield *f, float v, uint32_t ctype, uint64_t *wire)
{
	uint32_t bits;
	kpnp_sm p;
	uint64_t scale;

	if (f == NULL || wire == NULL || !args_ok(f, ctype)) {
		return KPNP_E_INVALID;
	}
	bits = kpnp_f32_bits(v);
	scale = is_angle(f) ? UINT64_C(1) << f->param : kpnp_lfield_divisor(f);
	if (!kpnp_f32_finite(bits) || !kpnp_f32_times(bits, scale, &p)) {
		return KPNP_E_RANGE;
	}
	if (is_angle(f)) {
		p.mag /= TURN_DEGREES;
		p.neg = p.neg && p.mag != 0u;
		*wire = kpnp_sm_pattern(p) & kpnp_lfield_turn_mask(f);
		return KPNP_OK;
	}
	return fit(f, p, wire);
}
