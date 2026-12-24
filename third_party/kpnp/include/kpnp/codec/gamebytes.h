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

#ifndef KPNP_CODEC_GAMEBYTES_H
#define KPNP_CODEC_GAMEBYTES_H

/* 9.3, 9.4: the game's bytes. The items of a GAMEDATA body (9.3), and the stuffed text of protocol 32 (message 13)
   that a KPNP connection carries as game bytes, split into the commands it holds (9.4).

   The input contract of the splitter: text is the string of ONE protocol 32 stuffed-text message exactly as the
   engine's protocol 32 reader returns it, without its terminating zero byte. The engine finds the message boundary,
   not the library. The splitter never joins text across two messages: a command cut in two by the message boundary
   is two fragments, and each is classified alone. It never runs anything; it only classifies.

   The splitter (9.4, 16). Commands end at a line feed, at a ";" whose command before it holds an even number of
   double quotes, and at the end of the text; a carriage return does not end one (REQ-STUFF-010 to REQ-STUFF-013).
   Words are split by kpnp_split_begin and kpnp_split_next (REQ-STUFF-014, REQ-STUFF-015). A command with no word is
   not returned (REQ-STUFF-017). The first word is compared, ASCII case blind, with the registry's stuffed-text
   words (kpnp_reg_stuff_word_find, REQ-STUFF-018); kpnp_stuffed_cmd.command is that first word as the split gives
   it. "play": arg is the command's bytes after the first word, the separators before it removed; the caller splits it
   with kpnp_split_begin and kpnp_split_next and passes each word to kpnp_stuffed_sound (REQ-REG-005 to REQ-REG-007). "cmd": arg is the same bytes, quotes
   kept (REQ-REG-008, REQ-REG-010), empty when there is no further word (REQ-REG-009); a text longer than 1023
   bytes makes the command KPNP_STUFF_DISCARDED (REQ-REG-012); any other text is KPNP_STUFF_CMD with that text,
   whatever its words (REQ-REG-011). "disconnect": arg is empty (REQ-REG-003). Any other first word is
   KPNP_STUFF_DISCARDED, arg the whole command (REQ-STUFF-002, REQ-STUFF-005). */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The class of one command (kpnp_stuffed_cmd.action). */
enum { KPNP_STUFF_PLAY = 1, KPNP_STUFF_CMD = 2, KPNP_STUFF_DISCONNECT = 3, KPNP_STUFF_DISCARDED = 4 };

/* A walk over the commands of one stuffed-text message: rest is the text not yet split. The walk has the same
   form as kpnp_frame_iter's. */
typedef struct kpnp_stuffed_iter {
	uint32_t size;
	uint32_t pad;
	kpnp_span rest;
} kpnp_stuffed_iter;

/* One command: its class, its first word and the rest. */
typedef struct kpnp_stuffed_cmd {
	uint32_t size;
	uint32_t action;
	kpnp_span command;
	kpnp_span arg;
} kpnp_stuffed_cmd;

/* Starts a walk over the text of one message (see the contract above). The caller sets it->size and it->pad
   (zero); begin checks them as every function checks a struct, and sets rest. */
KPNP_API kpnp_result kpnp_stuffed_begin(kpnp_stuffed_iter *it, kpnp_span text);
/* The next command, or KPNP_EMPTY at the end. The caller sets out->size. */
KPNP_API kpnp_result kpnp_stuffed_next(kpnp_stuffed_iter *it, kpnp_stuffed_cmd *out);
/* 16 "play": the sound name word with ".wav" added when it holds no "."; KPNP_E_MALFORMED for an empty word, a word
   that ends with "/" (REQ-REG-014), and a result that the checks of 12.5 refuse. */
KPNP_API kpnp_result kpnp_stuffed_sound(kpnp_span word, kpnp_path *out);

/* ---- 9.2, 9.3: the first byte of a game unit ---- */

/* What the server's test of a game unit's first byte finds (the *verdict of kpnp_legacy_unit_test and
   kpnp_gamedata_unit_test): the unit is sent; the connection is closed with reason 0 (the number 9) or with reason 6
   (the number 10); the unit is never sent. */
