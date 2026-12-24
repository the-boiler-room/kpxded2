/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's movement commands (10): the caller's row through its binding of the level's input class, and the
   INPUT the session sends with it. */

#include <string.h>

#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_input.h"
#include "endpoint/kpnp_client_impl.h"

/* The binding of the current level's input class (the decl area's, kpnp_session_decl_binding), into c->input.
   KPNP_E_STATE before the first level, and when the level has no input class or the caller's bindings hold none. */
static kpnp_result input_binding(kpnp_client *c)
{
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(c->conn.sess);
	const kpnp_class *cls = ctx != NULL ? ctx->input_class : NULL;
	kpnp_classdef d;

	if (kpnp_level_serial_is_none(kpnp_signon_serial(kpnp_session_signon(c->conn.sess))) || cls == NULL) {
		return KPNP_E_STATE;
	}
	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	if (kpnp_class_info(cls, &d) != KPNP_OK) {
		return KPNP_E_STATE;
	}
	c->input.binding = kpnp_session_decl_binding(c->conn.sess, d.id, &c->input.row_size);
	c->input.fields = d.field_count;
	return c->input.binding != NULL ? KPNP_OK : KPNP_E_STATE;
}

/* The connection, connected and not closing, as for every message the caller sends. */
static kpnp_result command_gate(const kpnp_client *c)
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

/* 10: the row may be NULL for an input class whose row size is 0. */
kpnp_result kpnp_client_command(kpnp_client *c, const void *cmd_row, kpnp_time_us now, kpnp_cmd_num *num)
{
	static const uint8_t none = 0u; /* a row of no bytes: the binding reads nothing from it */
	kpnp_session_send_room room;
	kpnp_result r;

	if (c == NULL || num == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_cli_call_ok(c, now);
	if (r == KPNP_OK) {
		r = command_gate(c);
	}
	if (r == KPNP_OK) {
		r = input_binding(c);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (cmd_row == NULL && c->input.row_size != 0u) {
		return KPNP_E_INVALID;
	}
	/* 10: the fields the binding does not hold stay zero */
	memset(c->wire, 0, c->input.fields * sizeof *c->wire);
	r = kpnp_bind_from_row(c->input.binding, cmd_row != NULL ? cmd_row : &none, c->wire);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_endpump_send_room(&c->conn, c->now, &room);
	r = kpnp_session_input_command(c->conn.sess, c->wire, &room, c->now, num);
	if (r == KPNP_OK) {
		c->cmd_gap = kpnp_cmd_num_is_none(c->cmd_sent) ? kpnp_dur_of(0u) : kpnp_time_since(c->now, c->cmd_at);
		c->cmd_sent = *num; /* 10: a console command from now on follows it */
		c->cmd_at = c->now;
		c->ack_held = false; /* the INPUT names the newest snapshot held */
	}
	kpnp_cli_drain(c);
	kpnp_cli_check_end(c);
	return r;
}
