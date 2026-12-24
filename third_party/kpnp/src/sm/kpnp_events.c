/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Events and client events (kpnp_events.h): joining, cursors, the client's window and the server's allowance. */

#include "sm/kpnp_events.h"

#include <string.h>

#include "base/kpnp_bytes.h"
#include "codec/kpnp_layout.h"
#include "kpnp/codec/prim.h"

_Static_assert(KPNP_EVENTS_BUCKET_US * (KPNP_EVENTS_BUCKETS - 1u) == KPNP_EVENTS_SECOND_US,
	"a second's buckets and the one its start falls in");

static uint64_t u64_add_sat(uint64_t a, uint64_t b)
{
	return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static uint64_t u64_mul_sat(uint64_t a, uint64_t b)
{
	return b != 0u && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}

/* ---- joining ---- */

kpnp_events_place kpnp_events_place_of(const kpnp_events_body *b, kpnp_tick tick, size_t head, size_t rec,
	size_t cap)
{
	if (b->len != 0u && kpnp_tick_eq(b->tick, tick) && b->len <= cap && rec <= cap - b->len) {
		return KPNP_EVENTS_JOIN;
	}
	return kpnp_fits_room(head, rec, cap) ? KPNP_EVENTS_NEW : KPNP_EVENTS_ALONE;
}

/* Two varints, the serial and v, into out. */
static kpnp_result two_varints(uint64_t a, uint64_t v, kpnp_mspan out, size_t *len)
{
	size_t n = 0u;
	size_t m = 0u;
	kpnp_result r = kpnp_varint_encode(a, out, &n);

	if (r == KPNP_OK) {
		r = kpnp_varint_encode(v, kpnp_mspan_of(out.p + n, out.n - n), &m);
	}
	*len = r == KPNP_OK ? n + m : 0u;
	return r;
}

kpnp_result kpnp_events_head(kpnp_level_serial serial, kpnp_tick tick, kpnp_mspan out, size_t *len)
{
	return two_varints(serial.v, tick.v, out, len);
}

kpnp_result kpnp_events_chead(kpnp_level_serial serial, kpnp_cmd_num after, kpnp_mspan out, size_t *len)
{
	return two_varints(serial.v, after.v, out, len);
}

kpnp_result kpnp_events_record(const kpnp_class *cls, const kpnp_wval *row, kpnp_cmd_num cmd, kpnp_mspan out,
	size_t *len)
{
	kpnp_classdef d;
	kpnp_record rec;
	kpnp_result r;

	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	r = kpnp_class_info(cls, &d);
	if (r != KPNP_OK) {
		return r;
	}
	if (d.kind != KPNP_KIND_EVENT && (d.kind != KPNP_KIND_CLIENT_EVENT || !kpnp_cmd_num_is_none(cmd))) {
		return KPNP_E_INVALID;
	}
	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = d.kind == KPNP_KIND_EVENT ? KPNP_SHAPE_EVENT : KPNP_SHAPE_CEVENT;
	rec.class_id = d.id;
	r = kpnp_record_diff(&rec, cls, NULL, row, &rec.head);
	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_cmd_num_is_none(cmd)) {
		kpnp_bits_set(&rec.head, 1u); /* 9.1: "cmd" follows */
		rec.ref = cmd.v;
	}
	return kpnp_record_write(&rec, cls, NULL, row, out, len);
}

bool kpnp_events_refs_ok(const kpnp_class *cls, const kpnp_wval *row, uint64_t max_entities)
{
	return cls != NULL && kpnp_class_entity_most(cls, row) < max_entities;
}

/* ---- cursors ---- */

kpnp_result kpnp_events_cursor_begin(kpnp_events_cursor *c, uint32_t shape, kpnp_span body)
{
	uint64_t v = 0u;
	size_t used = 0u;
	kpnp_result r = kpnp_varint_decode(body, &v, &used);

	if (r != KPNP_OK) {
		return r;
	}
	kpnp_events_cursor_records(c, shape, kpnp_span_of(body.p + used, body.n - used));
	c->head = v;
	return KPNP_OK;
}

