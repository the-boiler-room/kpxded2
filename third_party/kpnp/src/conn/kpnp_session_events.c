/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The events area (kpnp_session_events.h): its hooks and level memory, a client's EVENT and a server's CEVENT read,
   measured and given from a cursor. */

#include "conn/kpnp_session_events.h"

#include <string.h>

#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events_impl.h"
#include "conn/kpnp_session_hold.h"
#include "conn/kpnp_session_impl.h"
#include "sm/kpnp_events.h"

_Static_assert(sizeof(struct kpnp_session_events) + _Alignof(struct kpnp_session_events) - 1u <=
	               KPNP_SESSION_EVENTS_NEED,
	"the events area within its need");

struct kpnp_session_events *kpnp_session_events_of(const kpnp_session *s)
{
	if (s->srv != NULL) {
		return s->srv->events;
	}
	return s->cli != NULL ? s->cli->events : NULL;
}

size_t kpnp_session_events_need(const kpnp_params_config *cfg)
{
	(void)cfg;
	return KPNP_SESSION_EVENTS_NEED;
}

kpnp_result kpnp_session_events_create(kpnp_session *s)
{
	struct kpnp_session_events *ev;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof *ev, _Alignof(struct kpnp_session_events), &p);

	if (r != KPNP_OK) {
		return r;
	}
	ev = p;
	memset(ev, 0, sizeof *ev);
	if (s->srv != NULL) {
		s->srv->events = ev;
	} else {
		s->cli->events = ev;
	}
	return KPNP_OK;
}

/* A level begins: what was kept of the level before is in its memory, and is dropped; so are a server's CEVENTs
   still held (their classes are the level before's) and its bodies, which a flush before the level emptied. */
void kpnp_session_events_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level)
{
	struct kpnp_session_events *ev = kpnp_session_events_of(s);

	(void)serial;
	(void)level;
	memset(ev, 0, sizeof *ev);
	kpnp_session_hold_level(s);
}

/* ---- level memory ---- */

/* Where the area takes its level memory: a server's block, a client's level_arena; NULL when a server's level
   was taken without a block. */
static kpnp_arena *level_mem(const kpnp_session *s)
{
	return s->srv != NULL ? kpnp_session_decl_block(s) : s->level_arena;
}

/* The row records are read into, taken at the first need of the level. */
static kpnp_result take_row(const kpnp_session *s, struct kpnp_session_events *ev)
{
	kpnp_arena *a = level_mem(s);
	void *p = NULL;
	kpnp_result r;

	if (ev->row != NULL) {
		return KPNP_OK;
	}
	if (a == NULL) {
		return KPNP_E_STATE;
	}
	r = kpnp_arena_alloc(a, KPNP_CLASS_MAX_FIELDS * sizeof(kpnp_wval), _Alignof(kpnp_wval), &p);
	if (r == KPNP_OK) {
		ev->row = p;
	}
	return r;
}

static kpnp_session_ev_class *class_find(const struct kpnp_session_events *ev, kpnp_class_id id)
{
	kpnp_session_ev_class *k;

	for (k = ev->classes; k != NULL; k = k->next) {
		if (kpnp_class_id_eq(k->id, id)) {
			return k;
		}
	}
	return NULL;
}

kpnp_result kpnp_session_events_class(const kpnp_session *s, struct kpnp_session_events *ev, const kpnp_class *cls,
	kpnp_class_id id, kpnp_session_ev_class **out)
{
	kpnp_arena *a = level_mem(s);
	kpnp_classdef d;
	void *p = NULL;
	kpnp_session_ev_class *k = class_find(ev, id);

	if (k != NULL) {
		*out = k;
		return KPNP_OK;
	}
	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	if (a == NULL || kpnp_class_info(cls, &d) != KPNP_OK) {
		return KPNP_E_STATE;
	}
	if (kpnp_arena_alloc(a, sizeof *k, _Alignof(kpnp_session_ev_class), &p) != KPNP_OK) {
		return KPNP_E_NOMEM;
	}
	k = p;
	memset(k, 0, sizeof *k);
	k->id = id;
	k->rate = d.rate;
	kpnp_events_allowance_full(&k->allowance, d.rate, s->now); /* 9.5: full when the class is declared */
	k->next = ev->classes;
	ev->classes = k;
	*out = k;
	return KPNP_OK;
}

const kpnp_class *kpnp_session_events_kind(const kpnp_rec_ctx *ctx, kpnp_class_id id, uint64_t kind)
{
	const kpnp_class *cls = ctx != NULL ? ctx->class_of(ctx->user, id) : NULL;
	kpnp_classdef d;

	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	if (cls == NULL || kpnp_class_info(cls, &d) != KPNP_OK || d.kind != kind) {
		return NULL;
	}
	return cls;
}

