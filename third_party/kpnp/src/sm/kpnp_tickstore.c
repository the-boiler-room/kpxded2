/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's tick store (kpnp_tickstore.h). Pages are numbered from 0 in the order they were taken from the arena;
   a row reference is 1 + the row's place in 8-byte units counted from the start of page 0. A page index of NONE
   names no page. A tick slot is kept while it is the newest, the one being built, or referred to by a history
   entry (live counts the entries); a page while a tick that wrote into it, or a snapshot whose entries it holds,
   is kept (live counts those). */

#include "sm/kpnp_tickstore.h"

#include <string.h>

#include "codec/kpnp_rowpack.h"

#define NONE UINT32_MAX
#define UNIT KPNP_TICKSTORE_PAGE_UNIT
#define ALIGN_FIXED 16u
#define PAGE_MAX KPNP_TICKSTORE_PAGE_MAX
#define ENTITIES_MAX KPNP_TICKSTORE_ENTITIES_MAX
_Static_assert((KPNP_TICKSTORE_ENTITIES_MAX + 1u) * UNIT == KPNP_TICKSTORE_PAGE_MAX, "(E + 1) x 8 fits a page");
#define REF_SPACE ((size_t)UINT32_MAX - 1u)

enum { PAGE_FREE = 0, PAGE_ROWS = 1, PAGE_ENTRIES = 2 };

typedef struct ts_page {
	uint8_t *mem;
	uint32_t live;
	uint32_t next;  /* the page after this one in the row pages; free pages: the next free one */
	uint32_t kind;
	uint32_t pad;
} ts_page;

/* A tick: the first and last row pages it wrote into (they are consecutive in the row pages). */
typedef struct ts_slot {
	kpnp_tick t;
	uint32_t live;
	uint32_t first;
	uint32_t last;
	uint32_t next_free;
	uint32_t used;
	uint32_t pad;
} ts_slot;

/* The head of a stored row. */
typedef struct ts_head {
	uint32_t slot;
	uint32_t size;
	uint32_t cls;
	uint32_t pad;
} ts_head;

_Static_assert(sizeof(ts_head) == KPNP_TICKSTORE_ROW_HEAD, "the row head of the formula");
_Static_assert(sizeof(kpnp_tickstore_entry) == KPNP_TICKSTORE_ENTRY_BYTES, "the entry of the formula");

typedef struct ts_rec {
	kpnp_snap_num num;
	kpnp_tick tick;
	uint64_t oldest; /* the oldest tick number its entries refer to */
	uint32_t page;
	uint32_t at;     /* the first entry, in entries from the page's start */
	uint32_t count;
	uint32_t player; /* the bytes of its player row */
} ts_rec;

typedef struct ts_client {
	ts_rec rec[KPNP_TICKSTORE_HISTORY_MAX]; /* rec[0] to rec[n - 1], in rising number */
	uint32_t n;
	uint32_t cap;
	kpnp_snap_num last;  /* the newest number made */
	kpnp_snap_num base;
	bool has_base;
	bool begun;
	bool mark;
	uint32_t tail;       /* the page its next entries go into */
	size_t tail_at;      /* bytes of it in use */
	size_t pages;
	size_t player_bytes;
	uint8_t *block;
} ts_client;

typedef struct ts_event {
	uint64_t v;
	kpnp_tick t;
} ts_event;

/* The snapshot being built. */
typedef struct ts_open {
	bool on;
	size_t client;
	ts_rec rec;
	kpnp_tickstore_ref player;
	uint32_t room;
	uint32_t last_e;
} ts_open;

struct kpnp_tickstore {
	kpnp_arena *a;
	kpnp_arena_mark after_fixed;
	kpnp_tickstore_config cfg;
	size_t page;            /* G */
	size_t units;           /* G / UNIT */
	uint32_t page_cap;      /* the most pages the directory holds */
	uint32_t pages;         /* taken from the arena */
	uint32_t free_page;
	uint32_t row_tail;      /* the page rows go into next */
	size_t row_at;          /* bytes of it in use */
	ts_page *dir;
	ts_slot *slot;
	uint32_t slots;
	uint32_t free_slot;
	uint32_t newest;        /* a slot, or NONE */
	uint32_t building;      /* a slot, or NONE */
	uint32_t saved_tail;    /* the row pages as they were when the tick being built began */
	size_t saved_at;
	uint32_t *idx_new;      /* [entities]: the newest tick's rows */
	uint32_t *idx_build;    /* [entities]: the rows of the tick being built */
	uint64_t *ev_build;     /* [entities]: "event" values of the tick being built */
	ts_event *ev;           /* [entities] */
	ts_client *client;      /* [clients] */
	ts_open open;
	kpnp_tickstore_stats st;
};

