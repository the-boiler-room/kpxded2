/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's events to one client (9.1): the caller's row through the binding of its class, judged as a tick's
   rows are (kpnp_bind_from_row), and the connection's session (conn/kpnp_session_events.h), which joins the records
   of one tick and way until the next poll. The room it may take is delivery's as it stands at the call, less what
   the session holds. */

#include <stdint.h>
#include <string.h>

#include "codec/kpnp_bind.h"
#include "codec/kpnp_layout.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events.h"
#include "endpoint/kpnp_server_impl.h"

/* 7.2, REQ-CLASS-015: whether the connection's client has acknowledged the CLASSDEF of class id (the rule of
   kpnp_srv_decl_nums). */
static bool class_acked(const kpnp_server *s, const kpnp_srv_slot *x, kpnp_class_id id)
{
	uint64_t acked = kpnp_session_decl_acked(x->conn.sess);
	kpnp_srv_decl_nums n;
	uint32_t num;

	kpnp_srv_decl_nums_of(s, &n);
	if (n.class_decl == NULL) {
		return acked > 0u;
	}
	num = id.v < n.class_count ? n.class_decl[id.v] : 0u;
	return num != 0u && num <= acked;
}

/* The record of e for the connection of slot x, with what delivery lets it take now; an unreliable one not sent
   within one snapshot interval (the "snap_usec" the client was told, 4.6, one tick of the level at least) is
   dropped. */
static void event_of(const kpnp_server *s, const kpnp_srv_slot *x, const kpnp_event_out *e, kpnp_session_event_out *out)
{
	uint64_t sent = kpnp_params_snap_interval_sent(kpnp_session_params(x->conn.sess)).v;
	uint64_t wait = sent > s->level.tick_usec ? sent : s->level.tick_usec;

	memset(out, 0, sizeof *out);
	out->cls = e->cls;
	out->row = s->wire;
	out->tick = e->tick;
	out->predicted = e->predicted;
	out->reliable = e->reliable != 0u;
	out->acked = class_acked(s, x, e->cls);
	out->s0 = kpnp_endpump_s0_room(&x->conn);
	out->direct = kpnp_endpump_ungrouped_room(&x->conn); /* gives way to none */
	out->direct_max = kpnp_delivery_direct_max(x->conn.d);
	out->entry = KPNP_DELIVERY_DIRECT_ENTRY;
	out->expires = kpnp_time_of(s->now.v > UINT64_MAX - wait ? UINT64_MAX : s->now.v + wait);
}

/* 9.1: the row of e as wire values of its class (s->wire): KPNP_E_INVALID for a class of the level that is not
   of kind 3 or a NULL row of a class whose rows have bytes; kpnp_bind_from_row's KPNP_E_RANGE. */
static kpnp_result event_wire(kpnp_server *s, const kpnp_event_out *e)
{
	static const uint8_t none = 0u; /* a row of no bytes: the binding reads nothing from it */
	const kpnp_srv_class *k = kpnp_srv_class_of(s, e->cls);
	kpnp_classdef d;

	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	if (k == NULL || k->cls->kind != KPNP_KIND_EVENT || (e->row == NULL && k->row_size != 0u) ||
	    kpnp_class_info(k->cls, &d) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	memset(s->wire, 0, d.field_count * sizeof *s->wire);
	return kpnp_bind_from_row(k->binding, e->row != NULL ? e->row : &none, s->wire);
}

/* 9.1, 11.1 */
kpnp_result kpnp_server_send_event(kpnp_server *s, kpnp_conn_id c, const kpnp_event_out *e)
{
	kpnp_session_event_out out;
	kpnp_srv_slot *x;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || e == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_event_out(e);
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
	r = event_wire(s, e);
	if (r != KPNP_OK) {
		return r;
	}
	event_of(s, x, e, &out);
	r = kpnp_session_events_send(x->conn.sess, &out, s->now);
	kpnp_srv_drain(s, x); /* a record that does not join leaves the body before it waiting */
	kpnp_srv_check_end(s, x);
	return r;
}
