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

#ifndef KPNP_TYPES_H
#define KPNP_TYPES_H

/* The library's vocabulary: result codes, one type for every protocol quantity, and the helpers that carry their
   rules. A quantity is a one-member struct, so the compiler refuses to mix two of them (a snapshot number for a
   sequence number, a time for a duration). Arithmetic goes through the helpers; nothing wraps silently, except the
   16-bit wire sequence, which wraps because Section 5.1 says so.
   The header is C11 and C++11: no compound literals, no designated initialisers. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kpnp/export.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- results ---- */

/* A result: zero and every positive code are not errors (kpnp_ok), a negative code is. It is a fixed-width integer,
   so that a struct holding one has one layout everywhere; the codes are the constants below. A newer library may
   return a code this header does not name: a caller reads an unknown negative code as an error and an unknown
   positive one as a success it has no use for. */
typedef int32_t kpnp_result;

enum {
	KPNP_OK = 0,
	KPNP_NOT_MINE = 1,       /* a datagram that is protocol 32's (5.2 tests 1 and 5) */
	KPNP_EMPTY = 2,          /* nothing to send, no event, end of an iteration */
	KPNP_DISCARDED = 3,      /* a datagram discarded as 5.1 says: no effect at all */
	KPNP_WAIT = 4,           /* a stream run cut short: wait for more bytes (6.1 last sentence) */
	KPNP_E_INVALID = -1,     /* misuse: NULL, out-of-range argument; the object stays usable */
	KPNP_E_STRUCT_SIZE = -2, /* a size member this library does not accept */
	KPNP_E_STATE = -3,       /* not allowed in the object's present state */
	KPNP_E_NOMEM = -4,       /* arena budget or allocator exhausted */
	KPNP_E_BUFFER = -5,      /* an output buffer too small */
	KPNP_E_SHORT = -6,       /* input ends before a field */
	KPNP_E_MALFORMED = -7,   /* not the one accepted form (6.1: varint, bit string; zero byte in a string; grammar) */
	KPNP_E_RANGE = -8,       /* a value outside the range the RFC gives */
	KPNP_E_TRAILING = -9,    /* bytes after the last record or message where 6.2 forbids them */
	KPNP_E_LIMIT = -10,      /* beyond a stated limit (7.6) */
	KPNP_E_PROTOCOL = -11,   /* a protocol error: the connection closes with reason 1 (5.6) */
	KPNP_E_CLOSED = -12,     /* the connection is closed */
	KPNP_E_RANDOM = -13,     /* the caller's random source failed */
	KPNP_E_NOT_IMPLEMENTED = -14,
	KPNP_E_CANNOT_HOLD = -15 /* a declaration the caller's binding cannot hold (kpnp/kpnp.h, kpnp_field_bind) */
};

/* Not an error: zero and every positive code. */
static inline bool kpnp_ok(kpnp_result r)
{
	return r >= 0;
}

/* The rule for a struct's size member: KPNP_OK when v1_size <= given <= now_size, else KPNP_E_STRUCT_SIZE. A
   smaller size is a caller older than the first version; a larger one is a caller built against a newer header,
   whose unknown members the library cannot honour. */
static inline kpnp_result kpnp_check_size(uint32_t given, size_t v1_size, size_t now_size)
{
	if (given < v1_size || given > now_size) {
		return KPNP_E_STRUCT_SIZE;
	}
	return KPNP_OK;
}

/* Element i of an array of versioned structs (kpnp/kpnp.h): each element is as large as the first says in its
   size member, whatever sizeof is on the other side, so element i is at base + i * that size. For the caller's own
   arrays, for the ones an event gives (the extensions of a HELLO), and for the library's reading of both. base is
   not NULL and points to a struct whose first member is its uint32_t size. */
static inline const void *kpnp_strided_at(const void *base, size_t i)
{
	return (const char *)base + i * (size_t)*(const uint32_t *)base;
}

/* The code's name, "KPNP_E_SHORT"; "KPNP_UNKNOWN" for any other value. */
KPNP_API const char *kpnp_result_name(kpnp_result r);

/* ---- constants (each with the section that gives it) ---- */

