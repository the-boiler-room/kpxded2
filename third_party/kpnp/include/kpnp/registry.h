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

#ifndef KPNP_REGISTRY_H
#define KPNP_REGISTRY_H

/* The registry of the specification's Section 16 (and the tables it points to) as read-only data: the core message
   types (6.5), the HELLO parameters (4.5, 4.6), the close reasons (5.6), the forms and encodings (7.3), the
   declarations each field type accepts (7.4), the class kinds, field flags and button bits (7.2, 16), the GAMEDATA
   item kinds (9.3), the demo record kinds (13), and the names (7.4, 16). Everything is read through functions: a
   caller gets a pointer to one entry and never sees how the entries are stored. A pointer stays valid for the life
   of the program. The meanings and units the specification gives each entry are not held here. */

#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- who sends, and where (4.5, 4.6, 6.5) ---- */

/* A mask of the sides that send a message or a parameter: KPNP_FROM_EITHER is KPNP_FROM_CLIENT | KPNP_FROM_SERVER,
   and KPNP_FROM_NONE is no side (a parameter that a PARAM never carries, 4.6). */
typedef enum kpnp_reg_from {
	KPNP_FROM_NONE = 0,
	KPNP_FROM_CLIENT = 1,
	KPNP_FROM_SERVER = 2,
	KPNP_FROM_EITHER = 3
} kpnp_reg_from;

/* where a message travels (6.5): in a datagram (D), in stream 0 (S0), in stream 1 (S1); a mask of these */
typedef enum kpnp_reg_place { KPNP_PLACE_D = 1, KPNP_PLACE_S0 = 2, KPNP_PLACE_S1 = 4 } kpnp_reg_place;

/* ---- field types (7.4); the class kinds (7.2) are kpnp_class_kind of kpnp/types.h ---- */

/* 7.4: the type the registry gives a field name */
typedef enum kpnp_field_type {
	KPNP_FT_INTEGER = 1,
	KPNP_FT_REAL = 2,
	KPNP_FT_ANGLE = 3,
	KPNP_FT_INDEX = 4,
	KPNP_FT_ENTITY = 5,
	KPNP_FT_BYTES = 6
} kpnp_field_type;

/* ---- core message types (6.5) ---- */

/* 6.2: the kind of a message's body, which decides what a receiver does with bytes after the fields it knows */
typedef enum kpnp_reg_body {
	KPNP_BODY_FIXED = 1,      /* fixed fields; bytes after the last field known are ignored */
	KPNP_BODY_COUNTED = 2,    /* ends in a counted list; bytes after the last item are ignored */
	KPNP_BODY_REST = 3,       /* the last field is the rest of the body */
	KPNP_BODY_PARAMS = 4,     /* a list of parameters, read to its end */
	KPNP_BODY_RUN = 5,        /* records or messages, read to its end */
	KPNP_BODY_NONE = 6        /* no meaning, ignored whole */
} kpnp_reg_body;

/* The entries follow the layout, flag and pad rules of kpnp/kpnp.h. */
typedef struct kpnp_reg_msg {
	uint32_t size;
	uint32_t from;            /* kpnp_reg_from */
	kpnp_msg_type type;
	const char *name;         /* "SNAP" */
	const char *section;      /* the section that defines the message, for messages and reports */
	uint32_t places;          /* kpnp_reg_place mask */
	uint32_t body;            /* kpnp_reg_body: the Body column of 6.5 */
	uint32_t level_prefixed;  /* 1: the body begins with the level serial (6.5) */
	uint32_t pad;
} kpnp_reg_msg;

/* ---- HELLO parameters (4.5) ---- */

typedef enum kpnp_reg_pvalue {
	KPNP_PV_VARINT = 1,       /* one varint */
	KPNP_PV_VARINTS = 2,      /* varints that fill the value */
	KPNP_PV_TEXT = 3,         /* text that fills the value */
	KPNP_PV_EXT = 4           /* an extension (4.7) */
} kpnp_reg_pvalue;

