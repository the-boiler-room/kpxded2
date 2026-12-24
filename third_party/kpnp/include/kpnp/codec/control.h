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

#ifndef KPNP_CODEC_CONTROL_H
#define KPNP_CODEC_CONTROL_H

/* 4.5, 4.6, 5.6, 6.4, 10: the bodies of the control messages: HELLO, PARAM, CLOSE, STREAM, COMMAND and USERINFO.
   Each reader takes the body of a message (kpnp_msg_view.body) and each writer writes the body only;
   kpnp/codec/frame.h frames it. A span in a decoded struct points into the body that was read. The caller sets the
   size member of every struct a function fills.

   Bodies by kind (6.2): HELLO and PARAM are lists of parameters read to their end; the others end in a rest, or in
   a counted list. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/registry.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 4.5: one parameter of a body: its identifier and its value bytes. */
typedef struct kpnp_param_view {
	uint32_t size;
	uint32_t pad;
	kpnp_param_id id;
	kpnp_span value;
} kpnp_param_view;

/* A walk over the parameters of a body: rest is what is left to read. The walk has the same form as
   kpnp_frame_iter's. */
typedef struct kpnp_param_iter {
	uint32_t size;
	uint32_t pad;
	kpnp_span rest;
} kpnp_param_iter;

/* 4.5: an "ext" parameter. name_ok is 1 when the name matches the syntax of 4.7 and is at most 63 bytes, else 0
   (a zero byte in the name is KPNP_E_MALFORMED). */
typedef struct kpnp_ext_view {
	uint32_t size;
	uint32_t name_ok;
	uint64_t base;
	kpnp_span name;
	kpnp_span bytes;
} kpnp_ext_view;

/* 4.5: a HELLO. present has bit n set when parameter n of the table was in the body (a reader) or is to be sent (a
   writer); the reader sets bit 1 ("offered") and bit 13 ("software") like the others. Parameters that are absent
   hold their default. Values are as the wire carries them ("rate" below 2500 is not raised here). The members from
   mtu down to ack_delay are the varint parameters of the table in its order; software is parameter 13.
   Writer: "offered" is always sent, from offered_count (1 to 8; exactly 1 from a server) and offered, whatever bit 1
   of present says; "software" is sent when bit 13 of present is set; each of the other parameters is sent when its
   bit is set. */
typedef struct kpnp_hello {
	uint32_t size;
	uint32_t offered_count;
	uint64_t present;
	uint64_t mtu;
	kpnp_rate rate;
	uint64_t window;
	uint64_t max_message;
	uint64_t max_entities;
	uint64_t max_classes;
	uint64_t max_table_bytes;
	uint64_t max_table_entries;
	uint64_t snap_usec;
	uint64_t max_tables;
	uint64_t history;
	uint64_t max_parts;
	uint64_t max_manifest;
	uint64_t ack_delay;
	uint64_t reserved_id; /* writer: a reserved identifier (31 N + 27) sent last with an empty value; 0 for none */
	kpnp_span software;
	kpnp_span body; /* reader: the body, for kpnp_hello_ext; writer: ignored */
	const kpnp_ext_view *ext; /* writer: the "ext" parameters to send, in order, strided; reader: NULL */
	size_t ext_count; /* writer: the entries of ext; reader: the "ext" parameters the body holds */
	kpnp_proto_ver offered[KPNP_CONNECT_VERSIONS_MAX];
} kpnp_hello;

/* 4.6: a PARAM. present has bit 3 set when "rate" was in the body and bit 12 when "snap_usec" was. */
typedef struct kpnp_param {
	uint32_t size;
	uint32_t pad;
	uint64_t present;
	kpnp_rate rate;
	uint64_t snap_usec;
} kpnp_param;

/* 5.6: a CLOSE. */
typedef struct kpnp_close {
	uint32_t size;
	uint32_t pad;
	kpnp_close_reason reason;
	kpnp_span text;
} kpnp_close;

