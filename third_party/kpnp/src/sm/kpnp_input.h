/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Movement commands (10). Level 2, beside the session that drives it on both sides.

   Server: a cursor over one INPUT body after its serial (the session has read the serial). The head is read at
   begin; each next reads one command, the first from zero and each later one from the command before, which the
   row holds on entry (the row the call before filled, left as it was). Every command of the body is read and
   checked before one is given (kpnp_input_check), and a command is given to the engine as a record that starts
   from zero (kpnp_input_alone), so that it can be read alone.

   Client: the numbering of the commands (from 1, one for each command created, across level changes) and the ring
   of the commands of the current level kept for repeating them, as packed rows of the level's input class
   (codec/kpnp_rowpack.h); and the writer of an INPUT body, which carries the newest command and the two before it
   when they fit (REQ-INPUT-002). */

#ifndef KPNP_INPUT_H
#define KPNP_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/class.h"
#include "kpnp/codec/payload.h"
#include "kpnp/codec/record.h"
#include "kpnp/types.h"

/* 10, REQ-INPUT-002: the commands an INPUT carries when they fit: the newest and the two before it. */
#define KPNP_INPUT_REPEAT 3u

/* ---- server: the cursor ---- */

/* One INPUT body being read: its head and where the walk is. */
typedef struct kpnp_input_cursor {
	kpnp_body_iter it;
	kpnp_snap_num snap;     /* the newest snapshot the client holds complete, or 0 */
	kpnp_cmd_num newest;    /* the newest command the client has created, or 0 */
	uint32_t count;         /* the commands the body carries, numbered newest - count + 1 to newest */
	kpnp_cmd_num next;      /* the number of the command the next read gives */
} kpnp_input_cursor;

/* 10: the head of body (an INPUT after its serial) into c, and the walk set before its first command.
   KPNP_E_SHORT: the body ends inside the head; KPNP_E_RANGE: a count above 32 (REQ-INPUT-009) or above "newest"
   (REQ-INPUT-010); the varint reader's other results as they are. */
kpnp_result kpnp_input_cursor_begin(kpnp_input_cursor *c, kpnp_span body);

/* 10: the next command into row (field_count entries of ctx's input class), *num its number: KPNP_OK, KPNP_EMPTY
   after the last, or the reader's refusal of the body (kpnp_input_next: a head that breaks the rules,
   REQ-INPUT-011; bytes after the last command, REQ-INPUT-012; fewer commands than the count). */
kpnp_result kpnp_input_cursor_next(kpnp_input_cursor *c, const kpnp_rec_ctx *ctx, kpnp_wval *row, kpnp_cmd_num *num);

/* 10: reads the whole body with row as the scratch: KPNP_OK when every command is read and nothing follows the
   last, with c's head set; else the first refusal of begin or next. c's walk is then at the end: begin it again to
   give the commands. */
kpnp_result kpnp_input_check(kpnp_input_cursor *c, kpnp_span body, const kpnp_rec_ctx *ctx, kpnp_wval *row);

/* 10: the command row of the input class cls as a record that starts from zero, into out, *len its size; the
   record writer's refusals (KPNP_E_BUFFER when out is too short, nothing kept). */
kpnp_result kpnp_input_alone(const kpnp_class *cls, const kpnp_wval *row, kpnp_mspan out, size_t *len);

/* ---- client: the numbers, the ring and the writer ---- */

/* The commands of one connection: the newest number given, and the commands of the current level kept, the
   newest last. A ring with no class keeps nothing (before its first level, and before ENTER of a level). */
typedef struct kpnp_input_ring {
	kpnp_cmd_num last;             /* the newest command created; 0 before the first */
	const kpnp_class *cls;         /* the class of the rows kept, or NULL */
	uint8_t *slots;                /* KPNP_INPUT_REPEAT slots of slot bytes */
	size_t slot;
	kpnp_wval *rows;               /* two rows of the class's field_count, for the writer */
	size_t len[KPNP_INPUT_REPEAT]; /* the packed size of each row kept */
	uint32_t head;                 /* the slot of the oldest row kept */
	uint32_t n;                    /* the rows kept: the commands numbered last - n + 1 to last */
} kpnp_input_ring;

/* The bytes kpnp_input_ring_level takes for the class cls, aligned as a kpnp_wval: the slots and the writer's
   rows; SIZE_MAX for a class whose records have no bound (kpnp_class_max_record) or a sum that does not fit. */
size_t kpnp_input_ring_need(const kpnp_class *cls);

/* A level begins: the rows kept are dropped, the numbers go on. With cls and mem (kpnp_input_ring_need(cls) bytes,
   aligned as a kpnp_wval) the ring keeps the commands of that class from now on; with NULL it keeps none. */
void kpnp_input_ring_level(kpnp_input_ring *r, const kpnp_class *cls, void *mem);

/* 10: the number the next command created gets. */
kpnp_cmd_num kpnp_input_ring_next(const kpnp_input_ring *r);

/* 10: the next command is created: it gets kpnp_input_ring_next, and row (of the ring's class), when not NULL, is
   kept as the newest, the oldest kept going when KPNP_INPUT_REPEAT are; with NULL every row kept is dropped, so
   that the rows kept are always the commands just before the next. KPNP_E_RANGE when the numbers have run out, or
   row does not pack (kpnp_rowpack_size); nothing changes then. */
kpnp_result kpnp_input_ring_put(kpnp_input_ring *r, const kpnp_wval *row);

/* 10: the INPUT body after the command row (NULL: none, so a count of 0) is created, as kpnp_input_ring_put would
   create it, without changing r: level, snap, the new command's number as "newest", and the new command after as
   many of the kept commands before it (at most KPNP_INPUT_REPEAT - 1, the newest of them) as out holds.
   KPNP_E_LIMIT when the new command alone does not fit out; KPNP_E_INVALID for a row and a ring with no class;
   the writer's other refusals. */
kpnp_result kpnp_input_write(const kpnp_input_ring *r, kpnp_level_serial level, kpnp_snap_num snap,
	const kpnp_wval *row, kpnp_mspan out, size_t *len);

/* 10, 8.3: an INPUT body that carries no command and creates none: level, snap, and the newest command created as
   "newest" (0 before the first), with a count of 0. The writer's refusals (KPNP_E_BUFFER when out is too short). */
kpnp_result kpnp_input_write_ack(const kpnp_input_ring *r, kpnp_level_serial level, kpnp_snap_num snap,
	kpnp_mspan out, size_t *len);

#endif /* KPNP_INPUT_H */