#define KPNP_VARINT_MAX_BYTES 10u           /* 6.1 */
#define KPNP_BITSTR_MAX_BYTES 37u           /* 6.1 */
#define KPNP_BITSTR_MAX_BITS (KPNP_BITSTR_MAX_BYTES * 7u) /* 6.1: seven bits a byte, 259 */
#define KPNP_HEAD_MAX_BITS 257u             /* 6.1, 7.6 */
#define KPNP_CLASS_MAX_FIELDS 255u          /* 7.6 */
#define KPNP_CLASS_NUM_MAX 65535u           /* 7.2, 7.6: class numbers are 1 to 65535 */
#define KPNP_TABLE_NUM_MAX 65535u           /* 7.5, 7.6: table numbers are 1 to 65535 */
#define KPNP_NAME_MAX 63u                   /* 6.1 */
#define KPNP_EXT_NAME_MAX 63u               /* 4.7 */
#define KPNP_GAMEDIR_MAX 63u                /* 7.1 */
#define KPNP_MAP_MAX 63u                    /* 7.1 */
#define KPNP_PATH_MAX 127u                  /* 12.1 */
#define KPNP_HASHFETCH_URLS_MAX 4u          /* 12.4, REQ-HTTP-009: the most base URLs the hash-fetch extension gives */
#define KPNP_TITLE_MAX 255u                 /* 7.1 */
#define KPNP_MOVE_ID_MAX 64u                /* 7.1 */
#define KPNP_SOFTWARE_MAX 64u               /* 4.5 */
#define KPNP_CLOSE_TEXT_MAX 255u            /* 5.6 */
#define KPNP_COMMAND_TEXT_MAX 1023u         /* 10 */
#define KPNP_USERINFO_MAX 511u              /* 10 */
#define KPNP_INPUT_COUNT_MAX 32u            /* 10 */
#define KPNP_FILEDATA_MAX 16384u            /* 12.3 */
#define KPNP_HEADER_MIN 7u                  /* 5.1 */
#define KPNP_HEADER_WITH_ACK 14u            /* 5.1 */
#define KPNP_ACK_BITS 32u                   /* 5.3 */
#define KPNP_ACK_RANGE_MAX 16384u           /* 5.3 */
#define KPNP_ACK_DELAY_MAX 255u             /* 5.1, 5.3: the ack delay field; 255 stands for 255 ms or more */
#define KPNP_ACK_EVERY 16u                  /* 5.3: an owed acknowledgement goes by the 16th datagram after */
#define KPNP_PRE_HELLO_MTU 576u             /* 4.5 */
#define KPNP_PRE_HELLO_STREAM_OFFSET 4096u  /* 4.5: the first stream offset not allowed before the peer's HELLO */
#define KPNP_PRE_HELLO_MESSAGE_BODY 4096u   /* 4.5: the longest message body in a stream before the peer's HELLO */
#define KPNP_PRE_HELLO_RATE 25000u          /* 4.5 */
#define KPNP_HELLO_BODY_MAX 4096u           /* 4.5 */
#define KPNP_CONNECT_REQ_MAX 544u           /* 4.1 */
#define KPNP_CONNECT_VERSIONS_MAX 8u        /* 4.1 */
#define KPNP_PROTO_VER_MAX 999u             /* 4.1 */
#define KPNP_QUIET_US 5000000u              /* 5.6 */
#define KPNP_IDLE_MIN_US 30000000u          /* 5.6 */
#define KPNP_EXT_BLOCK 32u                  /* 4.7 */
#define KPNP_EXT_BASE_MIN 64u               /* 4.7 */
#define KPNP_CORE_SPACE 64u                 /* 4.7 */
#define KPNP_WORD_MAX 36u                   /* 4.1: "kpnp=", eight versions of three digits and seven commas */
#define KPNP_ANSWER_TEXT_MAX 1399u          /* 4.3, 4.5: an answer is one datagram under the 1400 bytes at which
                                               protocol 32 engines refuse one */
#define KPNP_MTU_MIN 576u                   /* 4.5 */
#define KPNP_MTU_MAX 1392u                  /* 4.5 */
#define KPNP_WINDOW_MIN 4096u               /* 4.5 */
#define KPNP_MAX_MESSAGE_MIN 4096u          /* 4.5 */
#define KPNP_CLIENT_LIMIT_MAX 4294967295u   /* 4.5: max_entities to max_manifest are 1 to this */
#define KPNP_SNAP_USEC_MAX 1000000u         /* 4.5 */
#define KPNP_HISTORY_MIN 16u                /* 4.5 */
#define KPNP_HISTORY_MAX 1024u              /* 4.5 */
#define KPNP_MAX_PARTS_MAX 255u             /* 4.5 */
#define KPNP_ACK_DELAY_PARAM_MAX 100u       /* 4.5: the "ack_delay" parameter, in milliseconds */
#define KPNP_TICK_USEC_MIN 1000u            /* 7.1 */
#define KPNP_TICK_USEC_MAX 1000000u         /* 7.1 */

/* 5.6: the close reasons this document defines (kpnp_close_reason_of(KPNP_CLOSE_PROTOCOL)). Numbers below
   KPNP_CORE_SPACE are this document's; from KPNP_EXT_BASE_MIN up a number belongs to the block of an extension that
   is active on the connection (4.7: an extension's block of 32 numbers serves message types, field encodings, close
   reasons and demo record kinds alike). A sender sends a reason defined here or one of an active extension; a client
   reads a reason it does not know as KPNP_CLOSE_PROTOCOL. */
#define KPNP_CLOSE_FINISHED 0u              /* the user left, or the server is going down */
#define KPNP_CLOSE_PROTOCOL 1u              /* protocol error */
#define KPNP_CLOSE_LIMITS 2u                /* the level needs more than the client's limits */
#define KPNP_CLOSE_EXTENSION 3u             /* a needed extension is not active */
#define KPNP_CLOSE_REMOVED 4u               /* removed by the server (kicked or banned) */
#define KPNP_CLOSE_FILE 5u                  /* a file could not be supplied or verified */
#define KPNP_CLOSE_RESTART 6u               /* the server is restarting: connect again */
#define KPNP_CLOSE_CANNOT_HOLD 7u           /* the client cannot hold what the level declares */

