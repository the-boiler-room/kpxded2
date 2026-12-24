/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An endpoint's event bytes (kpnp_endpump.h): the bytes the session's events of a record or a unit carry (a record
   of INPUT, CEVENT or EVENT, a unit of LEGACY or GAMEDATA), which point into a message and die at the session's
   next call. The endpoint copies them here when its sink takes the event and keeps them beside its event ring
   until the caller takes the ring's entry; a record becomes the caller's row only then, in one scratch row, through
   the binding of its class.

   The store is one ring of bytes, filled and emptied in the order of the event ring: each entry gives back its
   bytes when it is taken, the oldest first. A copy never wraps: one that does not fit before the end of the bytes
   starts again at the front, and what it left at the end comes back with the entries before it. The store holds
   twice the bytes of the largest event (kpnp_endevents_largest), so that an empty store always takes one; the
   endpoint takes an event of the session only while kpnp_endevents_room says the largest would fit (back-pressure
   by bytes, beside its ring's by entries). */

#ifndef KPNP_ENDEVENTS_H
#define KPNP_ENDEVENTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "codec/kpnp_bind.h"
#include "conn/kpnp_delivery.h"
#include "kpnp/codec/record.h"
#include "kpnp/types.h"

/* Where one event's bytes lie in the store. */
typedef struct kpnp_endev_ref {
	size_t at;
	size_t n;
} kpnp_endev_ref;

/* The store over bytes the endpoint owns. The live bytes run from head to tail; while wrapped they run from head
   to end and then from the front to tail. */
typedef struct kpnp_endevents {
	uint8_t *buf;
	size_t cap;
	size_t largest;
	size_t head;
	size_t tail;
	size_t end;
	size_t live;    /* the entries holding bytes, zero-length ones included */
	bool wrapped;
} kpnp_endevents;

/* The most bytes one event can carry on a side of these own limits: a record or a unit lies inside one message,
   which is at most the mtu sent directly, and at most max_message in a stream (whose message is put together in a
   buffer of max_message bytes, whatever the window). */
size_t kpnp_endevents_largest(const kpnp_delivery_limits *own);

/* The bytes of the store for that largest event: twice it; SIZE_MAX when that passes what a size_t holds. */
size_t kpnp_endevents_bytes(size_t largest);

/* An empty store over buf, which holds kpnp_endevents_bytes(largest) bytes. */
void kpnp_endevents_init(kpnp_endevents *st, uint8_t *buf, size_t largest);

/* Whether the bytes of any one event fit now. */
bool kpnp_endevents_room(const kpnp_endevents *st);

/* Copies bytes into the store, *r where they lie: true; false, and nothing copied, for more bytes than the largest
   event's or bytes that do not fit now (kpnp_endevents_room said the largest fits). */
bool kpnp_endevents_put(kpnp_endevents *st, kpnp_span bytes, kpnp_endev_ref *r);

/* The bytes of r, valid until r is given back. */
kpnp_span kpnp_endevents_at(const kpnp_endevents *st, kpnp_endev_ref r);

/* Gives back the bytes of r, the oldest entry still held. */
void kpnp_endevents_pop(kpnp_endevents *st, kpnp_endev_ref r);

/* ---- a record into the caller's row ---- */

/* What a record is read with: the classes of its level, the shape it has (KPNP_SHAPE_COMMAND, _CEVENT or _EVENT),
   room for the wire values of a class of KPNP_CLASS_MAX_FIELDS fields, and the scratch row the caller's row is
   written into. */
typedef struct kpnp_endev_conv {
	const kpnp_rec_ctx *ctx;
	uint32_t shape;
	kpnp_wval *wire;
	kpnp_mspan row;
} kpnp_endev_conv;

/* Reads record, which must be one whole record of cv->shape from zero (or, for an event, from its class's default
   row), into cv->wire; its class into *cls. KPNP_E_RANGE for bytes that are not that, or a class ctx does not
   hold; the record reader's other results as they are. */
kpnp_result kpnp_endevents_read(const kpnp_endev_conv *cv, kpnp_span record, kpnp_class_id *cls);

/* The wire values cv->wire into the scratch row through b, whose rows are row_size bytes; *row the bytes written.
   KPNP_E_NOMEM for a scratch row shorter than row_size; kpnp_bind_to_row's results. */
kpnp_result kpnp_endevents_bind(const kpnp_endev_conv *cv, const kpnp_binding *b, size_t row_size, kpnp_span *row);

#endif /* KPNP_ENDEVENTS_H */
