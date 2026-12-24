/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One value of one field, by form and encoding (kpnp_fields.h; RFC 7.3, 7.4). */

#include <float.h>
#include <stdbool.h>
#include <stdint.h>

#include "base/kpnp_encoding.h"
#include "base/kpnp_f32.h"
#include "codec/kpnp_fields.h"
#include "kpnp/registry.h"

/* 7.4: a default is added to a form 1 value in binary32, as `float r = a + b;`. That sum is the correctly rounded
   one on every evaluation method that holds at least 2 * 24 + 2 bits (the double rounding of two binary32 operands
   through binary64 or an x87 extended format never differs from one rounding), and the assignment rounds it to
   binary32: methods 0 (SSE and ARM, every preset here), 1 and 2 are fine; -1 (indeterminable) is not. The default
   floating-point environment is assumed: rounding to nearest, subnormals kept (no flush-to-zero, no
   denormals-are-zero), and the x87 precision control, where there is one, not lowered. */
_Static_assert(FLT_EVAL_METHOD >= 0 && FLT_EVAL_METHOD <= 2, "binary32 sums");

/* 7.4: the registry types the field real or angle. */
static bool registered_real(const kpnp_lfield *f)
{
	return f->reg != NULL && (f->reg->type == KPNP_FT_REAL || f->reg->type == KPNP_FT_ANGLE);
}

/* 7.3: whether a form 0 value is a two's complement number; an encoding this document does not define is not. */
static bool encoding_signed(const kpnp_lfield *f)
{
	return f->known && kpnp_enc_signed(f->enc);
}

/* 7.3, 7.4: whether the start is added to what is sent (a difference, or a registered default) or replaced by it. */
static bool adds_start(const kpnp_lfield *f)
{
	if (f->form == 1u) {
		return f->has_default;
	}
	if (!f->known) {
		return false;
	}
	return f->enc == 2u || f->enc == 3u || (f->has_default && f->enc <= 1u);
}

/* The start the caller gave, or the field's own when it gave none. */
static uint64_t start_of(const kpnp_lfield *f, const kpnp_wval *start)
{
	return start != NULL ? start->v : kpnp_lfield_start(f);
}

/* ---- reading ---- */

/* 7.3: the value of a form 0 field from the integer sent, the start added where it is. */
static uint64_t form0_value(const kpnp_lfield *f, uint64_t start, uint64_t sent)
{
	uint64_t v = adds_start(f) ? start + sent : sent;

	return f->known && f->enc == 3u ? v & kpnp_lfield_turn_mask(f) : v;
}

/* 7.3, REQ-FORM-001, REQ-FORM-002: the checks of encodings 4 and 5; 0 is "none". */
static kpnp_result check_reference(const kpnp_lfield *f, uint64_t max_entities, uint64_t sent)
{
	if (sent == 0u || !f->known) {
		return KPNP_OK;
	}
	if ((f->enc == 4u && sent >= f->table_entries) || (f->enc == 5u && sent >= max_entities)) {
		return KPNP_E_RANGE;
	}
	return KPNP_OK;
}

/* The value the wire carried for a field, as it came: the integer of the encoding (the difference of encodings 2 and 3
   before it is added to the start and, for encoding 3, reduced), the bits of a binary32 (a non-finite number
   included) or the bytes. wire may be NULL. */
static void put_wire(kpnp_wval *wire, uint64_t v, kpnp_span bytes)
{
	if (wire != NULL) {
		wire->v = v;
		wire->bytes = bytes;
	}
}

static kpnp_result read_form0(kpnp_reader *r, const kpnp_lfield *f, uint64_t max_entities, kpnp_wval *val,
                              kpnp_wval *wire)
{
	uint64_t sent = encoding_signed(f) ? (uint64_t)kpnp_read_zigzag(r) : kpnp_read_varint(r);
	uint64_t v;
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	res = check_reference(f, max_entities, sent);
	if (res != KPNP_OK) {
		return res;
	}
	v = form0_value(f, val->v, sent);
	if (kpnp_lfield_ranged(f) && !kpnp_reg_in_range_int(f->reg, f->enc, v, kpnp_lfield_divisor(f))) {
		return KPNP_E_RANGE;
	}
	val->v = v;
	val->bytes = kpnp_span_of(NULL, 0u);
	put_wire(wire, sent, kpnp_span_of(NULL, 0u));
	return KPNP_OK;
}