/* ---- sizes ---- */

static size_t round_to(size_t n, size_t m)
{
	return (n + (m - 1u)) / m * m;
}

/* a + b x c into *sum, false when it passes the largest size_t. */
static bool add_mul(size_t *sum, size_t b, size_t c)
{
	if (c != 0u && b > (SIZE_MAX - *sum) / c) {
		return false;
	}
	*sum += b * c;
	return true;
}

static bool config_ok(const kpnp_tickstore_config *cfg)
{
	return cfg != NULL && cfg->clients != 0u && cfg->entities >= 2u && cfg->entities <= ENTITIES_MAX &&
	       cfg->clients <= (UINT32_MAX - 2u) / KPNP_TICKSTORE_HISTORY_MAX;
}

size_t kpnp_tickstore_default_budget(size_t max_connections, size_t entities)
{
	size_t n = 0u;

	if (!add_mul(&n, max_connections, KPNP_TICKSTORE_CLIENT_BUDGET) ||
	    !add_mul(&n, entities, (size_t)KPNP_TICKSTORE_TICKS_HELD * KPNP_TICKSTORE_ROW_BUDGET)) {
		return SIZE_MAX;
	}
	return n < KPNP_TICKSTORE_BUDGET_MIN ? KPNP_TICKSTORE_BUDGET_MIN : n;
}

size_t kpnp_tickstore_page_bytes(const kpnp_tickstore_config *cfg)
{
	size_t floor;

	if (!config_ok(cfg)) {
		return 0u;
	}
	floor = (cfg->entities + 1u) * UNIT;
	if (floor < KPNP_TICKSTORE_PAGE_MIN) {
		floor = KPNP_TICKSTORE_PAGE_MIN;
	}
	if (cfg->page_bytes == 0u) {
		return floor <= PAGE_MAX ? floor : 0u;
	}
	return cfg->page_bytes < floor || cfg->page_bytes > PAGE_MAX ? 0u : round_to(cfg->page_bytes, UNIT);
}

/* The parts of the fixed block, in bytes, in the order they are laid out. */
typedef struct ts_layout {
	size_t part[8];
	size_t total;
} ts_layout;

static size_t slot_count(const kpnp_tickstore_config *cfg)
{
	return cfg->clients * KPNP_TICKSTORE_HISTORY_MAX + 2u;
}

static size_t page_cap(const kpnp_tickstore_config *cfg, size_t page)
{
	size_t n = cfg->budget / page + 1u;
	size_t most = REF_SPACE / (page / UNIT);

	return n < most ? n : most;
}

/* Every product and sum checked: a configuration whose fixed part passes the largest size_t has none. */
static bool layout_of(const kpnp_tickstore_config *cfg, size_t page, ts_layout *l)
{
	static const size_t per_entity[4] = {sizeof(uint32_t), sizeof(uint32_t), sizeof(uint64_t), sizeof(ts_event)};
	size_t client = sizeof(ts_client);
	size_t k;
	bool ok;

	memset(l, 0, sizeof *l);
	ok = add_mul(&client, 1u, round_to(cfg->client_block, ALIGN_FIXED)) && cfg->client_block < SIZE_MAX / 2u;
	l->part[0] = sizeof(kpnp_tickstore);
	ok = ok && add_mul(&l->part[1], page_cap(cfg, page), sizeof(ts_page));
	ok = ok && add_mul(&l->part[2], slot_count(cfg), sizeof(ts_slot));
	for (k = 0u; k < 4u; k++) {
		ok = ok && add_mul(&l->part[3u + k], cfg->entities, per_entity[k]);
	}
	ok = ok && add_mul(&l->part[7], cfg->clients, client);
	for (k = 0u; k < 8u && ok; k++) {
		ok = l->part[k] <= SIZE_MAX - ALIGN_FIXED;
		l->part[k] = ok ? round_to(l->part[k], ALIGN_FIXED) : 0u;
		ok = ok && add_mul(&l->total, l->part[k], 1u);
	}
	return ok;
}

size_t kpnp_tickstore_fixed_bytes(const kpnp_tickstore_config *cfg)
{
	size_t page = kpnp_tickstore_page_bytes(cfg);
	ts_layout l;

	return page != 0u && layout_of(cfg, page, &l) ? l.total : 0u;
}

/* ---- pages ---- */

static void client_bytes_changed(kpnp_tickstore *ts, const ts_client *c)
{
	size_t now = ts->cfg.client_block + c->pages * ts->page + c->player_bytes;

	if (now > ts->st.client_peak) {
		ts->st.client_peak = now;
	}
}

