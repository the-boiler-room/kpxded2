/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the session does with a message delivery hands it (4.5, 4.6, 6.3, 6.5, 11.1): the side, place and HELLO
   order checks, then one handler for each type, by table. Here: HELLO, PARAM, READY, ENTER and the level prefix;
   LEVEL is in kpnp_session_level.c, COMMAND and USERINFO in kpnp_session_hold.c, and the rest go to the
   replication area that reads them (kpnp_session_repl.h): MANIFEST, FILEREQ and FILEDATA, whole bodies, to the
   files area. */

#include "conn/kpnp_session_impl.h"

#include "base/kpnp_count.h"
#include "base/kpnp_registry.h"
#include "codec/kpnp_frame.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events.h"
#include "conn/kpnp_session_files.h"
#include "conn/kpnp_session_gamebytes.h"
#include "conn/kpnp_session_hold.h"
#include "conn/kpnp_session_input.h"
#include "conn/kpnp_session_snap_rx.h"
#include "kpnp/codec/frame.h"
#include "kpnp/codec/payload.h"

/* ---- HELLO and PARAM ---- */

/* 4.5, 4.7, 12.4: the peer's HELLO; delivery learns its limits first. A server answers with its own HELLO
   (REQ-HELLO-016: its first message on stream 0), written before anything is queued: a server that cannot write it
   is dead with the writer's result, and queues nothing. */
static kpnp_result rx_hello(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	kpnp_session_action *a;
	uint32_t diag = 0u;
	size_t len = 0u;
	kpnp_result r = kpnp_params_on_hello(s->params, s->conn_arena, body, &diag);

	if (r == KPNP_OK) {
		r = kpnp_signon_on_peer_hello(s->signon, &diag);
	}
	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, diag, t);
	}
	if (r == KPNP_OK && s->side == KPNP_FROM_SERVER) {
		r = kpnp_params_write_hello(s->params, kpnp_session_scratch(s), &len);
		s->dead = r != KPNP_OK;
	}
	if (r != KPNP_OK) {
		return r;
	}
	a = kpnp_session_act(s, KPNP_SACT_PEER_HELLO, t);
	a->has_msg_type = false;
	a->peer_limits = *kpnp_params_peer_limits(s->params);
	if (s->side == KPNP_FROM_SERVER) {
		(void)kpnp_signon_on_own_hello(s->signon);
		kpnp_session_send_scratch(s, t, len);
	}
	(void)kpnp_session_event_push(s, KPNP_SESEV_CONNECTED);
	return KPNP_OK;
}

/* 4.6, REQ-RATE-010: the peer's PARAM; a new rate goes to delivery. */
static kpnp_result rx_param(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	kpnp_param_update u;
	kpnp_session_event *e;
	uint32_t diag = 0u;
	kpnp_result r = kpnp_params_on_param(s->params, body, &u, &diag);

	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, diag, t);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (u.has_rate) {
		kpnp_session_action *a = kpnp_session_act(s, KPNP_SACT_PEER_RATE, t);

		a->has_msg_type = false;
		a->peer_rate = kpnp_params_peer_limits(s->params)->rate;
	}
	e = kpnp_session_event_push(s, KPNP_SESEV_PARAM);
	e->param = u;
	return KPNP_OK;
}

/* ---- serials ---- */

/* 6.1, 6.2: the serial a body begins with; one that is malformed or cut short is a protocol error. */
static kpnp_result serial_of(kpnp_session *s, kpnp_msg_type t, kpnp_span body, kpnp_level_serial *serial)
{
	kpnp_span rest;

	if (kpnp_serial_body_read(body, serial, &rest) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_STREAM_MALFORMED, t);
	}
	return KPNP_OK;
}

typedef kpnp_result (*signon_fn)(kpnp_signon *s, kpnp_level_serial serial, uint32_t *diag);

/* 11.1: a READY or ENTER the sign-on state judges: one of no use now is ignored, one out of order refused. */
static kpnp_result rx_signon(kpnp_session *s, kpnp_msg_type t, kpnp_span body, signon_fn on, kpnp_session_ev_kind k)
{
	kpnp_level_serial serial = kpnp_level_serial_of(0u);
	uint32_t diag = 0u;
	kpnp_session_event *e;
	kpnp_result r = serial_of(s, t, body, &serial);

	if (r != KPNP_OK) {
		return r;
	}
	r = on(s->signon, serial, &diag);
	if (r == KPNP_DISCARDED) {
		kpnp_session_note(s, diag, t);
		return KPNP_OK;
	}
	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, diag, t);
	}
	if (r != KPNP_OK) {
		return r;
	}
	e = kpnp_session_event_push(s, k);
	e->serial = serial;
	return KPNP_OK;
}

/* 7.2, 11.1: the server's READY (REQ-SIGNON-005, REQ-CLASS-018). */
static kpnp_result rx_ready(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	return rx_signon(s, t, body, kpnp_signon_on_ready, KPNP_SESEV_READY);
}

/* 11.1: the client's ENTER (REQ-SIGNON-006, REQ-SIGNON-007). */
static kpnp_result rx_enter(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	return rx_signon(s, t, body, kpnp_signon_on_enter, KPNP_SESEV_ENTER);
}

/* 6.5, REQ-MSG-002, REQ-MSG-006: SNAP, EVENT, LEGACY, GAMEDATA, INPUT and CEVENT of another level than the current
   one are discarded (every one before the first LEVEL); one of the current level goes to its area with what
   follows the serial. */