/* def, min, max and read_floor are the values 4.5 gives, each meaningful when its has_ flag is set; a value below
   read_floor is read as read_floor ("rate", 4.5 and 4.6). max_bytes is the longest value, meaningful when
   has_max_bytes is set. 4.5 gives "rate", "window" and "max_message" the upper bound 4294967295. The min 1 and
   max 999 of "offered" bound each version it lists, not the value as a whole (REQ-HELLO-023). */
typedef struct kpnp_reg_param {
	uint32_t size;
	uint32_t from;            /* kpnp_reg_from: who sends it in a HELLO (4.5) */
	kpnp_param_id id;
	uint64_t def;
	uint64_t min;
	uint64_t max;
	uint64_t read_floor;
	const char *name;         /* "mtu" */
	size_t max_bytes;
	uint32_t value_kind;      /* kpnp_reg_pvalue */
	uint32_t param_from;      /* kpnp_reg_from: who may send it in a PARAM (4.6); KPNP_FROM_NONE for most */
	uint32_t has_def;
	uint32_t has_min;
	uint32_t has_max;
	uint32_t has_read_floor;
	uint32_t has_max_bytes;
	uint32_t repeatable;      /* 1: may appear more than once in a HELLO ("ext", 4.5) */
} kpnp_reg_param;

/* ---- value spaces (5.6, 7.2, 7.3, 9.3, 13, 16) ---- */

typedef enum kpnp_reg_space {
	KPNP_SPACE_CLOSE = 1,     /* close reasons, 5.6 */
	KPNP_SPACE_DEMO_KIND = 2,     /* demo record kinds, 13 */
	KPNP_SPACE_GAMEDATA_ITEM = 3, /* GAMEDATA item kinds, 9.3 */
	KPNP_SPACE_CLASS_KIND = 4,    /* class kinds, 7.2 (the values of kpnp_class_kind) */
	KPNP_SPACE_FIELD_FLAG = 5,    /* field flag bits, 7.2 */
	KPNP_SPACE_BUTTON_BIT = 6,    /* bits of the "buttons" field, 16 */
	KPNP_SPACE_PROTO_VERSION = 7, /* protocol versions, 16 */
	KPNP_SPACE_FORM = 8           /* forms, 7.3 */
} kpnp_reg_space;

/* value is the number on the wire (a bit number for flags and buttons); name is NULL where the specification gives
   the value only a meaning (the close reasons, the demo record kinds, the GAMEDATA items, the forms and the protocol
   version). */
typedef struct kpnp_reg_value {
	uint32_t size;
	uint32_t pad;
	uint64_t value;
	const char *name;
	size_t pad_end;
} kpnp_reg_value;

/* ---- encodings (7.3) ---- */

/* what a field's param means for an encoding */
typedef enum kpnp_reg_eparam {
	KPNP_EP_DIVISOR = 1,      /* form 0 enc 0, 1, 2: divisor, or 0 */
	KPNP_EP_BITS = 2,         /* form 0 enc 3: bits, 8 to 32 */
	KPNP_EP_TABLE = 3,        /* form 0 enc 4: table number */
	KPNP_EP_ZERO = 4,         /* form 0 enc 5 and form 1 enc 0: 0 (a receiver ignores it for enc 5) */
	KPNP_EP_LENGTH = 5        /* form 2 enc 0, 1: greatest length */
} kpnp_reg_eparam;

/* param_min to param_max, when has_param_range is set, is the range 7.3 gives the param; a param outside it is a
   protocol error ("bits" outside 8 to 32, a greatest length above 4294967295). */
typedef struct kpnp_reg_encoding {
	uint32_t size;
	uint32_t form;
	uint32_t enc;
	uint32_t param_kind;      /* kpnp_reg_eparam */
	uint64_t param_min;
	uint64_t param_max;
	uint32_t has_param_range;
	uint32_t pad;
} kpnp_reg_encoding;

