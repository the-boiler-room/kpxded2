/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client inside a demo player (kpnp_client_play.h, 13): it opens its connection from the two HELLO records,
   takes the messages of the records through the pump's per-message step, and ends play with its one
   KPNP_CEV_CLOSED. It has no peer: nothing is polled, so nothing is sent, and the time it is given is the
   recording's own, which never falls. */

#include "endpoint/kpnp_client_play.h"

#include <string.h>

#include "base/kpnp_diag.h"
#include "base/kpnp_names.h"
#include "conn/kpnp_session.h"
#include "endpoint/kpnp_client_impl.h"
#include "endpoint/kpnp_endpump.h"
#include "kpnp/codec/control.h"
#include "kpnp/codec/frame.h"

/* ---- the end ---- */

/* The time of the recording, for the events from now on and for the connection's own clock. */
static void set_time(kpnp_client *c, kpnp_time_us now)
{
	c->now = now;
	c->play_time = kpnp_dur_of(now.v);
}

/* The connection's one KPNP_CEV_CLOSED, ended as cause and diag say. A close of this side's own gives reason 1; a
   demo's end gives reason 0. */
static void push_end(kpnp_client *c, uint32_t cause, uint32_t diag, kpnp_time_us now)
{
	kpnp_endclose end;

	memset(&end, 0, sizeof end);
	end.cause = cause;
	end.reason = kpnp_close_reason_of(cause == (uint32_t)KPNP_CAUSE_DEMO ? 0u : KPNP_CLOSE_PROTOCOL);
	end.diag = diag;
	end.when = now;
	kpnp_cli_push_closed(c, &end);
}

/* 5.6: the delivery has closed (a protocol error it was told of, or a fault of this side's own): that end is the
   play's, at once, as it is when this side's CLOSE datagrams have been given, which a player never gives. cause and
   diag stand in when there is no delivery or it has not ended. */
static void end_by_delivery(kpnp_client *c, uint32_t cause, uint32_t diag, kpnp_time_us now)
{
	kpnp_delivery_end_info e;
	kpnp_endclose end;

	if (c->state == KPNP_CLI_KPNP && kpnp_delivery_end(c->conn.d, &e) == KPNP_OK) {
		kpnp_endpump_end_of(&c->conn, &e, &end);
		kpnp_cli_push_closed(c, &end);
		return;
	}
	push_end(c, cause, diag, now);
}

/* 13, 6.5: a protocol error of the recording's: the connection closes with reason 1 and the table's text, as it
   would for the same message from a server, and play ends there. type: the message that broke the rule, or NULL. */
static void protocol_end(kpnp_client *c, uint32_t diag, const kpnp_msg_type *type, kpnp_time_us now)
{
	const kpnp_diag_info *i = kpnp_diag_info_of(diag);

	if (c->state == KPNP_CLI_KPNP) {
		(void)kpnp_delivery_protocol_error(c->conn.d, diag, type, i != NULL ? i->text : kpnp_span_of(NULL, 0u), now);
	}
	end_by_delivery(c, KPNP_CAUSE_PROTOCOL, diag, now);
}

/* 13: a CLOSE in a record of kind 4 is the peer's close: its reason (as a client reports it) and text. */
static void peer_close(kpnp_client *c, kpnp_span body, kpnp_time_us now)
{
	kpnp_close cl;
	kpnp_endclose end;

	memset(&cl, 0, sizeof cl);
	cl.size = (uint32_t)sizeof cl;
	(void)kpnp_close_read(body, &cl); /* never refuses a body */
	memset(&end, 0, sizeof end);
	end.cause = KPNP_CAUSE_PEER;
	end.reason = kpnp_session_map_peer_close(c->conn.sess, cl.reason);
	end.text = kpnp_close_text_shown(cl.text);
	end.when = now;
	kpnp_cli_push_closed(c, &end);
}

/* 13: a play that ends without a message to blame. A diagnostic the table calls a protocol error is a refused file
   or record (cause PROTOCOL); any other, and 0, is the demo's own end (cause DEMO). */
