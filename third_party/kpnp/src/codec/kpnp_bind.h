/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bindings over compiled classes: where the fields of a class live in the caller's rows (kpnp_field_bind of
   kpnp/kpnp.h), judged against the class when it is declared, and the conversions between a wire row and a caller's
   row. Level 1: the endpoints expand their kpnp_field_bind arrays into elements, one for each member, and give them
   here. Private to the library. */

#ifndef KPNP_BIND_H
#define KPNP_BIND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/class.h"

/* One member of the caller's row: an element of an array counts as one, named as the endpoint names it. ctype is a
   KPNP_CT_* value; scale is the divisor or the bits an integer member holds its field at (0 for a member of another
   C type); capacity is the room behind the length of a BYTES member (0 for another C type). */
typedef struct kpnp_bind_elem {
	uint32_t ctype;
	uint64_t scale;
	size_t offset;
	size_t capacity;
	kpnp_name name;
} kpnp_bind_elem;

/* The members of one class's binding and the context it is judged in. max_entities is what a client keeps (0: not
   known, not judged); client is true for a client or a demo player, false for a server. */
typedef struct kpnp_bind_src {
	const kpnp_bind_elem *elems;
	size_t count;
	size_t row_size;
	uint64_t max_entities;
	bool client;
} kpnp_bind_src;

/* A class bound to a row: opaque, owned by the arena it was compiled into, which must outlive it (as the class). */
typedef struct kpnp_binding kpnp_binding;

/* Judges each field of the class that has a member of its name against that member, and compiles the binding.
   A field with no member is not held; a member that no field names is not used; a field of an encoding this
   document does not define is not judged and not held (7.3).
   KPNP_E_INVALID: a NULL argument, more than KPNP_CLASS_MAX_FIELDS members, a C type that is not KPNP_CT_*, a scale
   on a member that is not an integer, a BYTES member with no room, a member that does not lie in row_size, two
   members of one name, or two that share a byte. KPNP_E_NOMEM: the arena.
   KPNP_E_CANNOT_HOLD (the kpnp/kpnp.h rules, "Narrow members" and the pairings among them): a field that is exact
   and held at another scale or in a float member; an angle in an integer member of fewer than its scale in bits or
   of no scale, or in KPNP_CT_F32; a form 1 field in a BYTES member and a form 0 one likewise; an index field whose
   table's entries - 1 does not fit its member, an entity field of a client whose max_entities - 1 does not,
   either of them in a member that is not an integer of scale 0; a registered range that its member, at its scale,
   does not hold; a form 2 field whose greatest length is above the capacity, or in another member than BYTES.
   Nothing is allocated in the arena on a failure. */
kpnp_result kpnp_bind_compile(const kpnp_class *c, const kpnp_bind_src *src, kpnp_arena *a,
                              const kpnp_binding **out);

/* Whether the binding holds field i of its class: false for a field no member names, one it does not judge (7.3),
   an i at or past the class's field count, and a NULL binding. */
bool kpnp_binding_holds(const kpnp_binding *b, size_t i);

/* A wire row into the caller's row, for each field the binding holds (fields it does not hold are not read, and the
   row's bytes of them are not touched). wire has an entry for every field of the class. KPNP_E_CANNOT_HOLD: a
   value that does not fit its member, converted by the scales (7.4 closes the values that are protocol errors, and
   this is not one: the value is never truncated); the row is then unspecified. Float members (kpnp_conv.h) give
   the results that header names. */
kpnp_result kpnp_bind_to_row(const kpnp_binding *b, const kpnp_wval *wire, void *row);

/* The caller's row into a wire row, for each field the binding holds (the entries of the others are not touched).
   An angle is given as 0 to 2^bits - 1. This is the one judge of a value that no client could be sent, whoever
   gives the row (a tick, a player row, an event, a baseline): KPNP_E_RANGE for a value that is not finite, whose
   integer does not fit the field's 64 bits (an unsigned field: a negative value too), an index (other than 0) at or
   beyond its table's entries, a value outside the range the registry states for its field (7.4, as the record
   writer judges it), or a length behind a BYTES member above its room or above the field's greatest length. An
   entity number at or above a client's max_entities is that client's, and is judged when its record is written.
   The wire row is then unspecified. A BYTES value's span points into the row. */
kpnp_result kpnp_bind_from_row(const kpnp_binding *b, const void *row, kpnp_wval *wire);

#endif /* KPNP_BIND_H */
