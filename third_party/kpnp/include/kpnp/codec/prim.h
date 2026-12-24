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

#ifndef KPNP_CODEC_PRIM_H
#define KPNP_CODEC_PRIM_H

/* 6.1: the primitives of the wire format, for tools. A value that is not in the one accepted form is an error, not
   a different value. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 6.1: reads one varint from the start of in; *used is the bytes it took. */
KPNP_API kpnp_result kpnp_varint_decode(kpnp_span in, uint64_t *v, size_t *used);
/* 6.1: writes v as a varint at the start of out; *len is the bytes written. */
KPNP_API kpnp_result kpnp_varint_encode(uint64_t v, kpnp_mspan out, size_t *len);
/* 6.1: reads one zigzag varint from the start of in. */
KPNP_API kpnp_result kpnp_zigzag_decode(kpnp_span in, int64_t *v, size_t *used);
/* 6.1: writes v as a zigzag varint at the start of out. */
KPNP_API kpnp_result kpnp_zigzag_encode(int64_t v, kpnp_mspan out, size_t *len);
/* 6.1: reads one bit string from the start of in; *used is the bytes it took. More than 37 bytes, or a last byte of
   zero after the first, is KPNP_E_MALFORMED; an input that ends inside it is KPNP_E_SHORT. */
KPNP_API kpnp_result kpnp_bits_decode(kpnp_span in, kpnp_bits *b, size_t *used);
/* 6.1: writes b in the fewest bytes (no bit set is the one byte 00). A bit set at or above KPNP_BITSTR_MAX_BITS
   is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_bits_encode(const kpnp_bits *b, kpnp_mspan out, size_t *len);
/* 6.1: reads one byte run (a varint length and that many bytes); *run points into in. A length past the end of in
   is KPNP_E_SHORT. */
KPNP_API kpnp_result kpnp_run_decode(kpnp_span in, kpnp_span *run, size_t *used);
/* 6.1: writes a byte run at the start of out. */
KPNP_API kpnp_result kpnp_run_encode(kpnp_span run, kpnp_mspan out, size_t *len);
/* 6.1: reads a run in which no byte is zero (KPNP_E_MALFORMED otherwise); *s points into in. */
KPNP_API kpnp_result kpnp_string_decode(kpnp_span in, kpnp_span *s, size_t *used);
/* 6.1: writes a string; a zero byte in s is KPNP_E_INVALID. A name is written with this function too (there is no
   kpnp_name_encode): kpnp_name_span gives its bytes. */
KPNP_API kpnp_result kpnp_string_encode(kpnp_span s, kpnp_mspan out, size_t *len);
/* 6.1: reads a name, a string of 1 to 63 bytes in the grammar of 6.1. A string outside the length range is
   KPNP_E_RANGE and one the grammar refuses KPNP_E_MALFORMED (as the library's name parser gives them); a malformed
   length or an input cut short is the string's. */
KPNP_API kpnp_result kpnp_name_decode(kpnp_span in, kpnp_name *n, size_t *used);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_PRIM_H */