enum { KPNP_UNIT_SEND = 1, KPNP_UNIT_CLOSE_FINISHED = 2, KPNP_UNIT_CLOSE_RESTART = 3, KPNP_UNIT_NEVER = 4 };

/* 9.2: the server's test of a unit's first byte: a number LEGACY lists is KPNP_UNIT_SEND, 9 is
   KPNP_UNIT_CLOSE_FINISHED, 10 is KPNP_UNIT_CLOSE_RESTART, any other is KPNP_UNIT_NEVER (REQ-LEGACY-001). An empty
   unit, a send call with no byte, makes no unit: KPNP_OK with KPNP_UNIT_NEVER. */
KPNP_API kpnp_result kpnp_legacy_unit_test(kpnp_span unit, uint32_t *verdict);
/* 9.3: the same test on a GAMEDATA unit's first item: an item of kind 1, 2 or 3 whose number is the low eight bits of
   the integer it holds. A unit with no item, or whose first byte is any other kind (zero and kinds above 3 included),
   is KPNP_UNIT_NEVER with KPNP_OK, whatever follows. A first item of kind 1 to 3 that kpnp_gamedata_read refuses
   gives that result. */
KPNP_API kpnp_result kpnp_gamedata_unit_test(kpnp_span items, uint32_t *verdict);

/* ---- 9.3: the items of a GAMEDATA body ----
   An item is one byte that names the write call of the game interface, then the value the module passed. The
   engine reads a GAMEDATA body with its protocol 32 message reader, taking one item wherever that reader takes one
   value, and writes one item for each write call of the module; the layouts of the messages are the engine's. */

/* 9.3: the item kinds (kpnp_gamedata_item.kind), the numbers of the table, each with its write call. */
/* BEGIN generated by tools/gen_registry.py from the registry data; do not edit */
enum {
	KPNP_GD_BYTE = 1,      /* char, byte */
	KPNP_GD_SHORT = 2,     /* short */
	KPNP_GD_LONG = 3,      /* long */
	KPNP_GD_FLOAT = 4,     /* float */
	KPNP_GD_STRING = 5,    /* string */
	KPNP_GD_POSITION = 6,  /* position */
	KPNP_GD_DIRECTION = 7, /* direction */
	KPNP_GD_ANGLE = 8      /* angle */
};
/* END generated by tools/gen_registry.py */

/* One item. Only the members of its kind carry a value:
     num   BYTE, SHORT and LONG: the integer passed; DIRECTION and ANGLE: the byte protocol 32 codes, 0 to 255;
     f32   FLOAT: the bits of the binary32 value;
     text  STRING: the bytes, without the zero byte that ends them on the wire;
     pos   POSITION: each coordinate in eighths of a unit.
   The reader sets the other members to zero, and the writer refuses an item whose other members, pad included,
   are not zero (KPNP_E_INVALID). text points into the bytes that were read. */
typedef struct kpnp_gamedata_item {
	uint32_t size;
	uint32_t kind;
	int64_t num;
	int64_t pos[3];
	kpnp_span text;
	uint32_t f32;
	uint32_t pad;
} kpnp_gamedata_item;

/* 9.3: reads the item at the start of in; *used is the bytes it took. A kind this document does not define, or a
   varint or zigzag value that is not in the one accepted form (6.1), is KPNP_E_MALFORMED; an in that ends inside the
   item is KPNP_E_SHORT, and so is a string with no zero byte before the end of in. The caller sets item->size. */
KPNP_API kpnp_result kpnp_gamedata_read(kpnp_span in, kpnp_gamedata_item *item, size_t *used);
/* 9.3: writes one item at the start of out; *len is the bytes written. A kind outside 1 to 8, a num outside 0 to 255
   for DIRECTION or ANGLE, a string that holds a zero byte, or a member set that the kind does not use is
   KPNP_E_INVALID; an out too small is KPNP_E_BUFFER, with nothing written. */
KPNP_API kpnp_result kpnp_gamedata_write(const kpnp_gamedata_item *item, kpnp_mspan out, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_GAMEBYTES_H */
