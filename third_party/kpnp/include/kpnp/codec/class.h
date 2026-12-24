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

#ifndef KPNP_CODEC_CLASS_H
#define KPNP_CODEC_CLASS_H

/* 7.2 to 7.5: the declarations of a level (a class, a field, a table) as the wire carries them, and a class
   compiled for the record codecs. The structs follow the layout, flag and pad rules of kpnp/kpnp.h.

   Wire values. A field's value is a kpnp_wval, one member of a wire row: an array of kpnp_wval indexed by field
   number, at least field_count long (KPNP_CLASS_MAX_FIELDS when the caller does not know the class). A record
   function reads and writes only the entries 0 to field_count - 1 of its record's class and never touches the
   rest. A row holds the field's value, not what was sent: encodings 2 and 3 are resolved against the start (7.3),
   and an event's field that is absent holds its default (7.4). Spans in a decoded row point into the body that was
   read, or into the start row that was given. A row is transient interchange between codecs, tools and bindings,
   valid for one call: the library keeps none. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One field's value (a value type). v holds form 0's 64 bits (encodings 1, 2 and 3 read as a two's complement
   number, the others as an unsigned one, 7.3) or form 1's 32 bits in its low half; bytes holds form 2's bytes. The
   other member is zero. */
typedef struct kpnp_wval {
	uint64_t v;
	kpnp_span bytes;
} kpnp_wval;

/* 7.2: one field as CLASSDEF declares it. */
typedef struct kpnp_fielddef {
	uint32_t size;
	uint32_t pad;
	uint64_t form;
	uint64_t enc;
	uint64_t param;
	uint64_t flags;
	kpnp_name name;
	uint8_t pad_end[7];
} kpnp_fielddef;

/* 7.2: a CLASSDEF. fields is an array of field_count fielddefs, strided by fields[0].size (kpnp/kpnp.h). */
typedef struct kpnp_classdef {
	uint32_t size;
	kpnp_class_id id;
	uint64_t kind;
	uint64_t rate;
	const kpnp_fielddef *fields;
	size_t field_count;
	kpnp_name name;
	uint8_t pad[7];
} kpnp_classdef;

/* 7.5: a TABLEDEF. */
typedef struct kpnp_tabledef {
	uint32_t size;
	kpnp_table_id id;
	uint64_t entries;
	uint64_t length;
	kpnp_name name;
	uint8_t pad[7];
} kpnp_tabledef;

/* A class compiled for records: opaque, owned by the arena it was compiled into. */
typedef struct kpnp_class kpnp_class;

/* The tables declared so far, by lookup: what compiling a class (encoding 4 names a table) and reading a TABLESET
   need. */
typedef struct kpnp_table_env {
	uint32_t size;
	uint32_t pad;
	void *user;
	/* Required. The table declared with number id: KPNP_OK, with *out filled (the caller sets out->size); KPNP_EMPTY
	   when there is none. An environment with no tables answers KPNP_EMPTY. */
	kpnp_result (*table_of)(void *user, kpnp_table_id id, kpnp_tabledef *out);
} kpnp_table_env;

/* 7.2, 7.3, 7.4: checks one declaration and compiles it into a, for the record codecs. KPNP_E_RANGE: a class number
   of 0 or over 65535; over 255 fields; two fields with one name; kind 5 with rate 0; a form over 2; encoding 3 with
   bits outside 8 to 32; encoding 4 naming a table that env does not hold; a registered name (registered for this
   kind, 7.4) in a defined encoding its type does not accept, or an index field whose table has another name. Any
   kind is accepted (7.2: a kind not known is stored). The class lives as long as a. */
KPNP_API kpnp_result kpnp_class_compile(const kpnp_classdef *d, const kpnp_table_env *env, kpnp_arena *a,
                                        const kpnp_class **out);
/* 7.2: the class as declared, without its fields: out->fields is NULL and field_count is set. The caller sets
   out->size. */
KPNP_API kpnp_result kpnp_class_info(const kpnp_class *c, kpnp_classdef *out);
/* 7.2: field i of the class, as declared. The caller sets out->size. KPNP_E_INVALID for an i past the last field. */
KPNP_API kpnp_result kpnp_class_field(const kpnp_class *c, size_t i, kpnp_fielddef *out);
/* 9.1, 9.5, 8.2, 8.5, 10: an upper bound, in bytes, of any record of this class, by the shape its kind takes, with
   9.1's conventions (10 for a varint whose value the RFC does not bound, 3 for a class number, 37 for a head) and
   F = the fields (10 for form 0, 4 for form 1, param + the varint size of param for form 2):
     kind 1  entity record   10 (step) + 37 + 10 (ref) + F    (also covers BASELINE's 10 + 3 + 37 + F)
     kind 2  player record   37 + 10 (ref) + F
     kind 3  event record    3 + 37 + 10 (cmd) + F            (REQ-EVENT-009)
     kind 4  input command   37 + F
     kind 5  client event    3 + 37 + F                       (REQ-CEVENT-010)
   SIZE_MAX for a kind this document does not define (no core message carries its records, 7.2), and with a form 2
   field of an encoding this document does not define (REQ-EVENT-010). The sum saturates at SIZE_MAX (32-bit).
   A NULL class gives 0. */
KPNP_API size_t kpnp_class_max_record(const kpnp_class *c);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_CLASS_H */