void kpnp_events_cursor_records(kpnp_events_cursor *c, uint32_t shape, kpnp_span records)
{
	memset(c, 0, sizeof *c);
	c->it.size = (uint32_t)sizeof c->it;
	c->it.rest = records;
	c->shape = shape;
}

kpnp_result kpnp_events_cursor_next(kpnp_events_cursor *c, const kpnp_rec_ctx *ctx, kpnp_wval *row,
	kpnp_record *rec, kpnp_span *bytes)
{
	kpnp_span at = c->it.rest;
	kpnp_result r;

	memset(rec, 0, sizeof *rec);
	rec->size = (uint32_t)sizeof *rec;
	rec->shape = c->shape;
	r = c->shape == KPNP_SHAPE_EVENT ? kpnp_event_next(&c->it, ctx, rec, row) : kpnp_cevent_next(&c->it, ctx, rec, row);
	if (r == KPNP_OK) {
		*bytes = kpnp_span_of(at.p, at.n - c->it.rest.n); /* the rest of an ended body may have no pointer */
	}
	return r;
}

bool kpnp_events_has_cmd(const kpnp_record *rec)
{
	return kpnp_bits_test(&rec->head, 1u);
}

/* ---- the client's window ---- */

/* What bucket i holds: its count while it is among the latest, else nothing. */
static uint64_t bucket(const kpnp_events_window *w, uint64_t i)
{
	if (i > w->last || w->last - i >= KPNP_EVENTS_BUCKETS) {
		return 0u;
	}
	return w->n[i % KPNP_EVENTS_BUCKETS];
}

bool kpnp_events_window_allows(const kpnp_events_window *w, uint64_t rate, kpnp_time_us now)
{
	uint64_t cur = now.v / KPNP_EVENTS_BUCKET_US;
	uint64_t sum = 0u;
	uint64_t k;

	/* (now - 1 s, now] lies within the buckets cur - (KPNP_EVENTS_BUCKETS - 1) to cur */
	for (k = 0u; k < KPNP_EVENTS_BUCKETS && k <= cur; k++) {
		sum += bucket(w, cur - k);
	}
	return sum < rate;
}

void kpnp_events_window_take(kpnp_events_window *w, kpnp_time_us now)
{
	uint64_t cur = now.v / KPNP_EVENTS_BUCKET_US;
	uint32_t *n;

	if (cur > w->last) {
		uint64_t gap = cur - w->last;
		uint64_t k;

		for (k = 1u; k <= gap && k <= KPNP_EVENTS_BUCKETS; k++) {
			w->n[(w->last + k) % KPNP_EVENTS_BUCKETS] = 0u;
		}
		w->last = cur;
	}
	n = &w->n[cur % KPNP_EVENTS_BUCKETS];
	if (*n < UINT32_MAX) { /* never reached: the window refuses far fewer records a second; saturating all the same */
		(*n)++;
	}
}

/* ---- the server's allowance ---- */

static uint64_t allowance_cap(uint64_t rate)
{
	return u64_mul_sat(rate, (uint64_t)KPNP_EVENTS_ALLOWANCE_S * KPNP_EVENTS_SECOND_US);
}

void kpnp_events_allowance_full(kpnp_events_allowance *a, uint64_t rate, kpnp_time_us now)
{
	a->units = allowance_cap(rate);
	a->at = now;
}

bool kpnp_events_allowance_take(kpnp_events_allowance *a, uint64_t rate, kpnp_time_us now)
{
	uint64_t cap = allowance_cap(rate);

	/* rate records a second are rate millionths of a record a microsecond */
	if (kpnp_time_lt(a->at, now)) {
		a->units = u64_add_sat(a->units, u64_mul_sat(rate, now.v - a->at.v));
		a->at = now;
	}
	if (a->units > cap) {
		a->units = cap;
	}
	if (a->units < KPNP_EVENTS_RECORD_COST) {
		return false;
	}
	a->units -= KPNP_EVENTS_RECORD_COST;
	return true;
}
