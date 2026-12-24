/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The decl area (kpnp_session_decl.h): a client's declarations as its CLASSDEF, TABLEDEF, TABLESET and BASELINE
   messages give them, in the level's schema, each class with the binding it is judged against (7.2); the classes
   and tables of a level on either side; a server's declaration numbers and what of them stream 0's
   acknowledgement covers. */

#include "conn/kpnp_session_decl.h"

#include <string.h>

#include "codec/kpnp_decl_private.h"
#include "conn/kpnp_session_impl.h"

/* 9.1: the scratch row is written member by member with memcpy (kpnp/kpnp.h, Members), so any alignment serves;
   it takes the most an allocator gives, as the endpoints' rows do (the session does not include kpnp/ports.h). */
#define EVENT_ROW_ALIGN 16u

struct kpnp_session_decl {
	const kpnp_rec_ctx *ctx;            /* what the other areas read: own_ctx on a client */
	const kpnp_table_env *tables;
	/* a client's */
	const kpnp_session_class_bind *binds;
	size_t bind_n;
	kpnp_schema *schema;                /* level_arena, taken with the level's first declaration */
	uint32_t taken;                     /* the declarations of the level taken (it stops at UINT32_MAX) */
	kpnp_rec_ctx own_ctx;
	kpnp_table_env own_tables;
	kpnp_arena stage;                   /* over the staging block (KPNP_SESSION_DECL_STAGE) */
	uint8_t *row;                       /* level_arena: the scratch row of an EVENT's record, row_cap bytes */
	size_t row_cap;                     /* the largest rows of a kind 3 class a binding matches; 0: none */
	bool keep_values;                   /* each level's schema keeps the values' bytes (kpnp_session_decl_keep_values) */
	/* a server's: given for the next level, taken when it begins */
	const kpnp_rec_ctx *next_ctx;
	const kpnp_table_env *next_tables;
	kpnp_arena *next_block;
	kpnp_arena *block;
	struct kpnp_session_decl_tx *tx;    /* the numbers and the sends (kpnp_session_decl_tx.c) */
};

_Static_assert(sizeof(struct kpnp_session_decl) + _Alignof(struct kpnp_session_decl) - 1u +
	KPNP_SESSION_DECL_TX_BYTES <= KPNP_SESSION_DECL_NEED, "the decl area and its send side within its need");

static struct kpnp_session_decl *decl_of(const kpnp_session *s)
{
	if (s->srv != NULL) {
		return s->srv->decl;
	}
	return s->cli != NULL ? s->cli->decl : NULL;
}

/* ---- kinds ---- */

kpnp_class_kind kpnp_session_class_kind_of(const kpnp_classdef *d)
{
	bool defined = d->kind >= KPNP_KIND_ENTITY && d->kind <= KPNP_KIND_CLIENT_EVENT;

	return defined ? (kpnp_class_kind)d->kind : KPNP_KIND_NONE;
}

/* ---- a client's classes and tables, as a kpnp_rec_ctx and a kpnp_table_env over its schema ---- */

/* The context's and the environment's user is the session. With no schema yet there is no class and no table. */
static const kpnp_class *client_class_of(void *user, kpnp_class_id id)
{
	return kpnp_schema_class(decl_of(user)->schema, id);
}

static kpnp_result client_table_of(void *user, kpnp_table_id id, kpnp_tabledef *out)
{
	const kpnp_schema *sc = decl_of(user)->schema;

	return sc != NULL ? kpnp_schema_table(sc, id, out) : KPNP_EMPTY;
}

/* The baselines are the schema's; the snapshot decoder answers for the bases a client holds itself. */
static kpnp_result client_start_of(void *user, uint32_t start, kpnp_entity e, kpnp_class_id want, kpnp_class_id *cls,
	const kpnp_wval **row)
{
	(void)want;
	if (start == KPNP_START_BASELINE) {
		return kpnp_schema_baseline(decl_of(user)->schema, e, cls, row);
	}
	return KPNP_EMPTY;
}

/* The client's context over no declaration: what a level begins with. */
static void client_ctx_reset(kpnp_session *s, struct kpnp_session_decl *dc)
{
	memset(&dc->own_ctx, 0, sizeof dc->own_ctx);
	dc->own_ctx.size = (uint32_t)sizeof dc->own_ctx;
	dc->own_ctx.max_entities = s->own.max_entities;
	dc->own_ctx.user = s;
	dc->own_ctx.class_of = client_class_of;
	dc->own_ctx.start_of = client_start_of;
	memset(&dc->own_tables, 0, sizeof dc->own_tables);
	dc->own_tables.size = (uint32_t)sizeof dc->own_tables;
	dc->own_tables.user = s;
	dc->own_tables.table_of = client_table_of;
	dc->ctx = &dc->own_ctx;
	dc->tables = &dc->own_tables;
	dc->schema = NULL;
	dc->taken = 0u;
	dc->row = NULL; /* with the level arena's reset */
	dc->row_cap = 0u;
}

