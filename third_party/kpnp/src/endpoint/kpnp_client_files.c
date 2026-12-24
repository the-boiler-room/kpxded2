/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's files (12.2-12.5): the answers to the manifest's entries and the bytes of the fetches the caller makes
   (conn/kpnp_session_files.h), the session's file events as the client's, and the close when an entry the level
   cannot be played without is lost. A call that changes something is followed by the drain of what the session then
   holds and by a step of the area (the next fetch, a FILEREQ due). */

#include <string.h>

#include "base/kpnp_count.h"
#include "conn/kpnp_session_files.h"
#include "endpoint/kpnp_client_impl.h"
#include "endpoint/kpnp_endargs.h"
#include "sm/kpnp_files.h"

/* The text of the close for a lost entry: this, and the path. */
#define LOST_TEXT "needed file not held: "
_Static_assert(sizeof LOST_TEXT - 1u + KPNP_PATH_MAX <= KPNP_CLOSE_TEXT_MAX, "the lost entry's close text fits");

/* ---- the events ---- */

/* 12.5: the line a person reads for each cause an entry fails with (kpnp_files_cause), indexed by it. */
static const char *const failed_line[] = {
	"the file cannot be had",
	"no base URL and not supplied in-band",
	"the path is not one a client may use",
	"the server cannot send it",
	"the server sent more than its size",
	"its SHA-256 differs from the manifest's",
	"every base URL failed and it is not supplied in-band",
};
_Static_assert(COUNT_OF(failed_line) == (size_t)KPNP_FILES_CAUSE_SOURCES + 1u, "a line for every cause");

static kpnp_span failed_why(uint32_t cause)
{
	const char *t = failed_line[cause < COUNT_OF(failed_line) ? cause : 0u];

	return kpnp_span_of(t, strlen(t));
}

/* Entry v->entry of the current level as its MANIFEST gave it; zeros for one the area cannot find, which does not
   happen while the event waits (the table only grows within a level), and costs one test. */
static void item_of(const kpnp_client *c, const kpnp_session_event *v, kpnp_manifest_item *item)
{
	if (kpnp_session_files_item(c->conn.sess, v->entry, item) != KPNP_OK) {
		memset(item, 0, sizeof *item);
	}
}

/* 12.2: an entry to answer; the serial is the current level's. */
static void want_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push(c, KPNP_CEV_FILE_WANT, false);
	kpnp_manifest_item item;

	item_of(c, v, &item);
	e->ev.u.file_want.serial = v->serial;
	e->ev.u.file_want.file_size = item.file_size;
	e->ev.u.file_want.flags = item.flags;
	e->ev.u.file_want.entry = v->entry;
	e->ev.u.file_want.hash = item.hash;
	e->ev.u.file_want.path = item.path;
}

/* 12.4: a GET of the next base URL, which the connection's parameter state holds as long as the connection lives. */
static void http_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push(c, KPNP_CEV_FILE_HTTP, false);
	kpnp_manifest_item item;

	item_of(c, v, &item);
	e->ev.u.file_http.serial = v->serial;
	e->ev.u.file_http.file_size = item.file_size;
	e->ev.u.file_http.base_url = kpnp_params_http_url_at(kpnp_session_params(c->conn.sess), (size_t)v->url);
	e->ev.u.file_http.entry = v->entry;
	e->ev.u.file_http.url = v->url + 1u; /* numbered from 1: 0 names no GET */
	e->ev.u.file_http.hash = item.hash;
}

/* 12.3: in-band bytes, into the store like every event of bytes; one the store cannot take is this side's fault,
   never a counted drop (the sink is called with room, and a body is within the client's own max_message). */
static void data_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push_bytes(c, KPNP_CEV_FILE_DATA, v->record);

	if (e == NULL) {
		kpnp_endpump_fault(&c->conn, KPNP_E_NOMEM, c->now);
		return;
	}
	e->ev.u.file_data.serial = v->serial;
	e->ev.u.file_data.offset = v->offset;
	e->ev.u.file_data.entry = v->entry;
}

