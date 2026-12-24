/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's snapshots (8.1, 8.4, 4.6): one client's view of the newest tick, and whether one is due.

   A snapshot is made at the call and its parts are queued in delivery before the call returns: the encoder and the
   part buffer are the server's (one each, beside the tick store, kpnp_server_tick.c), so no part outlives the call.
   The session's snap_tx area (conn/kpnp_session_snap_tx.h) makes it and gives the parts; the room it is made in is
   the pump's send room (kpnp_endpump_send_room), which leaves out what the session holds for its next flush.

   The interval. The one the client was last told (4.6), counted in ticks of the level. When the parameter state
   says a new one is due (the first snapshot, the first after a level of another tick length, a client's
   "snap_usec" that changes it), the new one is the application's (kpnp_server_param) if it set one, else the
   client's "snap_usec", taken up to whole ticks of the level, one tick at least; the PARAM that tells it goes on
   stream 0 before the SNAP. */

#include <string.h>

#include "codec/kpnp_bind.h"
#include "codec/kpnp_layout.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_session_snap_tx.h"
#include "endpoint/kpnp_server_impl.h"
#include "kpnp/diag.h"
#include "sm/kpnp_params.h"

/* The text of a CLOSE for a snapshot the client's limits cannot hold: the prefix, the fault's words and two
   numbers of at most 20 digits. */
#define SNAP_TEXT_MAX 128u
#define SNAP_TEXT "the snapshot needs more than the client's limits: "

/* ---- the interval ---- */

/* 4.6: the interval in whole ticks of the level, one at least: the one told, or the one to tell when it is due
   (the file's header). */
static uint64_t interval_ticks(const kpnp_server *s, const kpnp_srv_slot *x)
{
	const kpnp_params *p = kpnp_session_params(x->conn.sess);
	const kpnp_param_limits *peer = kpnp_params_peer_limits(p);
	uint64_t tick = s->level.tick_usec;
	uint64_t app = kpnp_params_snap_app(p).v;
	uint64_t v = kpnp_params_snap_interval_sent(p).v;
	uint64_t n;

	if (kpnp_params_snap_usec_due(p)) {
		v = app != 0u ? app : (peer != NULL ? peer->snap_interval.v : 0u);
	}
	if (tick == 0u) {
		return 1u;
	}
	n = v / tick + (v % tick != 0u ? 1u : 0u);
	return n == 0u ? 1u : n;
}

/* The newest tick of the current level, when one is stored. */
static bool stored_tick(const kpnp_server *s, kpnp_tick *newest)
{
	return s->have_level && s->ts != NULL && s->ts_level == s->level_gen &&
	       kpnp_tickstore_newest(s->ts, newest) == KPNP_OK;
}

/* 8.1, 4.6 */
kpnp_result kpnp_server_snapshot_due(const kpnp_server *s, kpnp_conn_id c, kpnp_time_us now, bool *due)
{
	const kpnp_srv_slot *x;
	kpnp_tick newest = kpnp_tick_of(0u);

	(void)now; /* the interval is counted in ticks */
	if (s == NULL || !kpnp_conn_id_valid(c) || due == NULL) {
		return KPNP_E_INVALID;
	}
	*due = false;
	x = kpnp_srv_find(s, c);
	if (x == NULL || x->state == KPNP_SLOT_ENDED || (x->state == KPNP_SLOT_ACTIVE && kpnp_srv_ending(x))) {
		return KPNP_E_CLOSED;
	}
	if (x->state != KPNP_SLOT_ACTIVE || x->level_gen != s->level_gen || !stored_tick(s, &newest)) {
		return KPNP_OK;
	}
	return kpnp_session_snap_tx_due(x->conn.sess, newest, interval_ticks(s, x), due);
}

/* ---- the steps of a snapshot ---- */

/* 11.1, 7.2: the connection may be sent a snapshot: it has the current level, a tick of it is stored, its ENTER is
   read and its level batch acknowledged (KPNP_E_STATE). Then the player's class: the level's class of kind 2, else
   KPNP_E_INVALID, as is a NULL row for a class whose rows are not empty. */
