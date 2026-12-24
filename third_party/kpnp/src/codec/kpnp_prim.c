/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The primitives of the wire format (kpnp/codec/prim.h): thin wrappers over the bounded reader and writer of
   base/kpnp_bytes.h, which hold the one decoder and the one encoder of each. A failed call gives zero in *used or
   *len and in a decoded integer, bit string or span; a name is left as it was. */

#include "base/kpnp_bytes.h"
#include "base/kpnp_names.h"
#include "kpnp/codec/prim.h"

/* The bytes a successful read took, or zero after a failure. */
static kpnp_result finish_read(const kpnp_reader *r, size_t *used)
{
	kpnp_result res = kpnp_reader_result(r);

	*used = res == KPNP_OK ? kpnp_reader_pos(r) : 0u;
	return res;
}

/* 6.1, REQ-INT-001 */
kpnp_result kpnp_varint_decode(kpnp_span in, uint64_t *v, size_t *used)
{
	kpnp_reader r;

	if (v == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, in);
	*v = kpnp_read_varint(&r);
	return finish_read(&r, used);
}

/* 6.1, REQ-INT-001 */
kpnp_result kpnp_varint_encode(uint64_t v, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, v);
	return kpnp_writer_finish(&w, len);
}

/* 6.1, REQ-INT-001 */
kpnp_result kpnp_zigzag_decode(kpnp_span in, int64_t *v, size_t *used)
{
	kpnp_reader r;

	if (v == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, in);
	*v = kpnp_read_zigzag(&r);
	return finish_read(&r, used);
}

/* 6.1, REQ-INT-001 */
kpnp_result kpnp_zigzag_encode(int64_t v, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_zigzag(&w, v);
	return kpnp_writer_finish(&w, len);
}

/* 6.1, REQ-INT-002 */
kpnp_result kpnp_bits_decode(kpnp_span in, kpnp_bits *b, size_t *used)
{
	kpnp_reader r;

	if (b == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, in);
	kpnp_read_bits(&r, b);
	return finish_read(&r, used);
}

/* 6.1, REQ-INT-002: a bit at or above KPNP_BITSTR_MAX_BITS is KPNP_E_INVALID (the writer's rule). */
kpnp_result kpnp_bits_encode(const kpnp_bits *b, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (b == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_bits(&w, b);
	return kpnp_writer_finish(&w, len);
}

/* 6.1 */
kpnp_result kpnp_run_decode(kpnp_span in, kpnp_span *run, size_t *used)
{
	kpnp_reader r;

	if (run == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, in);
	*run = kpnp_read_run(&r);
	return finish_read(&r, used);
}

/* 6.1 */
kpnp_result kpnp_run_encode(kpnp_span run, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (len == NULL || !kpnp_span_valid(run) || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_run(&w, run);
	return kpnp_writer_finish(&w, len);
}

/* 6.1, REQ-INT-003 */
kpnp_result kpnp_string_decode(kpnp_span in, kpnp_span *s, size_t *used)
{
	kpnp_reader r;

	if (s == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, in);
	*s = kpnp_read_string(&r);
	return finish_read(&r, used);
}

/* 6.1, REQ-INT-003: a zero byte in s is KPNP_E_INVALID (the writer's rule). */
kpnp_result kpnp_string_encode(kpnp_span s, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (len == NULL || !kpnp_span_valid(s) || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_string(&w, s);
	return kpnp_writer_finish(&w, len);
}

/* 6.1: a run, then the name grammar. The names parser gives KPNP_E_RANGE for a length outside 1 to 63 and
   KPNP_E_MALFORMED for a zero byte or a byte the grammar refuses. On a failure *used is 0 and *n is as it was. */
kpnp_result kpnp_name_decode(kpnp_span in, kpnp_name *n, size_t *used)
{
	kpnp_reader r;
	kpnp_span run;
	kpnp_result res;

	if (n == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, in);
	run = kpnp_read_run(&r);
	res = finish_read(&r, used);
	if (res != KPNP_OK) {
		return res;
	}
	res = kpnp_name_parse(run, n);
	if (res != KPNP_OK) {
		*used = 0u;
	}
	return res;
}