static void page_free(kpnp_tickstore *ts, uint32_t p)
{
	ts_page *pg = &ts->dir[p];

	if (pg->kind == PAGE_ROWS) {
		ts->st.row_bytes -= ts->page;
	} else {
		ts->st.history_bytes -= ts->page;
	}
	if (ts->row_tail == p) {
		ts->row_tail = NONE;
	}
	pg->kind = PAGE_FREE;
	pg->live = 0u;
	pg->next = ts->free_page;
	ts->free_page = p;
}

static void page_unref(kpnp_tickstore *ts, uint32_t p)
{
	if (--ts->dir[p].live == 0u) {
		page_free(ts, p);
	}
}

static bool evict_step(kpnp_tickstore *ts);

/* A page of this kind, from the free list, then the arena, then by eviction; NONE when there is none. */
static uint32_t page_take(kpnp_tickstore *ts, uint32_t kind)
{
	for (;;) {
		uint32_t p = ts->free_page;
		void *mem = NULL;

		if (p != NONE) {
			ts->free_page = ts->dir[p].next;
		} else if (ts->pages < ts->page_cap &&
		           kpnp_arena_alloc(ts->a, ts->page, UNIT, &mem) == KPNP_OK) {
			p = ts->pages++;
			ts->dir[p].mem = mem;
			ts->st.pages = ts->pages;
		} else if (!evict_step(ts)) {
			return NONE;
		} else {
			continue;
		}
		ts->dir[p].kind = kind;
		ts->dir[p].live = 0u;
		ts->dir[p].next = NONE;
		if (kind == PAGE_ROWS) {
			ts->st.row_bytes += ts->page;
		} else {
			ts->st.history_bytes += ts->page;
		}
		return p;
	}
}

/* ---- ticks ---- */

static void slot_free(kpnp_tickstore *ts, uint32_t s)
{
	ts_slot *sl = &ts->slot[s];
	uint32_t p = sl->first;

	while (p != NONE) {
		uint32_t next = ts->dir[p].next;
		bool last = p == sl->last;

		page_unref(ts, p);
		if (last) {
			break;
		}
		p = next;
	}
	memset(sl, 0, sizeof *sl);
	sl->first = NONE;
	sl->last = NONE;
	sl->next_free = ts->free_slot;
	ts->free_slot = s;
	ts->st.ticks_kept--;
}

static void slot_check(kpnp_tickstore *ts, uint32_t s)
{
	if (ts->slot[s].live == 0u && s != ts->newest && s != ts->building) {
		slot_free(ts, s);
	}
}

static uint32_t slot_take(kpnp_tickstore *ts, kpnp_tick t)
{
	uint32_t s;

	while (ts->free_slot == NONE) {
		if (!evict_step(ts)) {
			return NONE;
		}
	}
	s = ts->free_slot;
	ts->free_slot = ts->slot[s].next_free;
	memset(&ts->slot[s], 0, sizeof ts->slot[s]);
	ts->slot[s].t = t;
	ts->slot[s].used = 1u;
	ts->slot[s].first = NONE;
	ts->slot[s].last = NONE;
	ts->slot[s].next_free = NONE;
	if (++ts->st.ticks_kept > ts->st.ticks_peak) {
		ts->st.ticks_peak = ts->st.ticks_kept;
	}
	return s;
}

static kpnp_tickstore_ref ref_at(const kpnp_tickstore *ts, uint32_t p, size_t at)
{
	kpnp_tickstore_ref r;

	r.h = (uint32_t)(1u + (size_t)p * ts->units + at / UNIT);
	return r;
}

/* The head of the row ref names into *h, and where its packed bytes start; NULL when it names no kept row. */
static const uint8_t *head_of(const kpnp_tickstore *ts, kpnp_tickstore_ref ref, ts_head *h)
{
	size_t i;
	size_t p;
	size_t at;
	const uint8_t *mem;

	if (ref.h == 0u) {
		return NULL;
	}
	i = (size_t)ref.h - 1u;
	p = i / ts->units;
	at = (i % ts->units) * UNIT;
	if (p >= ts->pages || ts->dir[p].kind != PAGE_ROWS || at + sizeof *h > ts->page) {
		return NULL;
	}
	mem = ts->dir[p].mem + at;
	memcpy(h, mem, sizeof *h);
	if (h->slot >= ts->slots || ts->slot[h->slot].used == 0u || h->size > ts->page - at - sizeof *h) {
		return NULL;
	}
	return mem + sizeof *h;
}

