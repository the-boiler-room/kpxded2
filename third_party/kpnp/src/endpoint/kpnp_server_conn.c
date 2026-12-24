/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A connection's drive (4.5, 4.6, 5.5, 5.6): the shared pump (kpnp_endpump.h) between delivery and the session,
   the session's events turned into the server's, the end of the connection, and the calls that name one: poll,
   close and param. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "endpoint/kpnp_endargs.h"
#include "endpoint/kpnp_server_impl.h"

bool kpnp_srv_ending(const kpnp_srv_slot *x)
{
	return x->state != KPNP_SLOT_ACTIVE || kpnp_endpump_closing(&x->conn);
}

void kpnp_srv_fault(const kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_endpump_fault(&x->conn, KPNP_E_CLOSED, s->now);
}

void kpnp_srv_close_limits(kpnp_server *s, kpnp_srv_slot *x, kpnp_span text)
{
	if (kpnp_delivery_close(x->conn.d, kpnp_close_reason_of(KPNP_CLOSE_LIMITS), text, s->now) == KPNP_OK) {
		x->close_cause = (uint32_t)KPNP_CAUSE_CANNOT_HOLD;
	} else {
		kpnp_srv_fault(s, x);
	}
	kpnp_srv_check_end(s, x);
}

/* ---- the session's events ---- */

/* The connection a pump call serves, for its sink. */
typedef struct srv_pump {
	kpnp_server *s;
	kpnp_srv_slot *x;
} srv_pump;

static void event_in(void *owner, const kpnp_session_event *v)
{
	const srv_pump *q = owner;
	kpnp_server *s = q->s;
	kpnp_srv_slot *x = q->x;
	kpnp_srv_event *e;

	switch (v->kind) {
	case KPNP_SESEV_CONNECTED:
		e = kpnp_srv_push(s, x, KPNP_SEV_CONNECTED, false);
		kpnp_endpump_hello(&x->conn, &e->ev.u.connected);
		x->connected = true;
		break;
	case KPNP_SESEV_PARAM:
		e = kpnp_srv_push(s, x, KPNP_SEV_PARAM, false);
		kpnp_endpump_param(&v->param, &e->ev.u.param);
		break;
	case KPNP_SESEV_ENTER:
		e = kpnp_srv_push(s, x, KPNP_SEV_ENTER, false);
		e->ev.u.enter.serial = v->serial;
		break;
	case KPNP_SESEV_COMMAND:
		e = kpnp_srv_push(s, x, KPNP_SEV_COMMAND, false);
		e->ev.u.command.after = v->after;
		e->ev.u.command.text = kpnp_srv_text(e, v->text);
		break;
	case KPNP_SESEV_USERINFO:
		e = kpnp_srv_push(s, x, KPNP_SEV_USERINFO, false);
		e->ev.u.userinfo.text = kpnp_srv_text(e, v->text);
		break;
	case KPNP_SESEV_INPUT:
	case KPNP_SESEV_CEVENT:
		kpnp_srv_record_in(s, x, v);
		break;
	case KPNP_SESEV_FILE_NEED:
		kpnp_srv_files_event(s, x, v);
		break;
	default:
		break; /* LEVEL, CLASS and READY are a client's */
	}
}

void kpnp_srv_drain(kpnp_server *s, kpnp_srv_slot *x)
{
	srv_pump q = {s, x};
	const kpnp_endsink k = {.f = event_in, .owner = &q, .ring = &s->ring, .store = &s->store, .tap = NULL};

	kpnp_endpump_drain(&x->conn, s->now, &k);
	kpnp_srv_expire_note(s, kpnp_srv_end_due(x)); /* a refused action or a dead session faults the connection */
	if (x->conn.backlog) {
		s->catch_up_due = true; /* events wait in the session for room: next_event takes them */
	}
}

void kpnp_srv_feed(kpnp_server *s, kpnp_srv_slot *x)
{
	srv_pump q = {s, x};
	const kpnp_endsink k = {.f = event_in, .owner = &q, .ring = &s->ring, .store = &s->store, .tap = NULL};

	if (x->state != KPNP_SLOT_ACTIVE) {
		x->conn.backlog = false;
		return;
	}
	/* a protocol error closes this connection only (kpnp_server_datagram), and a server session holds no level */
	(void)kpnp_endpump_feed(&x->conn, s->now, &k);
}

/* ---- the end ---- */

kpnp_time_us kpnp_srv_end_due(const kpnp_srv_slot *x)
{
	return x->state == KPNP_SLOT_ACTIVE ? kpnp_endpump_end_due(&x->conn) : kpnp_time_never();
}

/* kpnp/diag.h: a diagnostic that does not end the connection, as KPNP_SEV_DIAGNOSTIC. */
static void diag_in(void *owner, const kpnp_ev_diag *g)
{
	const srv_pump *q = owner;
	kpnp_srv_event *e = kpnp_srv_push(q->s, q->x, KPNP_SEV_DIAGNOSTIC, false);

	e->ev.u.diagnostic = *g;
}

void kpnp_srv_check_end(kpnp_server *s, kpnp_srv_slot *x)
{
	srv_pump q = {s, x};
	kpnp_delivery_end_info e;
	kpnp_endclose end;

	if (x->state != KPNP_SLOT_ACTIVE) {
		return;
	}
	kpnp_srv_expire_note(s, kpnp_srv_end_due(x)); /* a close or protocol error just made may be due */
	kpnp_endpump_diags(&x->conn, &s->ring, diag_in, &q);
	if (x->conn.backlog || x->conn.diag_wait) {
		s->catch_up_due = true; /* next_event hands them up as the caller takes events */
	}
	if (!kpnp_endpump_end_ready(&x->conn, s->now, &e)) {
		return;
	}
	kpnp_endpump_end_of(&x->conn, &e, &end);
	if (x->close_cause != 0u) {
		end.cause = x->close_cause; /* 5.6: reason 2, which the cause says; no code (delivery's is 0) */
	}
	kpnp_srv_quarantine(s, x, true, kpnp_endpump_hold_end(e.when));
	kpnp_srv_push_closed(s, x, &end);
}

