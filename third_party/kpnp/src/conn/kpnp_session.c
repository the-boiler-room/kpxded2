/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Per-connection session state above delivery (4.5, 4.6, 5.6, 11.1): creation, start, the action and event rings,
   the tick, the sends of PARAM and ENTER, close reasons and accessors, and the replication half's need, creation
   and the hooks every area of a side shares. */

#include "conn/kpnp_session_impl.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events.h"
#include "conn/kpnp_session_files.h"
#include "conn/kpnp_session_gamebytes.h"
#include "conn/kpnp_session_hold.h"
#include "conn/kpnp_session_input.h"
#include "conn/kpnp_session_snap_rx.h"
#include "conn/kpnp_session_snap_tx.h"
#include "kpnp/codec/payload.h"

/* ---- the rings ---- */

/* The most one call queues: an action for a protocol error or a diagnostic, or the peer's limits and the server's
   HELLO answer, or a send; and events for every held message released plus one more. */
_Static_assert(KPNP_SESSION_ACTIONS >= 2u, "the most actions one call queues");
_Static_assert(KPNP_SESSION_EVENTS >= KPNP_SESSION_HOLD + 1u, "the most events one call queues");
_Static_assert(KPNP_SESSION_EVENTS >= KPNP_SESSION_FILES_EVENTS, "the most events one file call queues");

/* The slot for the next entry of a ring of cap entries holding *n from head, or cap when the ring is full. */
static uint32_t ring_slot(uint32_t head, uint32_t *n, uint32_t cap)
{
	if (*n == cap) {
		return cap;
	}
	(*n)++;
	return (head + *n - 1u) % cap;
}

/* A full ring, which the draining rule and the asserts above rule out: nothing queued is overwritten; the entry
   goes to a slot no one reads, and the session is dead (KPNP_E_CLOSED from then on). */
static void ring_overflow(kpnp_session *s)
{
	s->dead = true;
}

bool kpnp_session_waiting(const kpnp_session *s)
{
	return s->act_n > 0u || s->ev_n > 0u || s->batch.on || kpnp_session_repl_waiting(s);
}

kpnp_result kpnp_session_gate(const kpnp_session *s, kpnp_time_us now)
{
	if (s == NULL || kpnp_time_lt(now, s->now)) {
		return KPNP_E_INVALID;
	}
	if (s->dead) {
		return KPNP_E_CLOSED;
	}
	if (!s->started || kpnp_session_waiting(s)) {
		return KPNP_E_STATE;
	}
	return KPNP_OK;
}

kpnp_result kpnp_session_gate_send(const kpnp_session *s, kpnp_time_us now)
{
	if (s == NULL || kpnp_time_lt(now, s->now)) {
		return KPNP_E_INVALID;
	}
	if (s->dead) {
		return KPNP_E_CLOSED;
	}
	if (!s->started || s->act_n > 0u || s->batch.on || kpnp_session_snap_tx_waiting(s)) {
		return KPNP_E_STATE;
	}
	return KPNP_OK;
}

kpnp_result kpnp_session_gate_files(const kpnp_session *s, kpnp_time_us now)
{
	if (s == NULL || kpnp_time_lt(now, s->now)) {
		return KPNP_E_INVALID;
	}
	if (s->dead) {
		return KPNP_E_CLOSED;
	}
	if (!s->started || s->act_n > 0u || s->batch.on) {
		return KPNP_E_STATE;
	}
	return KPNP_SESSION_EVENTS - s->ev_n < KPNP_SESSION_FILES_EVENTS ? KPNP_E_BUFFER : KPNP_OK;
}

kpnp_session_action *kpnp_session_act(kpnp_session *s, kpnp_session_action_kind kind, kpnp_msg_type t)
{
	uint32_t i = ring_slot(s->act_head, &s->act_n, KPNP_SESSION_ACTIONS);
	kpnp_session_action *a = i < KPNP_SESSION_ACTIONS ? &s->act[i] : &s->act_lost;

	if (a == &s->act_lost) {
		ring_overflow(s);
	}
	memset(a, 0, sizeof *a);
	a->kind = kind;
	a->msg_type = t;
	a->has_msg_type = true;
	a->expires = kpnp_time_never();
	return a;
}

