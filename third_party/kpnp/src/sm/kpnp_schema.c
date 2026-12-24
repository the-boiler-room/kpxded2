/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The schema of a level (sm/kpnp_schema.h): its creation, the classes, the baselines and the record context. The
   tables and their values are kpnp_schema_tables.c's. */

#include "sm/kpnp_schema.h"

#include <stdbool.h>
#include <string.h>

#include "codec/kpnp_layout.h"
#include "codec/kpnp_rowpack.h"
#include "sm/kpnp_schema_impl.h"

_Static_assert(KPNP_SCHEMA_STAGE >= (size_t)KPNP_CLASS_MAX_FIELDS * sizeof(kpnp_wval),
	"the stage holds a row of the largest class");
_Static_assert(KPNP_SCHEMA_STAGE_ALIGN >= _Alignof(kpnp_wval), "the stage's alignment holds a row");

/* A class of the level: its link (by class number) first. */
typedef struct kpnp_schema_cnode {
	kpnp_schema_link link;
	struct kpnp_schema_cnode *next; /* in the order of declaration */
	const kpnp_class *cls;
	const kpnp_binding *binding;
	size_t row_size;
	uint32_t decl;
} kpnp_schema_cnode;

/* A baseline: its link (by entity number) first, its class and its values as a packed row, and the next baseline
   in the order of declaration. */
typedef struct kpnp_schema_bnode {
	kpnp_schema_link link;
	struct kpnp_schema_bnode *order;
	kpnp_class_id id;
	kpnp_span row;
	uint64_t most; /* the greatest entity field value of the row (7.6), for kpnp_schema_baseline_held */
	uint32_t decl;
} kpnp_schema_bnode;

/* ---- links ---- */

static kpnp_schema_link *link_find(kpnp_schema_link *const *buckets, size_t n, uint32_t key)
{
	kpnp_schema_link *l = buckets != NULL ? buckets[key % n] : NULL;

	while (l != NULL && l->key != key) {
		l = l->next;
	}
	return l;
}

static void link_put(kpnp_schema_link **buckets, size_t n, kpnp_schema_link *l)
{
	l->next = buckets[l->key % n];
	buckets[l->key % n] = l;
}

static const kpnp_schema_cnode *class_node(const kpnp_schema *sc, kpnp_class_id id)
{
	return (const kpnp_schema_cnode *)link_find(sc->classes, KPNP_SCHEMA_CLASS_BUCKETS, id.v);
}

static const kpnp_schema_bnode *baseline_node(const kpnp_schema *sc, kpnp_entity e)
{
	return (const kpnp_schema_bnode *)link_find(sc->baselines, KPNP_SCHEMA_BASELINE_BUCKETS, e.v);
}

/* ---- the record context ---- */

static const kpnp_class *ctx_class_of(void *user, kpnp_class_id id)
{
	return kpnp_schema_class(user, id);
}

/* A schema holds baselines and no snapshot: every other start is none. */
static kpnp_result ctx_start_of(void *user, uint32_t start, kpnp_entity e, kpnp_class_id want, kpnp_class_id *cls,
	const kpnp_wval **row)
{
	(void)want;
	if (start != KPNP_START_BASELINE) {
		return KPNP_EMPTY;
	}
	return kpnp_schema_baseline(user, e, cls, row);
}

/* ---- creation ---- */

/* 4.5: each limit from 1 to KPNP_CLIENT_LIMIT_MAX, so that a count of entries fits a size_t. */
static bool limit_ok(uint64_t v)
{
	return v != 0u && v <= KPNP_CLIENT_LIMIT_MAX;
}

static bool limits_ok(const kpnp_schema_limits *l)
{
	return limit_ok(l->max_entities) && limit_ok(l->max_classes) && limit_ok(l->max_tables) &&
	       limit_ok(l->max_table_entries) && limit_ok(l->max_table_bytes);
}

