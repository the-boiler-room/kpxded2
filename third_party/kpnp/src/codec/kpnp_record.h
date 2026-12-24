/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One record of a snapshot, an event, a client event, a command or a baseline, read from a reader and written to a
   writer (RFC 8.2, 8.5, 9.1, 9.5, 10). Private to the library: the public functions of kpnp/codec/record.h wrap
   these two, and the payload codec calls them for the records inside its bodies (a BASELINE body is one record and
   goes through the public functions). The public
   header says what a record is and what a start is; this one adds what a codec reading a body needs.

   Reading. rec gives the shape (and, for a command, its start; for an entity record, the number of the record
   before it in the part); on a return of KPNP_OK rec and the entries 0 to field_count - 1 of row are filled. On any
   other return rec and row are not to be used. The results:
     KPNP_E_SHORT, KPNP_E_MALFORMED  from the reader (a varint, a head or a text);
     KPNP_E_RANGE                    every protocol error of the record itself: a head that breaks the rules of
                                     the shape, a class that is not declared or not of the shape's kind, a "ref"
                                     that names a baseline or a base record the client does not hold, a step of
                                     zero, an entity number at or above max_entities or past 2^32 - 1, a value
                                     outside its field's range.
   A removal (an entity record whose head is bit 0 alone) leaves row alone, gives class_id 0 and start
   KPNP_START_BASE.

   Writing. The head written is rec->head, with the bits the shape allows; a field is written when its bit is set,
   from row against start. On any refusal the writer is as it was, but for its error: nothing of the record is
   kept. KPNP_E_INVALID is what a record cannot say: a class of another kind than the shape's, a head bit beyond
   the fields, a head that breaks the rules of the shape, an entity record with a step of zero, a "ref" that names
   another class than cls (or an odd one in a player record), a baseline of entity 0, a NULL start for a record that
   starts from the base's row, a baseline or the command before, and a value its field cannot send; KPNP_E_BUFFER is
   a record that does not fit. A removal needs no class (cls may be NULL). */

#ifndef KPNP_RECORD_H
#define KPNP_RECORD_H

#include "base/kpnp_bytes.h"
#include "codec/kpnp_layout.h"
#include "kpnp/codec/record.h"

/* The head's bits 0 and 1 (a removal; a "ref" follows); field f is bit KPNP_REC_BIT_FIRST_FIELD + f. */
#define KPNP_REC_BIT_REMOVE 0u
#define KPNP_REC_BIT_REF 1u
#define KPNP_REC_BIT_FIRST_FIELD 2u

/* Reads one record at the reader's position. */
kpnp_result kpnp_rec_read(kpnp_reader *r, const kpnp_rec_ctx *ctx, kpnp_record *rec, kpnp_wval *row);

/* The row a record read as rec starts from: for KPNP_START_BASE and KPNP_START_BASELINE what ctx->start_of holds
   (valid until its next call; KPNP_E_RANGE when it holds none, any other result of the callback as it is), for
   KPNP_START_PREVIOUS the row `previous`, and NULL for the others (zero, or an event's default row, which a writer
   takes from a NULL start). It is the row to give kpnp_rec_write, kpnp_record_write, _diff and _sent. */
kpnp_result kpnp_rec_start_row(const kpnp_rec_ctx *ctx, const kpnp_record *rec, const kpnp_wval *previous,
                               const kpnp_wval **row);

/* Writes one record. start NULL is the record's own start row (zero, or the default row of an event class). */
void kpnp_rec_write(kpnp_writer *w, const kpnp_record *rec, const kpnp_class *cls, const kpnp_wval *start,
                    const kpnp_wval *row);

#endif /* KPNP_RECORD_H */
