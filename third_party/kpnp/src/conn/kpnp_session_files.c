/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The files area (kpnp_session_files.h): MANIFEST, FILEREQ and FILEDATA, over the files component
   (sm/kpnp_files.h), which reads and writes their bodies. A client's table is made in level_arena; a server's is its
   endpoint's (the server's side is kpnp_session_files_srv.c). The area turns the components' results into
   diagnostics, events and one action at a time. */

#include "conn/kpnp_session_files.h"

#include <string.h>

#include "base/kpnp_bytes.h"
#include "base/kpnp_registry.h"
#include "conn/kpnp_session_files_impl.h"
#include "sm/kpnp_params.h"

/* ---- the hooks ---- */

size_t kpnp_session_files_need(const kpnp_params_config *cfg)
{
	(void)cfg;
	return KPNP_SESSION_FILES_NEED;
}

kpnp_result kpnp_session_files_create(kpnp_session *s)
{
	struct kpnp_session_files *f;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof *f, _Alignof(struct kpnp_session_files), &p);

	if (r != KPNP_OK) {
		return r;
	}
	f = p;
	memset(f, 0, sizeof *f);
	if (s->srv != NULL) {
		s->srv->files = f;
	} else {
		s->cli->files = f;
	}
	return KPNP_OK;
}

/* 11.2: a client's LEVEL ends every offer and fetch of the level before, with no event (level_arena is reset, so the
   table is gone). A server's level sent gives the serial the FILEREQs are judged by; its table is the endpoint's, set
   before the send, and stays. */
void kpnp_session_files_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level)
{
	struct kpnp_session_files *f = files_of(s);

	(void)level;
	if (s->srv != NULL) {
		f->serial = serial;
		kpnp_files_send_reset(&f->send);
		return;
	}
	f->table = NULL;
	f->offered = 0u;
	f->lost = 0u;
	kpnp_files_fetch_reset(&f->fetch);
}

/* ---- events and the end of a fetch ---- */

/* 12.2: the first entry with KPNP_MANIFEST_NEEDED that is SKIPPED or FAILED is the one the close names. */
static void note_lost(struct kpnp_session_files *f, kpnp_entry_ix e)
{
	if (f->lost == 0u && kpnp_files_lost_needed(f->table, e)) {
		f->lost = e.v + 1u;
	}
}

/* An answer or a fetch that FAILED the entry at once is an event, and may lose it. */
static void answered(kpnp_session *s, struct kpnp_session_files *f, kpnp_entry_ix e)
{
	kpnp_files_state st = KPNP_FILES_LISTED;
	kpnp_files_cause cause = KPNP_FILES_CAUSE_NONE;

	if (kpnp_files_state_get(f->table, e, &st) == KPNP_OK && st == KPNP_FILES_FAILED &&
	    kpnp_files_cause_get(f->table, e, &cause) == KPNP_OK) {
		ev_push(s, KPNP_SESEV_FILE_FAILED, kpnp_signon_serial(s->signon), e)->cause = (uint32_t)cause;
	}
	note_lost(f, e);
}

/* 12.5: the fetch has ended (ENDED): the event of its end, then no fetch. */
static void end_report(kpnp_session *s, struct kpnp_session_files *f)
{
	kpnp_files_cause cause = KPNP_FILES_CAUSE_NONE;
	kpnp_entry_ix e = f->fetch.entry;
	kpnp_session_event *ev;

	(void)kpnp_files_cause_get(f->table, e, &cause);
	ev = ev_push(s, cause == KPNP_FILES_CAUSE_NONE ? KPNP_SESEV_FILE_DONE : KPNP_SESEV_FILE_FAILED, f->fetch.serial,
	             e);
	ev->cause = (uint32_t)cause;
	note_lost(f, e);
	kpnp_files_fetch_reset(&f->fetch);
}

/* What a call that moved the fetch gives: the end, or the next base URL (url: the one before it). */
static void fetch_after(kpnp_session *s, struct kpnp_session_files *f, uint32_t url)
{
	if (f->fetch.phase == (uint32_t)KPNP_FILES_ENDED) {
		end_report(s, f);
	} else if (f->fetch.phase == (uint32_t)KPNP_FILES_HTTP && f->fetch.url != url) {
		ev_push(s, KPNP_SESEV_FILE_HTTP, f->fetch.serial, f->fetch.entry)->url = f->fetch.url;
	}
}

/* ---- the receive side ---- */

/* 12.1: a MANIFEST body into the level's table, made by the first of the level. */
static kpnp_result rx_manifest(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_result r;

	if (s->cli == NULL || kpnp_signon_phase_of(s->signon) < KPNP_PHASE_DECLARING) {
		return kpnp_session_fail(s, KPNP_DIAG_MANIFEST_BAD, t);
	}
	if (f->table == NULL) {
		r = kpnp_files_table_create(s->level_arena, s->own.max_manifest, &f->table);
		if (r != KPNP_OK) {
			return r;
		}
	}
	r = kpnp_files_table_take(f->table, s->level_arena, body);
	return r == KPNP_E_PROTOCOL ? kpnp_session_fail(s, KPNP_DIAG_MANIFEST_BAD, t) : r;
}