void kpnp_cli_play_end(kpnp_client *c, uint32_t diag, kpnp_time_us now)
{
	const kpnp_diag_info *i = kpnp_diag_info_of(diag);

	if (c->state == KPNP_CLI_ENDED || c->state == KPNP_CLI_OVER) {
		return;
	}
	set_time(c, now);
	kpnp_cli_check_end(c); /* the diagnostics found so far come first */
	if (c->state == KPNP_CLI_ENDED) {
		return; /* the check found the connection's own end and queued its one KPNP_CEV_CLOSED */
	}
	if (i != NULL && i->kind == KPNP_DIAGK_PROTOCOL) {
		protocol_end(c, diag, NULL, now);
	} else {
		push_end(c, KPNP_CAUSE_DEMO, diag, now);
	}
}

/* ---- the connection's start ---- */

/* Whether name is the one extension the library implements (12.4). */
static bool ext_known(kpnp_span name)
{
	return kpnp_span_eq(name, kpnp_span_of(KPNP_HASHFETCH_EXT, sizeof KPNP_HASHFETCH_EXT - 1u));
}

/* 4.7, 13: every extension the server's HELLO activates is one the library implements. */
static bool exts_known(const kpnp_hello *sh)
{
	size_t i;

	for (i = 0u; i < sh->ext_count; i++) {
		kpnp_ext_view v;

		memset(&v, 0, sizeof v);
		v.size = (uint32_t)sizeof v;
		if (kpnp_hello_ext(sh, i, &v) != KPNP_OK || !ext_known(v.name)) {
			return false;
		}
	}
	return true;
}

/* 13, 4.5: the client limits of the record of kind 1, and its "max_message", are within those the player holds
   (kpnp_cli_player_create keeps the player's message figure as its own max_message). */
static bool limits_within(const kpnp_param_limits *cap, const kpnp_hello *h)
{
	return h->max_message <= cap->max_message && h->max_entities <= cap->max_entities &&
	       h->max_classes <= cap->max_classes &&
	       h->max_tables <= cap->max_tables && h->max_table_entries <= cap->max_table_entries &&
	       h->max_table_bytes <= cap->max_table_bytes && h->max_manifest <= cap->max_manifest &&
	       h->history <= cap->history && h->max_parts <= cap->max_parts;
}

/* The limits a recorded client stated, as its parameter state takes them (each in the range the HELLO reader
   judged, and the client limits within the player's own). */
static void own_of(const kpnp_hello *h, kpnp_param_limits *o)
{
	memset(o, 0, sizeof *o);
	o->mtu = (uint32_t)h->mtu;
	o->rate = h->rate;
	o->window = h->window;
	o->max_message = h->max_message;
	o->max_table_bytes = h->max_table_bytes;
	o->max_manifest = h->max_manifest;
	o->snap_interval = kpnp_dur_of(h->snap_usec);
	o->ack_delay = kpnp_dur_of(h->ack_delay * 1000u);
	o->max_entities = (uint32_t)h->max_entities;
	o->max_classes = (uint32_t)h->max_classes;
	o->max_tables = (uint32_t)h->max_tables;
	o->max_table_entries = (uint32_t)h->max_table_entries;
	o->history = (uint32_t)h->history;
	o->max_parts = (uint32_t)h->max_parts;
}

/* 4.5, 4.7: the extensions the recorded client offered that the library implements, into ext (their bytes in the
   HELLO's body); how many. */
static size_t offered_exts(const kpnp_hello *ch, kpnp_param_ext *ext)
{
	size_t n = 0u;
	size_t i;

	for (i = 0u; i < ch->ext_count && n < KPNP_PARAMS_MAX_EXT; i++) {
		kpnp_ext_view v;

		memset(&v, 0, sizeof v);
		v.size = (uint32_t)sizeof v;
		if (kpnp_hello_ext(ch, i, &v) != KPNP_OK || !ext_known(v.name)) {
			continue;
		}
		memset(&ext[n], 0, sizeof ext[n]);
		if (kpnp_ext_name_parse(v.name, &ext[n].name) == KPNP_OK) {
			ext[n].bytes = v.bytes;
			n++;
		}
	}
	return n;
}

/* 4.1, 4.5: what the recorded client stated: its limits, the versions it offered, its software and the extensions
   it offered that the library implements. The spans point into its HELLO's body. */