/* 7.6: the staging block, a client's only, and the arena over it. */
static kpnp_result stage_create(kpnp_session *s, struct kpnp_session_decl *dc)
{
	kpnp_arena_config c;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, KPNP_SCHEMA_STAGE, KPNP_SCHEMA_STAGE_ALIGN, &p);

	if (r != KPNP_OK) {
		return r;
	}
	memset(&c, 0, sizeof c);
	c.size = (uint32_t)sizeof c;
	c.first = kpnp_mspan_of(p, KPNP_SCHEMA_STAGE);
	dc->stage.size = (uint32_t)sizeof dc->stage;
	return kpnp_arena_init(&dc->stage, &c);
}

/* ---- the hooks ---- */

size_t kpnp_session_decl_need(const kpnp_params_config *cfg)
{
	return KPNP_SESSION_DECL_NEED + (cfg->side == KPNP_FROM_SERVER ? 0u : KPNP_SESSION_DECL_STAGE);
}

kpnp_result kpnp_session_decl_create(kpnp_session *s)
{
	struct kpnp_session_decl *dc;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof *dc, _Alignof(struct kpnp_session_decl), &p);

	if (r != KPNP_OK) {
		return r;
	}
	dc = p;
	memset(dc, 0, sizeof *dc);
	if (s->srv != NULL) {
		s->srv->decl = dc;
		return kpnp_session_decl_tx_create(s, &dc->tx);
	}
	client_ctx_reset(s, dc);
	s->cli->decl = dc;
	return stage_create(s, dc);
}

/* A level begins: a client's schema of the level before went with level_arena's reset; a server takes the
   classes, tables, block and numbers given for this level (NULL and 0 for those not given); its batch is
   acknowledged once stream 0 passes the batch's end (kpnp_session_decl_on_batch follows). */
void kpnp_session_decl_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level)
{
	struct kpnp_session_decl *dc = decl_of(s);

	(void)serial;
	(void)level;
	if (s->cli != NULL) {
		client_ctx_reset(s, dc);
		return;
	}
	dc->ctx = dc->next_ctx;
	dc->tables = dc->next_tables;
	dc->block = dc->next_block;
	dc->next_ctx = NULL;
	dc->next_tables = NULL;
	dc->next_block = NULL;
	kpnp_session_decl_tx_on_level(dc->tx, s->s0_end);
}

/* ---- a client's CLASSDEF ---- */

/* 7.2: the binding that names the class's kind and name, else the one of its kind for any name. */
static const kpnp_session_class_bind *bind_of(const struct kpnp_session_decl *dc, kpnp_class_kind kind,
	const kpnp_name *name)
{
	const kpnp_session_class_bind *any = NULL;
	size_t i;

	for (i = 0u; i < dc->bind_n; i++) {
		const kpnp_session_class_bind *b = &dc->binds[i];

		if (b->kind != kind) {
			continue;
		}
		if (!b->any_name && kpnp_name_eq(&b->class_name, name)) {
			return b;
		}
		if (b->any_name && any == NULL) {
			any = b;
		}
	}
	return any;
}

/* The binding the class d is judged against, in *src; NULL when none holds its kind and name. */
static const kpnp_bind_src *bind_src(const kpnp_session *s, const kpnp_classdef *d, kpnp_bind_src *src)
{
	const kpnp_session_class_bind *b = bind_of(decl_of(s), kpnp_session_class_kind_of(d), &d->name);

	if (b == NULL) {
		return NULL;
	}
	src->elems = b->elems;
	src->count = b->count;
	src->row_size = b->row_size;
	src->max_entities = s->own.max_entities;
	src->client = true;
	return src;
}

/* 7.2: the class is the level's. A binding that cannot hold it leaves it unbound, with KPNP_DIAG_CANNOT_HOLD_CLASS
   and the code KPNP_E_CANNOT_HOLD; that is not a protocol error, and neither is a binding the compiler refuses
   for another reason (the host's binding, not the server, is at fault). */