kpnp_result kpnp_schema_create(kpnp_arena *level, const kpnp_schema_limits *lim, kpnp_schema **out)
{
	kpnp_schema *sc;
	void *p = NULL;
	kpnp_result r;

	if (level == NULL || lim == NULL || out == NULL || !limits_ok(lim)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arena_alloc(level, sizeof *sc, _Alignof(kpnp_schema), &p);
	if (r != KPNP_OK) {
		return r;
	}
	sc = p;
	sc->level = level;
	sc->lim = *lim;
	kpnp_schema_tables_init(sc);
	sc->ctx.size = (uint32_t)sizeof sc->ctx;
	sc->ctx.max_entities = lim->max_entities;
	sc->ctx.user = sc;
	sc->ctx.class_of = ctx_class_of;
	sc->ctx.start_of = ctx_start_of;
	*out = sc;
	return KPNP_OK;
}

const kpnp_rec_ctx *kpnp_schema_rec_ctx(const kpnp_schema *sc)
{
	return sc != NULL ? &sc->ctx : NULL;
}

/* ---- classes ---- */

/* 7.2, 7.6: the rules across messages first (REQ-CLASS-006, -007, -009), then max_classes (REQ-LIMIT-002). */
static kpnp_result class_judge(const kpnp_schema *sc, const kpnp_classdef *d)
{
	const kpnp_schema_cnode *c;

	if (class_node(sc, d->id) != NULL || (d->kind == KPNP_KIND_INPUT && sc->ctx.input_class != NULL)) {
		return KPNP_E_PROTOCOL;
	}
	for (c = sc->first; c != NULL; c = c->next) {
		if (kpnp_name_eq(&c->cls->name, &d->name)) {
			return KPNP_E_PROTOCOL;
		}
	}
	return sc->class_n < sc->lim.max_classes ? KPNP_OK : KPNP_E_LIMIT;
}

/* The binding of c, compiled after it; a refusal other than KPNP_E_NOMEM leaves it unbound, with nothing taken. */
static kpnp_result class_bind(kpnp_schema *sc, kpnp_schema_cnode *c, const kpnp_bind_src *src,
	kpnp_schema_class_out *out)
{
	kpnp_arena_mark mark = kpnp_arena_mark_now(sc->level);
	kpnp_result r = kpnp_bind_compile(c->cls, src, sc->level, &c->binding);

	out->bind_result = r;
	if (r == KPNP_OK || r == KPNP_E_NOMEM) {
		return r;
	}
	(void)kpnp_arena_rewind(sc->level, mark);
	c->binding = NULL;
	return KPNP_OK;
}

static void class_link(kpnp_schema *sc, kpnp_schema_cnode *c, const kpnp_classdef *d)
{
	c->link.key = d->id.v;
	link_put(sc->classes, KPNP_SCHEMA_CLASS_BUCKETS, &c->link);
	if (sc->last != NULL) {
		sc->last->next = c;
	} else {
		sc->first = c;
	}
	sc->last = c;
	sc->class_n++;
	if (d->kind == KPNP_KIND_INPUT) {
		sc->ctx.input_class = c->cls;
	}
}

/* The node, the class and its binding, taken from the level's arena in that order; nothing on a failure. */
static kpnp_result class_take(kpnp_schema *sc, const kpnp_schema_class_in *in, kpnp_schema_class_out *out,
	kpnp_schema_cnode **node)
{
	kpnp_schema_cnode *c;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(sc->level, sizeof *c, _Alignof(kpnp_schema_cnode), &p);

	if (r != KPNP_OK) {
		return r;
	}
	c = p;
	r = kpnp_class_compile(in->d, &sc->env, sc->level, &c->cls);
	if (r == KPNP_E_RANGE) {
		r = KPNP_E_PROTOCOL; /* 7.2, 7.3: the declaration breaks a rule */
	}
	if (r == KPNP_OK && in->bind != NULL) {
		c->row_size = in->bind->row_size;
		r = class_bind(sc, c, in->bind, out);
	}
	*node = c;
	return r;
}

kpnp_result kpnp_schema_class_add(kpnp_schema *sc, const kpnp_schema_class_in *in, kpnp_schema_class_out *out)
{
	kpnp_schema_cnode *c = NULL;
	kpnp_arena_mark mark;
	kpnp_result r;

	if (sc == NULL || in == NULL || in->d == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	memset(out, 0, sizeof *out);
	r = class_judge(sc, in->d);
	if (r != KPNP_OK) {
		return r;
	}
	mark = kpnp_arena_mark_now(sc->level);
	r = class_take(sc, in, out, &c);
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(sc->level, mark);
		memset(out, 0, sizeof *out);
		return r;
	}
	c->decl = in->decl;
	class_link(sc, c, in->d);
	out->cls = c->cls;
	out->binding = c->binding;
	return KPNP_OK;
}

const kpnp_class *kpnp_schema_class(const kpnp_schema *sc, kpnp_class_id id)
{
	const kpnp_schema_cnode *c = sc != NULL ? class_node(sc, id) : NULL;

	return c != NULL ? c->cls : NULL;
}

size_t kpnp_schema_class_count(const kpnp_schema *sc)
{
	return sc != NULL ? sc->class_n : 0u;
}

const kpnp_class *kpnp_schema_class_at(const kpnp_schema *sc, size_t i)
{
	const kpnp_schema_cnode *c = sc != NULL ? sc->first : NULL;

	for (; c != NULL && i > 0u; i--) {
		c = c->next;
	}
	return c != NULL ? c->cls : NULL;
}

const kpnp_class *kpnp_schema_class_next(const kpnp_schema *sc, kpnp_schema_cursor *c)
{
	const kpnp_schema_cnode *n;

	if (sc == NULL || c == NULL) {
		return NULL;
	}
	n = c->started ? (c->cls != NULL ? c->cls->next : NULL) : sc->first;
	c->started = true;
	c->cls = n;
	return n != NULL ? n->cls : NULL;
}

const kpnp_class *kpnp_schema_input_class(const kpnp_schema *sc)
{
	return sc != NULL ? sc->ctx.input_class : NULL;
}

/* Unlinks c from its bucket, wherever it is in the chain. */
static void link_drop(kpnp_schema_link **buckets, size_t n, const kpnp_schema_link *c)
{
	kpnp_schema_link **at = &buckets[c->key % n];

	while (*at != NULL && *at != c) {
		at = &(*at)->next;
	}
	if (*at != NULL) {
		*at = c->next;
	}
}

void kpnp_schema_classes_keep(kpnp_schema *sc, size_t n)
{
	kpnp_schema_cnode *keep = NULL;
	kpnp_schema_cnode *c;
	size_t i;

	if (sc == NULL || n >= sc->class_n) {
		return;
	}
	c = sc->first;
	for (i = 0u; i < n; i++) {
		keep = c;
		c = c->next;
	}
	for (; c != NULL; c = c->next) {
		link_drop(sc->classes, KPNP_SCHEMA_CLASS_BUCKETS, &c->link);
		if (c->cls == sc->ctx.input_class) {
			sc->ctx.input_class = NULL;
		}
	}
	*(keep != NULL ? &keep->next : &sc->first) = NULL;
	sc->last = keep;
	sc->class_n = n;
}

uint32_t kpnp_schema_class_decl(const kpnp_schema *sc, kpnp_class_id id)
{
	const kpnp_schema_cnode *c = sc != NULL ? class_node(sc, id) : NULL;

	return c != NULL ? c->decl : 0u;
}

const kpnp_binding *kpnp_schema_binding(const kpnp_schema *sc, kpnp_class_id id, size_t *row_size)
{
	const kpnp_schema_cnode *c = sc != NULL ? class_node(sc, id) : NULL;
	const kpnp_binding *b = c != NULL ? c->binding : NULL;

	if (row_size != NULL) {
		*row_size = b != NULL ? c->row_size : 0u;
	}
	return b;
}

/* ---- baselines ---- */

/* 8.5, REQ-BASELINE-004 to -007: an entity from 1 to below max_entities with no baseline yet, of a class of kind 1. */
static const kpnp_class *baseline_judge(const kpnp_schema *sc, kpnp_entity e, kpnp_class_id id)
{
	const kpnp_class *cls = kpnp_schema_class(sc, id);

	if (e.v == 0u || e.v >= sc->lim.max_entities || cls == NULL || cls->kind != KPNP_KIND_ENTITY ||
	    baseline_node(sc, e) != NULL) {
		return NULL;
	}
	return cls;
}

/* The buckets and the start row, taken with the first baseline. */
static kpnp_result baselines_ready(kpnp_schema *sc)
{
	void *buckets = NULL;
	void *start = NULL;
	kpnp_result r;

	if (sc->baselines != NULL) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc_array(sc->level, KPNP_SCHEMA_BASELINE_BUCKETS, sizeof *sc->baselines,
		_Alignof(kpnp_schema_link *), &buckets);
	if (r == KPNP_OK) {
		r = kpnp_arena_alloc_array(sc->level, KPNP_CLASS_MAX_FIELDS, sizeof *sc->start, _Alignof(kpnp_wval), &start);
	}
	if (r == KPNP_OK) {
		sc->baselines = buckets;
		sc->start = start;
	}
	return r;
}

/* The node and its packed row of size bytes, from the level's arena. */
static kpnp_result baseline_take(kpnp_schema *sc, const kpnp_class *cls, const kpnp_wval *row, size_t size,
	kpnp_schema_bnode **out)
{
	kpnp_schema_bnode *b;
	void *p = NULL;
	void *packed = NULL;
	kpnp_result r = baselines_ready(sc);

	if (r == KPNP_OK) {
		r = kpnp_arena_alloc(sc->level, sizeof *b, _Alignof(kpnp_schema_bnode), &p);
	}
	if (r == KPNP_OK && size != 0u) {
		r = kpnp_arena_alloc(sc->level, size, KPNP_ROWPACK_ALIGN, &packed);
	}
	if (r != KPNP_OK) {
		return r;
	}
	b = p;
	if (size != 0u) { /* a row of no slot packs to nothing */
		kpnp_rowpack_write(cls, row, kpnp_mspan_of(packed, size));
	}
	b->row = kpnp_span_of(packed, size);
	*out = b;
	return KPNP_OK;
}

/* The baseline b, taken, joins the schema: by its entity, and last in the order of declaration. */
static void baseline_link(kpnp_schema *sc, kpnp_schema_bnode *b, kpnp_entity e)
{
	b->link.key = e.v;
	link_put(sc->baselines, KPNP_SCHEMA_BASELINE_BUCKETS, &b->link);
	b->order = NULL;
	*(sc->blast != NULL ? &sc->blast->order : &sc->bfirst) = b;
	sc->blast = b;
	sc->baseline_n++;
}

kpnp_result kpnp_schema_baseline_add(kpnp_schema *sc, kpnp_entity e, kpnp_class_id id, const kpnp_wval *row,
	uint32_t decl)
{
	const kpnp_class *cls;
	kpnp_schema_bnode *b = NULL;
	kpnp_schema_link **before;
	kpnp_arena_mark mark;
	size_t size = 0u;
	kpnp_result r;

	if (sc == NULL || row == NULL) {
		return KPNP_E_INVALID;
	}
	cls = baseline_judge(sc, e, id);
	r = cls != NULL ? kpnp_rowpack_size(cls, row, &size) : KPNP_E_PROTOCOL;
	if (r != KPNP_OK) {
		return r == KPNP_E_RANGE ? KPNP_E_PROTOCOL : r;
	}
	before = sc->baselines;
	mark = kpnp_arena_mark_now(sc->level);
	r = baseline_take(sc, cls, row, size, &b);
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(sc->level, mark);
		sc->baselines = before;
		sc->start = before != NULL ? sc->start : NULL;
		return r;
	}
	b->id = id;
	b->most = kpnp_class_entity_most(cls, row);
	b->decl = decl;
	baseline_link(sc, b, e);
	return KPNP_OK;
}

