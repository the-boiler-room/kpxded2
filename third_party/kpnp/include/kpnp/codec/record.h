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

#ifndef KPNP_CODEC_RECORD_H
#define KPNP_CODEC_RECORD_H

/* 8.2, 8.3, 8.5, 9.1, 9.5, 10: the records of a snapshot, an event, a client event and a movement command, as a
   head (a bit string) and the values of the fields it names.

   Starts. A record's values are written against a start row: zero (a client event, the first command, a record with
   an even "ref", a baseline); the entity's record in the base (an entity record with no "ref", the player record
   with no "ref"); the entity's baseline (an odd "ref"); the previous command (the later commands of one INPUT); and,
   for an event, the class's default row, in which every field holds its registered default (7.4: "the field has its
   default when it is absent"; form 0 as default * divisor modulo 2^64, form 1 as the binary32 bits of the default)
   and zero where none is registered. One field is not state (16): the registered field "event" of an entity class
   starts from zero in every record, whatever the start row holds; the reader, kpnp_record_write, kpnp_record_diff
   and kpnp_record_sent take it so from any start row given to them. The reader copies the start into the row and
   then applies the fields present; a field whose head bit is clear keeps its start. In an event, a field that is present takes the start as the base
   of the sum (7.4: "default plus the value sent"). The functions of this header read and write only the entries
   0 to field_count - 1 of the row of the record's class. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/class.h"
#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* kpnp_record.shape: which record. */
enum {
	KPNP_SHAPE_ENTITY = 1,
	KPNP_SHAPE_PLAYER = 2,
	KPNP_SHAPE_EVENT = 3,
	KPNP_SHAPE_CEVENT = 4,
	KPNP_SHAPE_COMMAND = 5,
	KPNP_SHAPE_BASELINE = 6
};

/* kpnp_record.start: the row a record is applied to. KPNP_START_DEFAULT is an event's default row. */
enum {
	KPNP_START_ZERO = 1,
	KPNP_START_BASE = 2,
	KPNP_START_BASELINE = 3,
	KPNP_START_PREVIOUS = 4,
	KPNP_START_DEFAULT = 5
};

/* One record without its values (the values are a row of kpnp_wval beside it). */
typedef struct kpnp_record {
	uint32_t size;
	uint32_t shape; /* KPNP_SHAPE_*: in, for the reader and the writer */
	uint64_t step; /* entity: the step as sent */
	uint64_t ref; /* entity, player: "ref"; event: "cmd"; meaningful with head bit 1 */
	kpnp_bits head;
	kpnp_entity entity; /* entity: in, the number of the record before in the part (0 for the first); out, this
	                       record's. baseline: the entity */
	kpnp_class_id class_id; /* the record's class */
	uint32_t start; /* KPNP_START_*. command: in, KPNP_START_ZERO for the first and KPNP_START_PREVIOUS after (the
	                   row then holds the previous command); the other shapes: out */
	uint32_t pad;
	kpnp_wval *wire; /* in, for the readers (the caller sets it, NULL for none): room for wire_len values, at least the
	                    class's field_count (else KPNP_E_INVALID), in which a reader puts, for each field whose head
	                    bit is set, what the wire carried: the difference of an angle as it came, not reduced, a
	                    binary32 as its bits, a number that is not finite included. A writer does not read it */
	size_t wire_len; /* in: the entries of wire; 0 when wire is NULL */
} kpnp_record;

/* What reading records needs to know. class_of and start_of are required (an answer of "none" is a function that
   always gives it); the library calls them during the call only. */
typedef struct kpnp_rec_ctx {
	uint32_t size;
	uint32_t pad;
	uint64_t max_entities; /* the client's limit (REQ-FORM-002, REQ-LIMIT-007) */
	void *user;
	/* The class declared with number id; NULL when there is none. */
	const kpnp_class *(*class_of)(void *user, kpnp_class_id id);
	/* The start of a record: with KPNP_START_BASE, the class and row the base holds for entity e (e 0 is the
	   player record); with KPNP_START_BASELINE, the baseline of e of class want. KPNP_OK with *cls and *row set (the
	   row valid until the next call), or KPNP_EMPTY when there is none. */
	kpnp_result (*start_of)(void *user, uint32_t start, kpnp_entity e, kpnp_class_id want, kpnp_class_id *cls,
	                        const kpnp_wval **row);
	const kpnp_class *input_class; /* the class of kind 4, or NULL */
} kpnp_rec_ctx;
/* start_of with KPNP_START_BASE answers what the base the client holds has for the entity (or, with e 0, the player).
   A snapshot whose head says it has no base (base_back 0) holds nothing: the callback answers KPNP_EMPTY for every
   entity, which makes an entity record without head bit 1 an error (8.2). */

/* Reads one record of rec->shape at the start of in; *used is the bytes it took. row receives the values (it holds
   at least the class's field_count entries; KPNP_CLASS_MAX_FIELDS when the caller does not know it). An event starts
   from its class's default row (KPNP_START_DEFAULT). The caller sets rec->size, rec->shape, rec->wire and
   rec->wire_len (NULL and 0 when it does not want the wire's values) and, for a command or an entity record, the
   other members marked "in". On any result but KPNP_OK, *used is 0 and rec and row (a command's
   previous row included) are unspecified. */
KPNP_API kpnp_result kpnp_record_read(kpnp_span in, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row,
                                      size_t *used);
/* Writes one record of the class cls (rec->class_id is not read; a removal needs no class). start, here and in the
   two functions below, has one meaning: NULL is the record's own start row by its shape and class, zero or for an
   event (class kind 3) the class's default row; a record that starts from a base, a baseline or the previous
   command passes that row, and a NULL start for it is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_record_write(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                                       const kpnp_wval *row, kpnp_mspan out, size_t *len);
/* The row a record that was read (or is to be written) as rec starts from, for diff, sent and write: with
   KPNP_START_BASE and KPNP_START_BASELINE what ctx->start_of holds (valid until its next call; KPNP_E_RANGE when it
   holds none, any other result of the callback as it is), with KPNP_START_PREVIOUS the row `previous` (required), and
   with KPNP_START_ZERO and KPNP_START_DEFAULT NULL, which the functions here take as zero and as an event's default
   row. The row is the one held, its "event" included; the functions here restart that field (16). rec->start must be one of KPNP_START_*; *row is NULL on any result but KPNP_OK. */
KPNP_API kpnp_result kpnp_record_start_row(const kpnp_rec_ctx *ctx, const kpnp_record *rec, const kpnp_wval *previous,
                                           const kpnp_wval **row);
/* The head bits of the fields where row differs from start (a field of form 2 by its bytes). rec gives the shape,
   and so the start when start is NULL. */
KPNP_API kpnp_result kpnp_record_diff(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                                      const kpnp_wval *row, kpnp_bits *head);
/* What a writer sends for each present field: encodings 2 and 3 as their difference, an event default removed (what
   a reader received is in rec->wire, which this function does not read). Every entry 0 to field_count - 1 of sent is
   filled: a field that is absent gets what would be sent for it. */
KPNP_API kpnp_result kpnp_record_sent(const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                                      const kpnp_wval *row, kpnp_wval *sent);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_RECORD_H */