static void class_taken(kpnp_session *s, kpnp_class_kind kind, const kpnp_schema_class_out *out,
	kpnp_msg_type t)
{
	struct kpnp_session_decl *dc = decl_of(s);
	kpnp_session_event *e;

	dc->own_ctx.input_class = kpnp_schema_input_class(dc->schema);
	kpnp_signon_note_class(s->signon, kind);
	if (out->bind_result != KPNP_OK) {
		kpnp_session_note(s, KPNP_DIAG_CANNOT_HOLD_CLASS, t)->code = KPNP_E_CANNOT_HOLD;
	}
	e = kpnp_session_event_push(s, KPNP_SESEV_CLASS);
	e->cls = out->cls;
	e->bound = out->binding != NULL;
}

/* 9.1: a class of kind 3 a binding matches by kind and name: the scratch row its records are made into grown to
   its rows, in level_arena, before the class is taken, so that a level_arena that cannot hold it refuses the
   CLASSDEF (KPNP_E_NOMEM) and the row is never taken when an EVENT is given. */
static kpnp_result event_row_room(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_class_kind kind,
	const kpnp_bind_src *src)
{
	void *p = NULL;
	kpnp_result r;

	if (kind != KPNP_KIND_EVENT || src == NULL || src->row_size <= dc->row_cap) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc(s->level_arena, src->row_size, EVENT_ROW_ALIGN, &p);
	if (r == KPNP_OK) {
		dc->row = p;
		dc->row_cap = src->row_size;
	}
	return r;
}

/* 7.2, 9.1: the class, of kind "kind", into the schema, the scratch row grown first (event_row_room). On any refusal
   level_arena is rewound to where it was and the row is as it was, so that nothing of the CLASSDEF is kept. */
static kpnp_result class_add(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_class_kind kind,
	const kpnp_schema_class_in *in, kpnp_schema_class_out *out)
{
	kpnp_arena_mark mark = kpnp_arena_mark_now(s->level_arena);
	uint8_t *row = dc->row;
	size_t cap = dc->row_cap;
	kpnp_result r = event_row_room(s, dc, kind, in->bind);

	if (r == KPNP_OK) {
		r = kpnp_schema_class_add(dc->schema, in, out);
	}
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(s->level_arena, mark);
		dc->row = row;
		dc->row_cap = cap;
	}
	return r;
}

/* 7.2: CLASSDEF. Its fields are read into the staging block, which is rewound to its mark whatever came of it, and
   only the class (with its binding, and the scratch row of a class of kind 3) goes into level_arena. */
static kpnp_result rx_classdef(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_msg_type t, kpnp_span body)
{
	kpnp_arena_mark mark = kpnp_arena_mark_now(&dc->stage);
	kpnp_class_kind kind = KPNP_KIND_NONE;
	kpnp_schema_class_out out;
	kpnp_schema_class_in in;
	kpnp_bind_src src;
	kpnp_classdef d;
	kpnp_result r = kpnp_classdef_take(body, &dc->stage, &d);

	memset(&out, 0, sizeof out);
	if (r == KPNP_OK) {
		kind = kpnp_session_class_kind_of(&d);
		in.d = &d;
		in.decl = dc->taken + 1u; /* taken is at most UINT32_MAX - 1 */
		in.bind = bind_src(s, &d, &src);
		r = class_add(s, dc, kind, &in, &out);
	} else if (r != KPNP_E_NOMEM) {
		r = KPNP_E_PROTOCOL;
	}
	(void)kpnp_arena_rewind(&dc->stage, mark);
	if (r == KPNP_OK) {
		class_taken(s, kind, &out, t);
	}
	return r;
}

/* ---- a client's TABLEDEF, TABLESET and BASELINE ---- */

/* 7.5: TABLEDEF. */
static kpnp_result rx_tabledef(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_msg_type t, kpnp_span body)
{
	kpnp_session_event *e;
	kpnp_tabledef def;
	kpnp_result r = kpnp_schema_table_read(dc->schema, body, dc->taken + 1u, &def);

	(void)t;
	if (r == KPNP_OK) {
		e = kpnp_session_event_push(s, KPNP_SESEV_TABLE);
		e->record = body;
		e->table = def.id;
	}
	return r;
}

/* 7.5: TABLESET. */
static kpnp_result rx_tableset(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_msg_type t, kpnp_span body)
{
	kpnp_session_event *e;
	kpnp_tableset m;
	kpnp_result r = kpnp_schema_set_read(dc->schema, body, &m);

	(void)t;
	if (r == KPNP_OK) {
		e = kpnp_session_event_push(s, KPNP_SESEV_TABLE_SET);
		e->record = body;
		e->table = m.table;
	}
	return r;
}

