/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's events and slots: the ring of events, next_event, wake, and the life of a slot.

   The ring never overflows, by construction. Its capacity is n_slots + 2 steps + a spare. An ending event (CLOSED,
   REPLACED) is pushed only when a slot moves from PENDING or ACTIVE to ENDED, and a slot leaves ENDED only when it
   is released after its ending event was taken; so each slot has at most one ending event in the ring, and they
   number at most n_slots. A message event is pushed only by a session call or drain, which a connection makes
   only when kpnp_endring_room (capacity - n_slots - message events waiting) is at least one step, and one step
   gives at most KPNP_ENDPUMP_STEP - 2 events; so message events number at most capacity - n_slots. Together at
   most the capacity. A connection's messages wait in its delivery while there is no room for a step
   (back-pressure): next_event hands them up as the caller takes events, so no message event is lost. The pump
   hands the sink an event only while the room is at least one and the store has the bytes of the largest event
   (kpnp_endpump.h, Room), so the events a cursor gives from one message, which can be more than a step, keep the
   bound too; the ones that find no room wait in the session. A DIAGNOSTIC event is pushed only while the room is
   at least one, so it keeps the same bound.

   Records. An event of a record (INPUT, CEVENT) keeps the record's bytes in the store, which gives them back in
   ring order, and becomes the caller's row only at next_event, in the scratch row of the level arena, through the
   binding of its class. A level begun resets that arena: the events of a record of the level before are dropped
   there (their entry's kind 0, stepped over by next_event) and counted on their connection, and so is one that
   arrives for a level that has ended, or whose record its binding cannot turn into a row. The diagnostic that
   ends a connection takes no entry: next_event gives it from the slot when it reaches that connection's CLOSED
   event, which it gives at the next call (kpnp_endpump.h).

   A slot whose ending event the caller has taken keeps its memory, which that event pointed into, until the next
   non-const call on the server; that call gives it back first. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "endpoint/kpnp_server_impl.h"

/* ---- slots ---- */

void kpnp_srv_slot_unmem(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_endmem_layout l = {s->conn_budget};
	size_t i;

	for (i = 0u; i < 2u; i++) {
		if (x->lvl[i].has_block) {
			kpnp_arena_release(&x->lvl[i].block);
			x->lvl[i].has_block = false;
		}
	}
	if (!x->has_mem) {
		return;
	}
	kpnp_arena_release(&x->conn_arena);
	kpnp_arena_release(&x->level_arena);
	kpnp_endmem_free(&s->mem.alloc, x->block, &l);
	x->block = NULL;
	memset(&x->conn, 0, sizeof x->conn);
	x->has_mem = false;
	s->n_mem--;
}

static void count(kpnp_server *s, kpnp_srv_state st, bool add)
{
	size_t *n = st == KPNP_SLOT_PENDING ? &s->n_pending : st == KPNP_SLOT_ACTIVE ? &s->n_active : NULL;

	if (n != NULL) {
		*n = add ? *n + 1u : *n - 1u;
	}
}

void kpnp_srv_set_state(kpnp_server *s, kpnp_srv_slot *x, kpnp_srv_state st)
{
	count(s, x->state, false);
	count(s, st, true);
	if (st == KPNP_SLOT_FREE) {
		kpnp_srv_slot_unmem(s, x);
		memset(x, 0, sizeof *x);
	}
	x->state = st;
}

/* The index of the slot of a live id, the slot whose ending event was taken left out; SIZE_MAX for none. Leaving
   it out matters to the const callers, which cannot give that slot back first; the others settle before they
   look, so for them no slot is left out. */
static size_t find_at(const kpnp_server *s, kpnp_conn_id c)
{
	size_t i;

	for (i = 0u; i < s->n_slots; i++) {
		const kpnp_srv_slot *x = &s->slot[i];

		if (x->state != KPNP_SLOT_FREE && i != s->handed && kpnp_conn_id_eq(x->cid, c)) {
			return i;
		}
	}
	return SIZE_MAX;
}

kpnp_srv_slot *kpnp_srv_lookup(kpnp_server *s, kpnp_conn_id c)
{
	size_t i = find_at(s, c);

	return i != SIZE_MAX ? &s->slot[i] : NULL;
}

const kpnp_srv_slot *kpnp_srv_find(const kpnp_server *s, kpnp_conn_id c)
{
	size_t i = find_at(s, c);

	return i != SIZE_MAX ? &s->slot[i] : NULL;
}

void kpnp_srv_settle(kpnp_server *s)
{
	if (s->handed != SIZE_MAX) {
		kpnp_srv_set_state(s, &s->slot[s->handed], KPNP_SLOT_FREE);
		s->handed = SIZE_MAX;
	}
}

kpnp_result kpnp_srv_enter(kpnp_server *s, kpnp_time_us now)
{
	if (kpnp_time_lt(now, s->now)) {
		return KPNP_E_INVALID;
	}
	kpnp_srv_settle(s);
	s->now = now;
	return KPNP_OK;
}

/* ---- the ring ---- */

kpnp_srv_event *kpnp_srv_push(kpnp_server *s, const kpnp_srv_slot *x, uint32_t kind, bool ending)
{
	kpnp_srv_event *e = &s->ev[kpnp_endring_push(&s->ring, ending)];

	memset(e, 0, sizeof *e);
	e->ev.size = (uint32_t)sizeof e->ev;
	e->ev.kind = kind;
	e->ev.conn = x->cid;
	e->slot = ending ? (size_t)(x - s->slot) : SIZE_MAX;
	return e;
}

/* ---- the events of a record ---- */

void kpnp_srv_record_in(kpnp_server *s, kpnp_srv_slot *x, const kpnp_session_event *v)
{
	kpnp_srv_event *e;
	kpnp_endev_ref bytes;
	bool input = v->kind == KPNP_SESEV_INPUT;

	/* a level that has ended (its classes are gone), or a record larger than any message the server takes */
	if (x->level_gen != s->level_gen || !kpnp_endevents_put(&s->store, v->record, &bytes)) {
		x->conn.events_dropped++;
		return;
	}
	e = kpnp_srv_push(s, x, input ? KPNP_SEV_INPUT : KPNP_SEV_CEVENT, false);
	e->record = true;
	e->shape = input ? KPNP_SHAPE_COMMAND : KPNP_SHAPE_CEVENT;
	e->from = (size_t)(x - s->slot);
	e->gen = s->level_gen;
	e->bytes = bytes;
	if (input) {
		e->ev.u.input.cmd = v->cmd;
	} else {
		e->ev.u.cevent.after = v->after;
	}
}

/* An event of a record that will not be given: kind 0, counted on its connection. */
static void record_drop(kpnp_server *s, kpnp_srv_event *e)
{
	s->slot[e->from].conn.events_dropped++;
	e->ev.kind = 0u;
}

void kpnp_srv_drop_records(kpnp_server *s)
{
	size_t i;

	for (i = 0u; i < s->ring.n; i++) {
		kpnp_srv_event *e = &s->ev[(s->ring.head + i) % s->ring.cap];

		if (e->record && e->ev.kind != 0u && e->gen != s->level_gen) {
			record_drop(s, e);
		}
	}
}

/* The record of e as the caller's row of its class (e->ev's row and class set): KPNP_OK, or a result that drops
   it. */
static kpnp_result record_row(kpnp_server *s, kpnp_srv_event *e)
{
	const kpnp_srv_slot *x = &s->slot[e->from];
	kpnp_endev_conv cv;
	const kpnp_srv_class *k;
	kpnp_class_id id = kpnp_class_id_of(0u);
	kpnp_span row = kpnp_span_of(NULL, 0u);
	kpnp_result r;

	cv.ctx = &x->lvl[x->lvl_cur].ctx;
	cv.shape = e->shape;
	cv.wire = s->wire;
	cv.row = kpnp_mspan_of(s->row, s->row_cap);
	r = kpnp_endevents_read(&cv, kpnp_endevents_at(&s->store, e->bytes), &id);
	k = r == KPNP_OK ? kpnp_srv_class_of(s, id) : NULL;
	if (k == NULL) {
		return r == KPNP_OK ? KPNP_E_RANGE : r;
	}
	r = kpnp_endevents_bind(&cv, k->binding, k->row_size, &row);
	if (r != KPNP_OK) {
		return r;
	}
	if (e->ev.kind == KPNP_SEV_INPUT) {
		e->ev.u.input.row = row;
	} else {
		e->ev.u.cevent.row = row;
		e->ev.u.cevent.cls = id;
	}
	return KPNP_OK;
}

/* Takes the oldest entry off the ring, with its bytes; the bytes stay where they are until a later call puts
   others there. */
static void ring_pop(kpnp_server *s, const kpnp_srv_event *e)
{
	kpnp_endring_pop(&s->ring, e->slot != SIZE_MAX);
	if (e->record) {
		kpnp_endevents_pop(&s->store, e->bytes);
	}
}

/* The oldest entry that is given: entries dropped before are taken off, and so is an event of a record whose row
   cannot be made, which is dropped now. NULL when none is left. */
static kpnp_srv_event *front_given(kpnp_server *s)
{
	while (s->ring.n != 0u) {
		kpnp_srv_event *e = &s->ev[kpnp_endring_front(&s->ring)];

		if (e->record && e->ev.kind != 0u && record_row(s, e) != KPNP_OK) {
			record_drop(s, e);
		}
		if (e->ev.kind != 0u) {
			return e;
		}
		ring_pop(s, e);
	}
	return NULL;
}

/* Every text an event carries fits its entry: the readers of COMMAND, USERINFO and CLOSE and the caller's checks
   bound them by these maxima. */
_Static_assert(KPNP_SRV_TEXT > KPNP_COMMAND_TEXT_MAX && KPNP_SRV_TEXT > KPNP_USERINFO_MAX &&
	KPNP_SRV_TEXT > KPNP_CLOSE_TEXT_MAX, "an event's inline text holds the longest COMMAND, USERINFO and CLOSE text");

kpnp_span kpnp_srv_text(kpnp_srv_event *e, kpnp_span t)
{
	return kpnp_endpump_copy(e->text, sizeof e->text, t);
}

void kpnp_srv_freeze(kpnp_srv_slot *x, const kpnp_endclose *end)
{
	kpnp_endinfo i;

	i.opened = x->opened;
	i.peer = &x->addr;
	i.version = x->version;
	if (x->state == KPNP_SLOT_ACTIVE) {
		kpnp_endpump_freeze(&x->conn, &i, end, &x->sum);
	} else {
		kpnp_endpump_freeze_none(&i, end, NULL, &x->sum);
	}
}

void kpnp_srv_push_closed(kpnp_server *s, kpnp_srv_slot *x, const kpnp_endclose *end)
{
	kpnp_srv_event *e;

	kpnp_srv_freeze(x, end);
	e = kpnp_srv_push(s, x, KPNP_SEV_CLOSED, true);
	e->ev.u.closed.reason = end->reason;
	e->ev.u.closed.text = kpnp_srv_text(e, end->text);
	e->ev.u.closed.summary = &x->sum.sum;
	e->ev.u.closed.cause = end->cause;
	e->ev.u.closed.by_peer = end->cause == KPNP_CAUSE_PEER ? 1u : 0u;
	kpnp_srv_set_state(s, x, KPNP_SLOT_ENDED);
}

/* The active connections in slot order: the messages that waited for room, then the diagnostics. Only when one
   may have work waiting (catch_up_due): kpnp_srv_check_end sets it again for a connection still waiting. */
static void catch_up(kpnp_server *s)
{
	size_t i;

	if (!s->catch_up_due) {
		return;
	}
	s->catch_up_due = false;
	for (i = 0u; i < s->n_slots; i++) {
		kpnp_srv_slot *x = &s->slot[i];

		if (x->state != KPNP_SLOT_ACTIVE) {
			continue;
		}
		if (x->conn.backlog) {
			kpnp_srv_feed(s, x);
		}
		kpnp_srv_check_end(s, x);
	}
}

/* kpnp/diag.h: the diagnostic that ends the connection of e, when e is its CLOSED event and it is still due. */
static bool ending_diag(kpnp_server *s, const kpnp_srv_event *e, kpnp_server_event *ev)
{
	kpnp_ev_diag g;

	if (e->slot == SIZE_MAX || e->ev.kind != KPNP_SEV_CLOSED || !kpnp_endpump_end_diag(&s->slot[e->slot].sum, &g)) {
		return false;
	}
	ev->kind = KPNP_SEV_DIAGNOSTIC;
	ev->conn = e->ev.conn;
	ev->u.diagnostic = g;
	return true;
}

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_server_next_event(kpnp_server *s, kpnp_server_event *ev)
{
	kpnp_srv_event *e;
	uint32_t size;
	kpnp_result r;

	if (s == NULL || ev == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(ev->size, sizeof *ev, sizeof *ev);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_settle(s);
	catch_up(s);
	e = front_given(s);
	if (e == NULL) {
		return KPNP_EMPTY;
	}
	size = ev->size;
	memset(ev, 0, size);
	if (ending_diag(s, e, ev)) {
		ev->size = size;
		return KPNP_OK; /* the CLOSED event at the next call */
	}
	ring_pop(s, e);
	*ev = e->ev;
	ev->size = size;
	s->handed = e->slot;
	return KPNP_OK;
}

/* ---- wake ---- */

/* 5.5 */
kpnp_time_us kpnp_server_wake(const kpnp_server *s)
{
	kpnp_time_us wake = kpnp_time_never();
	size_t i;

	if (s == NULL) {
		return wake;
	}
	for (i = 0u; i < s->n_slots; i++) {
		const kpnp_srv_slot *x = &s->slot[i];
		kpnp_time_us t = wake;

		if (x->state == KPNP_SLOT_PENDING) {
			t = x->deadline; /* 4.4: its five seconds */
		} else if (x->state == KPNP_SLOT_ACTIVE) {
			t = kpnp_endpump_wake(&x->conn);
		}
		if (kpnp_time_lt(t, wake)) {
			wake = t;
		}
	}
	return wake;
}
