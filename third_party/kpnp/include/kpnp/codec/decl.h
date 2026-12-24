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

#ifndef KPNP_CODEC_DECL_H
#define KPNP_CODEC_DECL_H

/* 7.1, 7.2, 7.5, 8.5, 11.1, 12.1, 13: what a server declares to a client when a level starts: LEVEL, MANIFEST,
   TABLEDEF, CLASSDEF, TABLESET and BASELINE bodies, and the writer that turns a set of declarations in force back
   into those messages. Each reader takes the body of a message (kpnp_msg_view.body) and each writer writes the
   body only. A span in a decoded struct points into the body that was read. The caller sets the size member of every
   struct a function fills.

   LEVEL: max_entities is the caller's own limit and must be 1 to KPNP_CLIENT_LIMIT_MAX, else KPNP_E_INVALID. The
   serial is read and returned, not judged ("one more than the serial before" needs the connection's
   state); tick_usec outside 1000 to 1000000 is KPNP_E_RANGE (REQ-LEVEL-008); player at or above max_entities is
   KPNP_E_RANGE (REQ-LEVEL-009), 0 accepted; game is read by kpnp_gamedir_parse (REQ-LEVEL-010); map is a string of at
   most 63 bytes, empty accepted, any byte but zero (REQ-LEVEL-011); title at most 255 (REQ-LEVEL-012); movement is a
   name; move_id at most 64 (REQ-LEVEL-013); unknown flag bits are kept (REQ-LEVEL-001); bytes after move_id are
   ignored.

   MANIFEST: a count, then that many entries. A count above (bytes left / 35) is KPNP_E_SHORT before any entry is
   read; a path is a string of at most 127 bytes (REQ-MANIFEST-002, read by kpnp_manifest_path_parse); bytes after
   the last entry are ignored; flags are kept (REQ-MANIFEST-001). The checks across messages (duplicate paths,
   REQ-MANIFEST-007 and REQ-MANIFEST-009) belong to the schema of a level, not to this codec.

   CLASSDEF: class, kind, name, rate, count, fields. A count above (bytes left / 6) is KPNP_E_SHORT. The fields (up
   to 255 kpnp_fielddef) are taken from the arena argument, and on any error the arena is rewound to its mark from
   before the call. Then the class is compiled (kpnp_class_compile): a greatest length above 4294967295 in a field of
   form 2 and encoding 0 or 1 is KPNP_E_RANGE (REQ-FORM-017). kpnp_classdef_write refuses such a field with
   KPNP_E_INVALID. Bytes after the last field are ignored.
   TABLEDEF: a table of 0 or over 65535 is KPNP_E_RANGE (REQ-TABLE-009), and so are entries above the client's
   max_table_entries (REQ-LIMIT-003); the name is read by the names rules; length is any (0 accepted), entries too; bytes after are ignored. TABLESET: a table that env->table_of does not know is
   KPNP_E_RANGE (REQ-TABLE-003), an index at or beyond entries (REQ-TABLE-004), a value longer than length
   (REQ-TABLE-005) are KPNP_E_RANGE too; a zero byte in the value is KPNP_E_MALFORMED (REQ-TABLE-006).
   BASELINE: entity 0 (REQ-BASELINE-005) or at or above max_entities (REQ-BASELINE-006) is KPNP_E_RANGE, a class not
   of kind 1 is KPNP_E_RANGE (REQ-BASELINE-007), head bits 0 or 1 are KPNP_E_RANGE, the values start from zero, bytes
   after the values are KPNP_E_TRAILING. Duplicates across messages (classes, tables, baselines) are the schema's. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/class.h"
#include "kpnp/codec/record.h"
#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 7.1: a LEVEL. */
typedef struct kpnp_level {
	uint32_t size;
	kpnp_entity player;
	kpnp_level_serial serial;
	uint64_t flags;
	uint64_t tick_usec;
	kpnp_span map;
	kpnp_span title;
	kpnp_span move_id;
	kpnp_gamedir game;
	kpnp_name movement;
	uint8_t pad[6];
} kpnp_level;

/* 12.1: one entry of a MANIFEST. */
typedef struct kpnp_manifest_item {
	uint32_t size;
	uint32_t pad;
	uint64_t file_size;
	uint64_t flags;
	kpnp_sha256 hash;
	kpnp_manifest_path path;
	uint8_t pad_end[7];
} kpnp_manifest_item;

/* A walk over the entries of a MANIFEST: left is the entries not yet read, rest the bytes not yet read. */
typedef struct kpnp_manifest_iter {
	uint32_t size;
	uint32_t pad;
	uint64_t left;
	kpnp_span rest;
} kpnp_manifest_iter;

/* 7.5: a TABLESET. */
typedef struct kpnp_tableset {
	uint32_t size;
	kpnp_table_id table;
	uint64_t index;
	kpnp_span value;
} kpnp_tableset;

/* A baseline in force, for the writer. */
typedef struct kpnp_baseline_item {
	uint32_t size;
	kpnp_entity entity;
	const kpnp_class *cls;
	const kpnp_wval *row;
} kpnp_baseline_item;

/* The declarations in force for one level (11.1, 13), which kpnp_decl_write_next turns into messages. Each list
   is a count and an accessor: the accessor fills *out (whose size the writer sets) for an index i below the count
   and returns KPNP_OK. An accessor is required when its count is not zero. */