/* 7.4: the value of a form 1 field from the 32 bits sent: a number that is not finite is read as zero in a field
   the registry types real or angle that is not exact; then the default is added, in binary32. */
static uint32_t form1_value(const kpnp_lfield *f, uint32_t start, uint32_t sent)
{
	if (registered_real(f) && !f->exact && !kpnp_f32_finite(sent)) {
		sent = 0u;
	}
	if (f->has_default) {
		float r = kpnp_f32_from_bits(start) + kpnp_f32_from_bits(sent);

		return kpnp_f32_bits(r);
	}
	return sent;
}

static kpnp_result read_form1(kpnp_reader *r, const kpnp_lfield *f, kpnp_wval *val, kpnp_wval *wire)
{
	uint32_t sent = kpnp_read_u32le(r);
	uint32_t v;
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	v = form1_value(f, (uint32_t)val->v, sent);
	if (kpnp_lfield_ranged(f) && !kpnp_reg_in_range_real(f->reg, kpnp_f32_from_bits(v))) {
		return KPNP_E_RANGE;
	}
	val->v = v;
	val->bytes = kpnp_span_of(NULL, 0u);
	put_wire(wire, sent, kpnp_span_of(NULL, 0u));
	return KPNP_OK;
}

/* 7.3, REQ-FORM-006: a form 2 value of encoding 0 or 1 is no longer than the param. The length is held before the
   bytes are awaited, so a value that is too long is refused whatever the input holds; the refusal leaves the reader
   as it was. */
static kpnp_result read_form2(kpnp_reader *r, const kpnp_lfield *f, kpnp_wval *val, kpnp_wval *wire)
{
	bool bounded = f->known && f->enc <= 1u;
	uint64_t limit = bounded ? f->param : UINT64_MAX;
	kpnp_reader t = *r;
	kpnp_span s = f->known && f->enc == 1u ? kpnp_read_string_max(&t, limit) : kpnp_read_run_max(&t, limit);
	kpnp_result res = kpnp_reader_result(&t);

	if (res == KPNP_E_LIMIT) {
		return KPNP_E_RANGE;
	}
	*r = t;
	if (res != KPNP_OK) {
		return res;
	}
	val->v = 0u;
	val->bytes = s;
	put_wire(wire, 0u, s);
	return KPNP_OK;
}

/* 15: a value of an encoding this document does not define is read by its form and stepped over; what it held is
   not stored, so the entry keeps the start. */
static kpnp_result read_by_form(kpnp_reader *r, const kpnp_lfield *f, uint64_t max_entities, kpnp_wval *val,
                                kpnp_wval *wire)
{
	switch (f->form) {
	case 0u:
		return read_form0(r, f, max_entities, val, wire);
	case 1u:
		return read_form1(r, f, val, wire);
	case 2u:
		return read_form2(r, f, val, wire);
	default:
		return KPNP_E_INVALID;
	}
}

kpnp_result kpnp_field_read(kpnp_reader *r, const kpnp_lfield *f, uint64_t max_entities, kpnp_wval *val,
                            kpnp_wval *wire)
{
	kpnp_wval stepped = *val;
	kpnp_result res = kpnp_reader_result(r);

	if (res != KPNP_OK) {
		return res;
	}
	if (!f->known) {
		return read_by_form(r, f, max_entities, &stepped, NULL);
	}
	return read_by_form(r, f, max_entities, val, wire);
}

/* ---- sent ---- */

/* 7.3 encoding 3: the difference from start to value, reduced to -M/2 .. M/2 - 1 (a half turn is -M/2), as a
   two's complement 64-bit number. */
static uint64_t turn_difference(const kpnp_lfield *f, uint64_t start, uint64_t value)
{
	uint64_t mask = kpnp_lfield_turn_mask(f);
	uint64_t half = (mask >> 1) + 1u;

	return ((value - start + half) & mask) - half;
}