/* Flag bits of the declarations, as the varints of the wire carry them; a receiver ignores bits it does not know. */
#define KPNP_LEVEL_DEMO 1u                  /* 7.1 bit 0: the level is a demo or attract loop */
#define KPNP_LEVEL_OPEN 2u                  /* 7.1 bit 1: the level is an open level */
/* BEGIN generated by tools/gen_registry.py from the registry data; do not edit */
#define KPNP_FIELD_EXACT 1u                 /* 7.2 bit 0: the field is exact */
/* END generated by tools/gen_registry.py */
#define KPNP_MANIFEST_NEEDED 1u             /* 12.1 bit 0: the level cannot be played without the file */
#define KPNP_MANIFEST_IN_BAND 2u            /* 12.1 bit 1: the server supplies the file in-band */

/* 7.2: the class kinds. KPNP_KIND_NONE is no kind: what kpnp_reg_class_kind (kpnp/registry.h) gives for a name
   the registry does not hold; a CLASSDEF never carries it. */
typedef enum kpnp_class_kind {
	KPNP_KIND_NONE = 0,
	KPNP_KIND_ENTITY = 1,
	KPNP_KIND_PLAYER = 2,
	KPNP_KIND_EVENT = 3,
	KPNP_KIND_INPUT = 4,
	KPNP_KIND_CLIENT_EVENT = 5
} kpnp_class_kind;

/* How a field of a class lives in the caller's row (kpnp_field_bind of kpnp/kpnp.h, and the bindings of the codecs
   below it): the C type of one member. */
enum {
	KPNP_CT_I8 = 1,
	KPNP_CT_U8 = 2,
	KPNP_CT_I16 = 3,
	KPNP_CT_U16 = 4,
	KPNP_CT_I32 = 5,
	KPNP_CT_U32 = 6,
	KPNP_CT_I64 = 7,
	KPNP_CT_U64 = 8,
	KPNP_CT_F32 = 9,
	KPNP_CT_F32_DEG = 10, /* an angle in degrees */
	KPNP_CT_BYTES = 11
};

/* ---- domain types: one member each ---- */

/* 4.2, 5.1: a connection id; zero is not a valid one */
typedef struct kpnp_conn_id { uint32_t v; } kpnp_conn_id;

/* 6.4: a stream number */
typedef struct kpnp_stream_id { uint32_t v; } kpnp_stream_id;

/* 8.2: an entity number */
typedef struct kpnp_entity { uint32_t v; } kpnp_entity;

/* 7.2: a class number */
typedef struct kpnp_class_id { uint32_t v; } kpnp_class_id;

/* 7.5: a configuration table number */
typedef struct kpnp_table_id { uint32_t v; } kpnp_table_id;

/* 7.5: an index into a table */
typedef struct kpnp_table_ix { uint32_t v; } kpnp_table_ix;

/* 7.2: a field's index in its class */
typedef struct kpnp_field_ix { uint32_t v; } kpnp_field_ix;

/* 12.1: a manifest entry number */
typedef struct kpnp_entry_ix { uint32_t v; } kpnp_entry_ix;

/* 4.1: a protocol version number */
typedef struct kpnp_proto_ver { uint32_t v; } kpnp_proto_ver;

/* 6.2, 6.3: a message type */
typedef struct kpnp_msg_type { uint64_t v; } kpnp_msg_type;

/* 6.5: the core message types, as the numbers kpnp_msg_type_of takes */
/* BEGIN generated by tools/gen_registry.py from the registry data (message types); do not edit */
#define KPNP_MSG_PAD 0u                     /* 6.5: PAD */
#define KPNP_MSG_STREAM 1u                  /* 6.4: STREAM */
#define KPNP_MSG_EVENT 2u                   /* 9.1: EVENT */
#define KPNP_MSG_SNAP 3u                    /* 8.1: SNAP */
#define KPNP_MSG_INPUT 5u                   /* 10: INPUT */
#define KPNP_MSG_CLOSE 7u                   /* 5.6: CLOSE */
#define KPNP_MSG_HELLO 9u                   /* 4.5: HELLO */
#define KPNP_MSG_LEVEL 11u                  /* 7.1: LEVEL */
#define KPNP_MSG_CLASSDEF 13u               /* 7.2: CLASSDEF */
#define KPNP_MSG_TABLEDEF 15u               /* 7.5: TABLEDEF */
#define KPNP_MSG_TABLESET 17u               /* 7.5: TABLESET */
#define KPNP_MSG_BASELINE 19u               /* 8.5: BASELINE */
#define KPNP_MSG_MANIFEST 21u               /* 12.1: MANIFEST */
#define KPNP_MSG_READY 23u                  /* 11.1: READY */
#define KPNP_MSG_ENTER 25u                  /* 11.1: ENTER */
#define KPNP_MSG_LEGACY 27u                 /* 9.2: LEGACY */
#define KPNP_MSG_COMMAND 29u                /* 10: COMMAND */
#define KPNP_MSG_USERINFO 31u               /* 10: USERINFO */
#define KPNP_MSG_FILEREQ 33u                /* 12.3: FILEREQ */
#define KPNP_MSG_FILEDATA 35u               /* 12.3: FILEDATA */
#define KPNP_MSG_PARAM 37u                  /* 4.6: PARAM */
#define KPNP_MSG_GAMEDATA 39u               /* 9.3: GAMEDATA */
#define KPNP_MSG_CEVENT 41u                 /* 9.5: CEVENT */
/* END generated by tools/gen_registry.py (message types) */

