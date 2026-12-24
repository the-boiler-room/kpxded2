/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A server's level (7.1, 7.2, 11.1): the level begun for every connection and its classes. The level sent to one
   connection is kpnp_server_level_conn.c's.

   A level begun discards the declarations of the one before: the level arena is reset, and with it the level's
   schema and numbers. That is safe because no connection's level batch reads them afterwards: kpnp_server_level
   drains the session, which writes the batch to its end, before it returns. The events of a record of the level
   before that wait in the ring are dropped then (kpnp_srv_drop_records), and a connection's context of that level
   answers no class, no table and no baseline from then on, since its gen is no longer the server's.

   Classes. All the classes of one call, or none. Every class is checked for misuse alone first, then each goes
   into the level's schema, which judges it against the others and the level (a number or a name twice, a second
   class of kind 4) and compiles it with the tables declared (an index field names a table the level must have):
   each a misuse, KPNP_E_INVALID. Only once every class of the call is taken is a binding the compiler refused
   reported (KPNP_E_CANNOT_HOLD), so that a misuse is never reported as a class the server cannot hold. On a refusal
   the schema forgets the call's classes and the level arena is rewound to where the call found it. Classes given
   once a connection has been sent the level reach it on stream 0 after READY (kpnp_srv_decl_to_conns), one
   declaration each; one of kind 2 or 4 is KPNP_E_STATE then, since READY has counted them. */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_names.h"
#include "codec/kpnp_layout.h"
#include "endpoint/kpnp_bind_expand.h"
#include "endpoint/kpnp_server_impl.h"

/* ---- the level ---- */

/* The caller's text (checked: at most the array's room) into dst, as the bytes of a span: LEVEL carries a length,
   not a terminating zero. */
static kpnp_span text_into(uint8_t *dst, const char *src)
{
	kpnp_span t = kpnp_span_of(src, strlen(src));

	if (t.n != 0u) {
		/* NOLINTNEXTLINE(bugprone-not-null-terminated-result): a span's bytes, with no zero after them */
		memcpy(dst, t.p, t.n);
	}
	return kpnp_span_of(dst, t.n);
}

/* The level d describes, its texts in the server; the serial and the player are each connection's. */
static void level_take(kpnp_server *s, const kpnp_level_desc *d, const kpnp_gamedir *game, const kpnp_name *movement)
{
	memset(&s->level, 0, sizeof s->level);
	s->level.size = (uint32_t)sizeof s->level;
	s->level.flags = d->flags;
	s->level.tick_usec = d->tick_len.v;
	s->level.map = text_into(s->map, d->map);
	s->level.title = text_into(s->title, d->title);
	if (d->move_id.n != 0u) {
		memcpy(s->move_id, d->move_id.p, d->move_id.n);
	}
	s->level.move_id = kpnp_span_of(s->move_id, d->move_id.n);
	s->level.game = *game;
	s->level.movement = *movement;
}

/* kpnp_session_set_level_ctx: the context of every level sent before answers no class and no input class from
   now on (its class_of by its gen; its input class is cleared here), so a record of it reads as of no class. */
static void lvl_supersede(kpnp_server *s)
{
	size_t i;

	for (i = 0u; i < s->n_slots; i++) {
		s->slot[i].lvl[0].ctx.input_class = NULL;
		s->slot[i].lvl[1].ctx.input_class = NULL;
	}
}

/* The classes and declarations of the level before are gone with the level arena; the new level's LEVEL is its
   declaration 1. */
static void decls_forget(kpnp_server *s)
{
	s->level_sent = false;
	s->first = NULL;
	s->last = NULL;
	s->class_n = 0u;
	s->kind2 = 0u;
	s->kind4 = 0u;
	s->schema = NULL;
	s->decl_n = 1u;
	s->class_decl = NULL;
	s->class_decl_n = 0u;
	s->base_decl = NULL;
	s->base_decl_n = 0u;
	s->base_most = NULL;
	s->base_most_n = 0u;
}

