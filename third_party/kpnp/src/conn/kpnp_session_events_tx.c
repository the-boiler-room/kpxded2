/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The events area's sends (kpnp_session_events.h): a server's events joined into EVENT bodies and its units into
   LEGACY and GAMEDATA bodies, and flushed; a client's events sent within their rate. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events.h"
#include "conn/kpnp_session_events_impl.h"
#include "conn/kpnp_session_impl.h"
#include "conn/kpnp_session_input.h"
#include "sm/kpnp_events.h"

/* Where a server writes a record in the scratch: past an EVENT body joined (at most KPNP_MTU_MAX bytes, copied to
   the scratch's start when it goes first) and the head a record going alone takes just before it. */
#define REC_AT ((size_t)KPNP_MTU_MAX + KPNP_EVENTS_HEAD_MAX)

_Static_assert(REC_AT < KPNP_SESSION_BODY_SERVER, "a record has room in the server's scratch");

/* ---- a server's events ---- */

void kpnp_session_flush_held(const kpnp_session *s, kpnp_session_held *out)
{
	const struct kpnp_session_events *ev = kpnp_session_events_of(s);

	memset(out, 0, sizeof *out);
	if (s->srv == NULL || ev == NULL) {
		return;
	}
	if (ev->body[KPNP_SESSION_WAY_S0].len != 0u) {
		out->s0 = (uint64_t)kpnp_framed_size(ev->type[KPNP_SESSION_WAY_S0], ev->body[KPNP_SESSION_WAY_S0].len);
	}
	if (ev->body[KPNP_SESSION_WAY_DIRECT].len != 0u) {
		out->direct = (uint64_t)kpnp_size_add(ev->entry, ev->body[KPNP_SESSION_WAY_DIRECT].len);
	}
}

/* The message of type t and body queued the way way goes. */
static void queue_way(kpnp_session *s, unsigned way, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires)
{
	kpnp_session_action_kind k = way == KPNP_SESSION_WAY_S0 ? KPNP_SACT_SEND_S0 : KPNP_SACT_SEND_DIRECT;
	kpnp_session_action *a = kpnp_session_act(s, k, t);

	a->body = body;
	a->expires = way == KPNP_SESSION_WAY_S0 ? kpnp_time_never() : expires;
}

/* The body held on way, if any, queued with its type; then none is held there. copy: its buffer is written again
   in this call, so the action points at a copy at the scratch's start instead. */
static void queue_held(kpnp_session *s, unsigned way, bool copy)
{
	struct kpnp_session_events *ev = kpnp_session_events_of(s);
	kpnp_events_body *b = &ev->body[way];
	const uint8_t *p = b->buf;

	if (b->len == 0u) {
		return;
	}
	if (copy) {
		memcpy(s->scratch, b->buf, b->len); /* NOLINT: b->len is at most KPNP_MTU_MAX, within the scratch */
		p = s->scratch;
	}
	queue_way(s, way, ev->type[way], kpnp_span_of(p, b->len), b->expires);
	b->len = 0u;
}

kpnp_result kpnp_session_flush(kpnp_session *s, kpnp_time_us now)
{
	unsigned way;

	if (s == NULL || kpnp_time_lt(now, s->now)) {
		return KPNP_E_INVALID;
	}
	s->now = now;
	/* the endpoint takes every action after each call, so the ring has room for both; were it short, they wait */
	if (s->srv == NULL || s->dead || s->act_n + KPNP_SESSION_WAYS > KPNP_SESSION_ACTIONS) {
		return KPNP_OK;
	}
	for (way = 0u; way < KPNP_SESSION_WAYS; way++) {
		queue_held(s, way, false);
	}
	return KPNP_OK;
}

/* The bodies' buffers, taken at the level's first event. */
static kpnp_result take_bodies(const kpnp_session *s, struct kpnp_session_events *ev)
{
	void *p = NULL;
	kpnp_result r;

	if (ev->body[KPNP_SESSION_WAY_S0].buf != NULL) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc(kpnp_session_decl_block(s), (size_t)KPNP_SESSION_WAYS * KPNP_MTU_MAX, 1u, &p);
	if (r != KPNP_OK) {
		return KPNP_E_NOMEM;
	}
	ev->body[KPNP_SESSION_WAY_S0].buf = p;
	ev->body[KPNP_SESSION_WAY_DIRECT].buf = (uint8_t *)p + KPNP_MTU_MAX;
	return KPNP_OK;
}

