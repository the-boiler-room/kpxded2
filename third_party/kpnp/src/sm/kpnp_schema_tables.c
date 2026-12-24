/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The tables of a level's schema and the values set in them (sm/kpnp_schema.h; 7.5, 7.6): each table with the
   length of each entry's value (and its bytes, in a schema that keeps them), the entries of all tables and the
   bytes of all values, against the client's limits. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "sm/kpnp_schema.h"
#include "sm/kpnp_schema_impl.h"

static kpnp_schema_tnode *table_find(const kpnp_schema *sc, kpnp_table_id id)
{
	kpnp_schema_tnode *t;

	for (t = sc->tables; t != NULL && t->def.id.v != id.v; t = t->next) {
	}
	return t;
}

/* The environment's user is the schema. */
static kpnp_result env_table_of(void *user, kpnp_table_id id, kpnp_tabledef *out)
{
	return kpnp_schema_table(user, id, out);
}

void kpnp_schema_tables_init(kpnp_schema *sc)
{
	sc->env.size = (uint32_t)sizeof sc->env;
	sc->env.user = sc;
	sc->env.table_of = env_table_of;
}

const kpnp_table_env *kpnp_schema_table_env(const kpnp_schema *sc)
{
	return sc != NULL ? &sc->env : NULL;
}

static size_t size_of_u64(uint64_t v)
{
	return v > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)v;
}

/* 7.6 */
size_t kpnp_schema_values_need(const kpnp_schema_limits *lim, size_t block_extra)
{
	uint64_t bytes = lim->max_table_bytes;
	/* the entries that can hold a value at one time, and the longest value each holds when the bytes are shared
	   among them alike, which gives the most blocks (the count per entry grows as the log of its value) */
	uint64_t n = lim->max_table_entries < bytes ? lim->max_table_entries : bytes;
	uint64_t share = n != 0u ? bytes / n + (bytes % n != 0u ? 1u : 0u) : 0u;
	size_t steps = 2u;
	size_t arrays;
	size_t blocks;

	while (steps < 65u && (UINT64_C(1) << (steps - 2u)) < share) {
		steps++; /* 2 + log2(share), rounded up */
	}
	arrays = kpnp_size_add(kpnp_size_mul(size_of_u64(lim->max_table_entries), sizeof(kpnp_schema_vblock)),
	                       kpnp_size_mul(size_of_u64(lim->max_tables),
	                                     kpnp_size_add(block_extra, _Alignof(kpnp_schema_vblock) - 1u)));
	blocks = kpnp_size_add(kpnp_size_mul(4u, size_of_u64(bytes)),
	                       kpnp_size_mul(kpnp_size_mul(size_of_u64(n), steps), block_extra));
	return kpnp_size_add(arrays, blocks);
}

size_t kpnp_schema_values_held(const kpnp_schema *sc)
{
	return sc != NULL ? sc->values_held : 0u;
}

kpnp_result kpnp_schema_keep_values(kpnp_schema *sc)
{
	if (sc == NULL) {
		return KPNP_E_INVALID;
	}
	if (sc->tables != NULL) {
		return KPNP_E_STATE;
	}
	sc->keep_values = true;
	return KPNP_OK;
}