/* 6.4: a STREAM. */
typedef struct kpnp_stream {
	uint32_t size;
	kpnp_stream_id stream;
	kpnp_stream_off offset;
	kpnp_span data;
} kpnp_stream;

/* 10: a COMMAND. */
typedef struct kpnp_command {
	uint32_t size;
	uint32_t pad;
	kpnp_cmd_num after;
	kpnp_span text;
} kpnp_command;

/* 4.5: starts a walk over the parameters of body. The caller sets it->size and it->pad (zero); begin checks them
   as every function checks a struct, and sets rest. */
KPNP_API kpnp_result kpnp_params_begin(kpnp_param_iter *it, kpnp_span body);
/* 4.5: the next parameter, or KPNP_EMPTY at the end. A parameter cut short is KPNP_E_SHORT, a malformed id or length
   KPNP_E_MALFORMED (REQ-FRAME-010). The caller sets p->size. */
KPNP_API kpnp_result kpnp_params_next(kpnp_param_iter *it, kpnp_param_view *p);
/* 4.5: reads a HELLO. from (KPNP_FROM_CLIENT or KPNP_FROM_SERVER) is who sent it. A body over KPNP_HELLO_BODY_MAX
   bytes is KPNP_E_LIMIT (REQ-HELLO-018). An id the table does not define, a reserved or retired one, and one the
   table marks for the other side only, are ignored, their format and range not checked (REQ-HELLO-002); a second
   parameter with the same id, other than 10, is KPNP_E_RANGE, ignored ones included (REQ-HELLO-003); a "varint"
   value that is not exactly one varint is KPNP_E_MALFORMED (REQ-HELLO-004); a value outside the range of 4.5 is
   KPNP_E_RANGE (REQ-HELLO-005), except that one of the eight client limits above its greatest is read as the
   greatest (REQ-HELLO-025; the member holds it; the bytes keep what was sent), and "rate", "window" and "max_message" above 4294967295 are (REQ-HELLO-022), "rate"
   below 2500 never; "offered" absent is KPNP_E_RANGE (REQ-HELLO-006, REQ-HELLO-007), and so
   are more than eight offered versions from a client, more than one from a server (the version in use, 4.5), an empty
   "offered" and a version of 0 or above 999; "software" over 64 bytes
   is KPNP_E_RANGE (REQ-HELLO-009), and a text is a string, so a zero byte in it is KPNP_E_MALFORMED (REQ-INT-003). "ext": the base (a varint), the name (a string) and
   the rest as bytes; a name twice is KPNP_E_RANGE (REQ-EXT-007); from a server a base other than 0 that is not a
   multiple of 32 of at least 64, or one given twice, is KPNP_E_RANGE (REQ-EXT-009), and so is a name that is off
   the syntax of 4.7 or over 63 bytes (REQ-EXT-011); from a client the base is
   ignored and a bad name gives name_ok 0 (REQ-HELLO-008). */
KPNP_API kpnp_result kpnp_hello_read(kpnp_span body, kpnp_reg_from from, kpnp_hello *h);
/* 4.5: extension i of a HELLO that kpnp_hello_read filled (a re-read of h->body); out->size is set by the caller.
   KPNP_E_INVALID for an i that is not below ext_count. */
KPNP_API kpnp_result kpnp_hello_ext(const kpnp_hello *h, size_t i, kpnp_ext_view *out);
/* 4.5: writes a HELLO body in the order of the table, the "ext" entries at 10's place and the reserved identifier
   last. It refuses (KPNP_E_INVALID) what its own reader would refuse, a parameter that the table does not give to
   `from`, a bit 10 of present with no extensions to send, and (from a server) an offered_count other than 1. A body over KPNP_HELLO_BODY_MAX bytes, from a client over
   4093 (REQ-HELLO-027), is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_hello_write(const kpnp_hello *h, kpnp_reg_from from, kpnp_mspan out, size_t *len);
/* 4.6: reads a PARAM. A body over KPNP_HELLO_BODY_MAX (4096) bytes is KPNP_E_LIMIT (REQ-PARAM-008). Only "rate" (3)
   and "snap_usec" (12) are read, others are ignored, their values unchecked (REQ-PARAM-002); any id twice, "ext"
   (10) and the ignored ids included, is KPNP_E_RANGE (REQ-PARAM-003), however many ids the body holds: the test
   compares each id with those before it, which the 4096 bytes bound. "rate" above 4294967295 is KPNP_E_RANGE from
   either side (REQ-PARAM-010). "snap_usec" from a client over 1000000 is
   KPNP_E_RANGE; from a server over 4294967295 is KPNP_E_RANGE (REQ-PARAM-009; the client rounds it to its own ticks). The writer refuses
   (KPNP_E_INVALID) what the reader of `from` would. */
