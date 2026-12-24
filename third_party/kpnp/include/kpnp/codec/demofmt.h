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

#ifndef KPNP_CODEC_DEMOFMT_H
#define KPNP_CODEC_DEMOFMT_H

/* 13: the demo file: a signature and records of a kind, a time and a body. A demo player feeds the file's bytes
   through this codec; a recorder writes them. The structs follow the layout, flag and pad rules of kpnp/kpnp.h. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 13, REQ-COMPAT-013: the suffix of a demo file's name. */
#define KPNP_DEMO_SUFFIX ".kpnp"

/* 13: the length of the signature that starts a file, and the kind of the record that ends a recording in order. */
#define KPNP_DEMO_SIGNATURE_LEN 8u
#define KPNP_DEMO_KIND_END 5u

/* kpnp_demo_iter.end: how a walk ended; KPNP_DEMO_RUNNING while it has not. */
enum { KPNP_DEMO_RUNNING = 0, KPNP_DEMO_EOF = 1, KPNP_DEMO_CUT = 2, KPNP_DEMO_BROKEN = 3 };

/* 13: one record of a demo file. */
typedef struct kpnp_demo_record {
	uint32_t size;
	uint32_t pad;
	uint64_t kind;
	uint64_t time_us;
	kpnp_span body;
} kpnp_demo_record;

/* A walk over the records of a demo file: rest is the bytes not yet read, count the records returned. kpnp_demo_begin
   sets every member but size; end is an output. */
typedef struct kpnp_demo_iter {
	uint32_t size;
	uint32_t end; /* KPNP_DEMO_*: how the walk ended */
	uint64_t count;
	kpnp_span rest;
} kpnp_demo_iter;

/* 13: starts a walk over a file's bytes (end is KPNP_DEMO_RUNNING); KPNP_E_SHORT under 8 bytes,
   KPNP_E_MALFORMED when the bytes are not the signature. The caller sets it->size. */
KPNP_API kpnp_result kpnp_demo_begin(kpnp_demo_iter *it, kpnp_span file);
/* 13: the next record, kind 5 included. KPNP_EMPTY ends the walk, and it->end says how: KPNP_DEMO_EOF once the record
   of kind 5 has been returned (it->end is set then, and later records are ignored); KPNP_DEMO_CUT at a record cut
   short, and at the end of the file's bytes when no record of kind 5 came; KPNP_DEMO_BROKEN at a malformed record
   header, which ends the file like a cut. KPNP_E_RANGE: a whole first record that is not of kind 1, or a whole second
   record that is not of kind 2 (a record that is cut is a cut file, not this); the caller stops there. The time of
   the first record is ignored: it is returned as read, whatever its value (REQ-DEMO-007).
   Unknown kinds are returned: the caller skips them, adding the time of each to the next (REQ-DEMO-001,
   REQ-DEMO-003). The caller sets r->size. */
KPNP_API kpnp_result kpnp_demo_next(kpnp_demo_iter *it, kpnp_demo_record *r);
/* 13: a record's header, as kpnp_demo_head_read gives it. */
typedef struct kpnp_demo_head {
	uint32_t size;
	uint32_t pad;
	uint64_t kind;
	uint64_t time_us;
	uint64_t length;
} kpnp_demo_head;

/* 13: the header of the record at the start of bytes, *used its bytes: KPNP_OK; KPNP_E_SHORT when bytes end inside
   it (a cut, or more bytes to come); KPNP_E_MALFORMED at a malformed varint. The body is not looked at. The caller
   sets h->size. */
KPNP_API kpnp_result kpnp_demo_head_read(kpnp_span bytes, kpnp_demo_head *h, size_t *used);
/* 13: writes the signature at the start of out. */
KPNP_API kpnp_result kpnp_demo_signature_write(kpnp_mspan out, size_t *len);
/* 13: writes one record at the start of out. Kind and time are written as given: a recorder gives the first record
   the time 0 (REQ-DEMO-007). */
KPNP_API kpnp_result kpnp_demo_record_write(const kpnp_demo_record *r, kpnp_mspan out, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_DEMOFMT_H */