static void offer_of(const kpnp_hello *ch, kpnp_param_ext *ext, kpnp_cli_offer *off)
{
	size_t i;

	memset(off, 0, sizeof *off);
	own_of(ch, &off->own);
	off->versions.size = (uint32_t)sizeof off->versions;
	off->versions.count = ch->offered_count;
	for (i = 0u; i < ch->offered_count && i < KPNP_CONNECT_VERSIONS_MAX; i++) {
		off->versions.v[i] = ch->offered[i];
	}
	off->software = ch->software;
	off->ext = ext;
	off->ext_n = offered_exts(ch, ext);
}

/* Both bodies read: the client's as a client's, the server's as a server's. */
static kpnp_result hellos_read(kpnp_span client_hello, kpnp_span server_hello, kpnp_hello *ch, kpnp_hello *sh)
{
	kpnp_result r;

	memset(ch, 0, sizeof *ch);
	memset(sh, 0, sizeof *sh);
	ch->size = (uint32_t)sizeof *ch;
	sh->size = (uint32_t)sizeof *sh;
	r = kpnp_hello_read(client_hello, KPNP_FROM_CLIENT, ch);
	if (r == KPNP_OK) {
		r = kpnp_hello_read(server_hello, KPNP_FROM_SERVER, sh);
	}
	return r;
}

/* The connection opened as the accepting answer opens a client's: its state, the first datagram (a player has none
   to wait for), the reader's rule for the first LEVEL, and the limits the recorded client had. */
static void connected(kpnp_client *c, kpnp_proto_ver version, const kpnp_cli_offer *off)
{
	c->cid = kpnp_conn_id_of(0u);
	c->version = version;
	c->answered = c->now;
	c->got_dgram = true;
	c->state = KPNP_CLI_KPNP;
	c->offer.own = off->own;
	c->offer.versions = off->versions;
	(void)kpnp_session_set_demo_reader(c->conn.sess); /* a client's session, before any LEVEL */
}

/* 13: the server's HELLO as the first message of stream 0, in the player's datagram number
   KPNP_CLI_PLAY_SEQ_HELLO. */
static kpnp_result give_hello(kpnp_client *c, kpnp_span server_hello)
{
	const kpnp_endsink k = {.f = kpnp_cli_sink, .owner = c, .ring = &c->ring, .store = &c->store, .tap = NULL};
	kpnp_delivery_msg m;
	kpnp_result r;

	memset(&m, 0, sizeof m);
	m.type = kpnp_msg_type_of(KPNP_MSG_HELLO);
	m.place = KPNP_PLACE_S0;
	m.stream = kpnp_stream_id_of(0u);
	m.body = server_hello;
	m.seq = kpnp_seq_of(KPNP_CLI_PLAY_SEQ_HELLO);
	r = kpnp_endpump_give(&c->conn, &m, c->now, &k);
	kpnp_cli_check_end(c);
	if (r != KPNP_OK && c->state == KPNP_CLI_KPNP) {
		end_by_delivery(c, KPNP_CAUSE_FAULT, KPNP_DIAG_OWN_FAULT, c->now);
	}
	return r;
}

/* 4.2, 4.5: the connection, opened as a client opens it on an accepting answer, with the recorded client's offer. A
   refusal is the file's, but for the allocator's. */
static kpnp_result open_with_offer(kpnp_client *c, const kpnp_hello *sh, const kpnp_cli_offer *off)
{
	kpnp_result r = KPNP_E_INVALID; /* a version the library does not implement */

	if (sh->offered[0].v == KPNP_CLI_VERSION_IMPLEMENTED) {
		r = kpnp_cli_open_with(c, kpnp_conn_id_of(0u), sh->offered[0], off);
	}
	if (r == KPNP_OK) {
		connected(c, sh->offered[0], off);
		return KPNP_OK;
	}
	if (r == KPNP_E_NOMEM) {
		push_end(c, KPNP_CAUSE_FAULT, KPNP_DIAG_OWN_FAULT, c->now);
		return r;
	}
	kpnp_cli_play_end(c, KPNP_DIAG_DEMO_REFUSED, c->now);
	return KPNP_E_PROTOCOL;
}

