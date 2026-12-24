/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's tick (8.1): the world at one tick, shared by every client. Each present row is judged and turned
   into wire values once (kpnp_bind_from_row, the one judge of a value no client could be sent) and packed into the
   tick store (sm/kpnp_tickstore.h); no pointer into the caller's rows is kept.

   The count. kpnp_rows.count is the capacity of the caller's entity array, the same for the whole level, its
   unused rows given class 0 (kpnp/kpnp.h). The level's first stored tick fixes it: a present row at or beyond it
   in a later tick of the level is KPNP_E_INVALID. Until a tick of the level is stored, each call's count stands.

   The store. It lives in an arena of its own over the server's allocator, made at the first tick and made again
   at the first tick of a level that it cannot hold: more entity numbers than it was made for (the level's count,
   at least TICK_ENTITIES_LEAST) or a row of the level's entity and player classes larger than its page. Any other
   level's first tick resets it. A server states no max_entities of its own (4.5: that is a client's limit), so
   the count sizes the store. A count past KPNP_TICKSTORE_ENTITIES_MAX, or a class declared after the first tick
   whose rows are larger than the page, has no room: such a row is KPNP_E_NOMEM.

   The budget. tick_store_budget holds the store and the connections' level blocks (kpnp_server_impl.h), two a
   connection: each block takes at most a quarter of a connection's share of the budget, and at most
   KPNP_SRV_LEVEL_BLOCK, and the store takes the rest, at least half. A budget of 0 gives each block
   KPNP_SRV_LEVEL_BLOCK and the store kpnp_tickstore_default_budget for the connections and the entity numbers it
   is made for. The level blocks are arenas of their own over the allocator, counted against the budget here.

   The encoder (sm/kpnp_snapenc.h) and the part buffer of the snapshots (kpnp_server_snap.c) live in the store's
   arena and come out of its share: they are taken first, so that a reset of the store, which gives back what was
   taken after its fixed part, leaves them, and the store is given the rest. The buffer holds the parts of one
   snapshot, SNAP_OUT_BYTES: the direct queue takes no more at once (8 x (KPNP_MTU_MAX + 32) bytes with the queue
   entries). The encoder remembers the records of a tick in slots, the power of two at or above four for each
   entity number the store is made for, and ENC_POOL_PER_SLOT bytes of records each; it takes at most an
   ENC_SHARE-th of the store's share, fewer slots when that is less (a record it cannot remember is computed again
   for each client). A new level's encoder forgets its records when the store is reset.

   Hold-back with a base. Its memory is taken whole or not at all: the encoder's work entry for each entity number
   the store is made for, with its staging buffer, and the ages (kpnp_snapenc_ages_bytes) in each client's level
   block of the store. It is taken when the encoder's least configuration with the work array fits that
   ENC_SHARE-th, and the store's fixed part with the blocks, three pages, that ENC_SHARE-th and the part buffer fit
   the share; so a budget that holds the store without it is never refused for it. Otherwise neither is taken, and
   a snapshot with a base is made by the rule with no base. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "codec/kpnp_bind.h"
#include "codec/kpnp_layout.h"
#include "codec/kpnp_rowpack.h"
#include "endpoint/kpnp_server_impl.h"
#include "sm/kpnp_snapenc.h"
#include "sm/kpnp_tickstore.h"

/* The least entity numbers a store is made for: the default "max_entities" of a client (4.5). */
#define TICK_ENTITIES_LEAST ((size_t)2048u)
/* The part buffer of one snapshot, and the encoder's memory (the header comment). */
#define SNAP_OUT_BYTES ((size_t)8u * KPNP_MTU_MAX)
#define ENC_POOL_PER_SLOT ((size_t)32u)
#define ENC_SHARE ((size_t)8u)

/* ---- the budget ---- */

size_t kpnp_srv_level_block(size_t tick_store_budget, size_t max_connections)
{
	size_t share;

	if (tick_store_budget == 0u || max_connections == 0u) {
		return KPNP_SRV_LEVEL_BLOCK; /* the default; max_connections 0 is refused before */
	}
	share = tick_store_budget / kpnp_size_mul(4u, max_connections);
	/* a budget too small to share holds a block of no use, not a refusal: kpnp_server_config refuses no
	   tick_store_budget, and a level whose areas then cannot take their state closes only that connection */
	if (share == 0u) {
		return 1u;
	}
	return share < KPNP_SRV_LEVEL_BLOCK ? share : KPNP_SRV_LEVEL_BLOCK;
}

