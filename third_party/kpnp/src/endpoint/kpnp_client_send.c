/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's events to the server (9.5): the caller's row through its binding of the class, and the CEVENT the
   session sends with it within the class's rate. */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "codec/kpnp_bind.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events.h"
#include "endpoint/kpnp_client_impl.h"

/* 9.5: the row may be NULL (a class whose row size is 0); the library checks that against the class. */
static kpnp_result check_cevent_out(const kpnp_cevent_out *e)
{
	kpnp_result r = kpnp_check_size(e->size, sizeof *e, sizeof *e);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_class(e->cls) || !kpnp_arg_flag(e->reliable) || !kpnp_arg_pad_zero(&e->pad, sizeof e->pad)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* The connection, connected and not closing, as for every message the caller sends. */
static kpnp_result cevent_gate(const kpnp_client *c)
{
	kpnp_result r = kpnp_cli_live(c);

	if (r != KPNP_OK) {
		return r;
	}
	if (c->state != KPNP_CLI_KPNP) {
		return KPNP_E_STATE;
	}
	if (kpnp_endpump_closing(&c->conn)) {
		return KPNP_E_CLOSED;
	}
	return c->connected ? KPNP_OK : KPNP_E_STATE;
}

/* 9.5: the row of e as wire values of its class (c->wire): KPNP_E_STATE for a class the current level has not
   declared as kind 5, KPNP_E_CANNOT_HOLD for one no binding of the caller holds, KPNP_E_INVALID for a NULL row of
   a class whose rows have bytes; kpnp_bind_from_row's KPNP_E_RANGE. */
static kpnp_result cevent_wire(kpnp_client *c, const kpnp_cevent_out *e)
{
	static const uint8_t none = 0u; /* a row of no bytes: the binding reads nothing from it */
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(c->conn.sess);
	const kpnp_class *cls = ctx != NULL ? ctx->class_of(ctx->user, e->cls) : NULL;
	size_t row_size = 0u;
	const kpnp_binding *b = kpnp_session_decl_binding(c->conn.sess, e->cls, &row_size);
	kpnp_classdef d;

	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	if (cls == NULL || kpnp_class_info(cls, &d) != KPNP_OK || d.kind != KPNP_KIND_CLIENT_EVENT) {
		return KPNP_E_STATE;
	}
	if (b == NULL) {
		return KPNP_E_CANNOT_HOLD;
	}
	if (e->row == NULL && row_size != 0u) {
		return KPNP_E_INVALID;
	}
	/* 9.5: the fields the binding does not hold stay zero */
	memset(c->wire, 0, d.field_count * sizeof *c->wire);
	return kpnp_bind_from_row(b, e->row != NULL ? e->row : &none, c->wire);
}

/* 9.5 */
kpnp_result kpnp_client_cevent(kpnp_client *c, const kpnp_cevent_out *e)
{
	kpnp_session_send_room room;
	kpnp_session_cevent_out out;
	kpnp_result r;

	if (c == NULL || e == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_cevent_out(e);
	if (r == KPNP_OK) {
		r = cevent_gate(c);
	}
	if (r == KPNP_OK) {
		r = cevent_wire(c, e);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_endpump_send_room(&c->conn, c->now, &room);
	memset(&out, 0, sizeof out);
	out.cls = e->cls;
	out.row = c->wire;
	out.after = c->cmd_sent; /* 9.5: the newest command created */
	out.reliable = e->reliable != 0u;
	out.s0 = kpnp_endpump_s0_room(&c->conn);
	out.direct = room.room;
	out.direct_max = room.direct_max;
	out.entry = room.entry;
	r = kpnp_session_events_cevent(c->conn.sess, &out, c->now);
	kpnp_cli_drain(c);
	kpnp_cli_check_end(c);
	return r;
}