/* Room for bytes in the row pages for slot s: the page and the offset, or NONE. */
static uint32_t row_room(kpnp_tickstore *ts, uint32_t s, size_t bytes, size_t *at)
{
	ts_slot *sl;

	if (ts->row_tail == NONE || ts->row_at + bytes > ts->page) {
		uint32_t p = page_take(ts, PAGE_ROWS);
		uint32_t old = ts->row_tail;

		if (p == NONE) {
			return NONE;
		}
		if (old != NONE) {
			ts->dir[old].next = p;
		}
		ts->row_tail = p;
		ts->row_at = 0u;
	}
	sl = &ts->slot[s];
	if (sl->last != ts->row_tail) {
		ts->dir[ts->row_tail].live++;
		if (sl->first == NONE) {
			sl->first = ts->row_tail;
		}
		sl->last = ts->row_tail;
	}
	*at = ts->row_at;
	ts->row_at += bytes;
	return ts->row_tail;
}

/* Packs row into slot s: its reference, or a result. */
static kpnp_result row_put(kpnp_tickstore *ts, uint32_t s, const kpnp_class *c, const kpnp_wval *row,
                           kpnp_tickstore_ref *out)
{
	size_t size;
	size_t at;
	uint32_t p;
	ts_head h;
	kpnp_result r = kpnp_rowpack_size(c, row, &size);

	if (r != KPNP_OK) {
		return r;
	}
	if (size > ts->page - sizeof h) {
		return KPNP_E_NOMEM;
	}
	p = row_room(ts, s, sizeof h + size, &at);
	if (p == NONE) {
		return KPNP_E_NOMEM;
	}
	memset(&h, 0, sizeof h);
	h.slot = s;
	h.size = (uint32_t)size;
	h.cls = c->id.v;
	memcpy(ts->dir[p].mem + at, &h, sizeof h);
	kpnp_rowpack_write(c, row, kpnp_mspan_of(ts->dir[p].mem + at + sizeof h, size));
	ts->st.rows_packed++;
	ts->st.row_bytes_packed += size;
	*out = ref_at(ts, p, at);
	return KPNP_OK;
}

static uint32_t slot_of_ref(const kpnp_tickstore *ts, kpnp_tickstore_ref ref)
{
	ts_head h = {0u, 0u, 0u, 0u};

	return head_of(ts, ref, &h) != NULL ? h.slot : NONE;
}

static size_t size_of_ref(const kpnp_tickstore *ts, kpnp_tickstore_ref ref)
{
	ts_head h = {0u, 0u, 0u, 0u};

	return head_of(ts, ref, &h) != NULL ? h.size : 0u;
}

/* The place off bytes into a block, typed by whoever takes it. */
static void *place(uint8_t *base, size_t off)
{
	return base + off;
}

/* ---- histories ---- */

static const kpnp_tickstore_entry *entries_of(const kpnp_tickstore *ts, const ts_rec *r)
{
	const kpnp_tickstore_entry *e = place(ts->dir[r->page].mem, (size_t)r->at * UNIT);

	return e;
}

/* Lets go of what a snapshot holds: its entries' rows, its page, its player row's bytes. */
static void rec_release(kpnp_tickstore *ts, ts_client *c, const ts_rec *r)
{
	const kpnp_tickstore_entry *e = entries_of(ts, r);
	uint32_t i;

	for (i = 0u; i < r->count; i++) {
		uint32_t s = slot_of_ref(ts, e[i].ref);

		if (s != NONE) {
			ts->slot[s].live--;
			slot_check(ts, s);
		}
	}
	page_unref(ts, r->page);
	if (ts->dir[r->page].kind == PAGE_FREE) {
		c->pages--;
		if (c->tail == r->page) {
			c->tail = NONE;
		}
	}
	c->player_bytes -= r->player;
}

static void rec_drop(kpnp_tickstore *ts, ts_client *c, uint32_t i)
{
	ts_rec r = c->rec[i];

	memmove(&c->rec[i], &c->rec[i + 1u], (size_t)(c->n - i - 1u) * sizeof c->rec[0]);
	c->n--;
	ts->st.snaps_kept--;
	rec_release(ts, c, &r);
}

/* At the budget (8.3): the oldest tick kept that is not the newest; every snapshot that refers to it goes, client
   slot by client slot. False when there is no such tick or nothing went. */
static bool evict_step(kpnp_tickstore *ts)
{
	uint32_t s;
	uint32_t old = NONE;
	bool dropped = false;
	size_t k;

	for (s = 0u; s < ts->slots; s++) {
		if (ts->slot[s].used != 0u && s != ts->newest && s != ts->building &&
		    (old == NONE || ts->slot[s].t.v < ts->slot[old].t.v)) {
			old = s;
		}
	}
	if (old == NONE) {
		return false;
	}
	for (k = 0u; k < ts->cfg.clients; k++) {
		ts_client *c = &ts->client[k];
		uint32_t i = 0u;

		while (i < c->n) {
			if (c->rec[i].oldest != ts->slot[old].t.v) {
				i++;
				continue;
			}
			if (c->has_base && c->rec[i].num.v == c->base.v) {
				c->mark = true;
			}
			rec_drop(ts, c, i);
			ts->st.evictions++;
			dropped = true;
		}
	}
	return dropped;
}