/* What the store may hold: the budget less the level blocks, or the default for entities entity numbers. */
static size_t store_budget(const kpnp_server *s, size_t entities)
{
	size_t blocks = kpnp_size_mul(kpnp_size_mul(2u, s->max_conn), s->block_budget);

	if (s->tick_budget == 0u) {
		return kpnp_tickstore_default_budget(s->max_conn, entities);
	}
	return s->tick_budget > blocks ? s->tick_budget - blocks : 0u;
}

/* ---- the store's shape ---- */

/* The entity numbers a store is made for, given a world of count rows. */
static size_t entities_for(size_t count)
{
	if (count < TICK_ENTITIES_LEAST) {
		return TICK_ENTITIES_LEAST;
	}
	return count < KPNP_TICKSTORE_ENTITIES_MAX ? count : KPNP_TICKSTORE_ENTITIES_MAX;
}

/* The most bytes a packed row of the class takes: its slots and the greatest length of each form 2 value it
   keeps. */
static size_t class_row_most(const kpnp_class *c)
{
	size_t n = kpnp_rowpack_fixed(c);
	size_t i;

	for (i = 0u; i < c->field_count; i++) {
		const kpnp_lfield *f = kpnp_class_lfield(c, i);

		if (f->form == 2u && kpnp_rowpack_has_slot(c, i)) {
			n = kpnp_size_add(n, f->param < SIZE_MAX ? (size_t)f->param : SIZE_MAX);
		}
	}
	return n;
}

/* The page a store needs for the rows of the current level's entity and player classes, given the store's default
   page least: 0 (that default) when it holds them, else the largest row with its head, at most
   KPNP_TICKSTORE_PAGE_MAX (a larger row is refused when it is given). */
static size_t page_for(const kpnp_server *s, size_t least)
{
	size_t need = 0u;
	const kpnp_srv_class *k;

	for (k = s->first; k != NULL; k = k->next) {
		if (k->cls->kind == KPNP_KIND_ENTITY || k->cls->kind == KPNP_KIND_PLAYER) {
			size_t n = kpnp_size_add(class_row_most(k->cls), KPNP_TICKSTORE_ROW_HEAD);

			need = n > need ? n : need;
		}
	}
	if (need <= least) {
		return 0u;
	}
	if (need >= KPNP_TICKSTORE_PAGE_MAX) {
		return KPNP_TICKSTORE_PAGE_MAX;
	}
	return (need + KPNP_TICKSTORE_PAGE_UNIT - 1u) / KPNP_TICKSTORE_PAGE_UNIT * KPNP_TICKSTORE_PAGE_UNIT;
}

void kpnp_srv_tick_release(kpnp_server *s)
{
	if (s->tick_on) {
		kpnp_arena_release(&s->tick_arena);
	}
	s->tick_on = false;
	s->ts = NULL;
	s->enc = NULL;
	s->snap_out = kpnp_mspan_of(NULL, 0u);
	s->ts_level = 0u;
	s->ts_entities = 0u;
	s->ts_page = 0u;
	s->ts_fixed = false;
	s->ts_count = 0u;
}

/* The least encoder for a store whose share is budget: the fewest slots, with a work entry for each of work entity
   numbers when that fits an ENC_SHARE-th of budget, else none (the header comment). */
static kpnp_snapenc_config enc_least(size_t work, size_t budget)
{
	kpnp_snapenc_config c;
	size_t bytes;

	memset(&c, 0, sizeof c);
	c.slots = KPNP_SNAPENC_SLOTS_MIN;
	c.pool_bytes = kpnp_size_mul(c.slots, ENC_POOL_PER_SLOT);
	c.entities = work;
	bytes = kpnp_snapenc_bytes(&c);
	if (bytes == 0u || bytes > budget / ENC_SHARE) {
		c.entities = 0u;
	}
	return c;
}

/* The encoder for a store of entities entity numbers whose share is budget, with a work entry for each of work
   (0: none; the header comment). */
