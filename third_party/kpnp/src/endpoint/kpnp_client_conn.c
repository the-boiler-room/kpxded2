/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's connection (4.4, 4.6, 5.1, 5.5, 5.6, 7.2, 10, 11.1): its drive over the shared pump of
   kpnp_endpump.h, the first datagram's five seconds, the end of the connection, and the calls that act on it:
   datagram, poll, close, enter, param, console and userinfo, and class_field, which reads the level. */

#include <string.h>

#include "base/kpnp_bytes.h"
#include "endpoint/kpnp_client_impl.h"
#include "endpoint/kpnp_endargs.h"
#include "sm/kpnp_signon.h"

/* ---- the drive ---- */

/* Where the pump hands this client's events and, for a recording, its messages. */
static kpnp_endsink sink_of(kpnp_client *c)
{
	return (kpnp_endsink){.f = kpnp_cli_sink, .owner = c, .ring = &c->ring, .store = &c->store,
	                      .tap = kpnp_cli_demo_tap};
}

void kpnp_cli_drain(kpnp_client *c)
{
	const kpnp_endsink k = sink_of(c);

	kpnp_endpump_drain(&c->conn, c->now, &k);
	kpnp_cli_files_after(c);
}

kpnp_result kpnp_cli_feed(kpnp_client *c)
{
	const kpnp_endsink k = sink_of(c);
	kpnp_result r = kpnp_endpump_feed(&c->conn, c->now, &k);

	kpnp_cli_files_after(c);
	return r;
}

/* kpnp/diag.h: a diagnostic that does not end the connection, as KPNP_CEV_DIAGNOSTIC. */
static void diag_in(void *owner, const kpnp_ev_diag *g)
{
	kpnp_cli_event *e = kpnp_cli_push(owner, KPNP_CEV_DIAGNOSTIC, false);

	e->ev.u.diagnostic = *g;
}

void kpnp_cli_check_end(kpnp_client *c)
{
	kpnp_delivery_end_info e;
	kpnp_endclose end;

	if (c->state != KPNP_CLI_KPNP) {
		return;
	}
	kpnp_endpump_diags(&c->conn, &c->ring, diag_in, c);
	if (!kpnp_endpump_end_ready(&c->conn, c->now, &e)) {
		return;
	}
	kpnp_endpump_end_of(&c->conn, &e, &end);
	/* REQ-CLOSE-009: a reason the client does not know is 1; REQ-CLOSE-004: 6 as it is, the engine's to act on */
	if (e.cause == KPNP_DCAUSE_PEER) {
		end.reason = kpnp_session_map_peer_close(c->conn.sess, e.reason);
	}
	if (c->close_cause != 0u) {
		end.cause = c->close_cause; /* 5.6: this side's own close gives its cause */
	}
	kpnp_cli_push_closed(c, &end);
}

void kpnp_cli_expire(kpnp_client *c)
{
	kpnp_time_us due;

	if (c->state != KPNP_CLI_KPNP) {
		return;
	}
	/* REQ-XLOSS-003: no datagram five seconds after the accepting answer; none is sent for it. A close under way
	   ends as a close. */
	due = kpnp_endpump_hold_end(c->answered);
	if (!c->got_dgram && !kpnp_endpump_closing(&c->conn) && !kpnp_time_lt(c->now, due)) {
		kpnp_endclose end = {KPNP_CAUSE_TIMEOUT, {0u}, {NULL, 0u}, KPNP_DIAG_CONNECT_TIMEOUT, due};

		kpnp_cli_push_closed(c, &end);
		return;
	}
	kpnp_cli_check_end(c);
}

kpnp_result kpnp_cli_live(const kpnp_client *c)
{
	return c->state == KPNP_CLI_ENDED || c->state == KPNP_CLI_OVER ? KPNP_E_CLOSED : KPNP_OK;
}

kpnp_result kpnp_cli_call_ok(kpnp_client *c, kpnp_time_us now)
{
	if (c->state == KPNP_CLI_OVER) {
		return KPNP_E_CLOSED;
	}
	if (kpnp_time_lt(now, c->now)) {
		return KPNP_E_INVALID;
	}
	c->now = now;
	kpnp_cli_expire(c);
	return KPNP_OK;
}

/* ---- datagrams ---- */