typedef struct kpnp_decl_set {
	uint32_t size;
	uint32_t pad;
	uint64_t max_message; /* the peer's "max_message" */
	uint64_t max_manifest; /* the peer's "max_manifest" (REQ-MANIFEST-006) */
	const kpnp_level *level;
	void *user;
	size_t manifest_count;
	size_t table_count;
	size_t value_count;
	size_t class_count;
	size_t baseline_count;
	kpnp_result (*manifest_at)(void *user, size_t i, kpnp_manifest_item *out);
	kpnp_result (*table_at)(void *user, size_t i, kpnp_tabledef *out);
	kpnp_result (*value_at)(void *user, size_t i, kpnp_tableset *out); /* value spans valid until the next call */
	kpnp_result (*class_at)(void *user, size_t i, const kpnp_class **out);
	kpnp_result (*baseline_at)(void *user, size_t i, kpnp_baseline_item *out); /* row valid until the next call */
} kpnp_decl_set;

/* Where kpnp_decl_write_next is in its set: the caller sets size and calls kpnp_decl_cursor_init. */
typedef struct kpnp_decl_cursor {
	uint32_t size;
	uint32_t phase;
	uint64_t next;
} kpnp_decl_cursor;

/* 7.1 LEVEL. The caller sets m->size. */
KPNP_API kpnp_result kpnp_level_read(kpnp_span body, uint64_t max_entities, kpnp_level *m);
KPNP_API kpnp_result kpnp_level_write(const kpnp_level *m, kpnp_mspan out, size_t *len);
/* 12.1: the fewest bytes one MANIFEST entry takes: a path of no bytes (1), a size (1), the hash (32), the flags (1). */
#define KPNP_MANIFEST_ENTRY_MIN 35u
/* 12.1 MANIFEST: starts a walk over the entries of body (the caller sets it->size and it->pad, zero); the count is
   read here. */
KPNP_API kpnp_result kpnp_manifest_begin(kpnp_manifest_iter *it, kpnp_span body);
/* 12.1: the next entry, or KPNP_EMPTY at the end. The caller sets e->size. */
KPNP_API kpnp_result kpnp_manifest_next(kpnp_manifest_iter *it, kpnp_manifest_item *e);
/* 12.1: writes the n entries of items (strided by items[0].size) as one body. */
KPNP_API kpnp_result kpnp_manifest_write(const kpnp_manifest_item *items, size_t n, kpnp_mspan out, size_t *len);
/* 12.1: adds body's length to *total; KPNP_E_LIMIT, with *total unchanged, when the level's MANIFEST bodies pass
   max_manifest (REQ-MANIFEST-008), also when *total is already over it. */
KPNP_API kpnp_result kpnp_manifest_tally(uint64_t *total, kpnp_span body, uint64_t max_manifest);
/* 7.2 CLASSDEF: reads a body and compiles the class into a (see above); env gives the tables declared so far. */
KPNP_API kpnp_result kpnp_classdef_read(kpnp_span body, const kpnp_table_env *env, kpnp_arena *a,
                                        const kpnp_class **out);
KPNP_API kpnp_result kpnp_classdef_write(const kpnp_classdef *d, kpnp_mspan out, size_t *len);
/* 7.5 TABLEDEF. max_table_entries is the client's limit (4.5), 1 to KPNP_CLIENT_LIMIT_MAX, else KPNP_E_INVALID; a table
   of more entries than that is KPNP_E_RANGE (7.6; the sum over the tables of a level is the schema's). */
KPNP_API kpnp_result kpnp_tabledef_read(kpnp_span body, uint64_t max_table_entries, kpnp_tabledef *t);
KPNP_API kpnp_result kpnp_tabledef_write(const kpnp_tabledef *t, kpnp_mspan out, size_t *len);
/* 7.5 TABLESET: env tells which tables are declared and how large they are. */
KPNP_API kpnp_result kpnp_tableset_read(kpnp_span body, const kpnp_table_env *env, kpnp_tableset *m);
KPNP_API kpnp_result kpnp_tableset_write(const kpnp_tableset *m, kpnp_mspan out, size_t *len);
/* 8.5 BASELINE: reads the entity, the class and the values (from a zero start) into rec and row; ctx supplies the
   classes. */
KPNP_API kpnp_result kpnp_baseline_read(kpnp_span body, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row);
KPNP_API kpnp_result kpnp_baseline_write(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *row,
                                         kpnp_mspan out, size_t *len);
/* Sets the cursor to the first message of a set. */
KPNP_API kpnp_result kpnp_decl_cursor_init(kpnp_decl_cursor *c);
/* Writes the next message of the set as a body at the start of out (*len bytes) and gives its type in *type;
   KPNP_EMPTY when all are written. Order: LEVEL, MANIFEST (split so that each body is at most max_message), TABLEDEF,
   CLASSDEF (in the set's order), TABLESET, BASELINE. KPNP_E_LIMIT: one CLASSDEF, TABLESET or BASELINE body over
   max_message, or the manifest over max_manifest (REQ-MANIFEST-006). An accessor's error is passed on unchanged and the
   cursor does not move; *len is 0 after any refusal. Paths equal when letter case is ignored (REQ-MANIFEST-007) are
   the schema's to prevent, beside REQ-MANIFEST-009, and 12.1 requires the map to be listed: the set must hold it. The
   writer checks neither. A cursor whose index is past its phase's count is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_decl_write_next(const kpnp_decl_set *s, kpnp_decl_cursor *c, kpnp_msg_type *type,
                                          kpnp_mspan out, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_DECL_H */
