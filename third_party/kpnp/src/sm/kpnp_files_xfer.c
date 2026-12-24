/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A connection's one transfer of a file (sm/kpnp_files.h): the client's fetch, in-band (12.3), over HTTP (12.4) or
   resumed, checked by length and SHA-256 (12.5); and the server's send of FILEDATA for a FILEREQ (12.3). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_bytes.h"
#include "base/kpnp_sha256.h"
#include "kpnp/codec/payload.h"
#include "sm/kpnp_files.h"
#include "sm/kpnp_files_impl.h"

/* 12.3: FILEDATA status: the bytes follow, or the server cannot supply the file. */
#define STATUS_OK 0u
#define STATUS_CANNOT 1u

/* ---- the client's fetch ---- */

void kpnp_files_fetch_reset(kpnp_files_fetch *f)
{
	if (f != NULL) {
		memset(f, 0, sizeof *f);
	}
}

/* 12.5: the bytes taken so far, 0 to next, have the entry's hash. */
static bool hash_ok(const kpnp_files_fetch *f)
{
	kpnp_sha256_ctx c = f->sha;
	kpnp_sha256 d = kpnp_sha256_final(&c);

	return kpnp_sha256_eq(&d, &f->want);
}

/* Every end of a fetch: the entry DONE or FAILED with its cause, and the phase ENDED. */
static void fetch_end(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_files_cause cause)
{
	kpnp_files_end(t, f->entry, cause);
	f->phase = (uint32_t)KPNP_FILES_ENDED;
}

/* 12.5: the last byte came: DONE when the hash is the entry's. */
static void fetch_judge(kpnp_files_fetch *f, kpnp_files_table *t)
{
	fetch_end(f, t, hash_ok(f) ? KPNP_FILES_CAUSE_NONE : KPNP_FILES_CAUSE_HASH);
}

/* The bytes from offset 0 again, in phase. */
static void restart(kpnp_files_fetch *f, kpnp_files_phase phase)
{
	f->next = kpnp_file_off_of(0u);
	kpnp_sha256_init(&f->sha);
	f->phase = (uint32_t)phase;
}

/* 12.4: the source in use is over: the next base URL, then in-band (from offset 0) when the entry has it, else
   FAILED (SOURCES). Each source gives the whole file. */
static void next_source(kpnp_files_fetch *f, kpnp_files_table *t)
{
	if (f->url + 1u < f->urls) {
		f->url++;
		restart(f, KPNP_FILES_HTTP);
	} else if (f->in_band != 0u) {
		f->from = kpnp_file_off_of(0u);
		restart(f, KPNP_FILES_REQUEST);
	} else {
		fetch_end(f, t, KPNP_FILES_CAUSE_SOURCES);
	}
}

/* 12.3, 12.4: the first source of a fetch just started. */
static void first_source(kpnp_files_fetch *f, kpnp_files_table *t)
{
	if (f->end.v == 0u) {
		fetch_judge(f, t);
	} else if (f->urls == 0u && f->in_band == 0u) {
		fetch_end(f, t, KPNP_FILES_CAUSE_NO_SOURCE);
	} else if (f->from.v != 0u && f->in_band != 0u) {
		f->phase = (uint32_t)KPNP_FILES_PREFIX;
	} else {
		f->from = kpnp_file_off_of(0u);
		f->phase = (uint32_t)(f->urls != 0u ? KPNP_FILES_HTTP : KPNP_FILES_REQUEST);
	}
}

kpnp_result kpnp_files_fetch_next(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial, uint32_t urls)
{
	const kpnp_files_rec *r;
	kpnp_entry_ix e;

	if (f == NULL || urls > KPNP_HASHFETCH_URLS_MAX) {
		return KPNP_E_INVALID;
	}
	if (f->phase != (uint32_t)KPNP_FILES_IDLE && f->phase != (uint32_t)KPNP_FILES_ENDED) {
		return KPNP_E_STATE;
	}
	memset(f, 0, sizeof *f);
	if (!kpnp_files_dequeue(t, &e)) {
		return KPNP_EMPTY;
	}
	r = kpnp_files_rec_at(t, e.v);
	f->serial = serial;
	f->end = kpnp_file_off_of(r->size);
	f->from = kpnp_file_off_of(r->from);
	f->want = r->hash;
	f->entry = e;
	f->urls = urls;
	f->in_band = (r->flags & KPNP_MANIFEST_IN_BAND) != 0u ? 1u : 0u;
	kpnp_sha256_init(&f->sha);
	kpnp_files_rec_at(t, e.v)->state = (uint8_t)KPNP_FILES_ACTIVE;
	first_source(f, t);
	return KPNP_OK;
}