/* 5.1: a datagram of the connection, the backlog fed first. */
static kpnp_result receive(kpnp_client *c, kpnp_span d)
{
	kpnp_result r;
	kpnp_result fed;

	if (d.n > KPNP_ENDPUMP_DGRAM_MAX) {
		return KPNP_DISCARDED;
	}
	if (c->conn.backlog) {
		(void)kpnp_cli_feed(c); /* a fault found here is reported by the CLOSED event */
	}
	if (c->conn.backlog && !kpnp_endpump_can_carry(&c->conn, d)) {
		kpnp_cli_check_end(c);
		return KPNP_DISCARDED; /* the messages before it still wait for room, and it cannot wait beside them */
	}
	r = kpnp_endpump_receive(&c->conn, d, c->now);
	if (r != KPNP_OK && r != KPNP_E_PROTOCOL) {
		kpnp_cli_check_end(c);
		return KPNP_DISCARDED; /* 5.1: no effect; KPNP_E_CLOSED: the connection is closing (5.6) */
	}
	c->got_dgram = true;
	fed = kpnp_cli_feed(c);
	kpnp_cli_check_end(c);
	return r == KPNP_OK ? fed : r; /* a fault found in this call is its result */
}

/* 5.1 */
kpnp_result kpnp_client_datagram(kpnp_client *c, kpnp_span d, kpnp_time_us now)
{
	kpnp_result r;

	if (c == NULL || !kpnp_span_valid(d)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_cli_call_ok(c, now);
	if (r == KPNP_OK) {
		r = kpnp_cli_live(c);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state != KPNP_CLI_KPNP) {
		return KPNP_E_STATE; /* before the accepting answer */
	}
	/* 5.2 test 1: a connectionless packet of protocol 32 */
	if (d.n >= 4u && d.p[0] == 0xFFu && d.p[1] == 0xFFu && d.p[2] == 0xFFu && d.p[3] == 0xFFu) {
		return KPNP_NOT_MINE;
	}
	return receive(c, d);
}

/* 5.5 */
kpnp_result kpnp_client_poll(kpnp_client *c, kpnp_time_us now, kpnp_outgoing *out)
{
	kpnp_endsink k;
	kpnp_result r;

	if (c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	k = sink_of(c);
	r = kpnp_args_outgoing(out);
	if (r == KPNP_OK) {
		r = kpnp_cli_call_ok(c, now);
	}
	if (r != KPNP_OK) {
		return r;
	}
	out->len = 0u;
	/* REQ-CONNECT-005: nothing before the accepting answer; nothing once the CLOSED event is queued */
	if (c->state != KPNP_CLI_KPNP) {
		return KPNP_EMPTY;
	}
	kpnp_cli_snap_poll(c, c->now); /* 8.3: an INPUT for a snapshot no INPUT has named, before the datagram */
	kpnp_cli_files_poll(c, c->now); /* 12.3: the next file's request, before the datagram */
	r = kpnp_endpump_poll(&c->conn, c->now, kpnp_endring_room(&c->ring) >= KPNP_ENDPUMP_STEP, out, &k);
	kpnp_cli_check_end(c); /* an ending that is due is queued, short buffer or not */
	return r;
}

/* ---- close ---- */

/* 5.6 */
kpnp_result kpnp_client_close(kpnp_client *c, kpnp_close_reason r, const char *text)
{
	kpnp_span t;
	kpnp_result res;

	if (c == NULL || !kpnp_args_close(r, text)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_cli_live(c);
	if (res != KPNP_OK) {
		return res;
	}
	t = kpnp_span_of(text, strlen(text));
	if (c->state != KPNP_CLI_KPNP) {
		/* before the accepting answer nothing was sent, so nothing is; no extension is active */
		kpnp_endclose end = {KPNP_CAUSE_CALLER, r, t, 0u, c->now};

		if (r.v >= KPNP_EXT_BASE_MIN) {
			return KPNP_E_INVALID;
		}
		kpnp_cli_push_closed(c, &end);
		return KPNP_OK;
	}
	if (kpnp_endpump_closing(&c->conn)) {
		return KPNP_E_CLOSED;
	}
	if (r.v >= KPNP_EXT_BASE_MIN && !kpnp_session_close_reason_allowed(c->conn.sess, r)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_delivery_close(c->conn.d, r, t, c->now);
	kpnp_cli_check_end(c);
	return res;
}

/* ---- what the caller sends ---- */

/* The connection, connected and not closing: KPNP_E_STATE before KPNP_CEV_CONNECTED, KPNP_E_CLOSED once it is
   closing. */
static kpnp_result conn_gate(const kpnp_client *c)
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

/* KPNP_E_BUFFER when stream 0 has fewer than room bytes free. */
static kpnp_result room_gate(const kpnp_client *c, size_t room)
{
	return kpnp_delivery_stream_room(c->conn.d, kpnp_stream_id_of(0u)) < room ? KPNP_E_BUFFER : KPNP_OK;
}

/* conn_gate, then room_gate. */
static kpnp_result send_gate(const kpnp_client *c, size_t room)
{
	kpnp_result r = conn_gate(c);

	return r == KPNP_OK ? room_gate(c, room) : r;
}

/* What a session call that sends leaves: its actions carried out, its end found. */
static kpnp_result sent(kpnp_client *c, kpnp_result r)
{
	kpnp_cli_drain(c);
	kpnp_cli_check_end(c);
	return r;
}

/* 11.1: the serial of a level, never zero. */
kpnp_result kpnp_client_enter(kpnp_client *c, kpnp_level_serial s)
{
	kpnp_result r;

	if (c == NULL || kpnp_level_serial_is_none(s)) {
		return KPNP_E_INVALID;
	}
	r = conn_gate(c);
	/* REQ-SIGNON-003: KPNP_E_STATE before READY of that level, for another level and once its ENTER is sent;
	   judged before the room, which does not change it */
	if (r == KPNP_OK && !kpnp_signon_may_send_enter(kpnp_session_signon(c->conn.sess), s)) {
		r = KPNP_E_STATE;
	}
	if (r == KPNP_OK) {
		/* 11.1: an ENTER's body is the serial */
		r = room_gate(c, kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_ENTER), kpnp_varint_size(s.v)));
	}
	if (r != KPNP_OK) {
		return r;
	}
	return sent(c, kpnp_session_send_enter(c->conn.sess, s, c->now));
}

/* 4.6 */
kpnp_result kpnp_client_param(kpnp_client *c, const kpnp_param_change *p)
{
	kpnp_param_update u;
	kpnp_result r;

	if (c == NULL || p == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_param(p, false);
	if (r == KPNP_OK) {
		r = send_gate(c, KPNP_ENDPUMP_PARAM_ROOM);
	}
	if (r != KPNP_OK) {
		return r;
	}
	memset(&u, 0, sizeof u);
	u.has_rate = p->has_rate != 0u;
	u.rate = p->rate;
	u.has_snap_interval = p->has_snap_interval != 0u;
	u.snap_interval = p->snap_interval;
	return sent(c, kpnp_session_send_param(c->conn.sess, &u, c->now));
}

/* 10 */
kpnp_result kpnp_client_console(kpnp_client *c, const char *text)
{
	kpnp_span t;
	kpnp_result r;

	if (c == NULL || !kpnp_arg_text(text, 0u, KPNP_COMMAND_TEXT_MAX)) {
		return KPNP_E_INVALID;
	}
	t = kpnp_span_of(text, strlen(text));
	/* 10: a COMMAND's body is the number it follows and the text */
	r = send_gate(c, kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_COMMAND), kpnp_varint_size(c->cmd_sent.v) + t.n));
	if (r != KPNP_OK) {
		return r;
	}
	return sent(c, kpnp_session_send_command(c->conn.sess, c->cmd_sent, t, c->now));
}

/* 10 */
kpnp_result kpnp_client_userinfo(kpnp_client *c, const char *text)
{
	kpnp_span t;
	kpnp_result r;

	if (c == NULL || !kpnp_arg_text(text, 0u, KPNP_USERINFO_MAX)) {
		return KPNP_E_INVALID;
	}
	t = kpnp_span_of(text, strlen(text));
	/* 10: a USERINFO's body is the text */
	r = send_gate(c, kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_USERINFO), t.n));
	if (r != KPNP_OK) {
		return r;
	}
	return sent(c, kpnp_session_send_userinfo(c->conn.sess, t, c->now));
}

/* ---- the level ---- */

/* 7.2 */
kpnp_result kpnp_client_class_field(const kpnp_client *c, kpnp_class_id cls, size_t index, kpnp_field_info *out)
{
	kpnp_session_field_info f;
	uint32_t size;
	kpnp_result r;

	if (c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_field_info(cls, out);
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state == KPNP_CLI_OVER) {
		return KPNP_E_CLOSED;
	}
	if (c->conn.sess == NULL) {
		return KPNP_E_STATE; /* no connection, so no level */
	}
	r = kpnp_session_class_field(c->conn.sess, cls, index, &f);
	if (r != KPNP_OK) {
		return r; /* KPNP_EMPTY past the last field; KPNP_E_STATE for a class the level has not declared */
	}
	size = out->size;
	memset(out, 0, size);
	out->size = size;
	out->bound = f.bound ? 1u : 0u;
	out->form = f.def.form;
	out->enc = f.def.enc;
	out->param = f.def.param;
	out->flags = f.def.flags;
	out->name = f.def.name;
	return KPNP_OK;
}