/* 5.6: a close reason */
typedef struct kpnp_close_reason { uint64_t v; } kpnp_close_reason;

/* 4.5, 5.5: bytes per second */
typedef struct kpnp_rate { uint64_t v; } kpnp_rate;

/* 4.5, 4.6: the identifier of a HELLO or PARAM parameter */
typedef struct kpnp_param_id { uint64_t v; } kpnp_param_id;

/* a duration in microseconds */
typedef struct kpnp_dur_us { uint64_t v; } kpnp_dur_us;

/* 5.1, 5.3: the sequence number as the header carries it; it wraps */
typedef struct kpnp_seq16 { uint16_t v; } kpnp_seq16;

/* 5.3: a datagram sequence number counted without wrapping (the 16-bit wire value extended) */
typedef struct kpnp_seq { uint64_t v; } kpnp_seq;

/* 6.4: a byte offset in a stream */
typedef struct kpnp_stream_off { uint64_t v; } kpnp_stream_off;

/* 7.1: a level serial; zero is no level yet */
typedef struct kpnp_level_serial { uint64_t v; } kpnp_level_serial;

/* 8.1: a snapshot number */
typedef struct kpnp_snap_num { uint64_t v; } kpnp_snap_num;

/* 7.1, 8.1: a server tick */
typedef struct kpnp_tick { uint64_t v; } kpnp_tick;

/* 10: a movement command number */
typedef struct kpnp_cmd_num { uint64_t v; } kpnp_cmd_num;

/* a point in time, in microseconds from a clock the caller owns (the library reads no clock) */
typedef struct kpnp_time_us { uint64_t v; } kpnp_time_us;

/* 12.3: a byte offset in a file */
typedef struct kpnp_file_off { uint64_t v; } kpnp_file_off;

/* 12.1: a SHA-256 digest */
typedef struct kpnp_sha256 { uint8_t b[32]; } kpnp_sha256;

/* A read-only run of bytes: the pointer and the length always travel together. */
typedef struct kpnp_span { const uint8_t *p; size_t n; } kpnp_span;

/* A writable run of bytes. */
typedef struct kpnp_mspan { uint8_t *p; size_t n; } kpnp_mspan;

/* 6.1: a bit string, up to KPNP_BITSTR_MAX_BITS bits. Bit i is bit (i % KPNP_BITS_WORD_BITS) of
   w[i / KPNP_BITS_WORD_BITS]. The words hold a few spare bits above KPNP_BITSTR_MAX_BITS, which the wire cannot
   carry: the library reads them as clear and refuses a string in which one was set directly (KPNP_E_INVALID). A
   record's head is one. A value type. */
#define KPNP_BITS_WORD_BITS 64u
#define KPNP_BITS_WORDS ((KPNP_BITSTR_MAX_BITS + KPNP_BITS_WORD_BITS - 1u) / KPNP_BITS_WORD_BITS)
typedef struct kpnp_bits {
	uint64_t w[KPNP_BITS_WORDS];
} kpnp_bits;

/* ---- helpers: kpnp_<stem>_of builds a value, kpnp_<stem>_eq compares two ---- */

static inline kpnp_conn_id kpnp_conn_id_of(uint32_t v)
{
	kpnp_conn_id r;
	r.v = v;
	return r;
}

static inline bool kpnp_conn_id_eq(kpnp_conn_id a, kpnp_conn_id b)
{
	return a.v == b.v;
}

/* 4.2: zero is not a connection id */
static inline bool kpnp_conn_id_valid(kpnp_conn_id c)
{
	return c.v != 0u;
}

static inline kpnp_stream_id kpnp_stream_id_of(uint32_t v)
{
	kpnp_stream_id r;
	r.v = v;
	return r;
}

static inline bool kpnp_stream_id_eq(kpnp_stream_id a, kpnp_stream_id b)
{
	return a.v == b.v;
}

static inline kpnp_entity kpnp_entity_of(uint32_t v)
{
	kpnp_entity r;
	r.v = v;
	return r;
}

static inline bool kpnp_entity_eq(kpnp_entity a, kpnp_entity b)
{
	return a.v == b.v;
}