kpnp_result kpnp_schema_table(const kpnp_schema *sc, kpnp_table_id id, kpnp_tabledef *out)
{
	const kpnp_schema_tnode *t;

	if (sc == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	t = table_find(sc, id);
	if (t == NULL) {
		return KPNP_EMPTY;
	}
	*out = t->def;
	return KPNP_OK;
}

/* ---- declaring a table ---- */

/* 7.5, 7.6: a number from 1 to 65535 not declared before (REQ-TABLE-008, -009), then max_tables and the entries
   max_table_entries leaves (REQ-LIMIT-003). */
static kpnp_result table_judge(const kpnp_schema *sc, const kpnp_tabledef *t)
{
	if (t->id.v == 0u || t->id.v > KPNP_TABLE_NUM_MAX || table_find(sc, t->id) != NULL) {
		return KPNP_E_PROTOCOL;
	}
	if (sc->table_n >= sc->lim.max_tables || t->entries > sc->lim.max_table_entries - sc->entries) {
		return KPNP_E_LIMIT;
	}
	return KPNP_OK;
}

/* The table and the lengths of its entries (none for a table of none), from the level's arena. */
static kpnp_result table_take(kpnp_schema *sc, const kpnp_tabledef *t, kpnp_schema_tnode **out)
{
	kpnp_schema_tnode *n;
	void *p = NULL;
	void *len = NULL;
	kpnp_result r = kpnp_arena_alloc(sc->level, sizeof *n, _Alignof(kpnp_schema_tnode), &p);

	if (r == KPNP_OK && t->entries != 0u) { /* at most max_table_entries, a 32-bit count (4.5) */
		r = kpnp_arena_alloc_array(sc->level, (size_t)t->entries, sizeof *n->len, _Alignof(uint32_t), &len);
	}
	if (r != KPNP_OK) {
		return r;
	}
	n = p;
	n->def = *t;
	n->def.size = (uint32_t)sizeof n->def;
	n->len = len;
	n->val = NULL;
	*out = n;
	return KPNP_OK;
}

kpnp_result kpnp_schema_table_add(kpnp_schema *sc, const kpnp_tabledef *t, uint32_t decl)
{
	kpnp_schema_tnode *n = NULL;
	kpnp_arena_mark mark;
	kpnp_result r;

	if (sc == NULL || t == NULL) {
		return KPNP_E_INVALID;
	}
	r = table_judge(sc, t);
	if (r != KPNP_OK) {
		return r;
	}
	mark = kpnp_arena_mark_now(sc->level);
	r = table_take(sc, t, &n);
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(sc->level, mark);
		return r;
	}
	n->decl = decl;
	if (sc->tables_last != NULL) {
		sc->tables_last->next = n;
	} else {
		sc->tables = n;
	}
	sc->tables_last = n;
	sc->table_n++;
	sc->entries += t->entries;
	return KPNP_OK;
}

/* The client's own limit does not bound what the reader takes: passing it is the schema's to judge (7.6). */
kpnp_result kpnp_schema_table_read(kpnp_schema *sc, kpnp_span body, uint32_t decl, kpnp_tabledef *t)
{
	kpnp_tabledef got;
	kpnp_result r;

	if (sc == NULL) {
		return KPNP_E_INVALID;
	}
	memset(&got, 0, sizeof got);
	got.size = (uint32_t)sizeof got;
	r = kpnp_tabledef_read(body, KPNP_CLIENT_LIMIT_MAX, &got);
	if (r != KPNP_OK) {
		return r == KPNP_E_INVALID ? r : KPNP_E_PROTOCOL;
	}
	r = kpnp_schema_table_add(sc, &got, decl);
	if (r == KPNP_OK && t != NULL) {
		*t = got;
	}
	return r;
}

void kpnp_schema_tables_keep(kpnp_schema *sc, size_t n)
{
	kpnp_schema_tnode *keep = NULL;
	kpnp_schema_tnode *t;
	size_t i;

	if (sc == NULL || n >= sc->table_n) {
		return;
	}
	t = sc->tables;
	for (i = 0u; i < n; i++) {
		keep = t;
		t = t->next;
	}
	for (; t != NULL; t = t->next) {
		sc->entries -= t->def.entries;
	}
	*(keep != NULL ? &keep->next : &sc->tables) = NULL;
	sc->tables_last = keep;
	sc->table_n = n;
}

size_t kpnp_schema_table_count(const kpnp_schema *sc)
{
	return sc != NULL ? sc->table_n : 0u;
}

uint64_t kpnp_schema_entries(const kpnp_schema *sc)
{
	return sc != NULL ? sc->entries : 0u;
}