/* 7.4: the binary32 to send so that the field reads as val against start. The difference is tried first and the
   two binary32 values either side of it after (a sum with a default rounds, and the difference may not add back);
   false when none reads as val. A value that is read as zero or as a different number than sent has none. */
static bool form1_send(const kpnp_lfield *f, uint32_t start, uint32_t val, uint32_t *sent)
{
	uint32_t d = val;
	uint32_t c[3];
	size_t i;

	if (f->has_default) {
		d = kpnp_f32_bits(kpnp_f32_from_bits(val) - kpnp_f32_from_bits(start));
	}
	c[0] = d;
	c[1] = f->has_default ? kpnp_f32_step(d, true) : d;
	c[2] = f->has_default ? kpnp_f32_step(d, false) : d;
	for (i = 0u; i < 3u; i++) {
		if (form1_value(f, start, c[i]) == val) {
			*sent = c[i];
			return true;
		}
	}
	*sent = d;
	return false;
}

kpnp_wval kpnp_field_sent(const kpnp_lfield *f, const kpnp_wval *start, const kpnp_wval *val)
{
	kpnp_wval s = *val;
	uint64_t base = start_of(f, start);
	uint32_t bits;

	if (f->form == 1u) {
		(void)form1_send(f, (uint32_t)base, (uint32_t)val->v, &bits);
		s.v = bits;
	} else if (f->form == 0u && f->known && f->enc == 3u) {
		s.v = turn_difference(f, base, val->v);
	} else if (f->form == 0u && adds_start(f)) {
		s.v = val->v - base;
	}
	return s;
}

bool kpnp_field_equal(const kpnp_lfield *f, const kpnp_wval *a, const kpnp_wval *b)
{
	switch (f->form) {
	case 0u:
		return f->known && f->enc == 3u ? ((a->v ^ b->v) & kpnp_lfield_turn_mask(f)) == 0u : a->v == b->v;
	case 1u:
		return (uint32_t)a->v == (uint32_t)b->v;
	default:
		return kpnp_span_eq(a->bytes, b->bytes);
	}
}

/* ---- writing ---- */

static void write_form0(kpnp_writer *w, const kpnp_lfield *f, const kpnp_wval *start, const kpnp_wval *val)
{
	kpnp_wval sent;

	if (kpnp_lfield_ranged(f) && !kpnp_reg_in_range_int(f->reg, f->enc, val->v, kpnp_lfield_divisor(f))) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	sent = kpnp_field_sent(f, start, val);
	if (encoding_signed(f)) {
		kpnp_write_zigzag(w, (int64_t)sent.v);
	} else {
		kpnp_write_varint(w, sent.v);
	}
}

static void write_form1(kpnp_writer *w, const kpnp_lfield *f, const kpnp_wval *start, const kpnp_wval *val)
{
	uint32_t sent;

	if (kpnp_lfield_ranged(f) &&
	    (!kpnp_f32_finite((uint32_t)val->v) || !kpnp_reg_in_range_real(f->reg, kpnp_f32_from_bits((uint32_t)val->v)))) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	if (!form1_send(f, (uint32_t)start_of(f, start), (uint32_t)val->v, &sent)) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	kpnp_write_u32le(w, sent);
}

static void write_form2(kpnp_writer *w, const kpnp_lfield *f, const kpnp_wval *val)
{
	if (f->known && f->enc <= 1u && val->bytes.n > f->param) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
	} else if (f->known && f->enc == 1u) {
		kpnp_write_string(w, val->bytes);
	} else {
		kpnp_write_run(w, val->bytes);
	}
}

void kpnp_field_write(kpnp_writer *w, const kpnp_lfield *f, const kpnp_wval *start, const kpnp_wval *val)
{
	switch (f->form) {
	case 0u:
		write_form0(w, f, start, val);
		break;
	case 1u:
		write_form1(w, f, start, val);
		break;
	case 2u:
		write_form2(w, f, val);
		break;
	default:
		kpnp_writer_fail(w, KPNP_E_INVALID);
		break;
	}
}
