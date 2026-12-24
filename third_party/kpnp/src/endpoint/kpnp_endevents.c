/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An endpoint's event bytes (kpnp_endevents.h): the ring of bytes beside the event ring, and a record turned into
   the caller's row when its event is given. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "endpoint/kpnp_endevents.h"

size_t kpnp_endevents_largest(const kpnp_delivery_limits *own)
{
	uint64_t one = own->max_message > own->mtu ? own->max_message : own->mtu;

	return one > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)one;
}

size_t kpnp_endevents_bytes(size_t largest)
{
	return kpnp_size_mul(2u, largest);
}

void kpnp_endevents_init(kpnp_endevents *st, uint8_t *buf, size_t largest)
{
	memset(st, 0, sizeof *st);
	st->buf = buf;
	st->cap = kpnp_endevents_bytes(largest);
	st->largest = largest;
}

/* Where n bytes would go now, or SIZE_MAX when they do not fit. */
static size_t place(const kpnp_endevents *st, size_t n)
{
	if (st->wrapped) {
		return st->head - st->tail >= n ? st->tail : SIZE_MAX;
	}
	if (st->cap - st->tail >= n) {
		return st->tail;
	}
	return st->head >= n ? 0u : SIZE_MAX; /* again from the front, the end left to the entries before */
}

bool kpnp_endevents_room(const kpnp_endevents *st)
{
	return place(st, st->largest) != SIZE_MAX;
}

bool kpnp_endevents_put(kpnp_endevents *st, kpnp_span bytes, kpnp_endev_ref *r)
{
	size_t at = bytes.n <= st->largest ? place(st, bytes.n) : SIZE_MAX;

	if (at == SIZE_MAX) {
		return false;
	}
	if (!st->wrapped && at != st->tail) {
		st->wrapped = true;
		st->end = st->tail;
	}
	if (bytes.n != 0u) {
		memcpy(st->buf + at, bytes.p, bytes.n);
	}
	r->at = at;
	r->n = bytes.n;
	st->tail = at + bytes.n;
	st->live++;
	return true;
}

kpnp_span kpnp_endevents_at(const kpnp_endevents *st, kpnp_endev_ref r)
{
	return kpnp_span_of(r.n != 0u ? st->buf + r.at : NULL, r.n);
}

void kpnp_endevents_pop(kpnp_endevents *st, kpnp_endev_ref r)
{
	st->live--;
	if (st->live == 0u) {
		st->head = 0u;
		st->tail = 0u;
		st->end = 0u;
		st->wrapped = false;
		return;
	}
	if (st->wrapped && r.at < st->head) {
		st->wrapped = false; /* the first entry after the front: the end went with the ones before it */
	}
	st->head = r.at + r.n;
}

/* ---- a record into the caller's row ---- */

kpnp_result kpnp_endevents_read(const kpnp_endev_conv *cv, kpnp_span record, kpnp_class_id *cls)
{
	kpnp_record rec;
	size_t used = 0u;
	kpnp_result r;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = cv->shape;
	rec.start = KPNP_START_ZERO;
	r = kpnp_record_read(record, cv->ctx, &rec, cv->wire, &used);
	if (r != KPNP_OK) {
		return r;
	}
	if (used != record.n) {
		return KPNP_E_RANGE; /* one record, whole */
	}
	*cls = rec.class_id;
	return KPNP_OK;
}

kpnp_result kpnp_endevents_bind(const kpnp_endev_conv *cv, const kpnp_binding *b, size_t row_size, kpnp_span *row)
{
	uint8_t none = 0u; /* a row of no bytes: the binding holds no member, and writes nothing */
	kpnp_result r;

	if (row_size > cv->row.n) {
		return KPNP_E_NOMEM;
	}
	r = kpnp_bind_to_row(b, cv->wire, row_size != 0u ? cv->row.p : &none);
	if (r == KPNP_OK) {
		*row = kpnp_span_of(row_size != 0u ? cv->row.p : NULL, row_size);
	}
	return r;
}