/* 9.1, 10, 11.1: what kpnp_session_events_send refuses before it writes: the class of e in *cls. */
static kpnp_result send_gate(const kpnp_session *s, const kpnp_session_event_out *e, kpnp_time_us now,
	const kpnp_class **cls)
{
	kpnp_signon_phase ph;
	const kpnp_rec_ctx *ctx;
	kpnp_cmd_num given = kpnp_cmd_num_of(0u);
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (e == NULL || s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	ph = kpnp_signon_phase_of(s->signon);
	ctx = kpnp_session_decl_rec_ctx(s);
	if ((ph != KPNP_PHASE_READY && ph != KPNP_PHASE_PLAYING) || ctx == NULL || kpnp_session_decl_block(s) == NULL) {
		return KPNP_E_STATE;
	}
	*cls = kpnp_session_events_kind(ctx, e->cls, KPNP_KIND_EVENT);
	(void)kpnp_session_input_given(s, &given);
	if (*cls == NULL || e->row == NULL || kpnp_cmd_num_lt(given, e->predicted)) {
		return KPNP_E_INVALID; /* 9.1: "cmd" names a command the server has applied */
	}
	if (!kpnp_events_refs_ok(*cls, e->row, kpnp_params_peer_limits(s->params)->max_entities)) {
		return KPNP_E_RANGE;
	}
	return KPNP_OK;
}

/* The most bytes a joined body takes: the largest direct body, the peer's max_message and the buffer. */
static size_t body_cap(const kpnp_session *s, size_t direct_max)
{
	uint64_t mm = kpnp_params_peer_limits(s->params)->max_message;
	size_t cap = direct_max < KPNP_MTU_MAX ? direct_max : KPNP_MTU_MAX;

	return mm < (uint64_t)cap ? (size_t)mm : cap;
}

/* Where a record goes: its way, its place in that way's body, the bytes of its head and of the record. */
typedef struct rec_place {
	unsigned way;
	kpnp_events_place place;
	size_t h;
	size_t rec;
} rec_place;

/* 9.1: where the record of q goes in the body of its way, as e asks: never joined to a body of units, which goes
   first; the record then begins a new body when an empty one takes it with its head, else it goes alone. */
static kpnp_events_place record_place(const kpnp_session *s, const rec_place *q, const kpnp_session_event_out *e)
{
	const struct kpnp_session_events *ev = kpnp_session_events_of(s);
	size_t cap = body_cap(s, e->direct_max);
	kpnp_events_place p = kpnp_events_place_of(&ev->body[q->way], e->tick, q->h, q->rec, cap);

	if (p != KPNP_EVENTS_JOIN || ev->type[q->way].v == KPNP_MSG_EVENT) {
		return p;
	}
	return kpnp_fits_room(q->h, q->rec, cap) ? KPNP_EVENTS_NEW : KPNP_EVENTS_ALONE;
}

/* Whether e's room takes what the record of q adds to body b of its way. */
static bool room_for(const kpnp_events_body *b, const rec_place *q, const kpnp_session_event_out *e)
{
	kpnp_msg_type t = kpnp_msg_type_of(KPNP_MSG_EVENT);
	kpnp_events_place p = q->place;
	size_t len = p == KPNP_EVENTS_JOIN ? b->len + q->rec : q->h + q->rec;

	if (q->way == KPNP_SESSION_WAY_S0 || p == KPNP_EVENTS_ALONE) {
		size_t was = p == KPNP_EVENTS_JOIN ? kpnp_framed_size(t, b->len) : 0u;

		return (uint64_t)(kpnp_framed_size(t, len) - was) <= e->s0;
	}
	return (uint64_t)(p == KPNP_EVENTS_JOIN ? q->rec : kpnp_size_add(e->entry, len)) <= e->direct;
}

/* The record of q->rec bytes at REC_AT in the scratch, its head (q->h bytes at hb), into the body of its way at
   its place. A body that goes first is copied to the scratch's start when its buffer takes the new one, so that no
   action points at bytes this call writes again. */
static void place_record(kpnp_session *s, const rec_place *q, const uint8_t *hb, const kpnp_session_event_out *e)
{
	unsigned way = q->way;
	kpnp_events_place p = q->place;
	size_t h = q->h;
	size_t rec = q->rec;
	kpnp_events_body *b = &kpnp_session_events_of(s)->body[way];
	uint8_t *r = s->scratch + REC_AT;

	if (p == KPNP_EVENTS_JOIN) {
		memcpy(b->buf + b->len, r, rec);
		b->len += rec;
		b->expires = kpnp_time_lt(e->expires, b->expires) ? e->expires : b->expires;
		return;
	}
	if (p == KPNP_EVENTS_ALONE) {
		queue_held(s, way, false); /* its buffer is not written again in this call */
		memcpy(r - h, hb, h);
		queue_way(s, way, kpnp_msg_type_of(KPNP_MSG_EVENT), kpnp_span_of(r - h, h + rec), e->expires);
		return;
	}
	queue_held(s, way, true);
	kpnp_session_events_of(s)->type[way] = kpnp_msg_type_of(KPNP_MSG_EVENT);
	memcpy(b->buf, hb, h);
	memcpy(b->buf + h, r, rec);
	b->len = h + rec;
	b->tick = e->tick;
	b->expires = e->expires;
}

kpnp_result kpnp_session_events_send(kpnp_session *s, const kpnp_session_event_out *e, kpnp_time_us now)
{
	const kpnp_class *cls = NULL;
	uint8_t hb[KPNP_EVENTS_HEAD_MAX];
	rec_place q = {KPNP_SESSION_WAY_S0, KPNP_EVENTS_ALONE, 0u, 0u};
	kpnp_events_body *b;
	kpnp_result r = send_gate(s, e, now, &cls);

	if (r != KPNP_OK) {
		return r;
	}
	if (kpnp_signon_phase_of(s->signon) == KPNP_PHASE_READY && !e->reliable) {
		s->now = now; /* 11.1, REQ-SIGNON-002: not sent before ENTER */
		(void)kpnp_session_note(s, KPNP_DIAG_NOT_ENTERED, kpnp_msg_type_of(KPNP_MSG_EVENT));
		return KPNP_OK;
	}
	/* REQ-CLASS-015: a class the client has not acknowledged goes behind its CLASSDEF on stream 0 */
	q.way = e->reliable || !e->acked ? KPNP_SESSION_WAY_S0 : KPNP_SESSION_WAY_DIRECT;
	r = take_bodies(s, kpnp_session_events_of(s));
	if (r == KPNP_OK) {
		r = kpnp_events_record(cls, e->row, e->predicted, kpnp_mspan_of(s->scratch + REC_AT, s->scratch_cap - REC_AT),
			&q.rec);
	}
	if (r == KPNP_OK) {
		r = kpnp_events_head(kpnp_signon_serial(s->signon), e->tick, kpnp_mspan_of(hb, sizeof hb), &q.h);
	}
	if (r != KPNP_OK) {
		return r == KPNP_E_BUFFER ? KPNP_E_LIMIT : r;
	}
	b = &kpnp_session_events_of(s)->body[q.way];
	q.place = record_place(s, &q, e);
	if (q.place == KPNP_EVENTS_ALONE && (uint64_t)(q.h + q.rec) > kpnp_params_peer_limits(s->params)->max_message) {
		return KPNP_E_LIMIT;
	}
	if (!room_for(b, &q, e)) {
		return KPNP_E_BUFFER;
	}
	s->now = now;
	kpnp_session_events_of(s)->entry = e->entry;
	place_record(s, &q, hb, e);
	return KPNP_OK;
}

/* ---- a server's units ---- */

/* 9.2, 9.3: where a unit u, its body len bytes with the serial, goes on way: joined to the body held there when
   that body is of its type and the cap takes it; else into a new body when one takes it (the one held goes first);
   else alone, as no body can hold it (nor any when the level has no memory for the bodies). */
static kpnp_events_place unit_place(const kpnp_session *s, unsigned way, const kpnp_session_unit *u, size_t len)
{
	const struct kpnp_session_events *ev = kpnp_session_events_of(s);
	const kpnp_events_body *b = &ev->body[way];
	size_t cap = body_cap(s, u->direct_max);

	if (b->buf == NULL) {
		return KPNP_EVENTS_ALONE;
	}
	if (b->len != 0u && kpnp_msg_type_eq(ev->type[way], u->type) && b->len <= cap && u->bytes.n <= cap - b->len) {
		return KPNP_EVENTS_JOIN;
	}
	return len <= cap ? KPNP_EVENTS_NEW : KPNP_EVENTS_ALONE;
}

/* Whether u's room takes what its body of len bytes adds at place p on way: stream 0's framed bytes, or the
   direct queue's entry and body; one alone above u->direct_max needs stream 0's room (delivery moves it there). */
static bool unit_room(const kpnp_session *s, unsigned way, const kpnp_session_unit *u, kpnp_events_place p,
	size_t len)
{
	const kpnp_events_body *b = &kpnp_session_events_of(s)->body[way];

	if (p == KPNP_EVENTS_JOIN) {
		size_t was = kpnp_framed_size(u->type, b->len);

		return way == KPNP_SESSION_WAY_S0
		           ? (uint64_t)(kpnp_framed_size(u->type, b->len + u->bytes.n) - was) <= u->s0
		           : (uint64_t)u->bytes.n <= u->direct;
	}
	if (way == KPNP_SESSION_WAY_S0 || len > u->direct_max) {
		return (uint64_t)kpnp_framed_size(u->type, len) <= u->s0;
	}
	return (uint64_t)kpnp_size_add(len, u->entry) <= u->direct;
}

kpnp_result kpnp_session_events_unit(kpnp_session *s, const kpnp_session_unit *u, size_t len, kpnp_time_us now)
{
	struct kpnp_session_events *ev = kpnp_session_events_of(s);
	unsigned way = u->reliable ? KPNP_SESSION_WAY_S0 : KPNP_SESSION_WAY_DIRECT;
	kpnp_level_serial serial = kpnp_signon_serial(s->signon);
	kpnp_events_body *b = &ev->body[way];
	kpnp_events_place p;

	if (kpnp_session_decl_block(s) != NULL) {
		(void)take_bodies(s, ev); /* without them the unit goes alone */
	}
	p = unit_place(s, way, u, len);
	if (!unit_room(s, way, u, p, len)) {
		return KPNP_E_BUFFER;
	}
	s->now = now;
	ev->entry = u->entry;
	if (p == KPNP_EVENTS_JOIN) {
		memcpy(b->buf + b->len, u->bytes.p, u->bytes.n); /* NOLINT: the body's cap is within its buffer */
		b->len += u->bytes.n;
		b->expires = kpnp_time_lt(u->expires, b->expires) ? u->expires : b->expires;
		return KPNP_OK;
	}
	queue_held(s, way, p == KPNP_EVENTS_NEW);
	if (p == KPNP_EVENTS_NEW) {
		ev->type[way] = u->type;
		b->expires = u->expires;
		(void)kpnp_serial_body_write(serial, u->bytes, kpnp_mspan_of(b->buf, KPNP_MTU_MAX), &b->len); /* len <= cap */
		return KPNP_OK;
	}
	(void)kpnp_serial_body_write(serial, u->bytes, kpnp_session_scratch(s), &len); /* the caller checked len */
	queue_way(s, way, u->type, kpnp_span_of(s->scratch, len), u->expires);
	return KPNP_OK;
}

/* ---- a client's events ---- */

/* 9.5: the CEVENT of e written in the scratch, *len its size; its class state in *k. */
static kpnp_result cevent_write(kpnp_session *s, const kpnp_session_cevent_out *e, kpnp_session_ev_class **k,
	size_t *len)
{
	const kpnp_class *cls = kpnp_session_events_kind(kpnp_session_decl_rec_ctx(s), e->cls, KPNP_KIND_CLIENT_EVENT);
	kpnp_mspan out = kpnp_session_scratch(s);
	size_t h = 0u;
	size_t rec = 0u;
	kpnp_result r;

	if (kpnp_level_serial_is_none(kpnp_signon_serial(s->signon)) || cls == NULL) {
		return KPNP_E_STATE;
	}
	r = kpnp_session_events_class(s, kpnp_session_events_of(s), cls, e->cls, k);
	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_events_window_allows(&(*k)->window, (*k)->rate, s->now)) {
		return KPNP_E_LIMIT; /* REQ-CEVENT-003 */
	}
	r = kpnp_events_chead(kpnp_signon_serial(s->signon), e->after, out, &h);
	if (r == KPNP_OK) {
		r = kpnp_events_record(cls, e->row, kpnp_cmd_num_of(0u), kpnp_mspan_of(out.p + h, out.n - h), &rec);
	}
	*len = h + rec;
	if (r == KPNP_E_BUFFER || (r == KPNP_OK && (uint64_t)*len > kpnp_params_peer_limits(s->params)->max_message)) {
		return KPNP_E_LIMIT;
	}
	return r;
}

