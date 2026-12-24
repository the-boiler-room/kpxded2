/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The game's bytes to one client (9.2, 9.3): LEGACY and GAMEDATA, one unit a call, through the connection's
   session (conn/kpnp_session_gamebytes.h), which tests the unit, holds an unreliable one back before ENTER and
   joins the units sent one way into one message until its next flush (at the poll, and before a level). The room
   it may take is delivery's as it stands at the call, less the bytes the session holds. */

#include <stdint.h>

#include "conn/kpnp_session_gamebytes.h"
#include "endpoint/kpnp_server_impl.h"
#include "kpnp/codec/gamebytes.h"

/* The unit of g, with what delivery lets it take now; an unreliable one not sent within one snapshot interval
   (the "snap_usec" the client was told, 4.6, one tick of the level at least) is dropped, as an unreliable message
   of protocol 32 goes in the next frame or never. */
static void unit_of(const kpnp_server *s, const kpnp_srv_slot *x, const kpnp_game_bytes *g, kpnp_session_unit *out)
{
	uint64_t sent = kpnp_params_snap_interval_sent(kpnp_session_params(x->conn.sess)).v;
	uint64_t wait = sent > s->level.tick_usec ? sent : s->level.tick_usec;

	out->type = kpnp_msg_type_of(g->kind == KPNP_GB_LEGACY ? KPNP_MSG_LEGACY : KPNP_MSG_GAMEDATA);
	out->bytes = g->unit;
	out->reliable = g->reliable != 0u;
	out->s0 = kpnp_endpump_s0_room(&x->conn);
	out->direct = kpnp_endpump_ungrouped_room(&x->conn); /* gives way to none */
	out->direct_max = kpnp_delivery_direct_max(x->conn.d);
	out->entry = KPNP_DELIVERY_DIRECT_ENTRY;
	out->expires = kpnp_time_of(s->now.v > UINT64_MAX - wait ? UINT64_MAX : s->now.v + wait);
}

/* 9.2: the unit asked for the connection's end: 9 is reason 0, 10 reason 6, as they end a protocol 32 client's. */
static kpnp_result unit_close(kpnp_server *s, kpnp_srv_slot *x, uint32_t verdict)
{
	uint64_t reason = verdict == KPNP_UNIT_CLOSE_RESTART ? KPNP_CLOSE_RESTART : KPNP_CLOSE_FINISHED;
	kpnp_result r = kpnp_delivery_close(x->conn.d, kpnp_close_reason_of(reason), kpnp_span_of(NULL, 0u), s->now);

	kpnp_srv_check_end(s, x);
	return r == KPNP_E_CLOSED ? KPNP_E_CLOSED : KPNP_OK;
}

/* 9.2, 9.3, 11.1 */
kpnp_result kpnp_server_game_bytes(kpnp_server *s, kpnp_conn_id c, const kpnp_game_bytes *g)
{
	kpnp_session_unit u;
	uint32_t verdict = KPNP_UNIT_NEVER;
	kpnp_srv_slot *x;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || g == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_game_bytes(g);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_settle(s);
	r = kpnp_srv_open_conn(s, c, &x);
	if (r != KPNP_OK) {
		return r;
	}
	/* 11.1: the connection has been sent the current level (kpnp_server_level) */
	if (x->state != KPNP_SLOT_ACTIVE || !s->have_level || x->level_gen != s->level_gen) {
		return KPNP_E_STATE;
	}
	unit_of(s, x, g, &u);
	r = kpnp_session_gamebytes_send(x->conn.sess, &u, s->now, &verdict);
	kpnp_srv_drain(s, x); /* a refused unit may leave its diagnostic waiting */
	if (r == KPNP_OK && (verdict == KPNP_UNIT_CLOSE_FINISHED || verdict == KPNP_UNIT_CLOSE_RESTART)) {
		return unit_close(s, x, verdict);
	}
	kpnp_srv_check_end(s, x);
	return r;
}