/* 12.3, REQ-FETCH-002, -004, -005, -008: a FILEDATA. The data is an event of its own, then the end if it was the
   last. */
static kpnp_result rx_filedata(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_files_piece got;
	kpnp_result r;

	memset(&got, 0, sizeof got);
	r = kpnp_files_fetch_data(&f->fetch, f->table, body, &got);
	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, KPNP_DIAG_FILEDATA_BAD, t);
	}
	if (r == KPNP_DISCARDED) {
		(void)kpnp_session_note(s, KPNP_DIAG_FILEDATA_STALE, t);
		return KPNP_OK;
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (got.data.n > 0u) {
		kpnp_session_event *ev = ev_push(s, KPNP_SESEV_FILE_DATA, got.serial, got.entry);

		ev->offset = got.offset;
		ev->record = got.data;
	}
	if (f->fetch.phase == (uint32_t)KPNP_FILES_ENDED) {
		end_report(s, f);
	}
	return KPNP_OK;
}

/* The frame rule has refused a type from the wrong side before this runs (kpnp_session_rx.c): a FILEREQ comes to a
   server only, a MANIFEST and a FILEDATA to a client only. */
kpnp_result kpnp_session_files_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	if (kpnp_msg_type_eq(t, kpnp_msg_type_of(KPNP_MSG_MANIFEST))) {
		return rx_manifest(s, t, body);
	}
	if (kpnp_msg_type_eq(t, kpnp_msg_type_of(KPNP_MSG_FILEREQ))) {
		return kpnp_session_files_rx_filereq(s, t, body);
	}
	if (kpnp_msg_type_eq(t, kpnp_msg_type_of(KPNP_MSG_FILEDATA))) {
		return rx_filedata(s, t, body);
	}
	return KPNP_OK;
}

/* ---- the client's cursor and items ---- */

bool kpnp_session_files_waiting(const kpnp_session *s)
{
	const struct kpnp_session_files *f = files_of(s);

	return f != NULL && s->cli != NULL && (size_t)f->offered < kpnp_files_table_count(f->table);
}

kpnp_result kpnp_session_files_next_event(kpnp_session *s, kpnp_session_event *out)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_entry_ix e = kpnp_entry_ix_of(0u);

	if (!kpnp_session_files_waiting(s) || kpnp_files_offer_next(f->table, &e) != KPNP_OK) {
		return KPNP_E_STATE;
	}
	f->offered++;
	memset(out, 0, sizeof *out);
	out->kind = KPNP_SESEV_FILE_WANT;
	out->serial = kpnp_signon_serial(s->signon);
	out->entry = e;
	return KPNP_OK;
}

kpnp_result kpnp_session_files_item(const kpnp_session *s, kpnp_entry_ix e, kpnp_manifest_item *out)
{
	const struct kpnp_session_files *f = files_of(s);

	if (f == NULL || s->cli == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	return kpnp_files_table_item(f->table, e, out);
}

size_t kpnp_session_files_count(const kpnp_session *s)
{
	const struct kpnp_session_files *f = s != NULL && s->cli != NULL ? files_of(s) : NULL;

	return f != NULL ? kpnp_files_table_count(f->table) : 0u;
}

/* ---- the client's calls ---- */

/* The base URLs the server gave, as the files component counts them. */
static uint32_t url_count(const kpnp_session *s)
{
	size_t n = kpnp_params_http_url_count(s->params);

	return (uint32_t)(n < KPNP_HASHFETCH_URLS_MAX ? n : KPNP_HASHFETCH_URLS_MAX);
}

/* The files gate, then a client. */
static kpnp_result client_gate(kpnp_session *s, kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate_files(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->cli == NULL) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* The gate, and the serial of an answer is the current level's. */
static kpnp_result answer_gate(kpnp_session *s, kpnp_level_serial serial, kpnp_time_us now)
{
	kpnp_result r = client_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	return kpnp_level_serial_eq(serial, kpnp_signon_serial(s->signon)) ? KPNP_OK : KPNP_E_STATE;
}

typedef kpnp_result (*answer_fn)(kpnp_files_table *t, kpnp_entry_ix e);

static kpnp_result answer_of(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now,
	answer_fn fn)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_result r = answer_gate(s, serial, now);

	if (r != KPNP_OK) {
		return r;
	}
	r = fn(f->table, e);
	if (r == KPNP_OK) {
		s->now = now;
		answered(s, f, e);
	}
	return r;
}

kpnp_result kpnp_session_files_have(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now)
{
	return answer_of(s, serial, e, now, kpnp_files_have);
}

kpnp_result kpnp_session_files_skip(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now)
{
	return answer_of(s, serial, e, now, kpnp_files_skip);
}

kpnp_result kpnp_session_files_fetch(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_file_off from,
	kpnp_time_us now)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_result r = answer_gate(s, serial, now);

	if (r != KPNP_OK) {
		return r;
	}
	r = kpnp_files_queue(f->table, e, from, url_count(s));
	if (r == KPNP_OK) {
		s->now = now;
		answered(s, f, e);
	}
	return r;
}