kpnp_result kpnp_files_fetch_request(kpnp_files_fetch *f, kpnp_mspan out, size_t *len)
{
	kpnp_filereq m;
	kpnp_result r;

	if (f == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (f->phase != (uint32_t)KPNP_FILES_REQUEST) {
		return KPNP_E_STATE;
	}
	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	m.serial = f->serial;
	m.entry = f->entry.v;
	m.offset = f->from;
	r = kpnp_filereq_write(&m, out, len);
	if (r == KPNP_OK) {
		f->next = f->from;
		f->phase = (uint32_t)KPNP_FILES_IN_BAND;
	}
	return r;
}

/* REQ-FETCH-002: the FILEDATA the newest request leads the fetch to expect. */
static bool expected(const kpnp_files_fetch *f, const kpnp_filedata *m)
{
	return f->phase == (uint32_t)KPNP_FILES_IN_BAND && kpnp_level_serial_eq(m->serial, f->serial) &&
	       m->entry == (uint64_t)f->entry.v && kpnp_file_off_eq(m->offset, f->next);
}

/* 12.3, 12.5: an expected FILEDATA's status and data. */
static void take_data(kpnp_files_fetch *f, kpnp_files_table *t, const kpnp_filedata *m, kpnp_files_piece *got)
{
	kpnp_file_off to;

	if (m->status != STATUS_OK) {
		fetch_end(f, t, KPNP_FILES_CAUSE_STATUS);
		return;
	}
	if (m->data.n == 0u) {
		return;
	}
	if (!kpnp_file_off_add(f->next, m->data.n, &to) || kpnp_file_off_lt(f->end, to)) {
		fetch_end(f, t, KPNP_FILES_CAUSE_PAST_SIZE);
		return;
	}
	kpnp_sha256_update(&f->sha, m->data);
	f->next = to;
	got->data = m->data;
	if (kpnp_file_off_eq(to, f->end)) {
		fetch_judge(f, t);
	}
}

kpnp_result kpnp_files_fetch_data(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_span body, kpnp_files_piece *got)
{
	kpnp_filedata m;

	if (f == NULL || got == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	if (kpnp_filedata_read(body, &m) != KPNP_OK) {
		return KPNP_E_PROTOCOL;
	}
	if (!expected(f, &m) || kpnp_files_rec_get(t, f->entry) == NULL) {
		return KPNP_DISCARDED;
	}
	memset(got, 0, sizeof *got);
	got->serial = m.serial;
	got->entry = f->entry;
	got->offset = m.offset;
	got->data = kpnp_span_of(NULL, 0u);
	take_data(f, t, &m, got);
	return KPNP_OK;
}

/* The fetch of (serial, e) is in phase a, and its entry is still in t. */
static bool fetch_of(const kpnp_files_fetch *f, const kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_entry_ix e, kpnp_files_phase a)
{
	return (f->phase == (uint32_t)a) && kpnp_level_serial_eq(f->serial, serial) && kpnp_entry_ix_eq(f->entry, e) &&
	       kpnp_files_rec_get(t, e) != NULL;
}

/* 12.4, 12.5: the caller's held bytes in PREFIX, up to from. */
static kpnp_result take_prefix(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_span data)
{
	kpnp_file_off to;

	if (!kpnp_file_off_add(f->next, data.n, &to) || kpnp_file_off_lt(f->from, to)) {
		return KPNP_E_INVALID;
	}
	kpnp_sha256_update(&f->sha, data);
	f->next = to;
	if (!kpnp_file_off_eq(to, f->from)) {
		return KPNP_OK;
	}
	if (kpnp_file_off_eq(to, f->end)) {
		fetch_judge(f, t);
	} else {
		f->phase = (uint32_t)KPNP_FILES_REQUEST;
	}
	return KPNP_OK;
}

/* 12.4: bytes of the HTTP source; past the size, none is taken and the source is over. */
static kpnp_result take_http(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_span data)
{
	kpnp_file_off to;

	if (!kpnp_file_off_add(f->next, data.n, &to) || kpnp_file_off_lt(f->end, to)) {
		next_source(f, t);
		return KPNP_DISCARDED;
	}
	kpnp_sha256_update(&f->sha, data);
	f->next = to;
	return KPNP_OK;
}

kpnp_result kpnp_files_fetch_bytes(kpnp_files_fetch *f, kpnp_files_table *t, const kpnp_files_piece *p)
{
	bool http;

	if (f == NULL || p == NULL || !kpnp_span_valid(p->data)) {
		return KPNP_E_INVALID;
	}
	http = fetch_of(f, t, p->serial, p->entry, KPNP_FILES_HTTP);
	if (!http && !fetch_of(f, t, p->serial, p->entry, KPNP_FILES_PREFIX)) {
		return KPNP_E_STATE;
	}
	if (!kpnp_file_off_eq(p->offset, f->next)) {
		return KPNP_E_INVALID;
	}
	return http ? take_http(f, t, p->data) : take_prefix(f, t, p->data);
}

kpnp_result kpnp_files_fetch_http_done(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_entry_ix e)
{
	if (f == NULL) {
		return KPNP_E_INVALID;
	}
	if (!fetch_of(f, t, serial, e, KPNP_FILES_HTTP)) {
		return KPNP_E_STATE;
	}
	if (kpnp_file_off_eq(f->next, f->end) && hash_ok(f)) {
		fetch_end(f, t, KPNP_FILES_CAUSE_NONE);
	} else {
		next_source(f, t);
	}
	return KPNP_OK;
}

kpnp_result kpnp_files_fetch_http_fail(kpnp_files_fetch *f, kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_entry_ix e)
{
	if (f == NULL) {
		return KPNP_E_INVALID;
	}
	if (fetch_of(f, t, serial, e, KPNP_FILES_HTTP)) {
		next_source(f, t);
	} else if (fetch_of(f, t, serial, e, KPNP_FILES_PREFIX)) {
		f->from = kpnp_file_off_of(0u);
		restart(f, KPNP_FILES_REQUEST);
	} else {
		return KPNP_E_STATE;
	}
	return KPNP_OK;
}

/* ---- the server's send ---- */

void kpnp_files_send_reset(kpnp_files_send *s)
{
	if (s != NULL) {
		memset(s, 0, sizeof *s);
	}
}

kpnp_result kpnp_files_send_request(kpnp_files_send *s, const kpnp_files_table *t, kpnp_level_serial serial,
	kpnp_span body)
{
	kpnp_filereq m;
	const kpnp_files_rec *r;

	if (s == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	if (kpnp_filereq_read(body, &m) != KPNP_OK) {
		return KPNP_E_PROTOCOL;
	}
	if (kpnp_level_serial_is_none(serial) || !kpnp_level_serial_eq(m.serial, serial)) {
		return KPNP_DISCARDED;
	}
	if (t == NULL || m.entry >= (uint64_t)kpnp_files_table_count(t)) {
		return KPNP_E_PROTOCOL;
	}
	r = kpnp_files_rec_at(t, (size_t)m.entry);
	if (m.offset.v > r->size) {
		return KPNP_E_PROTOCOL;
	}
	memset(s, 0, sizeof *s);
	s->serial = serial;
	s->entry = kpnp_entry_ix_of((uint32_t)m.entry);
	s->next = m.offset;
	s->end = kpnp_file_off_of(r->size);
	if (m.offset.v == r->size) {
		s->phase = (uint32_t)KPNP_FILES_SEND_IDLE;
	} else if ((r->flags & KPNP_MANIFEST_IN_BAND) == 0u) {
		s->phase = (uint32_t)KPNP_FILES_SEND_REFUSE;
	} else {
		s->phase = (uint32_t)KPNP_FILES_SEND_ACTIVE;
	}
	return KPNP_OK;
}

/* 12.3: a FILEDATA of the transfer at its next offset into out; IDLE after one that ends it. */
static kpnp_result send_write(kpnp_files_send *s, uint64_t status, kpnp_span data, kpnp_mspan out, size_t *len)
{
	kpnp_filedata m;

	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	m.serial = s->serial;
	m.entry = s->entry.v;
	m.offset = s->next;
	m.status = status;
	m.data = data;
	return kpnp_filedata_write(&m, out, len);
}

kpnp_result kpnp_files_send_refusal(kpnp_files_send *s, kpnp_mspan out, size_t *len)
{
	kpnp_result r;

	if (s == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (s->phase != (uint32_t)KPNP_FILES_SEND_REFUSE) {
		return KPNP_E_STATE;
	}
	r = send_write(s, STATUS_CANNOT, kpnp_span_of(NULL, 0u), out, len);
	if (r == KPNP_OK) {
		s->phase = (uint32_t)KPNP_FILES_SEND_IDLE;
	}
	return r;
}

/* 12.3: the bytes a FILEDATA of status 0 takes before its data. */
static size_t data_head(const kpnp_files_send *s)
{
	return kpnp_varint_size(s->serial.v) + kpnp_varint_size(s->entry.v) + kpnp_varint_size(s->next.v) + 1u;
}

kpnp_result kpnp_files_send_ask(kpnp_files_send *s, size_t room, size_t *max)
{
	uint64_t left;
	size_t head;
	size_t most;

	if (s == NULL || max == NULL) {
		return KPNP_E_INVALID;
	}
	head = data_head(s);
	if (s->phase != (uint32_t)KPNP_FILES_SEND_ACTIVE || room <= head) {
		return KPNP_EMPTY;
	}
	most = room - head;
	if (most > KPNP_FILEDATA_MAX) {
		most = KPNP_FILEDATA_MAX;
	}
	left = kpnp_file_off_dist(s->next, s->end);
	if (left < (uint64_t)most) {
		most = (size_t)left;
	}
	s->phase = (uint32_t)KPNP_FILES_SEND_ASKED;
	*max = most;
	return KPNP_OK;
}

/* The transfer is ACTIVE or ASKED, for (serial, e). */
static bool sending(const kpnp_files_send *s, kpnp_level_serial serial, kpnp_entry_ix e)
{
	return (s->phase == (uint32_t)KPNP_FILES_SEND_ACTIVE || s->phase == (uint32_t)KPNP_FILES_SEND_ASKED) &&
	       kpnp_level_serial_eq(s->serial, serial) && kpnp_entry_ix_eq(s->entry, e);
}

kpnp_result kpnp_files_send_bytes(kpnp_files_send *s, const kpnp_files_piece *p, size_t room, kpnp_mspan out,
	size_t *len)
{
	kpnp_result r;
	size_t n;

	if (s == NULL || p == NULL || len == NULL || !kpnp_mspan_valid(out) || !kpnp_span_valid(p->data)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (!sending(s, p->serial, p->entry) || !kpnp_file_off_eq(p->offset, s->next)) {
		return KPNP_E_STATE;
	}
	n = p->data.n;
	if (n == 0u || (uint64_t)n > kpnp_file_off_dist(s->next, s->end)) {
		return KPNP_E_INVALID;
	}
	if (n > KPNP_FILEDATA_MAX || !kpnp_fits_room(data_head(s), n, room)) {
		return KPNP_E_BUFFER;
	}
	r = send_write(s, STATUS_OK, p->data, out, len);
	if (r == KPNP_OK) {
		s->next = kpnp_file_off_of(s->next.v + n);
		s->phase = (uint32_t)(kpnp_file_off_eq(s->next, s->end) ? KPNP_FILES_SEND_IDLE : KPNP_FILES_SEND_ACTIVE);
	}
	return r;
}

kpnp_result kpnp_files_send_fail(kpnp_files_send *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_mspan out,
	size_t *len)
{
	kpnp_result r;

	if (s == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (!sending(s, serial, e)) {
		return KPNP_E_STATE;
	}
	r = send_write(s, STATUS_CANNOT, kpnp_span_of(NULL, 0u), out, len);
	if (r == KPNP_OK) {
		s->phase = (uint32_t)KPNP_FILES_SEND_IDLE;
	}
	return r;
}