kpnp_session_event *kpnp_session_event_push(kpnp_session *s, kpnp_session_ev_kind kind)
{
	uint32_t i = ring_slot(s->ev_head, &s->ev_n, KPNP_SESSION_EVENTS);
	kpnp_session_event *e = i < KPNP_SESSION_EVENTS ? &s->ev[i] : &s->ev_lost;

	if (e == &s->ev_lost) {
		ring_overflow(s);
	}
	memset(e, 0, sizeof *e);
	e->kind = kind;
	return e;
}

kpnp_result kpnp_session_fail(kpnp_session *s, uint32_t diag, kpnp_msg_type t)
{
	kpnp_session_action *a = kpnp_session_act(s, KPNP_SACT_PROTO_ERROR, t);
	const kpnp_diag_info *info = kpnp_diag_info_of(diag);

	a->diag = diag;
	a->code = KPNP_E_PROTOCOL;
	a->body = info != NULL ? info->text : kpnp_span_of(NULL, 0u);
	s->dead = true;
	return KPNP_E_PROTOCOL;
}

kpnp_session_action *kpnp_session_note(kpnp_session *s, uint32_t diag, kpnp_msg_type t)
{
	kpnp_session_action *a = kpnp_session_act(s, KPNP_SACT_DIAG, t);
	const kpnp_diag_info *info = kpnp_diag_info_of(diag);

	a->diag = diag;
	a->code = info != NULL ? info->code : KPNP_OK;
	return a;
}

void kpnp_session_send_scratch(kpnp_session *s, kpnp_msg_type t, size_t len)
{
	kpnp_session_action *a = kpnp_session_act(s, KPNP_SACT_SEND_S0, t);

	a->body = kpnp_span_of(s->scratch, len);
}

kpnp_mspan kpnp_session_scratch(const kpnp_session *s)
{
	return kpnp_mspan_of(s->scratch, s->scratch_cap);
}

/* The stream-0 bytes of a message, framed (6.2), counted at the end of what this side has sent. */
static void s0_count(kpnp_session *s, const kpnp_session_action *a)
{
	s->s0_end = kpnp_stream_off_of(s->s0_end.v + kpnp_framed_size(a->msg_type, a->body.n));
}

kpnp_result kpnp_session_note_direct_on_s0(kpnp_session *s, const kpnp_session_action *a)
{
	if (s == NULL || a == NULL || a->kind != KPNP_SACT_SEND_DIRECT) {
		return KPNP_E_INVALID;
	}
	s0_count(s, a);
	return KPNP_OK;
}

/* The ring's actions first, then the level batch's bodies, then a snapshot's parts. */
static kpnp_result action_take(kpnp_session *s, kpnp_session_action *out)
{
	kpnp_result r;

	if (s->act_n == 0u) {
		r = kpnp_session_batch_next(s, out);
		return r == KPNP_E_STATE ? kpnp_session_snap_tx_next(s, out) : r;
	}
	*out = s->act[s->act_head];
	s->act_head = (s->act_head + 1u) % KPNP_SESSION_ACTIONS;
	s->act_n--;
	return KPNP_OK;
}

