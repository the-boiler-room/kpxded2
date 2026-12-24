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

#ifndef KPNP_CODEC_FRAME_H
#define KPNP_CODEC_FRAME_H

/* 6.2: messages in a datagram or a stream run: a type, a length and a body, one after the other. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/registry.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One message: its type and its body, which points into the bytes that were framed. */
typedef struct kpnp_msg_view {
	uint32_t size;
	uint32_t pad;
	kpnp_msg_type type;
	kpnp_span body;
} kpnp_msg_view;

/* A walk over the messages of one run of bytes: rest is what is left to read. The walk has the same form as
   kpnp_stuffed_iter's. */
typedef struct kpnp_frame_iter {
	uint32_t size;
	uint32_t pad;
	kpnp_span rest;
} kpnp_frame_iter;

/* 6.3, 6.5: what a receiver does with a message (kpnp_frame_rule's *rule). */
enum { KPNP_MSG_READ = 1, KPNP_MSG_SKIP = 2, KPNP_MSG_REFUSE = 3 };

/* 6.2: checks the whole run before anything in it is applied; *count is the number of messages. A malformed type
   or length is KPNP_E_MALFORMED; a message cut short, or a body past the end, KPNP_E_SHORT. */
KPNP_API kpnp_result kpnp_frame_check(kpnp_span messages, size_t *count);
/* Starts a walk over messages. The caller sets it->size and it->pad (zero); begin checks them as every function
   checks a struct, and sets rest. */
KPNP_API kpnp_result kpnp_frame_begin(kpnp_frame_iter *it, kpnp_span messages);
/* The next message, or KPNP_EMPTY at the end. The caller sets m->size. */
KPNP_API kpnp_result kpnp_frame_next(kpnp_frame_iter *it, kpnp_msg_view *m);
/* 6.2: writes one message at the start of out; *len is the bytes written. The whole message or nothing
   (KPNP_E_BUFFER, REQ-FRAME-001). It writes any type, so that tools can write messages a receiver must refuse. */
KPNP_API kpnp_result kpnp_frame_write(kpnp_msg_type t, kpnp_span body, kpnp_mspan out, size_t *len);
/* 6.3, 6.5: what a receiver does with a message of type t that arrived in place `in` (KPNP_PLACE_D, KPNP_PLACE_S0
   or KPNP_PLACE_S1 of kpnp/registry.h) from `from` (KPNP_FROM_CLIENT or KPNP_FROM_SERVER, the side that sent it):
   *rule is KPNP_MSG_READ for a core type allowed there from that side; KPNP_MSG_SKIP for a type with the lowest
   bit zero that is not a core type (types 48 to 62 among them, and every even type of 64 and above: the library
   implements no extension's messages); KPNP_MSG_REFUSE for a type with the lowest bit set that is not a core type,
   and for a core type from the wrong side or in the wrong place. */
KPNP_API kpnp_result kpnp_frame_rule(kpnp_msg_type t, kpnp_reg_place in, kpnp_reg_from from, uint32_t *rule);
/* 6.1, 6.2: the next whole message at the start of a delivered stream run; *used is the bytes it took. KPNP_E_SHORT
   while the run ends inside the type, the length or the body; KPNP_E_LIMIT as soon as the length passes
   max_message (REQ-FRAME-004), before the body is awaited. The caller sets m->size. */
KPNP_API kpnp_result kpnp_frame_stream_next(kpnp_span run, uint64_t max_message, kpnp_msg_view *m, size_t *used);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_FRAME_H */