void kpnp_cli_files_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e;

	switch (v->kind) {
	case KPNP_SESEV_FILE_WANT:
		want_event(c, v);
		break;
	case KPNP_SESEV_FILE_HTTP:
		http_event(c, v);
		break;
	case KPNP_SESEV_FILE_RESUME:
		e = kpnp_cli_push(c, KPNP_CEV_FILE_RESUME, false);
		e->ev.u.file_resume.serial = v->serial;
		e->ev.u.file_resume.from = v->offset;
		e->ev.u.file_resume.entry = v->entry;
		break;
	case KPNP_SESEV_FILE_DATA:
		data_event(c, v);
		break;
	case KPNP_SESEV_FILE_DONE:
		e = kpnp_cli_push(c, KPNP_CEV_FILE_DONE, false);
		e->ev.u.file_done.serial = v->serial;
		e->ev.u.file_done.entry = v->entry;
		break;
	case KPNP_SESEV_FILE_FAILED:
		e = kpnp_cli_push(c, KPNP_CEV_FILE_FAILED, false);
		e->ev.u.file_failed.serial = v->serial;
		e->ev.u.file_failed.why = failed_why(v->cause);
		e->ev.u.file_failed.entry = v->entry;
		break;
	default:
		break; /* FILE_NEED is a server's */
	}
}

/* ---- what the endpoint holds ---- */

void kpnp_cli_files_level(kpnp_client *c)
{
	c->files.given = false;
	c->files.lost_closed = false;
}

/* The fetch the caller answers next is the one of the event it took last. */
void kpnp_cli_files_given(kpnp_client *c, const kpnp_client_event *ev)
{
	if (ev->kind == KPNP_CEV_FILE_HTTP) {
		c->files.serial = ev->u.file_http.serial;
		c->files.entry = ev->u.file_http.entry;
		c->files.url = ev->u.file_http.url;
		c->files.given = true;
	} else if (ev->kind == KPNP_CEV_FILE_RESUME) {
		c->files.serial = ev->u.file_resume.serial;
		c->files.entry = ev->u.file_resume.entry;
		c->files.url = 0u;
		c->files.given = true;
	}
}

/* The close text: LOST_TEXT and the path, a byte a person cannot read shown as a question mark. */
static size_t lost_text(const kpnp_manifest_path *path, uint8_t *out)
{
	size_t n = sizeof LOST_TEXT - 1u;
	size_t i;

	memcpy(out, LOST_TEXT, n);
	for (i = 0u; i < path->len; i++) {
		uint8_t b = (uint8_t)path->text[i];

		out[n++] = b < 0x20u || b == 0x7fu ? (uint8_t)'?' : b;
	}
	return n;
}

/* 12.2: an entry with KPNP_MANIFEST_NEEDED that the client does not come to hold closes the connection with reason
   5, once; the cause is this side's only when the close took effect (one already under way keeps its own). */
void kpnp_cli_files_after(kpnp_client *c)
{
	kpnp_manifest_path path;
	uint8_t text[KPNP_CLOSE_TEXT_MAX];
	size_t n;

	if (c->state != KPNP_CLI_KPNP || c->files.lost_closed) {
		return;
	}
	memset(&path, 0, sizeof path);
	if (!kpnp_session_files_lost(c->conn.sess, &path)) {
		return;
	}
	c->files.lost_closed = true;
	n = lost_text(&path, text);
	if (kpnp_delivery_close(c->conn.d, kpnp_close_reason_of(KPNP_CLOSE_FILE), kpnp_span_of(text, n), c->now) ==
	    KPNP_OK) {
		c->close_cause = (uint32_t)KPNP_CAUSE_FILE;
	}
}

/* 12.3, 12.4: the next fetch begins and its FILEREQ goes out when stream 0 has room; the session says KPNP_E_STATE
   while anything waits, and the step is left for a later one. */
static void files_step(kpnp_client *c, kpnp_time_us now)
{
	if (kpnp_session_files_fetch_step(c->conn.sess, kpnp_endpump_s0_room(&c->conn), now) == KPNP_OK) {
		kpnp_cli_drain(c);
	}
}

void kpnp_cli_files_poll(kpnp_client *c, kpnp_time_us now)
{
	files_step(c, now);
}

/* ---- the calls ---- */

/* The connection, connected and not closing, as for every message the caller sends. */
static kpnp_result file_gate(const kpnp_client *c)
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