/* ---- reading: a client's EVENT, a server's CEVENT ---- */

/* Reads every record of c (a copy: the caller's walk stays at the start): KPNP_OK, or the reader's refusal.
   *given counts those to give: a client's of a class a binding holds; a server's all, each class's state made. */
static kpnp_result read_all(kpnp_session *s, struct kpnp_session_events *ev, kpnp_events_cursor c, uint32_t *given)
{
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(s);
	kpnp_record rec;
	kpnp_span bytes;
	kpnp_result r;

	*given = 0u;
	while ((r = kpnp_events_cursor_next(&c, ctx, ev->row, &rec, &bytes)) == KPNP_OK) {
		if (s->srv != NULL) {
			kpnp_session_ev_class *k = NULL;
			kpnp_result m = kpnp_session_events_class(s, ev, ctx->class_of(ctx->user, rec.class_id), rec.class_id, &k);

			if (m != KPNP_OK) {
				return m;
			}
		} else if (kpnp_session_decl_binding(s, rec.class_id, NULL) == NULL) {
			continue; /* 9.1: a class no binding holds is stepped over */
		}
		(*given)++;
	}
	return r == KPNP_EMPTY ? KPNP_OK : r;
}

/* 9.1: a client's EVENT: read whole, then given from the cursor. */
static kpnp_result rx_event(kpnp_session *s, struct kpnp_session_events *ev, kpnp_msg_type t, kpnp_span body)
{
	kpnp_events_cursor c;
	uint32_t given = 0u;
	kpnp_result r;

	if (kpnp_events_cursor_begin(&c, KPNP_SHAPE_EVENT, body) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_EVENT_BAD, t);
	}
	if (c.it.rest.n == 0u) {
		return KPNP_OK; /* REQ-EVENT-007: a body with no record has no effect */
	}
	r = take_row(s, ev);
	if (r == KPNP_OK) {
		r = read_all(s, ev, c, &given);
	}
	if (r == KPNP_E_NOMEM) {
		return r;
	}
	if (r != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_EVENT_BAD, t); /* REQ-EVENT-004 to -006 */
	}
	ev->cur = c;
	ev->left = given;
	ev->cursor_on = given > 0u;
	ev->at_once = false;
	return KPNP_OK;
}

/* What measure found: the records the allowances passed and dropped, and the bytes copied. */
typedef struct measured {
	uint32_t passed;
	uint32_t dropped;
	size_t len;
} measured;

/* 9.5: the records of c each class's allowance lets through at now, in order. With copy (a held CEVENT) they are
   copied to the scratch's start, m->len the bytes copied; else (one given at once) each is counted in its class's
   pass. m->passed and m->dropped count them. */
static void measure(kpnp_session *s, struct kpnp_session_events *ev, kpnp_events_cursor c, bool copy, measured *m)
{
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(s);
	kpnp_record rec;
	kpnp_span bytes;
	kpnp_session_ev_class *k;

	memset(m, 0, sizeof *m);
	for (k = ev->classes; k != NULL; k = k->next) {
		k->pass = 0u;
	}
	while (kpnp_events_cursor_next(&c, ctx, ev->row, &rec, &bytes) == KPNP_OK) {
		k = class_find(ev, rec.class_id); /* read_all made it */
		if (k == NULL || !kpnp_events_allowance_take(&k->allowance, k->rate, s->now)) {
			m->dropped++;
			continue;
		}
		m->passed++;
		if (copy) {
			memcpy(s->scratch + m->len, bytes.p, bytes.n);
			m->len += bytes.n;
		} else {
			k->pass++;
		}
	}
}

/* 9.5, 10: a server's CEVENT: read whole, measured, and held behind its "after", or given at once when its records
   do not fit a held text. */