static kpnp_result snap_gate(const kpnp_server *s, const kpnp_srv_slot *x, const kpnp_view *v,
	const kpnp_srv_class **pk)
{
	kpnp_tick newest = kpnp_tick_of(0u);

	if (x->state != KPNP_SLOT_ACTIVE || x->level_gen != s->level_gen || !stored_tick(s, &newest) ||
	    !kpnp_session_snap_tx_ready(x->conn.sess)) {
		return KPNP_E_STATE;
	}
	*pk = kpnp_srv_class_of(s, v->player_class);
	if (*pk == NULL || (*pk)->cls->kind != KPNP_KIND_PLAYER || (*pk)->binding == NULL ||
	    (v->player_row == NULL && (*pk)->row_size != 0u)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 4.6, REQ-PARAM-004: the PARAM that tells the interval, before the SNAP, when the client has not been told it;
   KPNP_E_BUFFER when stream 0 has no room for it. It stays queued whatever the snapshot then does. */
static kpnp_result snap_param(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_param_update u;
	kpnp_result r;

	if (!kpnp_params_snap_usec_due(kpnp_session_params(x->conn.sess))) {
		return KPNP_OK;
	}
	if (kpnp_endpump_s0_room(&x->conn) < KPNP_ENDPUMP_PARAM_ROOM) {
		return KPNP_E_BUFFER;
	}
	memset(&u, 0, sizeof u);
	u.has_snap_interval = true;
	u.snap_interval = kpnp_dur_of(interval_ticks(s, x) * s->level.tick_usec);
	r = kpnp_session_send_param(x->conn.sess, &u, s->now);
	kpnp_srv_drain(s, x);
	return r;
}

/* t's bytes at at in b (cap bytes); the end. */
static size_t text_put(uint8_t *b, size_t at, size_t cap, const char *t)
{
	size_t n = strlen(t);
	size_t k;

	n = n < cap - at ? n : cap - at;
	for (k = 0u; k < n; k++) {
		b[at + k] = (uint8_t)t[k]; /* text, not a string: no zero is written */
	}
	return at + n;
}

/* v in decimal at at in b (cap bytes); the end. The digits are written here: the library takes nothing from
   <stdio.h>. */
static size_t text_num(uint8_t *b, size_t at, size_t cap, uint64_t v)
{
	char d[21];
	size_t k = sizeof d - 1u;

	d[k] = '\0';
	do {
		d[--k] = (char)('0' + (int)(v % 10u));
		v /= 10u;
	} while (v != 0u && k > 0u);
	return text_put(b, at, cap, d + k);
}

/* 5.6, 7.6: the CLOSE text of a fault of the encoder, into b; its length. */
static size_t fault_text(const kpnp_snapenc_fault *f, uint8_t *b)
{
	size_t n = text_put(b, 0u, SNAP_TEXT_MAX, SNAP_TEXT);

	switch (f->what) {
	case KPNP_SNAPENC_FAULT_ENTITY:
		n = text_put(b, n, SNAP_TEXT_MAX, "entity ");
		n = text_num(b, n, SNAP_TEXT_MAX, f->entity.v);
		break;
	case KPNP_SNAPENC_FAULT_FIELD:
		n = text_put(b, n, SNAP_TEXT_MAX, "entity field value ");
		n = text_num(b, n, SNAP_TEXT_MAX, f->value);
		break;
	default:
		n = text_put(b, n, SNAP_TEXT_MAX, "record bytes ");
		n = text_num(b, n, SNAP_TEXT_MAX, (uint64_t)f->bytes);
		break;
	}
	n = text_put(b, n, SNAP_TEXT_MAX, f->what == KPNP_SNAPENC_FAULT_RECORD ? ", part bytes " : ", max_entities ");
	return text_num(b, n, SNAP_TEXT_MAX, (uint64_t)f->limit);
}

/* 7.6, 5.6: the client's limits cannot hold the snapshot: the connection closes with reason 2. */
static kpnp_result snap_close(kpnp_server *s, kpnp_srv_slot *x, const kpnp_snapenc_fault *f)
{
	uint8_t text[SNAP_TEXT_MAX];
	size_t n = fault_text(f, text);

	kpnp_srv_close_limits(s, x, kpnp_span_of(text, n));
	return KPNP_E_CLOSED;
}

/* 8.4: the parts of older snapshots that gave way to this one's in delivery's queue, each counted
   KPNP_DIAG_SNAP_DROPPED, and in the area's snaps_dropped. */
static void snap_replaced(kpnp_server *s, kpnp_srv_slot *x, uint64_t before)
{
	const kpnp_diag_info *info = kpnp_diag_info_of((uint32_t)KPNP_DIAG_SNAP_DROPPED);
	kpnp_msg_type t = kpnp_msg_type_of(KPNP_MSG_SNAP);
	uint64_t n = kpnp_delivery_parts_replaced(x->conn.d) - before;
	uint64_t i;

	for (i = 0u; i < n && info != NULL; i++) {
		(void)kpnp_delivery_note_survived(x->conn.d, (uint32_t)KPNP_DIAG_SNAP_DROPPED, info->code, &t, s->now);
	}
	kpnp_session_snap_tx_note_dropped(x->conn.sess, n);
}

/* The snapshot's input: the server's encoder, store and part buffer, the connection's slot and figures, and the
   declaration numbers of the level. */
static void snap_in_of(kpnp_server *s, const kpnp_srv_slot *x, const kpnp_view *v, kpnp_session_snap_in *in)
{
	kpnp_srv_decl_nums nums;

	kpnp_srv_decl_nums_of(s, &nums);
	in->enc = s->enc;
	in->ts = s->ts;
	in->client = (size_t)(x - s->slot);
	in->input = v->input_applied;
	in->vis = v->vis;
	in->visible = v->visible;
	in->visible_count = v->visible_count;
	in->class_decl = nums.class_decl;
	in->class_count = nums.class_count;
	in->baseline_decl = nums.baseline_decl;
	in->baseline_count = nums.baseline_count;
	in->baseline_most = nums.baseline_most;
	in->baseline_most_count = nums.baseline_most_count;
	in->interval = kpnp_dur_of(interval_ticks(s, x) * s->level.tick_usec);
	in->out = s->snap_out;
}

/* The snapshot made and its parts queued: KPNP_OK, KPNP_E_CLOSED after a close for the client's limits, or what
   the store or the area refused (KPNP_E_NOMEM: none is made, the connection stays). */
static kpnp_result snap_make(kpnp_server *s, kpnp_srv_slot *x, const kpnp_view *v, const kpnp_srv_class *pk)
{
	const kpnp_param_limits *peer = kpnp_params_peer_limits(kpnp_session_params(x->conn.sess));
	kpnp_session_send_room room;
	kpnp_session_snap_in in;
	kpnp_snapenc_out made;
	uint64_t before;
	kpnp_result r = KPNP_OK;

	if (peer == NULL) {
		return KPNP_E_STATE; /* ENTER is read: never without the client's HELLO */
	}
	if (!kpnp_session_snap_tx_made(x->conn.sess)) {
		r = kpnp_srv_tick_client(s, x, peer->history); /* 8.3: the first of the level begins its history */
	}
	if (r != KPNP_OK) {
		return r;
	}
	memset(&in, 0, sizeof in);
	memset(&made, 0, sizeof made);
	snap_in_of(s, x, v, &in);
	/* what was given before goes first (9.1, 9.2): the parts take the free bytes with nothing held back */
	r = kpnp_session_flush(x->conn.sess, s->now);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_drain(s, x);
	kpnp_endpump_send_room(&x->conn, s->now, &room);
	in.room = &room;
	in.player.cls = pk->cls;
	in.player.row = s->wire;
	in.made = &made;
	before = kpnp_delivery_parts_replaced(x->conn.d);
	r = kpnp_session_snap_tx_begin(x->conn.sess, &in, s->now);
	if (r == KPNP_E_LIMIT) {
		return snap_close(s, x, &made.fault);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_drain(s, x); /* every part goes now, or is forgotten: none outlives the call */
	snap_replaced(s, x, before);
	kpnp_srv_check_end(s, x);
	return KPNP_OK;
}

/* 8.1 */
kpnp_result kpnp_server_snapshot(kpnp_server *s, kpnp_conn_id c, const kpnp_view *v)
{
	static const uint8_t none = 0u; /* a row of no bytes: the binding reads nothing from it */
	const kpnp_srv_class *pk = NULL;
	kpnp_srv_slot *x = NULL;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || v == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_view(v);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_settle(s);
	r = kpnp_srv_open_conn(s, c, &x);
	if (r == KPNP_OK) {
		r = snap_gate(s, x, v, &pk);
	}
	if (r != KPNP_OK) {
		return r;
	}
	/* 14.3: the player row judged and turned into wire values once, over its class's start row */
	kpnp_class_start_row(pk->cls, s->wire);
	r = kpnp_bind_from_row(pk->binding, v->player_row != NULL ? v->player_row : &none, s->wire);
	if (r == KPNP_OK) {
		r = snap_param(s, x);
	}
	return r == KPNP_OK ? snap_make(s, x, v, pk) : r;
}
