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

#ifndef KPNP_CODEC_PAYLOAD_H
#define KPNP_CODEC_PAYLOAD_H

/* 6.5, 8.1, 9.1 to 9.3, 10, 12.3: the bodies that carry records or a level's game traffic: SNAP, EVENT, INPUT,
   CEVENT, LEGACY and GAMEDATA, FILEREQ and FILEDATA. A reader walks a body record by record (begin, then next
   until KPNP_EMPTY); a writer appends to a body in a kpnp_body_writer. A span in a decoded struct points into the
   body that was read. The caller sets the size member of every struct a function fills; the next functions set
   the shape of the record (and, in an INPUT, its start: zero for the first command, the command before for the
   others, whose row the caller leaves as the call before filled it).

   SNAP: snapshot number 0 is KPNP_E_RANGE; part 0's "pf" says it holds the input number, the player record and
   the visibility bytes; then entity records until the body ends; bytes that do not make a whole record are
   KPNP_E_SHORT or KPNP_E_TRAILING (REQ-FRAME-008). kpnp_snap_begin is given the client's "max_parts"
   and a part number at or above it (7.6, 8.4) is KPNP_E_RANGE from the head. The rules across parts (REQ-PART-003
   to REQ-PART-013) belong to the snapshot decoder, not to this codec. EVENT and CEVENT: one rule, records until the
   end; a body with none is valid (REQ-EVENT-007 says it of an EVENT; for a CEVENT the RFC is silent and the walk is
   the same). INPUT: a count over 32 (REQ-INPUT-009) or over newest (REQ-INPUT-010) is KPNP_E_RANGE; bytes after
   the last command are KPNP_E_TRAILING (REQ-INPUT-012). LEGACY and GAMEDATA: the serial and the rest,
   uninterpreted. FILEREQ is a "fixed" body (bytes after the fields are ignored). FILEDATA: data over
   KPNP_FILEDATA_MAX is KPNP_E_RANGE; any status is kept. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/class.h"
#include "kpnp/codec/record.h"
#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 8.1: the head of a SNAP; input and vis belong to part 0. base_back is as sent: 0, or the number less the base's
   number (a difference, not a snapshot number). pf is as sent: twice the part number, plus one for the last part. */
typedef struct kpnp_snap_head {
	uint32_t size;
	uint32_t pad;
	kpnp_level_serial level;
	kpnp_snap_num number;
	kpnp_snap_num base_back;
	kpnp_tick tick;
	uint64_t pf;
	kpnp_cmd_num input;
	kpnp_span vis; /* set by kpnp_snap_player; the writer does not read it (kpnp_snap_write_vis takes the bytes) */
} kpnp_snap_head;

/* 9.1: the head of an EVENT. */
typedef struct kpnp_event_head {
	uint32_t size;
	uint32_t pad;
	kpnp_level_serial level;
	kpnp_tick tick;
} kpnp_event_head;

/* 10: the head of an INPUT. */
typedef struct kpnp_input_head {
	uint32_t size;
	uint32_t pad;
	kpnp_level_serial level;
	kpnp_snap_num snap;
	kpnp_cmd_num newest;
	uint64_t count;
} kpnp_input_head;

/* 9.5: the head of a CEVENT. */
typedef struct kpnp_cevent_head {
	uint32_t size;
	uint32_t pad;
	kpnp_level_serial level;
	kpnp_cmd_num after;
} kpnp_cevent_head;

/* A walk over the records of a SNAP, EVENT, INPUT or CEVENT body. rest is the bytes not yet read. SNAP: prev is the
   entity number of the record before in this part, player_next is 1 until part 0's player record is read. INPUT: left
   is the commands the head counts that are not yet read, read those that are. */
typedef struct kpnp_body_iter {
	uint32_t size;
	uint32_t pad;
	kpnp_span rest;
	kpnp_entity prev;
	uint32_t player_next;
	uint32_t left;
	uint32_t read;
} kpnp_body_iter;

/* A body being written: buf is the room, len the bytes written, prev the entity number of the record before,
   pf_at the offset of the "pf" that kpnp_snap_write_head wrote (0 until it has). shape is the KPNP_SHAPE_* of the
   records the body takes (set by the head writer, 0 before it: KPNP_SHAPE_ENTITY for a SNAP, _EVENT, _COMMAND for an
   INPUT, _CEVENT), and left the commands that the INPUT head counts and are not yet written. */
typedef struct kpnp_body_writer {
	uint32_t size;
	kpnp_entity prev;
	kpnp_mspan buf;
	size_t len;
	size_t pf_at;
	uint32_t shape;
	uint32_t left;
} kpnp_body_writer;

/* 12.3: a FILEREQ. */
typedef struct kpnp_filereq {
	uint32_t size;
	uint32_t pad;
	kpnp_level_serial serial;
	uint64_t entry;
	kpnp_file_off offset;
} kpnp_filereq;

/* 12.3: a FILEDATA. */
typedef struct kpnp_filedata {
	uint32_t size;
	uint32_t pad;
	kpnp_level_serial serial;
	uint64_t entry;
	kpnp_file_off offset;
	uint64_t status;
	kpnp_span data;
} kpnp_filedata;

/* 6.2, 8.3: the number and the base of a SNAP (base_back is as sent). A SNAP whose base_back is not zero and is not
   below the number, or whose base the client does not hold, is discarded without reading further: a fault after the
   base is then no protocol error. KPNP_E_SHORT when body ends before the base, KPNP_E_RANGE for number 0, else
   KPNP_E_INVALID for a null pointer. */