/* ---- the calls that name a connection ---- */

kpnp_result kpnp_srv_open_conn(kpnp_server *s, kpnp_conn_id c, kpnp_srv_slot **out)
{
	kpnp_srv_slot *x = kpnp_srv_lookup(s, c);

	*out = x;
	if (x == NULL || x->state == KPNP_SLOT_ENDED || (x->state == KPNP_SLOT_ACTIVE && kpnp_srv_ending(x))) {
		return KPNP_E_CLOSED;
	}
	return KPNP_OK;
}

static kpnp_result poll_active(kpnp_server *s, kpnp_srv_slot *x, kpnp_outgoing *out, kpnp_addr *to)
{
	srv_pump q = {s, x};
	const kpnp_endsink k = {.f = event_in, .owner = &q, .ring = &s->ring, .store = &s->store, .tap = NULL};
	kpnp_result r;

	kpnp_srv_files_poll(s, x);
	r = kpnp_endpump_poll(&x->conn, s->now, kpnp_endring_room(&s->ring) >= KPNP_ENDPUMP_STEP, out, &k);
	if (r == KPNP_OK) {
		*to = x->addr;
	}
	kpnp_srv_check_end(s, x); /* an ending that is due is queued, short buffer or not */
	return r;
}

/* 5.5 */
kpnp_result kpnp_server_poll(kpnp_server *s, kpnp_conn_id c, kpnp_time_us now, kpnp_outgoing *out, kpnp_addr *to)
{
	kpnp_srv_slot *x;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || out == NULL || to == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_outgoing(out);
	if (r == KPNP_OK) {
		r = kpnp_check_size(to->size, sizeof *to, sizeof *to);
	}
	if (r == KPNP_OK) {
		r = kpnp_srv_enter(s, now);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_expire(s);
	x = kpnp_srv_lookup(s, c);
	if (x == NULL) {
		return KPNP_E_CLOSED;
	}
	out->len = 0u;
	/* REQ-ANSWER-005: nothing for a pending connection; nothing more for an ended one */
	return x->state == KPNP_SLOT_ACTIVE ? poll_active(s, x, out, to) : KPNP_EMPTY;
}

/* 5.6: a reason this document defines, or one of the block of an extension active on the connection; a pending
   connection has none active. */
static bool reason_allowed(const kpnp_srv_slot *x, kpnp_close_reason r)
{
	if (r.v < KPNP_EXT_BASE_MIN) {
		return true;
	}
	return x->state == KPNP_SLOT_ACTIVE && kpnp_session_close_reason_allowed(x->conn.sess, r);
}

/* 5.6 */
kpnp_result kpnp_server_close(kpnp_server *s, kpnp_conn_id c, kpnp_close_reason r, const char *text)
{
	kpnp_span t;
	kpnp_srv_slot *x;
	kpnp_result res;

	if (s == NULL || !kpnp_conn_id_valid(c) || !kpnp_args_close(r, text)) {
		return KPNP_E_INVALID;
	}
	kpnp_srv_settle(s);
	res = kpnp_srv_open_conn(s, c, &x);
	if (res != KPNP_OK) {
		return res;
	}
	if (!reason_allowed(x, r)) {
		return KPNP_E_INVALID;
	}
	t = kpnp_span_of(text, strlen(text));
	if (x->state == KPNP_SLOT_PENDING) {
		kpnp_endclose end = {KPNP_CAUSE_CALLER, r, t, 0u, s->now};

		/* REQ-ANSWER-005: no datagram was received, so none is sent */
		kpnp_srv_quarantine(s, x, true, kpnp_endpump_hold_end(s->now));
		kpnp_srv_push_closed(s, x, &end);
		return KPNP_OK;
	}
	res = kpnp_delivery_close(x->conn.d, r, t, s->now);
	kpnp_srv_check_end(s, x);
	return res;
}

/* 4.6: the application's change as the parameter state takes it. The interval is a whole number of the ticks of
   the connection's level: KPNP_E_STATE before it was sent one, KPNP_E_INVALID for another number (the parameter
   state judges both); once sent, it stands across levels and against the client's "snap_usec". */
static void param_update_of(const kpnp_param_change *p, kpnp_param_update *u)
{
	memset(u, 0, sizeof *u);
	u->has_rate = p->has_rate != 0u;
	u->rate = p->rate;
	u->has_snap_interval = p->has_snap_interval != 0u;
	u->snap_interval = p->snap_interval;
	u->app = true;
}

/* 4.6 */
kpnp_result kpnp_server_param(kpnp_server *s, kpnp_conn_id c, const kpnp_param_change *p)
{
	kpnp_param_update u;
	kpnp_srv_slot *x;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || p == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_param(p, true);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_settle(s);
	r = kpnp_srv_open_conn(s, c, &x);
	if (r != KPNP_OK) {
		return r;
	}
	if (!x->connected) {
		return KPNP_E_STATE;
	}
	if (kpnp_endpump_s0_room(&x->conn) < KPNP_ENDPUMP_PARAM_ROOM) {
		return KPNP_E_BUFFER;
	}
	param_update_of(p, &u);
	r = kpnp_session_send_param(x->conn.sess, &u, s->now);
	kpnp_srv_drain(s, x);
	kpnp_srv_check_end(s, x);
	return r;
}
