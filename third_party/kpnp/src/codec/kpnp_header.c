/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The datagram header (kpnp/codec/header.h), 5.1. */

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "kpnp/codec/header.h"

#define FLAGS_HIGH_MASK 0xC0u /* bits 6 and 7 */

/* 5.1: what the header's bytes can hold: one byte of flags and an ack delay of one byte. Whether the acknowledgement
   fields are written is KPNP_HEADER_ACK alone, so they are zero when it is clear. A tool may write flags 5.1
   forbids, for a vector a receiver must discard. */
static kpnp_result check_header(const kpnp_header *h)
{
	kpnp_result r = kpnp_check_size(h->size, sizeof *h, sizeof *h);
	bool ack = (h->flags & KPNP_HEADER_ACK) != 0u;

	if (r != KPNP_OK) {
		return r;
	}
	if (h->flags > 0xFFu || h->ack_delay_ms > KPNP_ACK_DELAY_MAX) {
		return KPNP_E_INVALID;
	}
	if (!ack && (h->ack.v != 0u || h->ack_bits != 0u || h->ack_delay_ms != 0u)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 5.1, REQ-HDR-006, REQ-HDR-007: bit 6 one and bit 7 zero, and bit 5 clear unless sealing is active. Bits 1 to 4
   are not looked at (REQ-HDR-003). */
static bool flags_ok(uint32_t flags, bool sealing_active)
{
	if ((flags & FLAGS_HIGH_MASK) != KPNP_HEADER_FIXED) {
		return false;
	}
	return sealing_active || (flags & KPNP_HEADER_SEALED) == 0u;
}

/* 5.1, REQ-HDR-011: the fields after the flags, little-endian, the acknowledgement ones only when bit 0 is set. */
static void read_fields(kpnp_reader *r, kpnp_header *h)
{
	h->conn = kpnp_conn_id_of(kpnp_read_u32le(r));
	h->seq = kpnp_seq16_of(kpnp_read_u16le(r));
	if ((h->flags & KPNP_HEADER_ACK) != 0u) {
		h->ack = kpnp_seq16_of(kpnp_read_u16le(r));
		h->ack_bits = kpnp_read_u32le(r);
		h->ack_delay_ms = kpnp_read_u8(r);
	} else {
		h->ack = kpnp_seq16_of(0u);
		h->ack_bits = 0u;
		h->ack_delay_ms = 0u;
	}
}

/* 5.1, REQ-HDR-003, -005 to -007, -011: a datagram too short is KPNP_E_SHORT, wrong bits 5 to 7 KPNP_E_MALFORMED; the
   bits are judged as soon as the first byte is there. On a failure *header_len is 0 and h is as it was. */
kpnp_result kpnp_header_decode(kpnp_span d, bool sealing_active, kpnp_header *h, size_t *header_len)
{
	kpnp_reader r;
	kpnp_header got;
	kpnp_result res;

	if (h == NULL || header_len == NULL || !kpnp_span_valid(d)) {
		return KPNP_E_INVALID;
	}
	*header_len = 0u;
	res = kpnp_check_size(h->size, sizeof *h, sizeof *h);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, d);
	got.size = h->size;
	got.flags = kpnp_read_u8(&r);
	if (kpnp_reader_result(&r) == KPNP_OK && !flags_ok(got.flags, sealing_active)) {
		return KPNP_E_MALFORMED;
	}
	read_fields(&r, &got);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		*h = got;
		*header_len = kpnp_reader_pos(&r);
	}
	return res;
}

kpnp_result kpnp_header_peek(kpnp_span d, kpnp_conn_id *conn)
{
	kpnp_reader r;

	if (conn == NULL || !kpnp_span_valid(d)) {
		return KPNP_E_INVALID;
	}
	if (d.n > 0u && (d.p[0] & FLAGS_HIGH_MASK) != KPNP_HEADER_FIXED) {
		return KPNP_E_MALFORMED;
	}
	if (d.n < KPNP_HEADER_MIN) {
		return KPNP_E_SHORT;
	}
	kpnp_reader_init(&r, kpnp_span_of(d.p + 1, d.n - 1u)); /* the identifier follows the flags byte */
	*conn = kpnp_conn_id_of(kpnp_read_u32le(&r));
	return KPNP_OK;
}

/* 5.1, REQ-HDR-011: the whole header or nothing (KPNP_E_BUFFER); *len is 0 on a failure. */
kpnp_result kpnp_header_encode(const kpnp_header *h, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;

	if (h == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	res = check_header(h);
	if (res != KPNP_OK) {
		return res;
	}
	if (out.n < ((h->flags & KPNP_HEADER_ACK) != 0u ? KPNP_HEADER_WITH_ACK : KPNP_HEADER_MIN)) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_u8(&w, (uint8_t)h->flags);
	kpnp_write_u32le(&w, h->conn.v);
	kpnp_write_u16le(&w, h->seq.v);
	if ((h->flags & KPNP_HEADER_ACK) != 0u) {
		kpnp_write_u16le(&w, h->ack.v);
		kpnp_write_u32le(&w, h->ack_bits);
		kpnp_write_u8(&w, (uint8_t)h->ack_delay_ms);
	}
	*len = kpnp_writer_written(&w).n;
	return kpnp_writer_result(&w);
}