/* ---- names (7.4, 16) ---- */

/* what a name entry names */
typedef enum kpnp_reg_what {
	KPNP_NAME_CLASS = 1,
	KPNP_NAME_TABLE = 2,
	KPNP_NAME_FIELD = 3,
	KPNP_NAME_MOVEMENT = 4,
	KPNP_NAME_STUFF_WORD = 5
} kpnp_reg_what;

/* 9.4, 16: the further words a stuffed-text word takes */
typedef enum kpnp_reg_takes {
	KPNP_TAKES_NONE = 0,         /* not a stuffed-text word */
	KPNP_TAKES_SOUND_NAMES = 1,  /* any number of further words, each a sound name ("play") */
	KPNP_TAKES_TEXT = 2,         /* a text: the bytes of the command after the first word ("cmd") */
	KPNP_TAKES_IGNORED = 3       /* any further words, which the client ignores ("disconnect") */
} kpnp_reg_takes;

/* kind is the kpnp_class_kind of a CLASS or FIELD entry and KPNP_KIND_NONE for the others; type is a field's
   kpnp_field_type and 0 for the others; is_flags is set for a field that is a set of flags. takes is the
   kpnp_reg_takes of a STUFF_WORD entry and KPNP_TAKES_NONE for the others. A field has a default (7.4, event
   classes) when has_default is set: default_num / default_den, in the field's unit, is what the value sent is added
   to (no arithmetic is done here). A field has a registered range when has_min and has_max are set: min to max,
   both ends included, whole numbers in the field's unit (7.4, 16; "channel" 0 to 7). of_class is NULL for a field
   registered for every class of its kind, else the one class it is registered for. table is the table name an
   INDEX field refers to. */
typedef struct kpnp_reg_name {
	uint32_t size;
	uint32_t what;            /* kpnp_reg_what */
	const char *name;
	const char *of_class;
	const char *table;
	uint32_t kind;            /* kpnp_class_kind */
	uint32_t type;            /* kpnp_field_type */
	uint32_t takes;           /* kpnp_reg_takes */
	int32_t default_num;
	uint32_t default_den;
	int32_t min;
	int32_t max;
	uint32_t is_flags;
	uint32_t has_default;
	uint32_t has_min;
	uint32_t has_max;
	uint32_t pad;
} kpnp_reg_name;

/* ---- reading the registry ---- */

/* 6.5: the core message types, in the table's order */
KPNP_API size_t kpnp_reg_msg_count(void);
KPNP_API const kpnp_reg_msg *kpnp_reg_msg_at(size_t i);                  /* NULL when i is out of range */
KPNP_API const kpnp_reg_msg *kpnp_reg_msg_find(kpnp_msg_type t);         /* NULL: not a core type */
/* 6.3, REQ-UNKNOWN-005, REQ-UNKNOWN-006: a type never defined (48 to 62, lowest bit zero), which a sender sends to
   exercise the receiver's skip path */
KPNP_API bool kpnp_reg_msg_reserved(kpnp_msg_type t);

/* 4.5: the defined parameters, in the table's order. A retired or reserved identifier is not defined. */
KPNP_API size_t kpnp_reg_param_count(void);
KPNP_API const kpnp_reg_param *kpnp_reg_param_at(size_t i);
KPNP_API const kpnp_reg_param *kpnp_reg_param_find(kpnp_param_id id);
KPNP_API bool kpnp_reg_param_reserved(kpnp_param_id id);                 /* 4.5, REQ-HELLO-014: 31 * N + 27 */
KPNP_API bool kpnp_reg_param_retired(kpnp_param_id id);                  /* 4.5: 11 */