KPNP_API kpnp_result kpnp_param_read(kpnp_span body, kpnp_reg_from from, kpnp_param *p);
KPNP_API kpnp_result kpnp_param_write(const kpnp_param *p, kpnp_reg_from from, kpnp_mspan out, size_t *len);
/* 5.6: a CLOSE is a reason (a varint) and the rest of the body as text, any bytes. The reader never refuses a body
   (KPNP_E_INVALID is for its arguments only): a body that does not begin with a well-formed reason (empty, cut, a
   varint not in its shortest form or past 64 bits) reads as reason 1 with no text (REQ-CLOSE-012); a well-formed
   reason keeps the number on the wire, whether this document defines it or not. The writer refuses (KPNP_E_INVALID)
   a text over 255 bytes or one that holds a zero byte (REQ-CLOSE-003). */
KPNP_API kpnp_result kpnp_close_read(kpnp_span body, kpnp_close *m);
KPNP_API kpnp_result kpnp_close_write(const kpnp_close *m, kpnp_mspan out, size_t *len);
/* 5.6: the text as it is shown: at most 255 bytes, cut at a zero byte. */
KPNP_API kpnp_span kpnp_close_text_shown(kpnp_span text);
/* 6.4: a STREAM. A stream other than 0, or 1 from a server, is KPNP_E_RANGE (REQ-STREAM-010, REQ-STREAM-011), and so
   is an offset plus a length past 2^64 - 1. The writer refuses (KPNP_E_INVALID) what the reader of `from` would. */
KPNP_API kpnp_result kpnp_stream_read(kpnp_span body, kpnp_reg_from from, kpnp_stream *m);
KPNP_API kpnp_result kpnp_stream_write(const kpnp_stream *m, kpnp_reg_from from, kpnp_mspan out, size_t *len);
/* READY and ENTER ("fixed" bodies of a level serial, REQ-FRAME-007) are read and written with kpnp_serial_body_read
   and kpnp_serial_body_write of kpnp/codec/payload.h. */
/* 10: COMMAND (over 1023 bytes is KPNP_E_RANGE) and USERINFO (over 511 bytes), each a text, so a zero byte in it is
   KPNP_E_MALFORMED (REQ-INPUT-005, REQ-INT-003). The writers refuse (KPNP_E_INVALID) a longer text and a zero byte. */
KPNP_API kpnp_result kpnp_command_read(kpnp_span body, kpnp_command *m);
KPNP_API kpnp_result kpnp_command_write(const kpnp_command *m, kpnp_mspan out, size_t *len);
KPNP_API kpnp_result kpnp_userinfo_read(kpnp_span body, kpnp_span *text);
KPNP_API kpnp_result kpnp_userinfo_write(kpnp_span text, kpnp_mspan out, size_t *len);
/* 6.3: the message type 48 + 2 * (pick mod 8), one of the types never defined that a sender sends to exercise the
   receiver's skip path (REQ-UNKNOWN-005). */
KPNP_API kpnp_msg_type kpnp_reserved_msg_type(uint64_t pick);
/* 4.5: the reserved parameter identifier 31 * (n mod 2^32) + 27 (REQ-HELLO-014). */
KPNP_API kpnp_param_id kpnp_reserved_param_id(uint64_t n);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_CONTROL_H */