static kpnp_result rx_cevent(kpnp_session *s, struct kpnp_session_events *ev, kpnp_msg_type t, kpnp_span body)
{
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(s);
	kpnp_events_cursor c;
	measured m;
	uint32_t given = 0u;
	bool held;
	kpnp_result r;

	if (kpnp_events_cursor_begin(&c, KPNP_SHAPE_CEVENT, body) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_CEVENT_BAD, t);
	}
	if (c.it.rest.n == 0u) {
		return KPNP_OK; /* 9.5: a body with no record has no effect */
	}
	if (ctx == NULL) {
		return KPNP_E_STATE; /* the caller gave the level no classes */
	}
	r = take_row(s, ev);
	if (r == KPNP_OK) {
		r = read_all(s, ev, c, &given);
	}
	if (r == KPNP_E_NOMEM || r == KPNP_E_STATE) {
		return r;
	}
	if (r != KPNP_OK) {
		/* a superseded level's context has no input class and answers no class: no fault of the peer's */
		return ctx->input_class == NULL ? KPNP_OK : kpnp_session_fail(s, KPNP_DIAG_CEVENT_BAD, t);
	}
	held = c.it.rest.n <= KPNP_SESSION_HOLD_TEXT; /* and so within the scratch */
	measure(s, ev, c, held, &m);
	if (m.dropped > 0u) {
		(void)kpnp_session_note(s, KPNP_DIAG_CEVENT_RATE, t); /* REQ-CEVENT-008, never a close */
	}
	if (m.passed > 0u && held) {
		kpnp_session_hold_cevent(s, kpnp_cmd_num_of(c.head), kpnp_span_of(s->scratch, m.len), m.passed);
	} else if (m.passed > 0u) {
		kpnp_session_hold_cevent_now(s, kpnp_cmd_num_of(c.head), c.it.rest, m.passed);
	}
	return KPNP_OK;
}

kpnp_result kpnp_session_events_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_events *ev = kpnp_session_events_of(s);

	return s->srv != NULL ? rx_cevent(s, ev, t, body) : rx_event(s, ev, t, body);
}

void kpnp_session_events_cevent_start(kpnp_session *s, kpnp_cmd_num after, kpnp_span records, uint32_t count,
	bool at_once)
{
	struct kpnp_session_events *ev = kpnp_session_events_of(s);

	kpnp_events_cursor_records(&ev->cur, KPNP_SHAPE_CEVENT, records);
	ev->after = after;
	ev->left = count;
	ev->at_once = at_once;
	ev->cursor_on = count > 0u && ev->row != NULL;
}

/* The next record the cursor gives into rec and *bytes: KPNP_OK, or KPNP_E_STATE when it has none left (a record
   the level's context no longer reads ends it: the level is over). */
static kpnp_result cursor_give(kpnp_session *s, struct kpnp_session_events *ev, kpnp_record *rec, kpnp_span *bytes)
{
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(s);

	while (ev->left > 0u && ctx != NULL && kpnp_events_cursor_next(&ev->cur, ctx, ev->row, rec, bytes) == KPNP_OK) {
		kpnp_session_ev_class *k = class_find(ev, rec->class_id);

		if (s->cli != NULL && kpnp_session_decl_binding(s, rec->class_id, NULL) == NULL) {
			continue; /* 9.1: stepped over */
		}
		if (ev->at_once && (k == NULL || k->pass == 0u)) {
			continue; /* beyond the class's allowance */
		}
		if (ev->at_once) {
			k->pass--;
		}
		ev->left--;
		ev->cursor_on = ev->left > 0u;
		return KPNP_OK;
	}
	ev->left = 0u;
	ev->cursor_on = false;
	return KPNP_E_STATE;
}

kpnp_result kpnp_session_events_next_event(kpnp_session *s, kpnp_session_event *out)
{
	struct kpnp_session_events *ev = kpnp_session_events_of(s);
	kpnp_record rec;
	kpnp_span bytes = kpnp_span_of(NULL, 0u);
	kpnp_result r;

	if (ev == NULL || !ev->cursor_on) {
		return KPNP_E_STATE;
	}
	ev->has_info = false;
	r = cursor_give(s, ev, &rec, &bytes);
	if (r == KPNP_OK) {
		memset(out, 0, sizeof *out);
		out->kind = s->srv != NULL ? KPNP_SESEV_CEVENT : KPNP_SESEV_EVENT;
		out->record = bytes;
		out->class_id = rec.class_id;
		out->after = ev->after;
		ev->info.tick = kpnp_tick_of(ev->cur.head);
		ev->info.predicted = kpnp_cmd_num_of(kpnp_events_has_cmd(&rec) ? rec.ref : 0u);
		ev->has_info = s->cli != NULL;
	}
	if (s->srv != NULL && !ev->cursor_on) {
		kpnp_session_hold_release(s); /* 10: what waited behind the CEVENT */
		if (r != KPNP_OK) {
			return kpnp_session_next_event(s, out); /* what that released, if anything */
		}
	}
	return r;
}

bool kpnp_session_events_waiting(const kpnp_session *s)
{
	const struct kpnp_session_events *ev = kpnp_session_events_of(s);

	return ev != NULL && ev->cursor_on;
}

bool kpnp_session_events_info(const kpnp_session *s, kpnp_session_event_info *out)
{
	const struct kpnp_session_events *ev = kpnp_session_events_of(s);

	if (ev == NULL || !ev->has_info) {
		return false;
	}
	*out = ev->info;
	return true;
}
