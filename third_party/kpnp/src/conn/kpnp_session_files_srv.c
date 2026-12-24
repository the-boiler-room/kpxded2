/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The files area's server side (kpnp_session_files.h): FILEREQ, the table and serial a connection is judged by, and
   the steps and calls that send FILEDATA on stream 1. */

#include "base/kpnp_bytes.h"
#include "base/kpnp_registry.h"
#include "conn/kpnp_session_files_impl.h"
#include "sm/kpnp_params.h"

/* 12.3, REQ-FETCH-001, -006, -007: a FILEREQ, judged against the table of the level and the serial this connection
   was sent it with. */
kpnp_result kpnp_session_files_rx_filereq(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_result r = kpnp_files_send_request(&f->send, f->given, f->serial, body);

	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, KPNP_DIAG_FILEREQ_BAD, t);
	}
	if (r == KPNP_DISCARDED) {
		(void)kpnp_session_note(s, KPNP_DIAG_STALE_LEVEL, t);
		return KPNP_OK;
	}
	return r;
}

/* ---- the server ---- */

void kpnp_session_files_set_table(kpnp_session *s, const kpnp_files_table *t)
{
	if (s != NULL && s->srv != NULL) {
		s->srv->files->given = t;
	}
}

void kpnp_session_files_drop(kpnp_session *s)
{
	struct kpnp_session_files *f;

	if (s == NULL || s->srv == NULL) {
		return;
	}
	f = s->srv->files;
	f->given = NULL;
	f->serial = kpnp_level_serial_of(0u);
	kpnp_files_send_reset(&f->send);
}

/* Whether a message of n body bytes, framed (type, length, body), is within room framed bytes. */
static bool frame_fits(size_t type_bytes, uint64_t n, uint64_t room)
{
	uint64_t head = (uint64_t)type_bytes + (uint64_t)kpnp_varint_size(n);

	return room >= head && n <= room - head;
}

/* 12.3, 6.2: the largest FILEDATA body whose framed size fits room (the framed bytes stream 1 takes now), no more
   than the peer's max_message and the scratch; 0 when room is below the frame's own head, and before the peer's
   HELLO is read (no limit of the peer is known, and no transfer can exist). */
static size_t body_room(const kpnp_session *s, uint64_t room)
{
	size_t type_bytes = kpnp_varint_size(KPNP_MSG_FILEDATA);
	const kpnp_param_limits *peer = kpnp_params_peer_limits(s->params);
	uint64_t cap;
	uint64_t n;

	if (peer == NULL || room < (uint64_t)type_bytes + 1u) {
		return 0u;
	}
	cap = peer->max_message;
	n = room - type_bytes - 1u;
	while (!frame_fits(type_bytes, n, room)) {
		n--;
	}
	if (cap > (uint64_t)s->scratch_cap) {
		cap = (uint64_t)s->scratch_cap;
	}
	return (size_t)(n < cap ? n : cap);
}

/* The FILEDATA in the scratch goes on stream 1. */
static void send_s1(kpnp_session *s, size_t len, kpnp_time_us now)
{
	kpnp_session_action *a = kpnp_session_act(s, KPNP_SACT_SEND_S1, kpnp_msg_type_of(KPNP_MSG_FILEDATA));

	a->body = kpnp_span_of(s->scratch, len);
	s->now = now;
}

/* 12.3: the game is asked for the bytes from the transfer's next offset. */
static kpnp_result ask(kpnp_session *s, struct kpnp_session_files *f, size_t body, kpnp_time_us now)
{
	size_t max = 0u;
	kpnp_session_event *ev;

	if (kpnp_files_send_ask(&f->send, body, &max) != KPNP_OK) {
		return KPNP_EMPTY;
	}
	ev = ev_push(s, KPNP_SESEV_FILE_NEED, f->send.serial, f->send.entry);
	ev->offset = f->send.next;
	ev->max_bytes = max;
	s->now = now;
	return KPNP_OK;
}

kpnp_result kpnp_session_files_send_step(kpnp_session *s, uint64_t room, kpnp_time_us now)
{
	struct kpnp_session_files *f;
	kpnp_result r = kpnp_session_gate(s, now);
	size_t body;
	size_t len = 0u;

	if (r != KPNP_OK) {
		return r;
	}
	if (s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	f = files_of(s);
	body = body_room(s, room);
	if (f->send.phase == (uint32_t)KPNP_FILES_SEND_ACTIVE) {
		return ask(s, f, body, now);
	}
	if (f->send.phase != (uint32_t)KPNP_FILES_SEND_REFUSE ||
	    kpnp_files_send_refusal(&f->send, kpnp_mspan_of(s->scratch, body), &len) != KPNP_OK) {
		return KPNP_EMPTY;
	}
	send_s1(s, len, now);
	return KPNP_OK;
}

kpnp_result kpnp_session_files_send_bytes(kpnp_session *s, const kpnp_files_piece *p, uint64_t room, kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate_send(s, now);
	size_t body;
	size_t len = 0u;

	if (r != KPNP_OK) {
		return r;
	}
	if (p == NULL || s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	body = body_room(s, room);
	r = kpnp_files_send_bytes(&files_of(s)->send, p, body, kpnp_mspan_of(s->scratch, body), &len);
	if (r == KPNP_OK) {
		send_s1(s, len, now);
	}
	return r;
}

kpnp_result kpnp_session_files_send_fail(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, uint64_t room,
	kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate_send(s, now);
	size_t body;
	size_t len = 0u;

	if (r != KPNP_OK) {
		return r;
	}
	if (s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	body = body_room(s, room);
	r = kpnp_files_send_fail(&files_of(s)->send, serial, e, kpnp_mspan_of(s->scratch, body), &len);
	if (r == KPNP_OK) {
		send_s1(s, len, now);
	}
	return r;
}