/* 8.5: BASELINE, its values read in the staging block. */
static kpnp_result rx_baseline(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_msg_type t, kpnp_span body)
{
	kpnp_session_event *e;
	kpnp_record rec;
	kpnp_result r = kpnp_schema_baseline_read(dc->schema, body, &dc->stage, dc->taken + 1u, &rec);

	(void)t;
	if (r == KPNP_OK) {
		e = kpnp_session_event_push(s, KPNP_SESEV_BASELINE);
		e->record = body;
		e->class_id = rec.class_id;
	}
	return r;
}

typedef kpnp_result (*decl_rx_fn)(kpnp_session *s, struct kpnp_session_decl *dc, kpnp_msg_type t, kpnp_span body);

typedef struct decl_rx_row {
	uint64_t type;
	decl_rx_fn fn;
	uint32_t bad; /* the diagnostic of a declaration that breaks a rule */
} decl_rx_row;

static const decl_rx_row decl_rx_table[] = {
	{KPNP_MSG_CLASSDEF, rx_classdef, KPNP_DIAG_CLASS_BAD},
	{KPNP_MSG_TABLEDEF, rx_tabledef, KPNP_DIAG_TABLE_BAD},
	{KPNP_MSG_TABLESET, rx_tableset, KPNP_DIAG_TABLE_BAD},
	{KPNP_MSG_BASELINE, rx_baseline, KPNP_DIAG_BASELINE_BAD},
};

static const decl_rx_row *decl_row_of(kpnp_msg_type t)
{
	size_t i;

	for (i = 0u; i < sizeof decl_rx_table / sizeof decl_rx_table[0]; i++) {
		if (decl_rx_table[i].type == t.v) {
			return &decl_rx_table[i];
		}
	}
	return NULL;
}

/* The level's schema, taken from level_arena with its first declaration, over the limits the client stated. */
static kpnp_result schema_ready(kpnp_session *s, struct kpnp_session_decl *dc)
{
	kpnp_schema_limits lim;
	kpnp_result r;

	if (dc->schema != NULL) {
		return KPNP_OK;
	}
	lim.max_entities = s->own.max_entities;
	lim.max_classes = s->own.max_classes;
	lim.max_tables = s->own.max_tables;
	lim.max_table_entries = s->own.max_table_entries;
	lim.max_table_bytes = s->own.max_table_bytes;
	r = kpnp_schema_create(s->level_arena, &lim, &dc->schema);
	if (r == KPNP_OK && dc->keep_values) {
		r = kpnp_schema_keep_values(dc->schema); /* a new schema has no table: KPNP_OK */
	}
	return r;
}

/* 7.2, 7.5, 7.6, 8.5: a declaration after the LEVEL it belongs to, into the schema; a rule broken or a limit
   passed closes the connection. One that level_arena cannot hold leaves it as it was, the schema taken for it
   included. */
kpnp_result kpnp_session_decl_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_decl *dc = decl_of(s);
	const decl_rx_row *row = decl_row_of(t);
	kpnp_arena_mark mark;
	bool had_schema;
	kpnp_result r;

	if (row == NULL || s->cli == NULL) {
		return KPNP_OK; /* the frame rule lets none of them reach a server */
	}
	if (kpnp_signon_phase_of(s->signon) < KPNP_PHASE_DECLARING) {
		return kpnp_session_fail(s, row->bad, t);
	}
	had_schema = dc->schema != NULL;
	mark = kpnp_arena_mark_now(s->level_arena);
	r = schema_ready(s, dc);
	if (r == KPNP_OK) {
		r = row->fn(s, dc, t, body);
	}
	if (r == KPNP_E_NOMEM && !had_schema) { /* not taken: level_arena as it was, the schema too */
		(void)kpnp_arena_rewind(s->level_arena, mark);
		dc->schema = NULL;
	}
	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, row->bad, t);
	}
	if (r == KPNP_E_LIMIT) {
		return kpnp_session_fail(s, KPNP_DIAG_DECL_LIMIT, t);
	}
	dc->taken += r == KPNP_OK && dc->taken < UINT32_MAX - 1u ? 1u : 0u;
	return r;
}

/* ---- the seams ---- */

const kpnp_rec_ctx *kpnp_session_decl_rec_ctx(const kpnp_session *s)
{
	return decl_of(s)->ctx;
}

const kpnp_table_env *kpnp_session_decl_tables(const kpnp_session *s)
{
	return decl_of(s)->tables;
}

const kpnp_schema *kpnp_session_decl_schema(const kpnp_session *s)
{
	return s != NULL && s->cli != NULL ? decl_of(s)->schema : NULL;
}

