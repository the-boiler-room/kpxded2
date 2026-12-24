/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's files (12): the manifest of the level the game gives, and the files the game supplies to a client
   that asks (conn/kpnp_session_files.h). The manifest is kept in the level arena as a files table
   (sm/kpnp_files.h); each connection judges its FILEREQs against it from the level it is sent, and the game is asked
   for the bytes of a file at a poll, while stream 1 has room. */

#include <string.h>

#include "base/kpnp_names.h"
#include "conn/kpnp_session_files.h"
#include "endpoint/kpnp_endargs.h"
#include "endpoint/kpnp_server_impl.h"

/* ---- the hooks of the server's other files ---- */

/* The table is gone with the level arena's reset; so is each connection's transfer of it, in the same call. A slot
   that still holds its arena (an ended one too) has a session to tell. */
void kpnp_srv_files_level_begin(kpnp_server *s)
{
	size_t i;

	s->files = NULL;
	for (i = 0u; i < s->n_slots; i++) {
		const kpnp_srv_slot *x = &s->slot[i];

		if (x->has_mem && x->conn.sess != NULL) {
			kpnp_session_files_drop(x->conn.sess);
		}
	}
}

void kpnp_srv_files_to_conn(const kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_session_files_set_table(x->conn.sess, s->files);
}

/* Entry i of the level's table as the writer of the declarations asks for it; the index is checked below the count
   before it narrows. */
static kpnp_result manifest_at(void *user, size_t i, kpnp_manifest_item *out)
{
	const kpnp_schema_walks *u = user;
	const kpnp_server *s = u->owner;

	if (i >= kpnp_files_table_count(s->files)) {
		return KPNP_E_INVALID;
	}
	return kpnp_files_table_item(s->files, kpnp_entry_ix_of((uint32_t)i), out);
}

void kpnp_srv_files_decl_set(const kpnp_server *s, kpnp_decl_set *set)
{
	set->manifest_count = kpnp_files_table_count(s->files);
	set->manifest_at = manifest_at;
}

/* 12.3: the game is asked for the bytes of the file the client's newest request names. */
void kpnp_srv_files_event(kpnp_server *s, kpnp_srv_slot *x, const kpnp_session_event *v)
{
	kpnp_srv_event *e = kpnp_srv_push(s, x, KPNP_SEV_FILE_NEED, false);

	e->ev.u.file_need.serial = v->serial;
	e->ev.u.file_need.entry = v->entry;
	e->ev.u.file_need.offset = v->offset;
	e->ev.u.file_need.max_bytes = v->max_bytes;
}

/* A refusal due, or the ask for the game's bytes, when stream 1 has room; the session says KPNP_E_STATE while events
   wait, and the step is left for a later poll. A connection whose HELLO is not read has no limits of the peer's to
   size a FILEDATA by, and no request. */
void kpnp_srv_files_poll(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_result r;

	if (kpnp_srv_ending(x) || !x->connected) {
		return;
	}
	r = kpnp_session_files_send_step(x->conn.sess, kpnp_endpump_s1_room(&x->conn), s->now);
	if (r == KPNP_OK) {
		kpnp_srv_drain(s, x);
	}
}

/* ---- the calls ---- */

/* 12.1: entry e of the call as the next entry of the table. */
static kpnp_result manifest_add_one(kpnp_server *s, const kpnp_manifest_entry *e)
{
	kpnp_manifest_item item;
	kpnp_result r;

	memset(&item, 0, sizeof item);
	item.size = (uint32_t)sizeof item;
	item.file_size = e->file_size;
	item.flags = e->flags;
	item.hash = e->hash;
	r = kpnp_manifest_path_parse(kpnp_span_of(e->path, strlen(e->path)), &item.path);
	return r == KPNP_OK ? kpnp_files_table_add(s->files, &s->level_arena, &item) : KPNP_E_INVALID;
}

/* The manifest is made with the level's first call, in the level arena. */
static kpnp_result manifest_table(kpnp_server *s)
{
	if (s->files != NULL) {
		return KPNP_OK;
	}
	return kpnp_files_table_create(&s->level_arena, s->own.max_manifest, &s->files);
}

/* 12.1: all of n entries or none: the first refusal puts the table, and the arena, back where they were. */
static kpnp_result manifest_add(kpnp_server *s, const kpnp_manifest_entry *e, size_t n)
{
	kpnp_files_mark m = kpnp_files_table_mark(s->files, &s->level_arena);
	kpnp_result r = KPNP_OK;
	size_t i;

	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_manifest_entry one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(e, i));
		r = manifest_add_one(s, &one);
	}
	if (r != KPNP_OK) {
		(void)kpnp_files_table_rewind(s->files, &s->level_arena, &m);
	}
	return r;
}

/* 12.1 */
kpnp_result kpnp_server_manifest(kpnp_server *s, const kpnp_manifest_entry *e, size_t n)
{
	kpnp_result r;
	size_t i;

	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_array(e, n, sizeof *e, sizeof *e);
	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_manifest_entry one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(e, i));
		r = kpnp_srv_check_manifest_entry(&one);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_settle(s);
	if (!s->have_level || s->level_sent) {
		return KPNP_E_STATE; /* the manifest goes with the level, before READY (as the tables) */
	}
	if (n == 0u) {
		return KPNP_OK;
	}
	r = manifest_table(s);
	return r == KPNP_OK ? manifest_add(s, e, n) : r;
}

/* The connection c, which the file calls need open and connected: before the client's HELLO is read there are no
   limits of the peer's to size a piece by, and nothing has been asked. */
static kpnp_result file_conn(kpnp_server *s, kpnp_conn_id c, kpnp_srv_slot **x)
{
	kpnp_result r;

	kpnp_srv_settle(s);
	r = kpnp_srv_open_conn(s, c, x);
	if (r == KPNP_OK && ((*x)->state != KPNP_SLOT_ACTIVE || !(*x)->connected)) {
		r = KPNP_E_STATE;
	}
	return r;
}

/* What a call that sent something does: the session's action is carried out, and an ending that is due is queued. */
static void file_sent(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_srv_drain(s, x);
	kpnp_srv_check_end(s, x);
}

/* 12.3 */
kpnp_result kpnp_server_file_bytes(kpnp_server *s, kpnp_conn_id c, const kpnp_file_chunk *b)
{
	kpnp_files_piece p;
	kpnp_srv_slot *x = NULL;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || b == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_server_file_chunk(b);
	if (r == KPNP_OK) {
		r = file_conn(s, c, &x);
	}
	if (r != KPNP_OK) {
		return r;
	}
	memset(&p, 0, sizeof p);
	p.serial = b->serial;
	p.entry = b->entry;
	p.offset = b->offset;
	p.data = b->data;
	r = kpnp_session_files_send_bytes(x->conn.sess, &p, kpnp_endpump_s1_room(&x->conn), s->now);
	file_sent(s, x);
	return r;
}

/* 12.3 */
kpnp_result kpnp_server_file_fail(kpnp_server *s, kpnp_conn_id c, const kpnp_file_ref *f)
{
	kpnp_srv_slot *x = NULL;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || f == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_server_file_ref(f);
	if (r == KPNP_OK) {
		r = file_conn(s, c, &x);
	}
	if (r != KPNP_OK) {
		return r;
	}
	r = kpnp_session_files_send_fail(x->conn.sess, f->serial, f->entry, kpnp_endpump_s1_room(&x->conn), s->now);
	file_sent(s, x);
	return r;
}