static ts_client *client_at(const kpnp_tickstore *ts, size_t client)
{
	return ts != NULL && client < ts->cfg.clients ? &ts->client[client] : NULL;
}

/* ---- create, reset ---- */

static void level_clear(kpnp_tickstore *ts)
{
	uint32_t s;
	size_t k;

	ts->pages = 0u;
	ts->free_page = NONE;
	ts->row_tail = NONE;
	ts->row_at = 0u;
	ts->newest = NONE;
	ts->building = NONE;
	ts->free_slot = NONE;
	ts->open.on = false;
	memset(ts->slot, 0, ts->slots * sizeof ts->slot[0]);
	for (s = ts->slots; s-- > 0u;) {
		ts->slot[s].first = NONE;
		ts->slot[s].last = NONE;
		ts->slot[s].next_free = ts->free_slot;
		ts->free_slot = s;
	}
	memset(ts->idx_new, 0, ts->cfg.entities * sizeof ts->idx_new[0]);
	memset(ts->ev, 0, ts->cfg.entities * sizeof ts->ev[0]);
	for (k = 0u; k < ts->cfg.clients; k++) {
		ts_client *c = &ts->client[k];
		uint8_t *block = c->block;

		memset(c, 0, sizeof *c);
		c->block = block;
		c->tail = NONE;
		if (block != NULL) {
			memset(block, 0, ts->cfg.client_block);
		}
	}
	ts->st.pages = 0u;
	ts->st.row_bytes = 0u;
	ts->st.history_bytes = 0u;
	ts->st.ticks_kept = 0u;
	ts->st.snaps_kept = 0u;
}

static void lay_out(kpnp_tickstore *ts, uint8_t *base, const ts_layout *l)
{
	size_t at = l->part[0];
	size_t k;

	ts->dir = place(base, at);
	at += l->part[1];
	ts->slot = place(base, at);
	at += l->part[2];
	ts->idx_new = place(base, at);
	at += l->part[3];
	ts->idx_build = place(base, at);
	at += l->part[4];
	ts->ev_build = place(base, at);
	at += l->part[5];
	ts->ev = place(base, at);
	at += l->part[6];
	ts->client = place(base, at);
	at += ts->cfg.clients * sizeof(ts_client);
	for (k = 0u; k < ts->cfg.clients; k++) {
		ts->client[k].block = ts->cfg.client_block != 0u ? base + at : NULL;
		at += round_to(ts->cfg.client_block, ALIGN_FIXED);
	}
}

kpnp_result kpnp_tickstore_create(kpnp_arena *a, const kpnp_tickstore_config *cfg, kpnp_tickstore **out)
{
	size_t page = kpnp_tickstore_page_bytes(cfg);
	ts_layout l;
	void *mem = NULL;
	kpnp_tickstore *ts;

	if (a == NULL || out == NULL || page == 0u || !layout_of(cfg, page, &l)) {
		return KPNP_E_INVALID;
	}
	if (cfg->budget / page < 2u || l.total > cfg->budget - 2u * page) {
		return KPNP_E_NOMEM;
	}
	if (kpnp_arena_alloc(a, l.total, ALIGN_FIXED, &mem) != KPNP_OK) {
		return KPNP_E_NOMEM;
	}
	ts = mem;
	ts->a = a;
	ts->cfg = *cfg;
	ts->page = page;
	ts->units = page / UNIT;
	ts->page_cap = (uint32_t)page_cap(cfg, page);
	ts->slots = (uint32_t)slot_count(cfg);
	lay_out(ts, mem, &l);
	level_clear(ts);
	ts->st.fixed_bytes = l.total;
	ts->st.page_bytes = page;
	ts->st.client_peak = cfg->client_block;
	ts->after_fixed = kpnp_arena_mark_now(a);
	*out = ts;
	return KPNP_OK;
}

void kpnp_tickstore_reset(kpnp_tickstore *ts)
{
	if (ts == NULL) {
		return;
	}
	(void)kpnp_arena_rewind(ts->a, ts->after_fixed);
	level_clear(ts);
}

/* ---- ticks: the calls ---- */