kpnp_result kpnp_session_files_bytes(kpnp_session *s, const kpnp_files_piece *p, kpnp_time_us now)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_result r = client_gate(s, now);
	uint32_t url;

	if (r != KPNP_OK) {
		return r;
	}
	if (p == NULL) {
		return KPNP_E_INVALID;
	}
	url = f->fetch.url;
	r = kpnp_files_fetch_bytes(&f->fetch, f->table, p);
	if (r == KPNP_OK || r == KPNP_DISCARDED) {
		s->now = now;
		fetch_after(s, f, url);
	}
	return r;
}

typedef kpnp_result (*http_fn)(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial, kpnp_entry_ix e);

static kpnp_result http_end(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now, http_fn fn)
{
	struct kpnp_session_files *f = files_of(s);
	kpnp_result r = client_gate(s, now);
	uint32_t url;

	if (r != KPNP_OK) {
		return r;
	}
	url = f->fetch.url;
	r = fn(&f->fetch, f->table, serial, e);
	if (r == KPNP_OK) {
		s->now = now;
		fetch_after(s, f, url);
	}
	return r;
}

kpnp_result kpnp_session_files_http_done(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now)
{
	return http_end(s, serial, e, now, kpnp_files_fetch_http_done);
}

kpnp_result kpnp_session_files_http_fail(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now)
{
	return http_end(s, serial, e, now, kpnp_files_fetch_http_fail);
}

/* ---- the client's step ---- */

/* 12.3, 12.4: the fetch just begun, as its phase says: the first base URL, the held part, or an end at once. A
   request waits for the step's room. */
static void begin_report(kpnp_session *s, struct kpnp_session_files *f)
{
	const kpnp_files_fetch *x = &f->fetch;

	if (x->phase == (uint32_t)KPNP_FILES_HTTP) {
		ev_push(s, KPNP_SESEV_FILE_HTTP, x->serial, x->entry)->url = x->url;
	} else if (x->phase == (uint32_t)KPNP_FILES_PREFIX) {
		ev_push(s, KPNP_SESEV_FILE_RESUME, x->serial, x->entry)->offset = x->from;
	} else if (x->phase == (uint32_t)KPNP_FILES_ENDED) {
		end_report(s, f);
	}
}

/* Begins the next queued entry when no fetch is in progress. True when it ended at once, so that another may begin;
   *began is set when an entry was taken. */
static bool begin_next(kpnp_session *s, struct kpnp_session_files *f, bool *began)
{
	if (f->fetch.phase != (uint32_t)KPNP_FILES_IDLE && f->fetch.phase != (uint32_t)KPNP_FILES_ENDED) {
		return false;
	}
	if (kpnp_files_fetch_next(&f->fetch, f->table, kpnp_signon_serial(s->signon), url_count(s)) != KPNP_OK) {
		return false;
	}
	*began = true;
	begin_report(s, f);
	return f->fetch.phase == (uint32_t)KPNP_FILES_IDLE;
}

/* 12.3: the FILEREQ of a fetch whose phase is REQUEST, when stream 0's room (framed bytes) holds it. */
static bool request_due(kpnp_session *s, struct kpnp_session_files *f, uint64_t room)
{
	const kpnp_files_fetch *x = &f->fetch;
	kpnp_msg_type t = kpnp_msg_type_of(KPNP_MSG_FILEREQ);
	size_t len = kpnp_varint_size(x->serial.v) + kpnp_varint_size(x->entry.v) + kpnp_varint_size(x->from.v);

	if (x->phase != (uint32_t)KPNP_FILES_REQUEST || (uint64_t)kpnp_framed_size(t, len) > room) {
		return false;
	}
	len = 0u;
	if (kpnp_files_fetch_request(&f->fetch, kpnp_session_scratch(s), &len) != KPNP_OK) {
		return false;
	}
	kpnp_session_send_scratch(s, t, len);
	return true;
}

kpnp_result kpnp_session_files_fetch_step(kpnp_session *s, uint64_t room, kpnp_time_us now)
{
	struct kpnp_session_files *f;
	kpnp_result r = kpnp_session_gate(s, now);
	bool did = false;

	if (r != KPNP_OK) {
		return r;
	}
	if (s->cli == NULL) {
		return KPNP_E_INVALID;
	}
	f = files_of(s);
	while (s->ev_n < KPNP_SESSION_FILES_EVENTS && begin_next(s, f, &did)) {
		/* each end at once is one event, and the ring was empty at the gate */
	}
	did = request_due(s, f, room) || did;
	if (!did) {
		return KPNP_EMPTY;
	}
	s->now = now;
	return KPNP_OK;
}

bool kpnp_session_files_lost(const kpnp_session *s, kpnp_manifest_path *path)
{
	const struct kpnp_session_files *f = files_of(s);
	kpnp_manifest_item item;

	if (f == NULL || s->cli == NULL || f->lost == 0u) {
		return false;
	}
	if (path != NULL && kpnp_files_table_item(f->table, kpnp_entry_ix_of(f->lost - 1u), &item) == KPNP_OK) {
		*path = item.path;
	}
	return true;
}