static kpnp_result rx_prefixed(kpnp_session *s, kpnp_msg_type t, kpnp_span body, kpnp_session_rx_fn area)
{
	kpnp_level_serial serial = kpnp_level_serial_of(0u);
	kpnp_span rest = kpnp_span_of(NULL, 0u);

	if (kpnp_serial_body_read(body, &serial, &rest) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_STREAM_MALFORMED, t);
	}
	if (!kpnp_level_serial_eq(serial, kpnp_signon_serial(s->signon)) || kpnp_level_serial_is_none(serial)) {
		kpnp_session_note(s, KPNP_DIAG_STALE_LEVEL, t);
		return KPNP_OK;
	}
	return area(s, t, rest);
}

/* The frame rule lets each through to one side only: SNAP, EVENT, LEGACY and GAMEDATA to a client, INPUT and
   CEVENT to a server. */
static kpnp_result rx_snap(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	return rx_prefixed(s, t, body, kpnp_session_snap_rx_rx);
}

static kpnp_result rx_input(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	return rx_prefixed(s, t, body, kpnp_session_input_rx);
}

static kpnp_result rx_events(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	return rx_prefixed(s, t, body, kpnp_session_events_rx);
}

static kpnp_result rx_gamebytes(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	return rx_prefixed(s, t, body, kpnp_session_gamebytes_rx);
}

/* Every type the frame rule lets through that rx_table does not list: PAD. Taken without effect. */
static kpnp_result rx_ignore(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	(void)s;
	(void)t;
	(void)body;
	return KPNP_OK;
}

/* ---- dispatch ---- */

typedef struct rx_row {
	kpnp_msg_type type;
	kpnp_session_rx_fn fn;
} rx_row;

/* The types the session reads; the frame rule has checked side and place. Every other is rx_ignore's. */
static const rx_row rx_table[] = {
	{{KPNP_MSG_EVENT}, rx_events},
	{{KPNP_MSG_SNAP}, rx_snap},
	{{KPNP_MSG_INPUT}, rx_input},
	{{KPNP_MSG_HELLO}, rx_hello},
	{{KPNP_MSG_LEVEL}, kpnp_session_rx_level},
	{{KPNP_MSG_CLASSDEF}, kpnp_session_decl_rx},
	{{KPNP_MSG_TABLEDEF}, kpnp_session_decl_rx},
	{{KPNP_MSG_TABLESET}, kpnp_session_decl_rx},
	{{KPNP_MSG_BASELINE}, kpnp_session_decl_rx},
	{{KPNP_MSG_MANIFEST}, kpnp_session_files_rx},
	{{KPNP_MSG_READY}, rx_ready},
	{{KPNP_MSG_ENTER}, rx_enter},
	{{KPNP_MSG_LEGACY}, rx_gamebytes},
	{{KPNP_MSG_COMMAND}, kpnp_session_rx_command},
	{{KPNP_MSG_USERINFO}, kpnp_session_rx_userinfo},
	{{KPNP_MSG_PARAM}, rx_param},
	{{KPNP_MSG_GAMEDATA}, rx_gamebytes},
	{{KPNP_MSG_CEVENT}, rx_events},
	{{KPNP_MSG_FILEREQ}, kpnp_session_files_rx},
	{{KPNP_MSG_FILEDATA}, kpnp_session_files_rx},
};

static kpnp_session_rx_fn handler_of(kpnp_msg_type t)
{
	size_t i;

	for (i = 0u; i < COUNT_OF(rx_table); i++) {
		if (kpnp_msg_type_eq(rx_table[i].type, t)) {
			return rx_table[i].fn;
		}
	}
	return rx_ignore;
}

static bool place_ok(kpnp_reg_place place, kpnp_msg_type t)
{
	bool known = place == KPNP_PLACE_D || place == KPNP_PLACE_S0 || place == KPNP_PLACE_S1;

	return known && t.v != KPNP_MSG_STREAM && t.v != KPNP_MSG_CLOSE;
}

/* 6.3, 6.5, 4.5: the frame rule, then the HELLO order of stream 0. A type skipped here is absent, so it does not
   count as a first message (REQ-HELLO-017). */
static kpnp_result judge(kpnp_session *s, kpnp_reg_place place, kpnp_msg_type t)
{
	kpnp_reg_from from = kpnp_reg_peer_of(s->side);
	uint32_t rule = 0u;
	uint32_t diag = 0u;

	(void)kpnp_frame_rule(t, place, from, &rule);
	if (rule == KPNP_MSG_REFUSE) {
		return kpnp_session_fail(s, kpnp_frame_refusal_diag(t, from), t);
	}
	if (rule == KPNP_MSG_SKIP) {
		return KPNP_EMPTY;
	}
	if (place == KPNP_PLACE_S0 && kpnp_signon_rx_s0_check(s->signon, t, &diag) != KPNP_OK) {
		return kpnp_session_fail(s, diag, t);
	}
	return KPNP_OK;
}

kpnp_result kpnp_session_recv(kpnp_session *s, kpnp_reg_place place, kpnp_msg_type type, kpnp_span body,
	kpnp_time_us now)
{
	kpnp_time_us before;
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (!place_ok(place, type) || (body.p == NULL && body.n != 0u)) {
		return KPNP_E_INVALID;
	}
	before = s->now;
	s->now = now;
	r = judge(s, place, type);
	if (r == KPNP_OK) {
		r = handler_of(type)(s, type, body);
	}
	if (r == KPNP_E_NOMEM) {
		s->now = before; /* the message was not taken: the call took no time */
		return r;
	}
	kpnp_session_hold_release(s);
	return r == KPNP_EMPTY ? KPNP_OK : r;
}
