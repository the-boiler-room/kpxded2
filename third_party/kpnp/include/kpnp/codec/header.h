/* SPDX-License-Identifier: MIT */
/*
 * Copyright (c) 2026 the libkpnp authors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef KPNP_CODEC_HEADER_H
#define KPNP_CODEC_HEADER_H

/* 5.1: the datagram header. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The header's fields as the bytes carry them. flags is the first byte; its bit 0 (KPNP_HEADER_ACK) is the one
   source of whether ack, ack_bits and ack_delay_ms are present, and they are zero when it is clear. ack_delay_ms
   is the wire's byte, in milliseconds, 255 standing for 255 or more (5.3). A sender sets bit 6 (KPNP_HEADER_FIXED) and
   clears bit 7, and sets bit 5 (KPNP_HEADER_SEALED) only on a sealed datagram (5.1). */
#define KPNP_HEADER_ACK 1u
#define KPNP_HEADER_SEALED 0x20u
#define KPNP_HEADER_FIXED 0x40u

typedef struct kpnp_header {
	uint32_t size;
	uint32_t flags;
	kpnp_conn_id conn;
	uint32_t ack_bits;
	uint32_t ack_delay_ms;
	kpnp_seq16 seq;
	kpnp_seq16 ack;
} kpnp_header;

/* 5.1: reads the header at the start of d; *header_len is its length. sealing_active tells whether the connection
   seals its datagrams (the header is then followed by the seal). The caller sets h->size. */
KPNP_API kpnp_result kpnp_header_decode(kpnp_span d, bool sealing_active, kpnp_header *h, size_t *header_len);
/* 5.2 test 3: the connection identifier of a datagram that has the header's shape, without judging the rest of
   the header: bit 6 of the first byte one and bit 7 zero (bit 5 is not looked at), and at least KPNP_HEADER_MIN
   bytes; *conn is bytes 1 to 4, least significant first. KPNP_E_MALFORMED for bits 6 and 7 not so (judged as soon
   as the first byte is there), else KPNP_E_SHORT for a shorter datagram; KPNP_E_INVALID for NULL conn or an
   invalid span. *conn changes only on KPNP_OK. */
KPNP_API kpnp_result kpnp_header_peek(kpnp_span d, kpnp_conn_id *conn);
/* 5.1: writes h at the start of out; *len is the bytes written. ack, ack_bits or ack_delay_ms not zero while
   KPNP_HEADER_ACK is clear is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_header_encode(const kpnp_header *h, kpnp_mspan out, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_HEADER_H */