kpnp_result kpnp_schema_baseline_read(kpnp_schema *sc, kpnp_span body, kpnp_arena *stage, uint32_t decl,
	kpnp_record *out)
{
	kpnp_arena_mark mark;
	kpnp_record rec;
	void *row = NULL;
	kpnp_result r;

	if (sc == NULL || stage == NULL) {
		return KPNP_E_INVALID;
	}
	mark = kpnp_arena_mark_now(stage);
	r = kpnp_arena_alloc_array(stage, KPNP_CLASS_MAX_FIELDS, sizeof(kpnp_wval), _Alignof(kpnp_wval), &row);
	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_BASELINE;
	if (r == KPNP_OK) {
		r = kpnp_baseline_read(body, &sc->ctx, &rec, row);
		r = r == KPNP_OK || r == KPNP_E_INVALID ? r : KPNP_E_PROTOCOL;
	}
	if (r == KPNP_OK) {
		r = kpnp_schema_baseline_add(sc, rec.entity, rec.class_id, row, decl);
	}
	if (r == KPNP_OK && out != NULL) {
		*out = rec;
	}
	(void)kpnp_arena_rewind(stage, mark);
	return r;
}

kpnp_result kpnp_schema_baseline(const kpnp_schema *sc, kpnp_entity e, kpnp_class_id *id, const kpnp_wval **row)
{
	const kpnp_schema_bnode *b = sc != NULL ? baseline_node(sc, e) : NULL;
	const kpnp_class *cls = b != NULL ? kpnp_schema_class(sc, b->id) : NULL;
	kpnp_result r;

	if (id == NULL || row == NULL) {
		return KPNP_E_INVALID;
	}
	if (cls == NULL) {
		return KPNP_EMPTY;
	}
	r = kpnp_rowpack_unpack(cls, b->row, sc->start);
	if (r != KPNP_OK) {
		return r;
	}
	*id = b->id;
	*row = sc->start;
	return KPNP_OK;
}