/* one value space, in the specification's order; an unknown space has no entries */
KPNP_API size_t kpnp_reg_value_count(kpnp_reg_space space);
KPNP_API const kpnp_reg_value *kpnp_reg_value_at(kpnp_reg_space space, size_t i);
KPNP_API const kpnp_reg_value *kpnp_reg_value_find(kpnp_reg_space space, uint64_t value);

/* 7.3: the encodings this document defines; encodings are numbered separately in each form */
KPNP_API size_t kpnp_reg_encoding_count(void);
KPNP_API const kpnp_reg_encoding *kpnp_reg_encoding_at(size_t i);
KPNP_API const kpnp_reg_encoding *kpnp_reg_encoding_find(uint64_t form, uint64_t enc);

/* 7.4, REQ-FNAME-001 to REQ-FNAME-007: whether a client accepts a field of this type declared with this form,
   encoding and param. An index field also needs a declared table with the name the registry gives the field (7.3,
   7.4), which the caller checks; an angle declared with encoding 3 needs bits from 8 to 32. A declaration in a form
   and encoding this document defines that the type does not accept is a protocol error; one in an encoding it does
   not define makes the field unknown (7.3). */
KPNP_API bool kpnp_reg_type_accepts(kpnp_field_type type, uint64_t form, uint64_t enc, uint64_t param);

/* 7.4, 16: class, table, field and movement names and the stuffed-text words, compared byte for byte */
KPNP_API size_t kpnp_reg_name_count(void);
KPNP_API const kpnp_reg_name *kpnp_reg_name_at(size_t i);
/* kind matters for CLASS and FIELD entries and is ignored for the rest. For a FIELD, an entry registered for that
   class (of_class) comes first, then one registered for every class of the kind; of_class may be NULL, and is
   ignored for the other kinds of entry. */
KPNP_API const kpnp_reg_name *kpnp_reg_name_find(kpnp_reg_what what, kpnp_class_kind kind, const char *of_class,
                                                 const char *name);
/* 7.4, REQ-FNAME-024, REQ-FNAME-025, REQ-REG-002: whether a field of form 0 is in the range its registry entry
   states. value is the 64 bits of the field, the default already added (7.4); encodings 1, 2 and 3 read them as a
   two's complement number, the others as an unsigned number (7.3). divisor is the field's divisor, 0 when it has
   none (read as 1). The value is in range when min * d <= value <= max * d, compared as whole numbers without
   overflow. A NULL field, or one whose entry states no range, is always in range. */
KPNP_API bool kpnp_reg_in_range_int(const kpnp_reg_name *field, uint64_t enc, uint64_t value, uint64_t divisor);
/* 7.4, REQ-FNAME-024, REQ-FNAME-026, REQ-REG-002: whether a field of form 1 is in the range its registry entry
   states: its binary32 value, the default added, lies from min to max. A value that is not a number is outside
   any stated range; a NULL field, or one whose entry states no range, is always in range. */
KPNP_API bool kpnp_reg_in_range_real(const kpnp_reg_name *field, float value);
/* 7.2, 16: the kind of a registered class name, whatever kind it is declared with, so that a check of a CLASSDEF can
   tell a name the registry does not hold (KPNP_KIND_NONE) from one declared with the wrong kind */
KPNP_API kpnp_class_kind kpnp_reg_class_kind(const char *name);
/* 9.4, REQ-STUFF-002: the stuffed-text word that a command's first word names, compared without regard to the case
   of ASCII letters; NULL when it names none */
KPNP_API const kpnp_reg_name *kpnp_reg_stuff_word_find(kpnp_span word);

/* 7.2, 16, "Recommended field order": the field names of a registered class in the order to declare them. When
   *rest_any_order is set, the class's remaining fields follow in any order. NULL, a count of zero and false for a
   class that has none. count and rest_any_order may be NULL. */
KPNP_API const char *const *kpnp_reg_order(const char *class_name, size_t *count, bool *rest_any_order);

#ifdef __cplusplus
}
#endif

#endif
