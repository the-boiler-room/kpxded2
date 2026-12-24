/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The packed row: one row of a class's wire values (a row of kpnp_wval, kpnp/codec/class.h) laid out in bytes that
   a store can keep and compare. Level 1, beside the class it lays out: the server's tick store, the client's
   snapshot rows and the baselines pack rows the same way.

   The layout. A fixed part, one slot per field in field order: 8 bytes for a form 0 value (its 64 bits), 4 for a
   form 1 value (its 32 bits), and 8 for a form 2 value (the offset of its bytes from the start of the row and their
   length, 4 bytes each); then the bytes of the form 2 values, in field order, with nothing between them; then zero
   bytes up to a multiple of KPNP_ROWPACK_ALIGN. Numbers are in the host's byte order: a packed row never leaves the
   process. The field "event" of an entity class (16: it is not state, kpnp_lfield.stateless) has no slot: a row
   keeps state, and the newest event is kept beside it by whoever needs it.

   Canonical: two rows whose values are equal, field by field, pack to equal bytes, whatever their spans point at
   and whatever the member a form does not use holds (v of a form 2 value, the bytes of a form 0 or 1 value, the
   high half of v for form 1); so "unchanged" is one comparison of bytes and never a decode. Unpacking gives each
   value with the member its form does not use zero, so a row of such values packs, unpacks and packs again to the
   same bytes. */

#ifndef KPNP_ROWPACK_H
#define KPNP_ROWPACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "codec/kpnp_layout.h"

#define KPNP_ROWPACK_ALIGN 8u        /* a packed row's size is a multiple of this */
#define KPNP_ROWPACK_NONE SIZE_MAX   /* the slot of a field that has none */

/* Field i of the class has a slot: false for the field kept out ("event") and for an i at or past the field count. */
bool kpnp_rowpack_has_slot(const kpnp_class *c, size_t i);

/* The index of the field kept out of the packed row (16: "event" of an entity class), or KPNP_ROWPACK_NONE. */
size_t kpnp_rowpack_kept_out(const kpnp_class *c);

/* The offset of field i's slot in the packed row, or KPNP_ROWPACK_NONE when it has none. O(field count). */
size_t kpnp_rowpack_offset(const kpnp_class *c, size_t i);

/* The bytes of the fixed part (every slot). A row's packed size is this, plus its form 2 values' bytes, rounded up
   to KPNP_ROWPACK_ALIGN. */
size_t kpnp_rowpack_fixed(const kpnp_class *c);

/* The packed size of row (a row of the class's wire values): KPNP_E_INVALID for a NULL argument or a form 2 value
   with bytes and no pointer; KPNP_E_RANGE for a form 2 value of 2^32 bytes or more, or a row whose size passes
   the largest 32-bit offset. */
kpnp_result kpnp_rowpack_size(const kpnp_class *c, const kpnp_wval *row, size_t *out);

/* Writes row into out, whose length is the size kpnp_rowpack_size gave for it with KPNP_OK: for a caller that has
   sized the row already. */
void kpnp_rowpack_write(const kpnp_class *c, const kpnp_wval *row, kpnp_mspan out);

/* Packs row into out, *len its size (kpnp_rowpack_size). KPNP_E_BUFFER when out is shorter: nothing is written.
   The other results are those of kpnp_rowpack_size. Bytes of out past *len are not touched. */
kpnp_result kpnp_rowpack_pack(const kpnp_class *c, const kpnp_wval *row, kpnp_mspan out, size_t *len);

/* The values of a packed row of the class into row (an entry for each field): spans point into packed, which must
   outlive their use. The field kept out is given as it starts a record (kpnp_lfield_start, no bytes).
   KPNP_E_INVALID: a NULL argument, or packed is not a row of this class (shorter than its fixed part, or a form 2
   value that lies outside it); row is then unspecified. */
kpnp_result kpnp_rowpack_unpack(const kpnp_class *c, kpnp_span packed, kpnp_wval *row);

/* Whether two packed rows are the same bytes (rows of one class: equal values, by the canonical rule). */
bool kpnp_rowpack_equal(kpnp_span a, kpnp_span b);

#endif /* KPNP_ROWPACK_H */