/* 7.1 */
kpnp_result kpnp_server_level_begin(kpnp_server *s, const kpnp_level_desc *d)
{
	kpnp_gamedir game;
	kpnp_name movement;
	kpnp_result r;

	if (s == NULL || d == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_level_desc(d);
	if (r != KPNP_OK) {
		return r;
	}
	/* REQ-LEVEL-010: a game directory and a movement name as LEVEL carries them */
	if (kpnp_gamedir_parse(kpnp_span_of(d->game, strlen(d->game)), &game) != KPNP_OK ||
	    kpnp_name_from_cstr(d->movement, &movement) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	kpnp_srv_settle(s);
	kpnp_arena_reset(&s->level_arena);
	level_take(s, d, &game, &movement);
	s->have_level = true;
	s->level_gen++;
	kpnp_srv_drop_records(s);
	lvl_supersede(s);
	kpnp_srv_files_level_begin(s);
	s->row = NULL;
	s->row_cap = 0u;
	decls_forget(s);
	return KPNP_OK;
}

/* ---- classes ---- */

const kpnp_srv_class *kpnp_srv_class_of(const kpnp_server *s, kpnp_class_id id)
{
	const kpnp_srv_class *k;

	for (k = s->first; k != NULL; k = k->next) {
		if (k->cls->id.v == id.v) {
			return k;
		}
	}
	return NULL;
}

static void desc_at(const kpnp_class_desc *c, size_t i, kpnp_class_desc *out)
{
	kpnp_arg_load(out, sizeof *out, kpnp_strided_at(c, i));
}

/* 7.2, 11.1: classes need a level, numbers left and the level's schema; once a connection has the level, READY
   has counted the classes of kinds 2 and 4, and no more may come. */
static kpnp_result classes_gate(kpnp_server *s, const kpnp_class_desc *c, size_t n)
{
	kpnp_class_desc d;
	size_t i;

	kpnp_srv_settle(s);
	if (!s->have_level) {
		return KPNP_E_STATE;
	}
	for (i = 0u; i < n && s->level_sent; i++) {
		desc_at(c, i, &d);
		if (d.kind == KPNP_KIND_PLAYER || d.kind == KPNP_KIND_INPUT) {
			return KPNP_E_STATE;
		}
	}
	if (!kpnp_srv_decl_left(s, n)) {
		return KPNP_E_LIMIT;
	}
	return kpnp_srv_schema(s);
}

/* The fields of class d as its CLASSDEF declares them, into s->fd: one for each element of its bindings, named as
   kpnp_bind_expand_class named the elements in s->el, in the same order. */
static void fielddefs_from_descs(kpnp_server *s, const kpnp_class_desc *d)
{
	size_t k = 0u;
	size_t i;

	for (i = 0u; i < d->field_count; i++) {
		kpnp_field_desc f;
		kpnp_field_bind b;
		size_t e;

		kpnp_arg_load(&f, sizeof f, kpnp_strided_at(d->fields, i));
		kpnp_arg_load(&b, sizeof b, f.bind);
		for (e = 0u; e < b.count; e++, k++) {
			kpnp_fielddef *o = &s->fd[k];

			memset(o, 0, sizeof *o);
			o->size = (uint32_t)sizeof *o;
			o->form = f.form;
			o->enc = f.enc;
			o->param = f.param;
			o->flags = f.flags;
			o->name = s->el[k].name;
		}
	}
}

/* Class d's declaration and its binding to the server's rows (kpnp/kpnp.h, kpnp_field_bind), from the n elements
   kpnp_bind_expand_class gave in s->el. A name the names rules refuse is KPNP_E_INVALID. */
static kpnp_result class_in(kpnp_server *s, const kpnp_class_desc *d, size_t n, kpnp_classdef *def,
	kpnp_bind_src *src)
{
	fielddefs_from_descs(s, d);
	memset(def, 0, sizeof *def);
	def->size = (uint32_t)sizeof *def;
	def->id = d->id;
	def->kind = d->kind;
	def->rate = d->rate;
	def->fields = s->fd;
	def->field_count = n;
	memset(src, 0, sizeof *src);
	src->elems = s->el;
	src->count = n;
	src->row_size = d->row_size;
	src->client = false;
	return kpnp_name_from_cstr(d->name, &def->name) == KPNP_OK ? KPNP_OK : KPNP_E_INVALID;
}

/* 7.2: class d into the level's schema, numbered decl, and its node of the level (not yet in its list). A class
   the schema refuses is KPNP_E_INVALID; a binding the compiler refused leaves the class unbound and its result in
   *held, unless one is there already. */
static kpnp_result class_take(kpnp_server *s, const kpnp_class_desc *d, uint32_t decl, kpnp_srv_class **out,
	kpnp_result *held)
{
	kpnp_schema_class_out got;
	kpnp_schema_class_in in;
	kpnp_classdef def;
	kpnp_bind_src src;
	kpnp_srv_class *k;
	void *p = NULL;
	size_t n = 0u;
	kpnp_result r = kpnp_bind_expand_class(d, s->el, &n);

	memset(&got, 0, sizeof got);
	memset(&def, 0, sizeof def);
	if (r == KPNP_OK) {
		r = class_in(s, d, n, &def, &src);
	}
	if (r == KPNP_OK) {
		in.d = &def;
		in.decl = decl;
		in.bind = &src;
		r = kpnp_schema_class_add(s->schema, &in, &got);
		r = r == KPNP_OK || r == KPNP_E_NOMEM ? r : KPNP_E_INVALID;
	}
	if (r == KPNP_OK) {
		r = kpnp_arena_alloc(&s->level_arena, sizeof *k, _Alignof(kpnp_srv_class), &p);
	}
	if (r != KPNP_OK) {
		return r;
	}
	k = p;
	k->row_size = d->row_size;
	k->cls = got.cls;
	k->binding = got.binding;
	*held = *held != KPNP_OK ? *held : got.bind_result;
	*out = k;
	return KPNP_OK;
}

/* Every class of the call into the schema, as a chain from *head, numbered on from the level's newest number. */
static kpnp_result classes_take(kpnp_server *s, const kpnp_class_desc *c, size_t n, kpnp_srv_class **head)
{
	kpnp_srv_class *tail = NULL;
	kpnp_srv_class *k = NULL;
	kpnp_result held = KPNP_OK;
	kpnp_class_desc d;
	kpnp_result r = KPNP_OK;
	size_t i;

	*head = NULL;
	for (i = 0u; i < n && r == KPNP_OK; i++) {
		desc_at(c, i, &d);
		r = class_take(s, &d, s->decl_n + 1u + (uint32_t)i, &k, &held); /* numbers left: classes_gate */
		if (r == KPNP_OK) {
			*(tail != NULL ? &tail->next : head) = k;
			tail = k;
		}
	}
	return r != KPNP_OK ? r : held;
}

/* The scratch row a record of the level is turned into (kpnp_server_impl.h): as long as the largest row of the
   classes from head, taken anew in the level arena when it grows; NULL with *cap as it was when it need not. */
static kpnp_result row_scratch(kpnp_server *s, const kpnp_srv_class *head, uint8_t **row, size_t *cap)
{
	const kpnp_srv_class *k;
	size_t need = *cap;
	void *p = NULL;
	kpnp_result r;

	*row = NULL;
	for (k = head; k != NULL; k = k->next) {
		need = k->row_size > need ? k->row_size : need;
	}
	if (need == *cap) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc(&s->level_arena, need, KPNP_ALIGN_MAX, &p);
	if (r == KPNP_OK) {
		*row = p;
		*cap = need;
	}
	return r;
}

/* The chain from head joins the level's classes, each with its number by class id: the scratch row and the
   numbers' array are taken first, and nothing changes when they do not fit. */
static kpnp_result classes_join(kpnp_server *s, kpnp_srv_class *head)
{
	uint32_t *nums = s->class_decl;
	size_t n = s->class_decl_n;
	size_t cap = s->row_cap;
	uint8_t *row = NULL;
	size_t top = 0u;
	kpnp_srv_class *k;
	kpnp_result r;

	for (k = head; k != NULL; k = k->next) {
		top = k->cls->id.v > top ? k->cls->id.v : top;
	}
	r = row_scratch(s, head, &row, &cap);
	if (r == KPNP_OK && head != NULL) {
		r = kpnp_srv_decl_hold(s, &nums, &n, top);
	}
	if (r != KPNP_OK) {
		return r;
	}
	s->row = row != NULL ? row : s->row;
	s->row_cap = cap;
	s->class_decl = nums;
	s->class_decl_n = n;
	for (k = head; k != NULL; k = k->next) {
		*(s->last != NULL ? &s->last->next : &s->first) = k;
		s->last = k;
		s->class_n++;
		s->kind2 += k->cls->kind == KPNP_KIND_PLAYER ? 1u : 0u;
		s->kind4 += k->cls->kind == KPNP_KIND_INPUT ? 1u : 0u;
		s->class_decl[k->cls->id.v] = ++s->decl_n;
	}
	return KPNP_OK;
}

/* 7.2: the classes from head to every connection that has the level, one after the other. */
static void classes_send(kpnp_server *s, const kpnp_srv_class *head)
{
	kpnp_session_decl_out d;
	const kpnp_srv_class *k;

	for (k = head; k != NULL; k = k->next) {
		memset(&d, 0, sizeof d);
		d.type = kpnp_msg_type_of(KPNP_MSG_CLASSDEF);
		d.cls = k->cls;
		d.number = s->class_decl[k->cls->id.v];
		kpnp_srv_decl_to_conns(s, &d);
	}
}

/* 7.2 */
kpnp_result kpnp_server_classes(kpnp_server *s, const kpnp_class_desc *c, size_t n)
{
	kpnp_srv_class *head = NULL;
	kpnp_arena_mark mark;
	size_t keep;
	kpnp_result r;

	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_classes(c, n);
	if (r == KPNP_OK) {
		r = classes_gate(s, c, n);
	}
	if (r != KPNP_OK) {
		return r;
	}
	keep = s->class_n;
	mark = kpnp_arena_mark_now(&s->level_arena);
	r = classes_take(s, c, n, &head);
	if (r == KPNP_OK) {
		r = classes_join(s, head);
	}
	if (r != KPNP_OK) {
		kpnp_schema_classes_keep(s->schema, keep);
		(void)kpnp_arena_rewind(&s->level_arena, mark);
		return r;
	}
	if (s->level_sent) {
		classes_send(s, head);
	}
	return KPNP_OK;
}