static inline kpnp_class_id kpnp_class_id_of(uint32_t v)
{
	kpnp_class_id r;
	r.v = v;
	return r;
}

static inline bool kpnp_class_id_eq(kpnp_class_id a, kpnp_class_id b)
{
	return a.v == b.v;
}

static inline kpnp_table_id kpnp_table_id_of(uint32_t v)
{
	kpnp_table_id r;
	r.v = v;
	return r;
}

static inline bool kpnp_table_id_eq(kpnp_table_id a, kpnp_table_id b)
{
	return a.v == b.v;
}

static inline kpnp_table_ix kpnp_table_ix_of(uint32_t v)
{
	kpnp_table_ix r;
	r.v = v;
	return r;
}

static inline bool kpnp_table_ix_eq(kpnp_table_ix a, kpnp_table_ix b)
{
	return a.v == b.v;
}

static inline kpnp_field_ix kpnp_field_ix_of(uint32_t v)
{
	kpnp_field_ix r;
	r.v = v;
	return r;
}

static inline bool kpnp_field_ix_eq(kpnp_field_ix a, kpnp_field_ix b)
{
	return a.v == b.v;
}

static inline kpnp_entry_ix kpnp_entry_ix_of(uint32_t v)
{
	kpnp_entry_ix r;
	r.v = v;
	return r;
}

static inline bool kpnp_entry_ix_eq(kpnp_entry_ix a, kpnp_entry_ix b)
{
	return a.v == b.v;
}

static inline kpnp_proto_ver kpnp_proto_ver_of(uint32_t v)
{
	kpnp_proto_ver r;
	r.v = v;
	return r;
}

static inline bool kpnp_proto_ver_eq(kpnp_proto_ver a, kpnp_proto_ver b)
{
	return a.v == b.v;
}

static inline kpnp_msg_type kpnp_msg_type_of(uint64_t v)
{
	kpnp_msg_type r;
	r.v = v;
	return r;
}

static inline bool kpnp_msg_type_eq(kpnp_msg_type a, kpnp_msg_type b)
{
	return a.v == b.v;
}

/* 6.3: a receiver may skip a type whose lowest bit is zero */
static inline bool kpnp_msg_type_may_skip(kpnp_msg_type t)
{
	return (t.v & 1u) == 0u;
}

static inline kpnp_close_reason kpnp_close_reason_of(uint64_t v)
{
	kpnp_close_reason r;
	r.v = v;
	return r;
}

static inline bool kpnp_close_reason_eq(kpnp_close_reason a, kpnp_close_reason b)
{
	return a.v == b.v;
}

static inline kpnp_param_id kpnp_param_id_of(uint64_t v)
{
	kpnp_param_id r;
	r.v = v;
	return r;
}

static inline bool kpnp_param_id_eq(kpnp_param_id a, kpnp_param_id b)
{
	return a.v == b.v;
}

static inline kpnp_rate kpnp_rate_of(uint64_t v)
{
	kpnp_rate r;
	r.v = v;
	return r;
}

static inline bool kpnp_rate_eq(kpnp_rate a, kpnp_rate b)
{
	return a.v == b.v;
}

static inline kpnp_dur_us kpnp_dur_of(uint64_t v)
{
	kpnp_dur_us r;
	r.v = v;
	return r;
}

static inline bool kpnp_dur_eq(kpnp_dur_us a, kpnp_dur_us b)
{
	return a.v == b.v;
}

static inline kpnp_dur_us kpnp_dur_of_ms(uint32_t ms)
{
	return kpnp_dur_of((uint64_t)ms * 1000u);
}

static inline bool kpnp_dur_lt(kpnp_dur_us a, kpnp_dur_us b)
{
	return a.v < b.v;
}

/* False, with *out untouched, when the sum passes 2^64-1. */
static inline bool kpnp_dur_add(kpnp_dur_us a, kpnp_dur_us b, kpnp_dur_us *out)
{
	if (b.v > UINT64_MAX - a.v) {
		return false;
	}
	*out = kpnp_dur_of(a.v + b.v);
	return true;
}

/* 5.1: the wire sequence wraps after 65535. */
static inline kpnp_seq16 kpnp_seq16_of(uint16_t v)
{
	kpnp_seq16 r;
	r.v = v;
	return r;
}

static inline bool kpnp_seq16_eq(kpnp_seq16 a, kpnp_seq16 b)
{
	return a.v == b.v;
}

static inline kpnp_seq16 kpnp_seq16_next(kpnp_seq16 s)
{
	return kpnp_seq16_of((uint16_t)(s.v + 1u));
}

/* 5.3: s is newer than h when (s - h) modulo 65536 lies from 1 to 32767. */
static inline bool kpnp_seq16_newer(kpnp_seq16 s, kpnp_seq16 h)
{
	uint32_t d = ((uint32_t)s.v - (uint32_t)h.v) & 0xFFFFu;
	return d >= 1u && d <= 32767u;
}

/* The counter set: every ordered 64-bit counter has _of, _eq, _lt, _dist and a checked _next. Offsets have _add
   instead of _next, because they advance by lengths; a point in time has neither: two times are never added. Nothing here wraps: an
   addition that would pass 2^64-1 returns false and leaves *out unchanged. */