/* 13, 4.5 */
kpnp_result kpnp_cli_play_hello(kpnp_client *c, kpnp_span client_hello, kpnp_span server_hello, kpnp_time_us now,
	uint64_t *max_message)
{
	kpnp_param_ext ext[KPNP_PARAMS_MAX_EXT];
	kpnp_cli_offer off;
	kpnp_hello ch;
	kpnp_hello sh;
	kpnp_result r;

	if (c->state != KPNP_CLI_NEW) {
		return KPNP_E_STATE;
	}
	set_time(c, now); /* CONNECTED, and an end found here, carry the time of the second record */
	if (hellos_read(client_hello, server_hello, &ch, &sh) != KPNP_OK) {
		kpnp_cli_play_end(c, KPNP_DIAG_DEMO_REFUSED, c->now);
		return KPNP_E_PROTOCOL;
	}
	if (!limits_within(&c->offer.own, &ch)) {
		kpnp_cli_play_end(c, KPNP_DIAG_DEMO_LIMIT, c->now);
		return KPNP_E_LIMIT;
	}
	if (!exts_known(&sh)) {
		kpnp_cli_play_end(c, KPNP_DIAG_DEMO_EXT, c->now);
		return KPNP_E_CLOSED;
	}
	offer_of(&ch, ext, &off);
	*max_message = ch.max_message;
	r = open_with_offer(c, &sh, &off);
	return r == KPNP_OK ? give_hello(c, server_hello) : r;
}

/* ---- the messages ---- */

/* 13, 6.5: STREAM and PAD are in no record, and neither is a CLOSE of stream 0; a CLOSE of a record of kind 4 is the
   peer's, and play ends there. KPNP_OK: the message goes to the session. */
static kpnp_result record_rule(kpnp_client *c, const kpnp_delivery_msg *m, kpnp_time_us now)
{
	if (m->type.v == KPNP_MSG_CLOSE && m->place == KPNP_PLACE_D) {
		peer_close(c, m->body, now);
		return KPNP_E_CLOSED;
	}
	if (m->type.v == KPNP_MSG_STREAM || m->type.v == KPNP_MSG_PAD || m->type.v == KPNP_MSG_CLOSE) {
		protocol_end(c, KPNP_DIAG_WRONG_PLACE, &m->type, now);
		return KPNP_E_PROTOCOL;
	}
	return KPNP_OK;
}

/* 13 */
kpnp_result kpnp_cli_play_msg(kpnp_client *c, const kpnp_delivery_msg *m, kpnp_time_us now)
{
	const kpnp_endsink k = {.f = kpnp_cli_sink, .owner = c, .ring = &c->ring, .store = &c->store, .tap = NULL};
	kpnp_result r;

	if (c->state != KPNP_CLI_KPNP) {
		return KPNP_E_CLOSED;
	}
	set_time(c, now);
	r = record_rule(c, m, now);
	if (r != KPNP_OK) {
		return r;
	}
	r = kpnp_endpump_give(&c->conn, m, now, &k);
	kpnp_cli_check_end(c); /* the diagnostics it found, as events */
	if (r != KPNP_OK && c->state == KPNP_CLI_KPNP) {
		end_by_delivery(c, KPNP_CAUSE_FAULT, KPNP_DIAG_OWN_FAULT, now);
	}
	return r;
}

/* Whether a KPNP_CEV_SNAPSHOT event, or the KPNP_CEV_EVENT of a record, waits untaken in the ring. */
static bool level_bound_waits(const kpnp_client *c)
{
	size_t i;

	for (i = 0u; i < c->ring.n; i++) {
		const kpnp_cli_event *e = &c->ev[(c->ring.head + i) % c->ring.cap];

		if (e->ev.kind == KPNP_CEV_SNAPSHOT || (e->record && e->ev.kind != 0u)) {
			return true;
		}
	}
	return false;
}

/* 13: a snapshot, and the record of an event, is taken before the next record plays, as a live client's is before
   its next datagram: a LEVEL played behind its event would drop it (the record's classes, the snapshot itself), and
   later SNAPs could push the snapshot out of the history. */
bool kpnp_cli_play_room(const kpnp_client *c)
{
	return kpnp_endring_room(&c->ring) >= KPNP_ENDPUMP_STEP && !c->conn.backlog && !level_bound_waits(c);
}