kpnp_result kpnp_schema_table_next(const kpnp_schema *sc, kpnp_schema_cursor *c, kpnp_tabledef *out)
{
	const kpnp_schema_tnode *t;

	if (sc == NULL || c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	t = c->started ? c->table : sc->tables;
	c->started = true;
	if (t == NULL) {
		return KPNP_EMPTY;
	}
	*out = t->def;
	c->table = t->next;
	return KPNP_OK;
}

/* ---- values ---- */

uint64_t kpnp_schema_value_bytes(const kpnp_schema *sc)
{
	return sc != NULL ? sc->bytes : 0u;
}

uint64_t kpnp_schema_value_count(const kpnp_schema *sc)
{
	return sc != NULL ? sc->values : 0u;
}

uint64_t kpnp_schema_value_len(const kpnp_schema *sc, kpnp_table_id id, kpnp_table_ix index)
{
	const kpnp_schema_tnode *t = sc != NULL ? table_find(sc, id) : NULL;

	return t != NULL && index.v < t->def.entries ? t->len[index.v] : 0u;
}

/* The bytes of entry i of t: an empty span when they are not kept or the entry is empty. */
static kpnp_span value_of(const kpnp_schema_tnode *t, uint64_t i)
{
	if (t->val == NULL || t->len[i] == 0u) {
		return kpnp_span_of(NULL, 0u);
	}
	return kpnp_span_of(t->val[i].p, t->len[i]);
}

kpnp_span kpnp_schema_value(const kpnp_schema *sc, kpnp_table_id id, kpnp_table_ix index)
{
	const kpnp_schema_tnode *t = sc != NULL ? table_find(sc, id) : NULL;

	return t != NULL && index.v < t->def.entries ? value_of(t, index.v) : kpnp_span_of(NULL, 0u);
}

/* 7.5, REQ-TABLE-003 to -006: a table declared, an index below its entries, a value no longer than its length and
   with no zero byte. */
static kpnp_schema_tnode *set_judge(const kpnp_schema *sc, const kpnp_tableset *m)
{
	kpnp_schema_tnode *t = table_find(sc, m->table);

	if (t == NULL || m->index >= t->def.entries || m->value.n > t->def.length || kpnp_span_has_zero(m->value)) {
		return NULL;
	}
	return t;
}

/* The block of a value of n bytes (n not 0, at most t's length): twice the entry's block until it holds n, at most
   the table's length (and 32 bits); the block the entry has when it holds n already. */
static uint64_t block_size(const kpnp_schema_tnode *t, uint64_t i, uint64_t n)
{
	uint64_t most = t->def.length < UINT32_MAX ? t->def.length : UINT32_MAX;
	uint64_t c = t->val[i].cap != 0u ? t->val[i].cap : n;

	while (c < n) {
		c *= 2u; /* c < n <= UINT32_MAX: no overflow */
	}
	return c < most ? c : most;
}

/* The block entry i of t needs for a value of n bytes, from the level's arena: the lengths' twin array of blocks
   first, at the table's first value. Nothing changes on a failure but the arena, which the caller rewinds. */
static kpnp_result value_block(kpnp_schema *sc, kpnp_schema_tnode *t, uint64_t i, uint64_t n, kpnp_schema_vblock *out)
{
	kpnp_schema_vblock *val = t->val;
	void *p = NULL;
	uint64_t c;
	kpnp_result r = KPNP_OK;

	if (val == NULL) {
		r = kpnp_arena_alloc_array(sc->level, (size_t)t->def.entries, sizeof *val, _Alignof(kpnp_schema_vblock), &p);
		val = p;
	}
	if (r != KPNP_OK || val == NULL) {
		return r != KPNP_OK ? r : KPNP_E_NOMEM;
	}
	t->val = val;
	*out = val[i];
	if (n <= val[i].cap) {
		return KPNP_OK;
	}
	c = block_size(t, i, n);
	r = kpnp_arena_alloc(sc->level, (size_t)c, 1u, &p);
	if (r == KPNP_OK) {
		out->p = p;
		out->cap = (uint32_t)c;
	}
	return r;
}

/* m's bytes into the entry's block, a larger one taken when they do not fit: all or nothing. */
static kpnp_result value_keep(kpnp_schema *sc, kpnp_schema_tnode *t, const kpnp_tableset *m)
{
	kpnp_arena_mark mark = kpnp_arena_mark_now(sc->level);
	size_t held = kpnp_arena_held(sc->level);
	kpnp_schema_vblock *had = t->val;
	kpnp_schema_vblock b;
	kpnp_result r = value_block(sc, t, m->index, m->value.n, &b);

	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(sc->level, mark);
		t->val = had;
		return r;
	}
	sc->values_held = kpnp_size_add(sc->values_held, kpnp_arena_held(sc->level) - held); /* the arena only grew */
	/* NOLINTNEXTLINE(bugprone-not-null-terminated-result): a value's bytes, with no zero after them */
	memcpy(b.p, m->value.p, (size_t)m->value.n);
	t->val[m->index] = b;
	return KPNP_OK;
}