static inline kpnp_seq kpnp_seq_of(uint64_t v)
{
	kpnp_seq r;
	r.v = v;
	return r;
}

static inline bool kpnp_seq_eq(kpnp_seq a, kpnp_seq b)
{
	return a.v == b.v;
}

static inline bool kpnp_seq_lt(kpnp_seq a, kpnp_seq b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_seq_dist(kpnp_seq a, kpnp_seq b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* x + 1; false at 2^64-1. */
static inline bool kpnp_seq_next(kpnp_seq x, kpnp_seq *out)
{
	if (x.v == UINT64_MAX) {
		return false;
	}
	*out = kpnp_seq_of(x.v + 1u);
	return true;
}

static inline kpnp_stream_off kpnp_stream_off_of(uint64_t v)
{
	kpnp_stream_off r;
	r.v = v;
	return r;
}

static inline bool kpnp_stream_off_eq(kpnp_stream_off a, kpnp_stream_off b)
{
	return a.v == b.v;
}

static inline bool kpnp_stream_off_lt(kpnp_stream_off a, kpnp_stream_off b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_stream_off_dist(kpnp_stream_off a, kpnp_stream_off b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* 6.4: o + n; false, with *out unchanged, when the sum passes 2^64-1. */
static inline bool kpnp_stream_off_add(kpnp_stream_off o, size_t n, kpnp_stream_off *out)
{
	if (n > UINT64_MAX - o.v) {
		return false;
	}
	*out = kpnp_stream_off_of(o.v + n);
	return true;
}

static inline kpnp_level_serial kpnp_level_serial_of(uint64_t v)
{
	kpnp_level_serial r;
	r.v = v;
	return r;
}

static inline bool kpnp_level_serial_eq(kpnp_level_serial a, kpnp_level_serial b)
{
	return a.v == b.v;
}

static inline bool kpnp_level_serial_lt(kpnp_level_serial a, kpnp_level_serial b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_level_serial_dist(kpnp_level_serial a, kpnp_level_serial b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* x + 1; false at 2^64-1. */
static inline bool kpnp_level_serial_next(kpnp_level_serial x, kpnp_level_serial *out)
{
	if (x.v == UINT64_MAX) {
		return false;
	}
	*out = kpnp_level_serial_of(x.v + 1u);
	return true;
}

/* 7.1: serial zero is no level: the current serial before the first LEVEL. */
static inline bool kpnp_level_serial_is_none(kpnp_level_serial l)
{
	return l.v == 0u;
}

static inline kpnp_snap_num kpnp_snap_num_of(uint64_t v)
{
	kpnp_snap_num r;
	r.v = v;
	return r;
}

static inline bool kpnp_snap_num_eq(kpnp_snap_num a, kpnp_snap_num b)
{
	return a.v == b.v;
}

static inline bool kpnp_snap_num_lt(kpnp_snap_num a, kpnp_snap_num b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_snap_num_dist(kpnp_snap_num a, kpnp_snap_num b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* x + 1; false at 2^64-1. */
static inline bool kpnp_snap_num_next(kpnp_snap_num x, kpnp_snap_num *out)
{
	if (x.v == UINT64_MAX) {
		return false;
	}
	*out = kpnp_snap_num_of(x.v + 1u);
	return true;
}

/* 8.3, 10: snapshot number zero is none: the "snap" of an INPUT when no complete snapshot is held. */
static inline bool kpnp_snap_num_is_none(kpnp_snap_num s)
{
	return s.v == 0u;
}

static inline kpnp_tick kpnp_tick_of(uint64_t v)
{
	kpnp_tick r;
	r.v = v;
	return r;
}

static inline bool kpnp_tick_eq(kpnp_tick a, kpnp_tick b)
{
	return a.v == b.v;
}

static inline bool kpnp_tick_lt(kpnp_tick a, kpnp_tick b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_tick_dist(kpnp_tick a, kpnp_tick b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* x + 1; false at 2^64-1. */
static inline bool kpnp_tick_next(kpnp_tick x, kpnp_tick *out)
{
	if (x.v == UINT64_MAX) {
		return false;
	}
	*out = kpnp_tick_of(x.v + 1u);
	return true;
}

static inline kpnp_cmd_num kpnp_cmd_num_of(uint64_t v)
{
	kpnp_cmd_num r;
	r.v = v;
	return r;
}

static inline bool kpnp_cmd_num_eq(kpnp_cmd_num a, kpnp_cmd_num b)
{
	return a.v == b.v;
}

static inline bool kpnp_cmd_num_lt(kpnp_cmd_num a, kpnp_cmd_num b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_cmd_num_dist(kpnp_cmd_num a, kpnp_cmd_num b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* x + 1; false at 2^64-1. */
static inline bool kpnp_cmd_num_next(kpnp_cmd_num x, kpnp_cmd_num *out)
{
	if (x.v == UINT64_MAX) {
		return false;
	}
	*out = kpnp_cmd_num_of(x.v + 1u);
	return true;
}

/* 10: command number zero is none: the "newest" of an INPUT when the client has created no command. */
static inline bool kpnp_cmd_num_is_none(kpnp_cmd_num c)
{
	return c.v == 0u;
}

static inline kpnp_time_us kpnp_time_of(uint64_t v)
{
	kpnp_time_us r;
	r.v = v;
	return r;
}

static inline bool kpnp_time_eq(kpnp_time_us a, kpnp_time_us b)
{
	return a.v == b.v;
}

static inline bool kpnp_time_lt(kpnp_time_us a, kpnp_time_us b)
{
	return a.v < b.v;
}

/* t + d; false, with *out unchanged, when the sum passes 2^64-1. There is no time + time. */
static inline bool kpnp_time_add(kpnp_time_us t, kpnp_dur_us d, kpnp_time_us *out)
{
	if (d.v > UINT64_MAX - t.v) {
		return false;
	}
	*out = kpnp_time_of(t.v + d.v);
	return true;
}

/* The duration from then to now; zero when then is later than now. */
static inline kpnp_dur_us kpnp_time_since(kpnp_time_us now, kpnp_time_us then)
{
	return kpnp_dur_of(now.v >= then.v ? now.v - then.v : 0u);
}

static inline kpnp_file_off kpnp_file_off_of(uint64_t v)
{
	kpnp_file_off r;
	r.v = v;
	return r;
}

static inline bool kpnp_file_off_eq(kpnp_file_off a, kpnp_file_off b)
{
	return a.v == b.v;
}

static inline bool kpnp_file_off_lt(kpnp_file_off a, kpnp_file_off b)
{
	return a.v < b.v;
}

/* b - a for a <= b; 0 otherwise. */
static inline uint64_t kpnp_file_off_dist(kpnp_file_off a, kpnp_file_off b)
{
	return a.v <= b.v ? b.v - a.v : 0u;
}

/* 12.3: o + n; false, with *out unchanged, when the sum passes 2^64-1. */
static inline bool kpnp_file_off_add(kpnp_file_off o, size_t n, kpnp_file_off *out)
{
	if (n > UINT64_MAX - o.v) {
		return false;
	}
	*out = kpnp_file_off_of(o.v + n);
	return true;
}

/* 5.3: the low 16 bits of a sequence number, as the header carries them. */
static inline kpnp_seq16 kpnp_seq_low16(kpnp_seq s)
{
	return kpnp_seq16_of((uint16_t)(s.v & 0xFFFFu));
}

/* 5.3: how many times the 16-bit sequence has wrapped. */
static inline uint64_t kpnp_seq_wraps(kpnp_seq s)
{
	return s.v >> 16;
}

/* 5.3: the sequence number whose low 16 bits are w and that is nearest ref: on the newer side when w is newer than
   the low 16 bits of ref (5.3's rule), else on the older side. False, with *out unchanged, when the value would be
   below zero or above 2^64-1. */
static inline bool kpnp_seq_extend(kpnp_seq16 w, kpnp_seq ref, kpnp_seq *out)
{
	uint32_t d = ((uint32_t)w.v - (uint32_t)kpnp_seq_low16(ref).v) & 0xFFFFu;
	uint64_t back;

	if (d == 0u) {
		*out = ref;
		return true;
	}
	if (d <= 32767u) {
		if (d > UINT64_MAX - ref.v) {
			return false;
		}
		*out = kpnp_seq_of(ref.v + d);
		return true;
	}
	back = 65536u - d;
	if (ref.v < back) {
		return false;
	}
	*out = kpnp_seq_of(ref.v - back);
	return true;
}

/* ---- byte runs ---- */

/* The empty span is kpnp_span_of(NULL, 0). */
static inline kpnp_span kpnp_span_of(const void *p, size_t n)
{
	kpnp_span s;
	s.p = (const uint8_t *)p;
	s.n = n;
	return s;
}

static inline bool kpnp_sha256_eq(const kpnp_sha256 *a, const kpnp_sha256 *b)
{
	return memcmp(a->b, b->b, sizeof a->b) == 0;
}

/* 12.1: a digest from its 32 bytes; false, with *out untouched, for any other length. There is no kpnp_sha256_of:
   that name belongs to the function that computes a digest. */
static inline bool kpnp_sha256_from_span(kpnp_span s, kpnp_sha256 *out)
{
	if (s.n != sizeof out->b) {
		return false;
	}
	memcpy(out->b, s.p, sizeof out->b);
	return true;
}

/* Equal when the lengths are equal and the bytes are. */
static inline bool kpnp_span_eq(kpnp_span a, kpnp_span b)
{
	return a.n == b.n && (a.n == 0u || memcmp(a.p, b.p, a.n) == 0);
}

static inline kpnp_mspan kpnp_mspan_of(void *p, size_t n)
{
	kpnp_mspan m;
	m.p = (uint8_t *)p;
	m.n = n;
	return m;
}

/* A span the library can read: a pointer, or NULL with no bytes. */
static inline bool kpnp_span_valid(kpnp_span s)
{
	return s.p != NULL || s.n == 0u;
}

/* A span the library can write: a pointer, or NULL with no room. */
static inline bool kpnp_mspan_valid(kpnp_mspan m)
{
	return m.p != NULL || m.n == 0u;
}

/* The same bytes, read-only. */
static inline kpnp_span kpnp_mspan_const(kpnp_mspan m)
{
	return kpnp_span_of(m.p, m.n);
}

/* ---- checked strings ----
   Each holds NUL-terminated text of the length len. Only the parser in the names component fills one, so a value
   of the type has passed its checks; the helpers here only read. */

/* 6.1: a name, 1 to 63 bytes (KPNP_NAME_MAX) */
typedef struct kpnp_name { uint8_t len; char text[KPNP_NAME_MAX + 1u]; } kpnp_name;

/* 4.7: an extension name with its draft and prefix lengths, at most 63 bytes */
typedef struct kpnp_ext_name {
	uint8_t len;
	uint8_t draft;
	uint8_t prefix_len;
	char text[KPNP_EXT_NAME_MAX + 1u];
} kpnp_ext_name;

/* 7.1: a game directory name, 1 to 63 bytes */
typedef struct kpnp_gamedir { uint8_t len; char text[KPNP_GAMEDIR_MAX + 1u]; } kpnp_gamedir;

/* 12.1: the path string a manifest carries, at most 127 bytes; an empty one is accepted here */
typedef struct kpnp_manifest_path { uint8_t len; char text[KPNP_PATH_MAX + 1u]; } kpnp_manifest_path;

/* 12.5: a manifest path that also passed the checks of 12.5; made only from a kpnp_manifest_path */
typedef struct kpnp_path { uint8_t len; char text[KPNP_PATH_MAX + 1u]; } kpnp_path;

/* The lengths are trusted, not checked against the buffer: only the parser in the names component fills these
   types, and it never sets a length beyond the text it wrote. The _span helpers below rely on the same. */
static inline bool kpnp_types_text_eq(const char *a, uint8_t alen, const char *b, uint8_t blen)
{
	return alen == blen && memcmp(a, b, alen) == 0;
}

static inline kpnp_span kpnp_name_span(const kpnp_name *n)
{
	return kpnp_span_of(n->text, n->len);
}

static inline bool kpnp_name_eq(const kpnp_name *a, const kpnp_name *b)
{
	return kpnp_types_text_eq(a->text, a->len, b->text, b->len);
}

static inline kpnp_span kpnp_ext_name_span(const kpnp_ext_name *n)
{
	return kpnp_span_of(n->text, n->len);
}

/* 4.7: byte for byte; draft and prefix_len follow from the text, so they are not compared. */
static inline bool kpnp_ext_name_eq(const kpnp_ext_name *a, const kpnp_ext_name *b)
{
	return kpnp_types_text_eq(a->text, a->len, b->text, b->len);
}

static inline kpnp_span kpnp_gamedir_span(const kpnp_gamedir *n)
{
	return kpnp_span_of(n->text, n->len);
}

static inline bool kpnp_gamedir_eq(const kpnp_gamedir *a, const kpnp_gamedir *b)
{
	return kpnp_types_text_eq(a->text, a->len, b->text, b->len);
}

static inline kpnp_span kpnp_manifest_path_span(const kpnp_manifest_path *n)
{
	return kpnp_span_of(n->text, n->len);
}

static inline bool kpnp_manifest_path_eq(const kpnp_manifest_path *a, const kpnp_manifest_path *b)
{
	return kpnp_types_text_eq(a->text, a->len, b->text, b->len);
}

static inline kpnp_span kpnp_path_span(const kpnp_path *n)
{
	return kpnp_span_of(n->text, n->len);
}

static inline bool kpnp_path_eq(const kpnp_path *a, const kpnp_path *b)
{
	return kpnp_types_text_eq(a->text, a->len, b->text, b->len);
}

/* 12.5, bullets 1 and 2: the one way to make a kpnp_path, from the path a manifest entry carries (a KPNP_CEV_FILE_WANT
   event of kpnp/kpnp.h gives one). The path is relative, uses "/" between its parts, has no part that is empty, "."
   or ".." or that ends with ".", holds only A-Z, a-z, 0-9, "_", "-", "." and "/", and has no part that, up to its
   first "." and in any letter case, is CON, PRN, AUX or NUL, or COM or LPT followed by one digit. KPNP_OK fills
   *out; KPNP_E_INVALID for a NULL argument or a length beyond KPNP_PATH_MAX (only a value built by hand has one);
   KPNP_E_RANGE for the empty path; KPNP_E_MALFORMED for every other refusal. A refusal leaves *out untouched. The
   checks of bullets 3 to 5 (the content types, the temporary name, the size limit) are the caller's store's. */
KPNP_API kpnp_result kpnp_path_check(const kpnp_manifest_path *m, kpnp_path *out);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_TYPES_H */
