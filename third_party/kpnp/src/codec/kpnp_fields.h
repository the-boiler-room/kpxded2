/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One value of one field, read and written by form and encoding against its start (RFC 7.3, 7.4). Private to the
   library: the records, the declarations and the tools read and write a field's value through these four functions.

   The start. A field's start is the value it takes when nothing is sent: zero, the entity's value in a base, the
   previous command's value, or, in an event class, the field's registered default (kpnp_lfield_start; a record of
   an event class is given the default row, kpnp_class_start_row, as its start). The start is added to what is sent
   for the encodings that send a difference (form 0 encodings 2 and 3), and for every form 0 and form 1 field that
   has a registered default (7.4: the default plus the value sent); in every other case what is sent replaces the
   start. A start of NULL in the writing functions is the field's own start, kpnp_lfield_start. */

#ifndef KPNP_FIELDS_H
#define KPNP_FIELDS_H

#include <stdbool.h>
#include <stdint.h>

#include "base/kpnp_bytes.h"
#include "codec/kpnp_layout.h"
#include "kpnp/codec/class.h"

/* 7.3, 7.4: reads one value of field f. On entry val holds the start; on a return of KPNP_OK it holds the value, in
   this order: (1) the value is decoded; (2) a form 1 value that is not a finite number, in a field the registry
   types real or angle and that is not exact, becomes +0 (an exact field hands it on); (3) the start is added as
   above; (4) a value outside the range the registry states for the field is refused. On any other return val is
   not changed.
     KPNP_E_RANGE      an index at or past the table's entries; an entity number at or above max_entities (the
                       value 0 is "none" in both); a value outside a registered range; a form 2 value of encoding
                       0 or 1 longer than the param (found before its bytes are looked for; the reader is left as
                       it was);
     KPNP_E_MALFORMED  a zero byte in a form 2 text (encoding 1), and a varint that is not in its one form;
     KPNP_E_SHORT      the input ends inside the value;
     KPNP_E_INVALID    a form over 2 (a class compiled by the library has none).
   A field of an encoding this document does not define (f->known false, any form) is stepped over by its form
   (form 0 as a varint, form 1 as four bytes, form 2 as a run) without being stored (Section 15): nothing is
   checked, and on a return of KPNP_OK val still holds the start. The record API has no per-field way to say
   "not stored": kpnp_record_sent still fills the entry from the row (the start), and a caller that reports the row or
   what was sent leaves out a field whose encoding the registry does not define (kpnp_reg_encoding_find). A known form 2
   value's bytes point into the reader's input. After a refusal for its value (RANGE) the reader holds no error;
   after SHORT or MALFORMED it holds that error, as after any read. */
kpnp_result kpnp_field_read(kpnp_reader *r, const kpnp_lfield *f, uint64_t max_entities, kpnp_wval *val,
                            kpnp_wval *wire);
/* wire is NULL, or receives, on KPNP_OK for a field of a known encoding, what the wire carried before any rule of the
   RFC reads it: form 0 the integer sent (a two's complement number for the signed encodings; for encoding 3 the
   difference as it came, not reduced to the half turn), form 1 the 32 bits (a number that is not finite included,
   which val reads as zero in a registered real field), form 2 the bytes. */

/* 7.3, 7.4: writes the value val of field f against start, in the fewest bytes: the difference for the encodings
   that send one. The writer's error is KPNP_E_INVALID, and nothing is written, for a form 2 value of encoding 0 or
   1 longer than the param, a zero byte in a text, a value outside a registered range, a non-finite form 1 value
   in a field with a registered range, and a form 1 value that no binary32 sent against this start reads as (a
   default added to a sent number is rounded, and a non-finite number sent in a registered real or angle field is
   read as zero). It does not check encodings 4 and 5 (the limits are the server's). */
void kpnp_field_write(kpnp_writer *w, const kpnp_lfield *f, const kpnp_wval *start, const kpnp_wval *val);

/* 7.3, 7.4: what is sent for val against start, as kpnp_field_read takes it: form 0 holds the integer of the
   encoding (an unsigned number for encodings 0, 4 and 5, a two's complement number for encodings 1, 2 and 3, the
   difference reduced to the half turn either side for encoding 3), form 1 the bits of the binary32 that reads as
   val (the plain difference when none does), form 2 the bytes. A field that sends no difference gives val. */
kpnp_wval kpnp_field_sent(const kpnp_lfield *f, const kpnp_wval *start, const kpnp_wval *val);

/* Whether a and b are one value of the field: form 0 the same integer (the same angle for encoding 3), form 1 the
   same 32 bits (so -0 and +0 differ, and a NaN equals itself), form 2 the same bytes. */
bool kpnp_field_equal(const kpnp_lfield *f, const kpnp_wval *a, const kpnp_wval *b);

#endif /* KPNP_FIELDS_H */