KPNP_API kpnp_result kpnp_snap_base(kpnp_span body, kpnp_snap_num *number, kpnp_snap_num *base_back);
/* 8.1 SNAP: reads the head of body into h and starts the walk in it. The caller sets h->size, it->size and it->pad
   (zero). max_parts is the client's limit (4.5), 1 to KPNP_MAX_PARTS_MAX, else KPNP_E_INVALID; a part number at or
   above it is KPNP_E_RANGE. */
KPNP_API kpnp_result kpnp_snap_begin(kpnp_body_iter *it, kpnp_snap_head *h, kpnp_span body, uint64_t max_parts);
/* 8.1: part 0 only: the input number, the player record and the visibility bytes (h->input, rec and row, h->vis). The
   record is read as kpnp_record_read does (rec->wire and rec->wire_len are in members); a player record without head
   bit 1 in a snapshot whose head has base_back 0 is KPNP_E_RANGE (8.2). */
KPNP_API kpnp_result kpnp_snap_player(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_snap_head *h,
                                      kpnp_record *rec, kpnp_wval *row);
/* 8.2: the next entity record, or KPNP_EMPTY at the end of the body; rec->wire and rec->wire_len as for
   kpnp_record_read. An entity record without head bit 1 starts from what ctx->start_of gives for KPNP_START_BASE:
   nothing (KPNP_EMPTY) in a snapshot with no base. */
KPNP_API kpnp_result kpnp_snap_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row);
/* 9.1 EVENT. The next functions of EVENT, INPUT and CEVENT take rec->wire and rec->wire_len as kpnp_record_read
   does. */
KPNP_API kpnp_result kpnp_event_begin(kpnp_body_iter *it, kpnp_event_head *h, kpnp_span body);
KPNP_API kpnp_result kpnp_event_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row);
/* 10 INPUT: the commands, each from the one before. */
KPNP_API kpnp_result kpnp_input_begin(kpnp_body_iter *it, kpnp_input_head *h, kpnp_span body);
KPNP_API kpnp_result kpnp_input_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row);
/* 9.5 CEVENT. */
KPNP_API kpnp_result kpnp_cevent_begin(kpnp_body_iter *it, kpnp_cevent_head *h, kpnp_span body);
KPNP_API kpnp_result kpnp_cevent_next(kpnp_body_iter *it, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row);

/* Starts a body in buf. The caller sets w->size. */
KPNP_API kpnp_result kpnp_body_writer_init(kpnp_body_writer *w, kpnp_mspan buf);
/* 8.1: the head up to "pf" and, in part 0, "input" (h->input); number 0, or an input other than 0 in a later part, is
   KPNP_E_INVALID. The writer then takes entity records (and, in part 0, the player record and "vis" first). */
KPNP_API kpnp_result kpnp_snap_write_head(kpnp_body_writer *w, const kpnp_snap_head *h);
/* 8.1 part 0: the player record, against start (NULL: zero). */
KPNP_API kpnp_result kpnp_snap_write_player(kpnp_body_writer *w, const kpnp_record *rec, const kpnp_class *cls,
                                            const kpnp_wval *start, const kpnp_wval *row);
KPNP_API kpnp_result kpnp_snap_write_vis(kpnp_body_writer *w, kpnp_span vis);
/* 8.4: sets the last-part bit of the "pf" that kpnp_snap_write_head wrote (at w->pf_at), once the part's records
   are written; the varint keeps its length (bit 0 lies in its first byte). KPNP_E_INVALID when no head was
   written. */
KPNP_API kpnp_result kpnp_snap_mark_last(kpnp_body_writer *w);
KPNP_API kpnp_result kpnp_event_write_head(kpnp_body_writer *w, const kpnp_event_head *h);
KPNP_API kpnp_result kpnp_input_write_head(kpnp_body_writer *w, const kpnp_input_head *h);
KPNP_API kpnp_result kpnp_cevent_write_head(kpnp_body_writer *w, const kpnp_cevent_head *h);
/* One entity record (its step from w->prev), event record, client event record or command record, written against
   start (NULL: the record's own start, as kpnp_record_write has it). The record's shape must be the body's (w->shape):
   anything else, a record before the head, and a command beyond the head's count are KPNP_E_INVALID. Any refusal,
   KPNP_E_BUFFER included, leaves w unchanged. */
KPNP_API kpnp_result kpnp_body_write_record(kpnp_body_writer *w, const kpnp_record *rec, const kpnp_class *cls,
                                            const kpnp_wval *start, const kpnp_wval *row);

/* 6.5: the level serial that begins a level-prefixed body, and the rest of the body, uninterpreted: LEGACY (9.2),
   GAMEDATA (9.3), and the receiver's test of REQ-MSG-002 before it reads on. READY and ENTER (REQ-FRAME-007) are the
   serial alone, with the rest ignored on reading and empty on writing. */
KPNP_API kpnp_result kpnp_serial_body_read(kpnp_span body, kpnp_level_serial *level, kpnp_span *rest);
KPNP_API kpnp_result kpnp_serial_body_write(kpnp_level_serial level, kpnp_span rest, kpnp_mspan out, size_t *len);
/* 12.3 FILEREQ and FILEDATA. */
KPNP_API kpnp_result kpnp_filereq_read(kpnp_span body, kpnp_filereq *m);
KPNP_API kpnp_result kpnp_filereq_write(const kpnp_filereq *m, kpnp_mspan out, size_t *len);
KPNP_API kpnp_result kpnp_filedata_read(kpnp_span body, kpnp_filedata *m);
KPNP_API kpnp_result kpnp_filedata_write(const kpnp_filedata *m, kpnp_mspan out, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_PAYLOAD_H */