size_t kpnp_schema_baseline_count(const kpnp_schema *sc)
{
	return sc != NULL ? sc->baseline_n : 0u;
}

uint32_t kpnp_schema_baseline_decl(const kpnp_schema *sc, kpnp_entity e)
{
	const kpnp_schema_bnode *b = sc != NULL ? baseline_node(sc, e) : NULL;

	return b != NULL ? b->decl : 0u;
}

/* 8.5, 7.6, REQ-LIMIT-001: e, and the greatest entity field value of its row, below the limit. */
static bool baseline_held_by(const kpnp_schema_bnode *b, uint64_t max_entities)
{
	return b->link.key < max_entities && b->most < max_entities;
}

bool kpnp_schema_baseline_held(const kpnp_schema *sc, uint64_t max_entities, kpnp_entity e)
{
	const kpnp_schema_bnode *b = sc != NULL ? baseline_node(sc, e) : NULL;

	return b != NULL && baseline_held_by(b, max_entities);
}

size_t kpnp_schema_baselines_held(const kpnp_schema *sc, uint64_t max_entities)
{
	const kpnp_schema_bnode *b;
	size_t n = 0u;

	for (b = sc != NULL ? sc->bfirst : NULL; b != NULL; b = b->order) {
		n += baseline_held_by(b, max_entities) ? 1u : 0u;
	}
	return n;
}

kpnp_result kpnp_schema_baseline_next(const kpnp_schema *sc, kpnp_schema_cursor *c, kpnp_baseline_item *out)
{
	const kpnp_schema_bnode *b;
	const kpnp_class *cls;
	kpnp_result r;

	if (sc == NULL || c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	b = c->started ? c->baseline : sc->bfirst;
	c->started = true;
	if (b == NULL) {
		return KPNP_EMPTY;
	}
	cls = kpnp_schema_class(sc, b->id);
	r = cls != NULL ? kpnp_rowpack_unpack(cls, b->row, sc->start) : KPNP_E_STATE; /* a baseline's class is kept */
	if (r != KPNP_OK) {
		return r;
	}
	c->baseline = b->order;
	out->entity = kpnp_entity_of(b->link.key);
	out->cls = cls;
	out->row = sc->start;
	return KPNP_OK;
}