kpnp_result kpnp_session_next_action(kpnp_session *s, kpnp_session_action *out)
{
	kpnp_result r;

	if (s == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = action_take(s, out);
	if (r == KPNP_OK && out->kind == KPNP_SACT_SEND_S0) {
		s0_count(s, out);
	}
	return r;
}

kpnp_result kpnp_session_next_event(kpnp_session *s, kpnp_session_event *out)
{
	if (s == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	if (s->ev_n == 0u) {
		return kpnp_session_repl_next_event(s, out);
	}
	*out = s->ev[s->ev_head];
	s->ev_head = (s->ev_head + 1u) % KPNP_SESSION_EVENTS;
	s->ev_n--;
	return KPNP_OK;
}

/* ---- creation ---- */

/* What create takes, in its order: the session, params (with the peer's HELLO), signon, the scratch, on a server
   the hold queue with its texts, and the replication half, each with its worst padding. */
size_t kpnp_session_need(const kpnp_params_config *cfg)
{
	size_t n;

	if (cfg == NULL) {
		return SIZE_MAX;
	}
	n = kpnp_size_add(sizeof(kpnp_session) + _Alignof(kpnp_session) - 1u, kpnp_params_need(cfg));
	n = kpnp_size_add(n, kpnp_signon_need());
	n = kpnp_size_add(n, kpnp_session_repl_need(cfg));
	if (cfg->side != KPNP_FROM_SERVER) {
		return kpnp_size_add(n, KPNP_SESSION_BODY_CLIENT);
	}
	n = kpnp_size_add(n, KPNP_SESSION_BODY_SERVER);
	return kpnp_size_add(n, kpnp_session_hold_need(cfg));
}

/* The parts in conn_arena after the session itself. */
static kpnp_result session_parts(kpnp_session *s, const kpnp_params_config *cfg)
{
	void *p = NULL;
	kpnp_result r = kpnp_params_create(s->conn_arena, cfg, &s->params);

	if (r == KPNP_OK) {
		r = kpnp_signon_create(s->conn_arena, cfg->side, &s->signon);
	}
	if (r == KPNP_OK) {
		s->scratch_cap = cfg->side == KPNP_FROM_SERVER ? KPNP_SESSION_BODY_SERVER : KPNP_SESSION_BODY_CLIENT;
		r = kpnp_arena_alloc(s->conn_arena, s->scratch_cap, 1u, &p);
		s->scratch = p;
	}
	if (r == KPNP_OK) {
		r = kpnp_session_hold_create(s);
	}
	if (r == KPNP_OK) {
		r = kpnp_session_repl_create(s);
	}
	return r;
}

kpnp_result kpnp_session_create(kpnp_arena *conn_arena, kpnp_arena *level_arena, const kpnp_params_config *cfg,
	kpnp_time_us now, kpnp_session **out)
{
	kpnp_arena_mark mark;
	kpnp_session *s;
	void *p = NULL;
	kpnp_result r;

	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (conn_arena == NULL || level_arena == NULL || cfg == NULL) {
		return KPNP_E_INVALID;
	}
	mark = kpnp_arena_mark_now(conn_arena);
	r = kpnp_arena_alloc(conn_arena, sizeof *s, _Alignof(kpnp_session), &p);
	if (r != KPNP_OK) {
		return r;
	}
	s = p;
	s->conn_arena = conn_arena;
	s->level_arena = level_arena;
	s->side = cfg->side;
	s->own = cfg->own;
	s->opened = now;
	s->now = now;
	s->level.size = (uint32_t)sizeof s->level;
	r = session_parts(s, cfg);
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(conn_arena, mark);
		return r;
	}
	*out = s;
	return KPNP_OK;
}

kpnp_result kpnp_session_start(kpnp_session *s, kpnp_time_us now)
{
	size_t len = 0u;
	kpnp_result r;

	if (s == NULL || kpnp_time_lt(now, s->now)) {
		return KPNP_E_INVALID;
	}
	if (s->started) {
		return KPNP_E_STATE;
	}
	if (s->side == KPNP_FROM_CLIENT) {
		r = kpnp_params_write_hello(s->params, kpnp_session_scratch(s), &len);
		if (r != KPNP_OK) {
			return r;
		}
		(void)kpnp_signon_on_own_hello(s->signon);
		kpnp_session_send_scratch(s, kpnp_msg_type_of(KPNP_MSG_HELLO), len);
	}
	s->now = now;
	s->started = true;
	return KPNP_OK;
}

/* ---- the replication half ---- */

size_t kpnp_session_repl_need(const kpnp_params_config *cfg)
{
	size_t n;

	if (cfg == NULL) {
		return SIZE_MAX;
	}
	if (cfg->side == KPNP_FROM_SERVER) {
		n = sizeof(struct kpnp_session_srv) + _Alignof(struct kpnp_session_srv) - 1u;
		n = kpnp_size_add(n, kpnp_session_snap_tx_need(cfg));
	} else {
		n = sizeof(struct kpnp_session_cli) + _Alignof(struct kpnp_session_cli) - 1u;
		n = kpnp_size_add(n, kpnp_session_snap_rx_need(cfg));
	}
	n = kpnp_size_add(n, kpnp_session_input_need(cfg));
	n = kpnp_size_add(n, kpnp_session_decl_need(cfg));
	n = kpnp_size_add(n, kpnp_session_events_need(cfg));
	n = kpnp_size_add(n, kpnp_session_gamebytes_need(cfg));
	return kpnp_size_add(n, kpnp_session_files_need(cfg));
}

/* The side's struct of areas, empty. */
static kpnp_result repl_half(kpnp_session *s)
{
	void *p = NULL;
	kpnp_result r;

	if (s->side == KPNP_FROM_SERVER) {
		r = kpnp_arena_alloc(s->conn_arena, sizeof *s->srv, _Alignof(struct kpnp_session_srv), &p);
		if (r == KPNP_OK) {
			s->srv = p;
			memset(s->srv, 0, sizeof *s->srv);
		}
		return r;
	}
	r = kpnp_arena_alloc(s->conn_arena, sizeof *s->cli, _Alignof(struct kpnp_session_cli), &p);
	if (r == KPNP_OK) {
		s->cli = p;
		memset(s->cli, 0, sizeof *s->cli);
	}
	return r;
}

kpnp_result kpnp_session_repl_create(kpnp_session *s)
{
	kpnp_result r = repl_half(s);

	if (r == KPNP_OK) {
		r = kpnp_session_input_create(s);
	}
	if (r == KPNP_OK) {
		r = kpnp_session_decl_create(s);
	}
	if (r == KPNP_OK) {
		r = s->srv != NULL ? kpnp_session_snap_tx_create(s) : kpnp_session_snap_rx_create(s);
	}
	if (r == KPNP_OK) {
		r = kpnp_session_events_create(s);
	}
	if (r == KPNP_OK) {
		r = kpnp_session_gamebytes_create(s);
	}
	if (r == KPNP_OK) {
		r = kpnp_session_files_create(s);
	}
	return r;
}

void kpnp_session_repl_on_level(kpnp_session *s, kpnp_level_serial serial)
{
	kpnp_arena *level;

	kpnp_session_decl_on_level(s, serial, s->srv != NULL ? NULL : s->level_arena);
	level = s->srv != NULL ? kpnp_session_decl_block(s) : s->level_arena;
	kpnp_session_input_on_level(s, serial, level);
	if (s->srv != NULL) {
		kpnp_session_snap_tx_on_level(s, serial, level);
	} else {
		kpnp_session_snap_rx_on_level(s, serial, level);
	}
	kpnp_session_events_on_level(s, serial, level);
	kpnp_session_gamebytes_on_level(s, serial, level);
	kpnp_session_files_on_level(s, serial, level);
}

kpnp_result kpnp_session_repl_next_event(kpnp_session *s, kpnp_session_event *out)
{
	/* a CEVENT the input area's cursor released goes before that INPUT's later commands */
	kpnp_result r = kpnp_session_events_next_event(s, out);

	if (r == KPNP_E_STATE) {
		r = kpnp_session_input_next_event(s, out);
	}
	if (r == KPNP_E_STATE) {
		r = kpnp_session_gamebytes_next_event(s, out);
	}
	if (r == KPNP_E_STATE) {
		r = kpnp_session_files_next_event(s, out);
	}
	return r;
}

bool kpnp_session_repl_waiting(const kpnp_session *s)
{
	return kpnp_session_input_waiting(s) || kpnp_session_events_waiting(s) || kpnp_session_gamebytes_waiting(s) ||
	       kpnp_session_files_waiting(s) || kpnp_session_snap_tx_waiting(s);
}

/* ---- the tick ---- */

kpnp_result kpnp_session_tick(kpnp_session *s, kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	s->now = now;
	kpnp_session_hold_release(s);
	return KPNP_OK;
}

/* ---- PARAM and ENTER ---- */

kpnp_result kpnp_session_send_param(kpnp_session *s, const kpnp_param_update *p, kpnp_time_us now)
{
	size_t len = 0u;
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (p == NULL) {
		return KPNP_E_INVALID;
	}
	if (!kpnp_signon_own_hello_sent(s->signon)) {
		return KPNP_E_STATE;
	}
	r = kpnp_params_write_param(s->params, p, kpnp_session_scratch(s), &len);
	if (r != KPNP_OK) {
		return r;
	}
	s->now = now;
	kpnp_session_send_scratch(s, kpnp_msg_type_of(KPNP_MSG_PARAM), len);
	return KPNP_OK;
}

/* The body is written first, which changes nothing; the sign-on state then takes the ENTER. Its refusal (a serial
   not that of a level whose READY was read, or an ENTER sent before) is the call's KPNP_E_STATE, and so is a serial
   the writer refuses, which no level has. */
kpnp_result kpnp_session_send_enter(kpnp_session *s, kpnp_level_serial serial, kpnp_time_us now)
{
	uint32_t diag = 0u;
	size_t len = 0u;
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->side != KPNP_FROM_CLIENT) {
		return KPNP_E_INVALID;
	}
	if (kpnp_serial_body_write(serial, kpnp_span_of(NULL, 0u), kpnp_session_scratch(s), &len) != KPNP_OK ||
	    kpnp_signon_on_enter(s->signon, serial, &diag) != KPNP_OK) {
		return KPNP_E_STATE;
	}
	s->now = now;
	kpnp_session_send_scratch(s, kpnp_msg_type_of(KPNP_MSG_ENTER), len);
	return KPNP_OK;
}

