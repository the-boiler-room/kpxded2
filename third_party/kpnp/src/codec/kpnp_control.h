/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The control messages' private interface (kpnp/codec/control.h is the public one): the writer-based form of each
   body, which the public writers wrap and the datagram and stream writers of the transport call straight into their
   buffers, and the helpers HELLO and PARAM share. A put function writes what it is given and checks nothing; a
   writer that runs out of room is KPNP_E_BUFFER in the kpnp_writer. */

#ifndef KPNP_CODEC_CONTROL_PRIV_H
#define KPNP_CODEC_CONTROL_PRIV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/kpnp_bytes.h"
#include "kpnp/codec/control.h"

/* 4.5: the identifiers of the table. */
#define KPNP_PID_OFFERED 1u
#define KPNP_PID_MTU 2u
#define KPNP_PID_RATE 3u
#define KPNP_PID_WINDOW 4u
#define KPNP_PID_MAX_MESSAGE 5u
#define KPNP_PID_MAX_ENTITIES 6u
#define KPNP_PID_MAX_CLASSES 7u
#define KPNP_PID_MAX_TABLE_BYTES 8u
#define KPNP_PID_MAX_TABLE_ENTRIES 9u
#define KPNP_PID_EXT 10u
#define KPNP_PID_SNAP_USEC 12u
/* 4.6 (B.44), REQ-PARAM-009: the greatest "snap_usec" a server sends in a PARAM, as sent (a client rounds it to its
   own ticks). */
#define KPNP_SNAP_USEC_SERVER_MAX 4294967295u
#define KPNP_PID_SOFTWARE 13u
#define KPNP_PID_MAX_TABLES 14u
#define KPNP_PID_HISTORY 15u
#define KPNP_PID_MAX_PARTS 16u
#define KPNP_PID_MAX_MANIFEST 17u
#define KPNP_PID_ACK_DELAY 18u

/* The bit of an identifier in a set of present parameters; 0 for an identifier of 64 or more. */
static inline uint64_t kpnp_pid_bit(uint64_t id)
{
	return id < 64u ? UINT64_C(1) << id : 0u;
}

/* 4.5, 4.6: a side that sends a message is the client or the server. */
bool kpnp_control_side_ok(kpnp_reg_from from);

/* 4.5, REQ-HELLO-005: v lies in the range the registry gives the parameter; no range is stated for a bound the
   entry does not have. */
static inline bool kpnp_reg_value_ok(const kpnp_reg_param *reg, uint64_t v)
{
	return !((reg->has_min != 0u && v < reg->min) || (reg->has_max != 0u && v > reg->max));
}

/* 4.5, REQ-HELLO-004, REQ-HELLO-005: the value of a parameter the registry types "varint": exactly one varint
   (anything else is KPNP_E_MALFORMED), within the range of the registry (KPNP_E_RANGE). One of the eight client limits above its greatest is read as the
   greatest (REQ-HELLO-025), in a HELLO only: a PARAM carries none of them. */
kpnp_result kpnp_param_varint_read(const kpnp_reg_param *reg, kpnp_span value, uint64_t *out);

/* 4.5, 4.6: whether a parameter before `later` among the first `count` parameters of body has its identifier
   (KPNP_E_RANGE), the scan HELLO and PARAM share. ext_repeats lets "ext" repeat (HELLO compares those by name and
   base itself). The cost is linear in count; a body is at most KPNP_HELLO_BODY_MAX bytes. */
kpnp_result kpnp_params_repeat(kpnp_span body, size_t count, const kpnp_param_view *later, bool ext_repeats);

/* 4.6 (B.44): a copy of the registry entry with the range the side `from` is held to in a PARAM: a server's
   "snap_usec" is at most KPNP_SNAP_USEC_SERVER_MAX. */
kpnp_reg_param kpnp_param_reg_for(const kpnp_reg_param *reg, kpnp_reg_from from);

/* 4.5: a parameter whose value is one varint. */
void kpnp_param_put_varint(kpnp_writer *w, uint64_t id, uint64_t v);

/* 4.5, REQ-HELLO-018, REQ-HELLO-027: the most bytes of a HELLO body a side sends: a client's HELLO, with its type and length, ends
   by offset 4095 of its stream 0, so its body is at most 4093; a server's is at most KPNP_HELLO_BODY_MAX. */
#define KPNP_HELLO_BODY_CLIENT_MAX (KPNP_HELLO_BODY_MAX - 3u) /* the type byte and a two-byte length */

static inline size_t kpnp_hello_body_most(kpnp_reg_from from)
{
	return from == KPNP_FROM_CLIENT ? KPNP_HELLO_BODY_CLIENT_MAX : KPNP_HELLO_BODY_MAX;
}

/* 4.5: the rules of kpnp_hello_write without the writing: KPNP_OK with *len the body's bytes, or the result the
   writer gives a HELLO it refuses (KPNP_E_INVALID, a body over kpnp_hello_body_most(from) bytes included), with *len 0.
   It writes nothing else, so a configuration can be judged before any memory is taken. h and len are not NULL. */
kpnp_result kpnp_hello_check(const kpnp_hello *h, kpnp_reg_from from, size_t *len);

/* 4.5: kpnp_hello_read, and in *fault the identifier of the parameter a refusal is for: one whose value, repeat
   or clash with an earlier one was refused, or KPNP_PID_OFFERED when "offered" is absent or lists a number of
   versions the side may not send. *fault is 0 on KPNP_OK, for a body that does not split into parameters, and for
   a refusal before the body is read (KPNP_E_LIMIT over KPNP_HELLO_BODY_MAX bytes among them). The results are
   kpnp_hello_read's. fault is not NULL. */
kpnp_result kpnp_hello_read_fault(kpnp_span body, kpnp_reg_from from, kpnp_hello *h, uint64_t *fault);

/* 4.5, 4.6, 5.6, 6.4, 10: the bodies. */
void kpnp_hello_put(kpnp_writer *w, const kpnp_hello *h);
void kpnp_param_put(kpnp_writer *w, const kpnp_param *p);
void kpnp_close_put(kpnp_writer *w, const kpnp_close *m);
void kpnp_stream_put(kpnp_writer *w, const kpnp_stream *m);
void kpnp_command_put(kpnp_writer *w, const kpnp_command *m);
void kpnp_userinfo_put(kpnp_writer *w, kpnp_span text);

#endif /* KPNP_CODEC_CONTROL_PRIV_H */