kpnp_result kpnp_session_events_cevent(kpnp_session *s, const kpnp_session_cevent_out *e, kpnp_time_us now)
{
	static const kpnp_dur_us life = {KPNP_SESSION_CEVENT_LIFE_US};
	kpnp_msg_type t = kpnp_msg_type_of(KPNP_MSG_CEVENT);
	kpnp_time_us before;
	kpnp_session_ev_class *k = NULL;
	size_t len = 0u;
	bool s0;
	kpnp_session_action *a;
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (e == NULL || s->cli == NULL || e->row == NULL) {
		return KPNP_E_INVALID;
	}
	before = s->now;
	s->now = now; /* the window counts at now */
	r = cevent_write(s, e, &k, &len);
	s0 = e->reliable || len > e->direct_max; /* delivery moves a direct one above direct_max onto stream 0 */
	if (r == KPNP_OK && !(s0 ? (uint64_t)kpnp_framed_size(t, len) <= e->s0
	                         : (uint64_t)kpnp_size_add(len, e->entry) <= e->direct)) {
		r = KPNP_E_BUFFER;
	}
	if (r != KPNP_OK) {
		s->now = before;
		return r;
	}
	kpnp_events_window_take(&k->window, now);
	a = kpnp_session_act(s, s0 ? KPNP_SACT_SEND_S0 : KPNP_SACT_SEND_DIRECT, t);
	a->body = kpnp_span_of(s->scratch, len);
	if (s0 || !kpnp_time_add(now, life, &a->expires)) {
		a->expires = kpnp_time_never();
	}
	return KPNP_OK;
}