static kpnp_snapenc_config enc_config(size_t entities, size_t work, size_t budget)
{
	size_t want = kpnp_size_mul(4u, entities);
	kpnp_snapenc_config c = enc_least(work, budget);
	kpnp_snapenc_config next = c;

	while (c.slots < want) {
		size_t bytes;

		next.slots = kpnp_size_mul(c.slots, 2u);
		next.pool_bytes = kpnp_size_mul(next.slots, ENC_POOL_PER_SLOT);
		bytes = kpnp_snapenc_bytes(&next);
		if (bytes == 0u || bytes > budget / ENC_SHARE) {
			break;
		}
		c = next;
	}
	return c;
}

/* The encoder and the part buffer, first in the store's arena; the bytes they leave the store: *left less the
   chunks the arena took for them (alignment and chunk heads included). KPNP_E_NOMEM when they do not fit. */
static kpnp_result enc_make(kpnp_server *s, const kpnp_snapenc_config *ec, size_t *left)
{
	size_t before = kpnp_arena_held(&s->tick_arena);
	size_t took;
	void *p = NULL;

	if (kpnp_snapenc_create(&s->tick_arena, ec, &s->enc) != KPNP_OK ||
	    kpnp_arena_alloc(&s->tick_arena, SNAP_OUT_BYTES, 8u, &p) != KPNP_OK) {
		return KPNP_E_NOMEM; /* the configuration is the library's own: only room can fail it */
	}
	took = kpnp_arena_held(&s->tick_arena) - before;
	if (*left <= took) {
		return KPNP_E_NOMEM;
	}
	s->snap_out = kpnp_mspan_of(p, SNAP_OUT_BYTES);
	*left -= took;
	return KPNP_OK;
}

/* Whether the store whose share is budget takes the memory of hold-back with a base, both parts or neither: the
   ages in each client's level block (cfg->client_block, set here, else 0) and the encoder's work array. Both only
   when the encoder's least configuration with the work array fits an ENC_SHARE-th of budget, and the store's fixed
   part with the blocks, three pages (the two the store needs, and one for the arena's chunk heads and alignment),
   that ENC_SHARE-th and the part buffer fit budget. */
static bool hold_back_fits(kpnp_tickstore_config *cfg, size_t budget)
{
	kpnp_snapenc_config least = enc_least(cfg->entities, budget);
	size_t fixed;
	size_t need;

	cfg->client_block = kpnp_snapenc_ages_bytes(cfg->entities);
	fixed = kpnp_tickstore_fixed_bytes(cfg);
	need = kpnp_size_add(fixed, kpnp_size_mul(3u, kpnp_tickstore_page_bytes(cfg)));
	need = kpnp_size_add(kpnp_size_add(need, budget / ENC_SHARE), SNAP_OUT_BYTES);
	if (least.entities == 0u || cfg->client_block == 0u || fixed == 0u || need > budget) {
		cfg->client_block = 0u;
		return false;
	}
	return true;
}

/* Makes the store for the current level as cfg gives it, its budget set here, with the encoder and the part
   buffer. KPNP_E_NOMEM when the budget or the allocator cannot hold them, the store's fixed part and two pages. */
static kpnp_result store_make(kpnp_server *s, kpnp_tickstore_config *cfg)
{
	kpnp_snapenc_config ec;
	size_t budget;

	kpnp_srv_tick_release(s);
	budget = store_budget(s, cfg->entities);
	if (budget == 0u || kpnp_endmem_arena(&s->mem, &s->tick_arena, budget) != KPNP_OK) {
		return KPNP_E_NOMEM;
	}
	s->tick_on = true;
	ec = enc_config(cfg->entities, hold_back_fits(cfg, budget) ? cfg->entities : 0u, budget);
	cfg->budget = budget;
	if (enc_make(s, &ec, &cfg->budget) != KPNP_OK || kpnp_tickstore_create(&s->tick_arena, cfg, &s->ts) != KPNP_OK) {
		kpnp_srv_tick_release(s);
		return KPNP_E_NOMEM; /* the configuration is the library's own: only room can fail it */
	}
	s->ts_level = s->level_gen;
	s->ts_entities = cfg->entities;
	s->ts_page = kpnp_tickstore_page_bytes(cfg);
	return KPNP_OK;
}

/* The store, holding the ticks of the current level for a world of count rows: kept while a tick of the level is
   stored or while it holds the count, else reset, or made again when it cannot hold the level's rows. */