/* ---- close reasons, counters, accessors ---- */

bool kpnp_session_close_reason_allowed(const kpnp_session *s, kpnp_close_reason r)
{
	if (s == NULL) {
		return false;
	}
	if (r.v <= KPNP_CLOSE_CANNOT_HOLD) {
		return true;
	}
	return r.v >= KPNP_EXT_BASE_MIN && kpnp_params_ext_owns(s->params, r.v);
}

kpnp_close_reason kpnp_session_map_peer_close(const kpnp_session *s, kpnp_close_reason r)
{
	if (s == NULL || s->side != KPNP_FROM_CLIENT || kpnp_session_close_reason_allowed(s, r)) {
		return r;
	}
	return kpnp_close_reason_of(KPNP_CLOSE_PROTOCOL);
}

void kpnp_session_fill_stats(const kpnp_session *s, kpnp_conn_stats *st)
{
	if (s == NULL || st == NULL) {
		return;
	}
	st->levels = kpnp_signon_levels_count(s->signon);
	st->level = kpnp_signon_serial(s->signon);
	if (s->srv != NULL) {
		kpnp_session_snap_tx_stats(s, st);
	} else {
		kpnp_session_snap_rx_stats(s, st);
	}
}

const kpnp_params *kpnp_session_params(const kpnp_session *s)
{
	return s != NULL ? s->params : NULL;
}

const kpnp_signon *kpnp_session_signon(const kpnp_session *s)
{
	return s != NULL ? s->signon : NULL;
}

const kpnp_level *kpnp_session_level_current(const kpnp_session *s)
{
	if (s == NULL || s->side != KPNP_FROM_CLIENT || kpnp_signon_levels_count(s->signon) == 0u) {
		return NULL;
	}
	return &s->level;
}

kpnp_result kpnp_session_set_demo_reader(kpnp_session *s)
{
	if (s == NULL || s->side != KPNP_FROM_CLIENT) {
		return KPNP_E_INVALID;
	}
	return kpnp_signon_set_reader(s->signon);
}