void kpnp_session_decl_keep_values(kpnp_session *s)
{
	struct kpnp_session_decl *dc = s->cli != NULL ? decl_of(s) : NULL;

	if (dc != NULL) {
		dc->keep_values = true;
	}
}

const kpnp_binding *kpnp_session_decl_binding(const kpnp_session *s, kpnp_class_id id, size_t *row_size)
{
	const kpnp_schema *sc = s->cli != NULL ? decl_of(s)->schema : NULL;

	return kpnp_schema_binding(sc, id, row_size);
}

kpnp_mspan kpnp_session_decl_event_row(const kpnp_session *s)
{
	const struct kpnp_session_decl *dc = s->cli != NULL ? decl_of(s) : NULL;

	return dc != NULL ? kpnp_mspan_of(dc->row, dc->row_cap) : kpnp_mspan_of(NULL, 0u);
}

kpnp_arena *kpnp_session_decl_block(const kpnp_session *s)
{
	return decl_of(s)->block;
}

struct kpnp_session_decl_tx *kpnp_session_decl_tx_of(const kpnp_session *s)
{
	return decl_of(s)->tx;
}

kpnp_result kpnp_session_set_level_ctx(kpnp_session *s, const kpnp_rec_ctx *ctx, const kpnp_table_env *tables)
{
	struct kpnp_session_decl *dc;

	if (s == NULL || ctx == NULL || tables == NULL || s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	dc = decl_of(s);
	dc->next_ctx = ctx;
	dc->next_tables = tables;
	return KPNP_OK;
}

kpnp_result kpnp_session_level_block(kpnp_session *s, kpnp_arena *block)
{
	if (s == NULL || block == NULL || s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	decl_of(s)->next_block = block;
	return KPNP_OK;
}

/* ---- bindings and fields ---- */

bool kpnp_session_bind_same_target(const kpnp_session_class_bind *a, const kpnp_session_class_bind *b)
{
	if (a->kind != b->kind || a->any_name != b->any_name) {
		return false;
	}
	return a->any_name || kpnp_name_eq(&a->class_name, &b->class_name);
}

static bool binds_ok(const kpnp_session_class_bind *binds, size_t n)
{
	size_t i;
	size_t j;

	for (i = 0u; i < n; i++) {
		if ((uint32_t)binds[i].kind < KPNP_KIND_ENTITY || (uint32_t)binds[i].kind > KPNP_KIND_CLIENT_EVENT) {
			return false; /* a kind 7.2 does not define is KPNP_KIND_NONE as a class's kind: it would match any */
		}
		if (binds[i].count > KPNP_CLASS_MAX_FIELDS || (binds[i].count != 0u && binds[i].elems == NULL)) {
			return false;
		}
		for (j = 0u; j < i; j++) {
			if (kpnp_session_bind_same_target(&binds[i], &binds[j])) {
				return false;
			}
		}
	}
	return true;
}

kpnp_result kpnp_session_set_binds(kpnp_session *s, const kpnp_session_class_bind *binds, size_t n)
{
	struct kpnp_session_decl *dc;

	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	if (s->dead) {
		return KPNP_E_CLOSED;
	}
	if (kpnp_session_waiting(s) || kpnp_signon_levels_count(s->signon) > 0u) {
		return KPNP_E_STATE;
	}
	if (s->side != KPNP_FROM_CLIENT || (n != 0u && binds == NULL) || !binds_ok(binds, n)) {
		return KPNP_E_INVALID;
	}
	dc = decl_of(s);
	dc->binds = binds;
	dc->bind_n = n;
	return KPNP_OK;
}

kpnp_result kpnp_session_class_field(const kpnp_session *s, kpnp_class_id cls, size_t index,
	kpnp_session_field_info *out)
{
	const kpnp_schema *sc;
	const kpnp_class *c;
	kpnp_classdef d;

	if (s == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	sc = s->cli != NULL ? decl_of(s)->schema : NULL;
	c = kpnp_schema_class(sc, cls);
	if (c == NULL) {
		return KPNP_E_STATE;
	}
	d.size = (uint32_t)sizeof d;
	(void)kpnp_class_info(c, &d);
	if (index >= d.field_count) {
		return KPNP_EMPTY;
	}
	memset(out, 0, sizeof *out);
	out->def.size = (uint32_t)sizeof out->def;
	(void)kpnp_class_field(c, index, &out->def);
	out->bound = kpnp_binding_holds(kpnp_schema_binding(sc, cls, NULL), index);
	return KPNP_OK;
}