kpnp_result kpnp_tickstore_tick_begin(kpnp_tickstore *ts, kpnp_tick t)
{
	uint32_t s;

	if (ts == NULL) {
		return KPNP_E_INVALID;
	}
	if (ts->building != NONE || ts->open.on) {
		return KPNP_E_STATE;
	}
	if (ts->newest != NONE && t.v <= ts->slot[ts->newest].t.v) {
		return KPNP_E_INVALID;
	}
	s = slot_take(ts, t);
	if (s == NONE) {
		return KPNP_E_NOMEM;
	}
	ts->building = s;
	ts->saved_tail = ts->row_tail;
	ts->saved_at = ts->row_at;
	memset(ts->idx_build, 0, ts->cfg.entities * sizeof ts->idx_build[0]);
	memset(ts->ev_build, 0, ts->cfg.entities * sizeof ts->ev_build[0]);
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_tick_row(kpnp_tickstore *ts, kpnp_entity e, const kpnp_class *c, const kpnp_wval *row)
{
	kpnp_tickstore_ref ref;
	size_t ev;
	kpnp_result r;

	if (ts == NULL || c == NULL || row == NULL || e.v == 0u || e.v >= ts->cfg.entities) {
		return KPNP_E_INVALID;
	}
	if (ts->building == NONE) {
		return KPNP_E_STATE;
	}
	if (ts->idx_build[e.v] != 0u) {
		return KPNP_E_INVALID;
	}
	r = row_put(ts, ts->building, c, row, &ref);
	if (r != KPNP_OK) {
		return r;
	}
	ts->idx_build[e.v] = ref.h;
	ev = kpnp_rowpack_kept_out(c);
	if (ev != KPNP_ROWPACK_NONE) {
		ts->ev_build[e.v] = row[ev].v;
	}
	return KPNP_OK;
}

static void tick_keep(kpnp_tickstore *ts)
{
	uint32_t *idx = ts->idx_new;
	uint32_t old = ts->newest;
	kpnp_tick t = ts->slot[ts->building].t;
	size_t e;

	ts->idx_new = ts->idx_build;
	ts->idx_build = idx;
	for (e = 0u; e < ts->cfg.entities; e++) {
		if (ts->ev_build[e] != 0u) {
			ts->ev[e].v = ts->ev_build[e];
			ts->ev[e].t = t;
		}
	}
	ts->newest = ts->building;
	ts->building = NONE;
	if (old != NONE) {
		slot_check(ts, old);
	}
}

kpnp_result kpnp_tickstore_tick_end(kpnp_tickstore *ts, bool keep)
{
	uint32_t s;

	if (ts == NULL) {
		return KPNP_E_INVALID;
	}
	if (ts->building == NONE) {
		return KPNP_E_STATE;
	}
	if (keep) {
		tick_keep(ts);
		return KPNP_OK;
	}
	s = ts->building;
	ts->building = NONE;
	slot_check(ts, s);
	if (ts->saved_tail != NONE && ts->dir[ts->saved_tail].kind == PAGE_ROWS) {
		ts->row_tail = ts->saved_tail;
		ts->row_at = ts->saved_at;
	} else {
		ts->row_tail = NONE;
	}
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_newest(const kpnp_tickstore *ts, kpnp_tick *t)
{
	if (ts == NULL || t == NULL) {
		return KPNP_E_INVALID;
	}
	if (ts->newest == NONE) {
		return KPNP_EMPTY;
	}
	*t = ts->slot[ts->newest].t;
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_row_of(const kpnp_tickstore *ts, kpnp_entity e, kpnp_tickstore_ref *out)
{
	if (ts == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	out->h = ts->newest != NONE && e.v < ts->cfg.entities ? ts->idx_new[e.v] : 0u;
	return out->h != 0u ? KPNP_OK : KPNP_EMPTY;
}

kpnp_result kpnp_tickstore_row_get(const kpnp_tickstore *ts, kpnp_tickstore_ref ref, kpnp_tickstore_row *out)
{
	ts_head h = {0u, 0u, 0u, 0u};
	const uint8_t *packed = ts != NULL && out != NULL ? head_of(ts, ref, &h) : NULL;

	if (packed == NULL) {
		return KPNP_E_INVALID;
	}
	out->cls = kpnp_class_id_of(h.cls);
	out->tick = ts->slot[h.slot].t;
	out->packed = kpnp_span_of(packed, h.size);
	return KPNP_OK;
}

bool kpnp_tickstore_same(kpnp_tickstore *ts, kpnp_tickstore_ref a, kpnp_tickstore_ref b)
{
	kpnp_tickstore_row ra;
	kpnp_tickstore_row rb;

	if (kpnp_tickstore_row_get(ts, a, &ra) != KPNP_OK || kpnp_tickstore_row_get(ts, b, &rb) != KPNP_OK) {
		return false;
	}
	if (a.h == b.h) {
		return true;
	}
	if (ra.cls.v != rb.cls.v || ra.packed.n != rb.packed.n) {
		return false;
	}
	ts->st.bytes_compared += ra.packed.n;
	return kpnp_rowpack_equal(ra.packed, rb.packed);
}

kpnp_result kpnp_tickstore_event(const kpnp_tickstore *ts, kpnp_entity e, uint64_t *value, kpnp_tick *t)
{
	if (ts == NULL || value == NULL || t == NULL || e.v >= ts->cfg.entities) {
		return KPNP_E_INVALID;
	}
	if (ts->ev[e.v].v == 0u) {
		return KPNP_EMPTY;
	}
	*value = ts->ev[e.v].v;
	*t = ts->ev[e.v].t;
	return KPNP_OK;
}

/* ---- histories: the calls ---- */

static void client_drop_all(kpnp_tickstore *ts, ts_client *c)
{
	while (c->n > 0u) {
		rec_drop(ts, c, c->n - 1u);
	}
}

kpnp_result kpnp_tickstore_client_reset(kpnp_tickstore *ts, size_t client, uint32_t history)
{
	ts_client *c = client_at(ts, client);

	if (c == NULL || history == 0u) {
		return KPNP_E_INVALID;
	}
	if (ts->open.on) {
		return KPNP_E_STATE;
	}
	client_drop_all(ts, c);
	c->cap = history < KPNP_TICKSTORE_HISTORY_MAX ? history : KPNP_TICKSTORE_HISTORY_MAX;
	c->last.v = 0u;
	c->base.v = 0u;
	c->has_base = false;
	c->mark = false;
	c->begun = true;
	if (c->block != NULL) {
		memset(c->block, 0, ts->cfg.client_block);
	}
	return KPNP_OK;
}

void *kpnp_tickstore_client_block(kpnp_tickstore *ts, size_t client)
{
	ts_client *c = client_at(ts, client);

	return c != NULL ? c->block : NULL;
}

size_t kpnp_tickstore_client_block_bytes(const kpnp_tickstore *ts)
{
	return ts != NULL ? ts->cfg.client_block : 0u;
}

/* Room for n entries in the client's pages: the page and the first entry, or NONE. */
static uint32_t entries_room(kpnp_tickstore *ts, ts_client *c, size_t n, uint32_t *at)
{
	size_t bytes = n * KPNP_TICKSTORE_ENTRY_BYTES;

	if (c->tail == NONE || c->tail_at + bytes > ts->page) {
		uint32_t p = page_take(ts, PAGE_ENTRIES);

		if (p == NONE) {
			return NONE;
		}
		c->tail = p;
		c->tail_at = 0u;
		c->pages++;
	}
	ts->dir[c->tail].live++;
	*at = (uint32_t)(c->tail_at / UNIT);
	c->tail_at += bytes;
	return c->tail;
}

static kpnp_result snap_args(const kpnp_tickstore *ts, const ts_client *c, kpnp_snap_num n, size_t count)
{
	if (c == NULL || !c->begun || n.v <= c->last.v || count >= ts->cfg.entities) {
		return KPNP_E_INVALID;
	}
	if (ts->newest == NONE || ts->building != NONE || ts->open.on) {
		return KPNP_E_STATE;
	}
	return KPNP_OK;
}

/* The player row and the room: the open record's page, place and player row, or a result. */
static kpnp_result snap_alloc(kpnp_tickstore *ts, ts_client *c, kpnp_tickstore_wire player, size_t room)
{
	ts_open *o = &ts->open;
	kpnp_tickstore_ref ref;
	size_t tail_at = c->tail_at;
	kpnp_result r;

	o->rec.page = entries_room(ts, c, room, &o->rec.at);
	if (o->rec.page == NONE) {
		return KPNP_E_NOMEM;
	}
	r = row_put(ts, ts->newest, player.cls, player.row, &ref);
	if (r != KPNP_OK) {
		c->tail_at = tail_at;
		page_unref(ts, o->rec.page);
		if (ts->dir[o->rec.page].kind == PAGE_FREE) {
			c->pages--;
			c->tail = NONE;
		}
		return r;
	}
	o->rec.player = (uint32_t)(sizeof(ts_head) + size_of_ref(ts, ref));
	o->player = ref;
	ts->slot[ts->newest].live++;
	memcpy(ts->dir[o->rec.page].mem + (size_t)o->rec.at * UNIT,
	       &(kpnp_tickstore_entry){kpnp_entity_of(0u), ref}, sizeof(kpnp_tickstore_entry));
	o->rec.count = 1u;
	ts->st.entries_written++;
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_snap_begin(kpnp_tickstore *ts, size_t client, kpnp_snap_num n, kpnp_tickstore_wire player,
                                      size_t count)
{
	ts_client *c = client_at(ts, client);
	kpnp_result r;

	if (c == NULL || player.cls == NULL || player.row == NULL) {
		return KPNP_E_INVALID;
	}
	r = snap_args(ts, c, n, count);
	if (r != KPNP_OK) {
		return r;
	}
	memset(&ts->open, 0, sizeof ts->open);
	ts->open.client = client;
	ts->open.rec.num = n;
	ts->open.rec.tick = ts->slot[ts->newest].t;
	ts->open.rec.oldest = ts->open.rec.tick.v;
	ts->open.room = (uint32_t)count + 1u;
	r = snap_alloc(ts, c, player, ts->open.room);
	if (r != KPNP_OK) {
		return r;
	}
	ts->open.on = true;
	c->player_bytes += ts->open.rec.player;
	client_bytes_changed(ts, c);
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_snap_add(kpnp_tickstore *ts, kpnp_entity e, kpnp_tickstore_ref ref)
{
	ts_open *o;
	uint32_t s;

	if (ts == NULL) {
		return KPNP_E_INVALID;
	}
	o = &ts->open;
	if (!o->on) {
		return KPNP_E_STATE;
	}
	s = slot_of_ref(ts, ref);
	if (e.v == 0u || (o->rec.count > 1u && e.v <= o->last_e) || o->rec.count >= o->room || s == NONE) {
		return KPNP_E_INVALID;
	}
	memcpy(ts->dir[o->rec.page].mem + ((size_t)o->rec.at + o->rec.count) * UNIT,
	       &(kpnp_tickstore_entry){e, ref}, sizeof(kpnp_tickstore_entry));
	ts->slot[s].live++;
	if (ts->slot[s].t.v < o->rec.oldest) {
		o->rec.oldest = ts->slot[s].t.v;
	}
	o->rec.count++;
	o->last_e = e.v;
	ts->st.entries_written++;
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_snap_end(kpnp_tickstore *ts, bool keep)
{
	ts_client *c;
	ts_open *o;

	if (ts == NULL) {
		return KPNP_E_INVALID;
	}
	o = &ts->open;
	if (!o->on) {
		return KPNP_E_STATE;
	}
	o->on = false;
	c = &ts->client[o->client];
	if (c->tail == o->rec.page) {
		c->tail_at = ((size_t)o->rec.at + o->rec.count) * UNIT;
	}
	if (!keep) {
		rec_release(ts, c, &o->rec);
		return KPNP_OK;
	}
	while (c->n >= c->cap) {
		rec_drop(ts, c, 0u);
	}
	c->rec[c->n++] = o->rec;
	c->last = o->rec.num;
	ts->st.snaps_kept++;
	return KPNP_OK;
}

kpnp_result kpnp_tickstore_get(const kpnp_tickstore *ts, size_t client, kpnp_snap_num n, kpnp_tickstore_snap *out)
{
	const ts_client *c = client_at(ts, client);
	uint32_t i;

	if (c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < c->n; i++) {
		if (c->rec[i].num.v == n.v) {
			out->num = n;
			out->tick = c->rec[i].tick;
			out->entries = entries_of(ts, &c->rec[i]);
			out->count = c->rec[i].count;
			return KPNP_OK;
		}
	}
	return KPNP_EMPTY;
}

kpnp_result kpnp_tickstore_drop_below(kpnp_tickstore *ts, size_t client, kpnp_snap_num n)
{
	ts_client *c = client_at(ts, client);

	if (c == NULL) {
		return KPNP_E_INVALID;
	}
	if (ts->open.on) {
		return KPNP_E_STATE;
	}
	if (c->has_base && n.v <= c->base.v) {
		return KPNP_OK;
	}
	while (c->n > 0u && c->rec[0].num.v < n.v) {
		rec_drop(ts, c, 0u);
	}
	c->base = n;
	c->has_base = true;
	if (c->n > 0u && c->rec[0].num.v == n.v) {
		c->mark = false; /* the new base is kept: nothing is lost */
	}
	return KPNP_OK;
}

kpnp_tickstore_ref kpnp_tickstore_snap_player(const kpnp_tickstore *ts)
{
	kpnp_tickstore_ref none = {0u};

	return ts != NULL && ts->open.on ? ts->open.player : none;
}

bool kpnp_tickstore_take_mark(kpnp_tickstore *ts, size_t client)
{
	ts_client *c = client_at(ts, client);
	bool m;

	if (c == NULL) {
		return false;
	}
	m = c->mark;
	c->mark = false;
	return m;
}

void kpnp_tickstore_stats_get(const kpnp_tickstore *ts, kpnp_tickstore_stats *out)
{
	if (ts == NULL || out == NULL) {
		return;
	}
	*out = ts->st;
}

size_t kpnp_tickstore_client_bytes(const kpnp_tickstore *ts, size_t client)
{
	const ts_client *c = client_at(ts, client);

	return c != NULL ? ts->cfg.client_block + c->pages * ts->page + c->player_bytes : 0u;
}