/* 7.6, REQ-LIMIT-004: the bytes of every value set at one time, the entry's old value gone, within
   max_table_bytes. */
kpnp_result kpnp_schema_set(kpnp_schema *sc, const kpnp_tableset *m)
{
	kpnp_schema_tnode *t;
	uint64_t bytes;
	uint64_t n;
	kpnp_result r;

	if (sc == NULL || m == NULL || !kpnp_span_valid(m->value)) {
		return KPNP_E_INVALID;
	}
	t = set_judge(sc, m);
	if (t == NULL) {
		return KPNP_E_PROTOCOL;
	}
	bytes = sc->bytes - t->len[m->index];
	n = m->value.n;
	if (n > sc->lim.max_table_bytes - bytes) {
		return KPNP_E_LIMIT;
	}
	r = sc->keep_values && n != 0u ? value_keep(sc, t, m) : KPNP_OK;
	if (r != KPNP_OK) {
		return r;
	}
	sc->values = sc->values - (t->len[m->index] != 0u ? 1u : 0u) + (n != 0u ? 1u : 0u);
	t->len[m->index] = (uint32_t)n;
	sc->bytes = bytes + n;
	return KPNP_OK;
}

kpnp_result kpnp_schema_set_read(kpnp_schema *sc, kpnp_span body, kpnp_tableset *m)
{
	kpnp_tableset got;
	kpnp_result r;

	if (sc == NULL) {
		return KPNP_E_INVALID;
	}
	memset(&got, 0, sizeof got);
	got.size = (uint32_t)sizeof got;
	r = kpnp_tableset_read(body, &sc->env, &got);
	if (r != KPNP_OK) {
		return r == KPNP_E_INVALID ? r : KPNP_E_PROTOCOL;
	}
	r = kpnp_schema_set(sc, &got);
	if (r == KPNP_OK && m != NULL) {
		*m = got;
	}
	return r;
}

kpnp_result kpnp_schema_value_next(const kpnp_schema *sc, kpnp_schema_cursor *c, kpnp_tableset *out)
{
	const kpnp_schema_tnode *t;
	uint64_t i;

	if (sc == NULL || c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	if (!sc->keep_values) {
		return KPNP_E_STATE;
	}
	t = c->started ? c->table : sc->tables;
	i = c->started ? c->index : 0u;
	c->started = true;
	for (; t != NULL; t = t->next, i = 0u) {
		for (; i < t->def.entries; i++) {
			if (t->len[i] != 0u) {
				out->table = t->def.id;
				out->index = i;
				out->value = value_of(t, i);
				c->table = t;
				c->index = i + 1u;
				return KPNP_OK;
			}
		}
	}
	c->table = NULL;
	return KPNP_EMPTY;
}