/* What a call that changed something does: what the session holds is drained, the next step taken, and an ending
   that is due queued. */
static void file_done(kpnp_client *c)
{
	kpnp_cli_drain(c);
	files_step(c, c->now);
	kpnp_cli_check_end(c);
}

/* 12.2-12.4 */
static kpnp_result answer_call(kpnp_client *c, const kpnp_file_answer *a)
{
	if (a->answer == KPNP_FILE_HAVE) {
		return kpnp_session_files_have(c->conn.sess, a->serial, a->entry, c->now);
	}
	if (a->answer == KPNP_FILE_SKIP) {
		return kpnp_session_files_skip(c->conn.sess, a->serial, a->entry, c->now);
	}
	return kpnp_session_files_fetch(c->conn.sess, a->serial, a->entry, a->from, c->now);
}

/* 12.2, 12.3 */
kpnp_result kpnp_client_file_answer(kpnp_client *c, const kpnp_file_answer *a)
{
	kpnp_result r;

	if (c == NULL || a == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_file_answer(a);
	if (r == KPNP_OK) {
		r = file_gate(c);
	}
	if (r == KPNP_OK) {
		r = answer_call(c, a);
	}
	if (r == KPNP_OK) {
		file_done(c);
	}
	return r;
}

/* The fetch the call names is the one of the event the caller took last: its level, its entry and its base URL (the
   event's url, 1 to 4; 0 answering a FILE_RESUME). A late call for an earlier URL of the same entry is not it. */
static kpnp_result fetch_given(const kpnp_client *c, kpnp_level_serial serial, kpnp_entry_ix e, uint32_t url)
{
	const kpnp_cli_files *g = &c->files;
	bool same = g->given && g->url == url && kpnp_level_serial_eq(g->serial, serial) && kpnp_entry_ix_eq(g->entry, e);

	return same ? KPNP_OK : KPNP_E_STATE;
}

/* 12.4 */
kpnp_result kpnp_client_file_bytes(kpnp_client *c, const kpnp_file_chunk *b)
{
	kpnp_files_piece p;
	kpnp_result r;

	if (c == NULL || b == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_file_chunk(b);
	if (r == KPNP_OK) {
		r = file_gate(c);
	}
	if (r == KPNP_OK) {
		r = fetch_given(c, b->serial, b->entry, b->url);
	}
	if (r != KPNP_OK) {
		return r;
	}
	memset(&p, 0, sizeof p);
	p.serial = b->serial;
	p.entry = b->entry;
	p.offset = b->offset;
	p.data = b->data;
	r = kpnp_session_files_bytes(c->conn.sess, &p, c->now);
	if (r == KPNP_DISCARDED) {
		c->files.given = false; /* that source is over: nothing more of it */
	}
	if (r == KPNP_OK || r == KPNP_DISCARDED) {
		file_done(c);
	}
	return r;
}

/* The end of the fetch of f by fn (kpnp_session_files_http_done or _http_fail): the fetch is over. */
static kpnp_result fetch_end(kpnp_client *c, const kpnp_file_ref *f,
	kpnp_result (*fn)(kpnp_session *, kpnp_level_serial, kpnp_entry_ix, kpnp_time_us))
{
	kpnp_result r = kpnp_args_file_ref(f);

	if (r == KPNP_OK) {
		r = file_gate(c);
	}
	if (r == KPNP_OK) {
		r = fetch_given(c, f->serial, f->entry, f->url);
	}
	if (r != KPNP_OK) {
		return r;
	}
	r = fn(c->conn.sess, f->serial, f->entry, c->now);
	if (r == KPNP_OK) {
		c->files.given = false;
		file_done(c);
	}
	return r;
}

/* 12.4 */
kpnp_result kpnp_client_file_done(kpnp_client *c, const kpnp_file_ref *f)
{
	if (c == NULL || f == NULL) {
		return KPNP_E_INVALID;
	}
	return fetch_end(c, f, kpnp_session_files_http_done);
}

/* 12.4 */
kpnp_result kpnp_client_file_fail(kpnp_client *c, const kpnp_file_ref *f)
{
	if (c == NULL || f == NULL) {
		return KPNP_E_INVALID;
	}
	return fetch_end(c, f, kpnp_session_files_http_fail);
}