static kpnp_result store_for_level(kpnp_server *s, size_t count)
{
	kpnp_tickstore_config cfg;

	if (s->ts != NULL && s->ts_level == s->level_gen && (s->ts_fixed || entities_for(count) <= s->ts_entities)) {
		return KPNP_OK;
	}
	memset(&cfg, 0, sizeof cfg);
	cfg.clients = s->n_slots;
	cfg.entities = entities_for(count);
	cfg.page_bytes = page_for(s, kpnp_tickstore_page_bytes(&cfg));
	if (s->ts != NULL && cfg.entities <= s->ts_entities && kpnp_tickstore_page_bytes(&cfg) <= s->ts_page) {
		kpnp_tickstore_reset(s->ts);
		kpnp_snapenc_level(s->enc); /* the records of the level before go with its ticks */
		s->ts_level = s->level_gen;
		s->ts_fixed = false;
		return KPNP_OK;
	}
	return store_make(s, &cfg);
}

kpnp_tickstore *kpnp_srv_ticks(kpnp_server *s)
{
	return s->ts != NULL && s->have_level && s->ts_level == s->level_gen ? s->ts : NULL;
}

kpnp_result kpnp_srv_tick_client(kpnp_server *s, const kpnp_srv_slot *x, uint32_t history)
{
	kpnp_tickstore *ts = kpnp_srv_ticks(s);

	if (ts == NULL) {
		return KPNP_E_STATE;
	}
	return kpnp_tickstore_client_reset(ts, (size_t)(x - s->slot), history);
}

/* ---- the tick ---- */

/* Entity e of the tick being built: the row of class k at row, judged and turned into wire values over the
   class's start row (a field the binding does not hold goes as it starts a record), then packed. */
static kpnp_result row_put(kpnp_server *s, const kpnp_srv_class *k, kpnp_entity e, const void *row)
{
	kpnp_result r;

	kpnp_class_start_row(k->cls, s->wire);
	r = kpnp_bind_from_row(k->binding, row, s->wire);
	return r == KPNP_OK ? kpnp_tickstore_tick_row(s->ts, e, k->cls, s->wire) : r;
}

/* Every present row but row 0, in entity order. A present row at or beyond limit (the level's count), or of a
   class the level does not declare or not of kind 1, is KPNP_E_INVALID; an entity number past what the store was
   made for, KPNP_E_NOMEM. */
static kpnp_result rows_put(kpnp_server *s, const kpnp_rows *w, size_t limit)
{
	const kpnp_srv_class *k = NULL;
	size_t i;

	for (i = 1u; i < w->count; i++) {
		kpnp_class_id id = w->class_of[i];
		kpnp_result r;

		if (id.v == 0u) {
			continue;
		}
		if (i >= limit) {
			return KPNP_E_INVALID;
		}
		if (k == NULL || k->cls->id.v != id.v) {
			k = kpnp_srv_class_of(s, id);
			if (k == NULL || k->cls->kind != KPNP_KIND_ENTITY || k->binding == NULL) {
				return KPNP_E_INVALID;
			}
		}
		if (i >= s->ts_entities) {
			return KPNP_E_NOMEM;
		}
		r = row_put(s, k, kpnp_entity_of((uint32_t)i), (const uint8_t *)w->base + i * w->stride);
		if (r != KPNP_OK) {
			return r;
		}
	}
	return KPNP_OK;
}

/* 8.1 */
kpnp_result kpnp_server_tick(kpnp_server *s, kpnp_tick t, const kpnp_rows *world)
{
	kpnp_result kept;
	kpnp_result r;

	if (s == NULL || world == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_rows(world);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_settle(s);
	if (!s->have_level) {
		return KPNP_E_STATE;
	}
	r = store_for_level(s, world->count);
	if (r == KPNP_OK) {
		r = kpnp_tickstore_tick_begin(s->ts, t);
	}
	if (r != KPNP_OK) {
		return r;
	}
	r = rows_put(s, world, s->ts_fixed ? s->ts_count : world->count);
	/* a tick refused is dropped whole and leaves the newest as it was */
	kept = kpnp_tickstore_tick_end(s->ts, r == KPNP_OK);
	r = r == KPNP_OK ? kept : r;
	if (r == KPNP_OK && !s->ts_fixed) {
		s->ts_fixed = true;
		s->ts_count = world->count;
	}
	return r;
}
