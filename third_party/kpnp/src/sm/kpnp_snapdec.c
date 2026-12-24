/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's snapshot decoder (kpnp_snapdec.h). A block is a head and its bytes, in a chunk; the head counts the
   holders of the block (a snapshot's list of entries, or the parts being built) and the chunk counts its live
   blocks. Blocks are cut from the current chunk one after the other; a chunk whose blocks have all gone is used
   again from its start, the current one at once and another from the free list. The parts being built keep their
   records part after part, in the order the parts came, with the place of each part's records (seg_at, seg_len);
   the snapshot made from them merges those records, in part order, with the entries of its base. */

#include "sm/kpnp_snapdec.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "codec/kpnp_layout.h"
#include "codec/kpnp_record.h"
#include "codec/kpnp_record_args.h"
#include "codec/kpnp_rowpack.h"
#include "kpnp/codec/payload.h"
#include "kpnp/diag.h"

#define UNIT 8u
#define NONE UINT32_MAX
#define CHUNK_ALIGN 16u
#define CHUNK_MIN 256u
#define LIST_FIRST 32u
#define PARTS KPNP_MAX_PARTS_MAX

typedef struct sd_chunk {
	struct sd_chunk *next_free;
	size_t size; /* the bytes after the head */
	size_t used;
	size_t live; /* blocks held in it */
} sd_chunk;

typedef struct sd_block {
	sd_chunk *chunk;
	uint32_t refs;
	uint32_t len;      /* the bytes after the head */
	kpnp_class_id cls; /* a row's class; 0 for a block that is not a row */
	uint32_t pad;
	uint64_t event;    /* a row's "event" (16), as its record carried it */
} sd_block;

struct kpnp_snapdec_entry {
	kpnp_entity e;
	uint32_t fresh; /* the snapshot carried a record for the entity, which made the row */
	sd_block *row;  /* NULL: a removal (in the parts being built only) */
};

typedef struct kpnp_snapdec_entry sd_entry;

typedef struct sd_snap {
	bool used;
	bool vis_all;
	kpnp_snap_num num;
	kpnp_snap_num base;
	kpnp_tick tick;
	kpnp_cmd_num input;
	sd_block *vis;  /* NULL: no bits */
	sd_block *list; /* count entries, the player record first */
	size_t count;
} sd_snap;

enum { BUILD_NONE = 0, BUILD_PARTS = 1, BUILD_DONE = 2, BUILD_DROPPED = 3 };

/* The snapshot with the highest number taken: its parts being built, or what is left of it once it is complete
   (which parts came) or given up for room. */
typedef struct sd_build {
	uint32_t state;
	uint32_t last; /* the part marked last; NONE until it comes */
	uint32_t top;  /* the highest part number that came (got > 0) */
	uint32_t got;  /* the parts that came */
	kpnp_snap_num num;
	kpnp_snap_num base_num; /* 0: no base */
	sd_snap *base;          /* while state is BUILD_PARTS */
	kpnp_tick tick;
	kpnp_cmd_num input;
	sd_block *player;
	sd_block *vis;
	sd_block *list; /* the entity records of the parts that came */
	uint32_t len;
	uint32_t cap;
	uint8_t have[(PARTS + 7u) / 8u];
	uint32_t seg_at[PARTS];
	uint32_t seg_len[PARTS];
} sd_build;

struct kpnp_snapdec {
	kpnp_arena *arena;
	kpnp_snapdec_config cfg;
	bool failed;
	kpnp_snap_num highest;     /* the highest number of a part taken */
	const kpnp_rec_ctx *outer; /* the caller's context, during kpnp_snapdec_part */
	kpnp_rec_ctx ctx;          /* the reader's: the caller's classes and baselines, the decoder's base */
	sd_snap *slots;
	size_t slot_count;
	sd_build build;
	sd_chunk *cur;
	sd_chunk *free_chunks;
	size_t taken; /* bytes of chunks taken from the arena */
	kpnp_snapdec_stats stats;
	kpnp_wval start_row[KPNP_CLASS_MAX_FIELDS];
	kpnp_wval rec_row[KPNP_CLASS_MAX_FIELDS];
};

#define BLOCK_HEAD ((sizeof(sd_block) + UNIT - 1u) / UNIT * UNIT)
#define CHUNK_HEAD ((sizeof(sd_chunk) + CHUNK_ALIGN - 1u) / CHUNK_ALIGN * CHUNK_ALIGN)

/* ---- the pool ---- */

/* The memory at off bytes past base, for a struct laid out there (aligned by the pool's rules). */
static void *place(uint8_t *base, size_t off)
{
	return base + off;
}

static uint8_t *block_data(sd_block *b)
{
	return (uint8_t *)b + BLOCK_HEAD;
}

static kpnp_span block_span(const sd_block *b)
{
	return kpnp_span_of((const uint8_t *)b + BLOCK_HEAD, b->len);
}

static sd_entry *entries_of(sd_block *b)
{
	return place(block_data(b), 0u);
}

/* A chunk none of whose blocks is held: used again from its start, at once when it is the current one. */
static void chunk_idle(kpnp_snapdec *d, sd_chunk *c)
{
	c->used = 0u;
	if (c != d->cur) {
		c->next_free = d->free_chunks;
		d->free_chunks = c;
	}
}

/* Gives up one hold of b (NULL: nothing). */
static void block_put(kpnp_snapdec *d, sd_block *b)
{
	if (b == NULL || --b->refs != 0u) {
		return;
	}
	if (b->cls.v != 0u) {
		d->stats.rows_live--;
	}
	d->stats.blocks_live--;
	if (--b->chunk->live == 0u) {
		chunk_idle(d, b->chunk);
	}
}

/* The first free chunk of need bytes or more, taken off the free list; NULL when there is none. */
static sd_chunk *chunk_reuse(kpnp_snapdec *d, size_t need)
{
	sd_chunk **at = &d->free_chunks;
	sd_chunk *c;

	while (*at != NULL && (*at)->size < need) {
		at = &(*at)->next_free;
	}
	c = *at;
	if (c != NULL) {
		*at = c->next_free;
		c->next_free = NULL;
	}
	return c;
}

/* A new chunk of at least need bytes after its head, its size a multiple of the configured one (so that chunks
   given back fit later blocks of similar size), within the budgets; NULL when there is no room. */
static sd_chunk *chunk_new(kpnp_snapdec *d, size_t need)
{
	size_t unit = d->cfg.chunk_bytes;
	size_t total;
	size_t size;
	void *p = NULL;
	sd_chunk *c;

	if (need > SIZE_MAX - CHUNK_HEAD - unit) {
		return NULL;
	}
	total = (need + CHUNK_HEAD + unit - 1u) / unit * unit;
	size = total - CHUNK_HEAD;
	if (d->cfg.budget != 0u && (total > d->cfg.budget || d->taken > d->cfg.budget - total)) {
		return NULL;
	}
	if (kpnp_arena_alloc(d->arena, total, CHUNK_ALIGN, &p) != KPNP_OK) {
		return NULL;
	}
	c = p;
	c->next_free = NULL;
	c->size = size;
	c->used = 0u;
	c->live = 0u;
	d->taken += total;
	d->stats.chunks++;
	d->stats.chunk_bytes += total;
	return c;
}

/* A block of len bytes, held once; NULL when the pool has no room. */
static sd_block *block_take(kpnp_snapdec *d, size_t len)
{
	sd_chunk *c = d->cur;
	sd_block *b;
	size_t need;

	if (len > UINT32_MAX || len > SIZE_MAX - BLOCK_HEAD - UNIT) {
		return NULL;
	}
	need = BLOCK_HEAD + (len + UNIT - 1u) / UNIT * UNIT;
	if (c == NULL || c->size - c->used < need) {
		c = chunk_reuse(d, need);
		if (c == NULL) {
			c = chunk_new(d, need);
		}
		if (c == NULL) {
			return NULL;
		}
		if (d->cur != NULL && d->cur->live == 0u) {
			d->cur->next_free = d->free_chunks;
			d->free_chunks = d->cur;
		}
		d->cur = c;
	}
	b = place((uint8_t *)c, CHUNK_HEAD + c->used);
	c->used += need;
	c->live++;
	memset(b, 0, sizeof *b);
	b->chunk = c;
	b->refs = 1u;
	b->len = (uint32_t)len;
	d->stats.blocks_live++;
	return b;
}

/* ---- held snapshots ---- */

static sd_snap *slot_of(const kpnp_snapdec *d, kpnp_snap_num n)
{
	size_t i;

	for (i = 0u; i < d->slot_count; i++) {
		if (d->slots[i].used && d->slots[i].num.v == n.v) {
			return &d->slots[i];
		}
	}
	return NULL;
}

/* A slot no snapshot holds; there is always one when the window has been released (history + 2 slots). */
static sd_snap *slot_free(kpnp_snapdec *d)
{
	size_t i;

	for (i = 0u; i < d->slot_count; i++) {
		if (!d->slots[i].used) {
			return &d->slots[i];
		}
	}
	return NULL;
}

static size_t held_count(const kpnp_snapdec *d)
{
	size_t i;
	size_t n = 0u;

	for (i = 0u; i < d->slot_count; i++) {
		n += d->slots[i].used ? 1u : 0u;
	}
	return n;
}

static void slot_release(kpnp_snapdec *d, sd_snap *s)
{
	const sd_entry *en = entries_of(s->list);
	size_t i;

	for (i = 0u; i < s->count; i++) {
		block_put(d, en[i].row);
	}
	block_put(d, s->list);
	block_put(d, s->vis);
	memset(s, 0, sizeof *s);
}

/* 8.3: a held snapshot goes once a part numbered more than "history" above it has been taken; the base of the
   parts being built stays until they are complete or given up. */
static void release_window(kpnp_snapdec *d)
{
	const sd_snap *pinned = d->build.state == BUILD_PARTS ? d->build.base : NULL;
	size_t i;

	for (i = 0u; i < d->slot_count; i++) {
		sd_snap *s = &d->slots[i];

		if (s->used && s != pinned && d->highest.v - s->num.v > d->cfg.history) {
			slot_release(d, s);
		}
	}
}

/* The entry of entity e in held snapshot s, or NULL. */
static const sd_entry *entry_find(const sd_snap *s, kpnp_entity e)
{
	const sd_entry *en = entries_of(s->list);
	size_t lo = 0u;
	size_t hi = s->count;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2u;

		if (en[mid].e.v == e.v) {
			return &en[mid];
		}
		if (en[mid].e.v < e.v) {
			lo = mid + 1u;
		} else {
			hi = mid;
		}
	}
	return NULL;
}

/* ---- the reader's context ---- */

static const kpnp_class *sd_class_of(void *user, kpnp_class_id id)
{
	const kpnp_snapdec *d = user;

	return d->outer->class_of(d->outer->user, id);
}

/* 8.2: the base's row of entity e, unpacked; a baseline from the caller's context. KPNP_EMPTY only when the base
   does not hold e (the reader makes that the peer's error); a row of the decoder's own that it cannot read back is
   this side's fault. */
static kpnp_result sd_start_of(void *user, uint32_t start, kpnp_entity e, kpnp_class_id want, kpnp_class_id *cls,
                               const kpnp_wval **row)
{
	kpnp_snapdec *d = user;
	const sd_entry *en;
	const kpnp_class *c;

	if (start == KPNP_START_BASELINE) {
		return d->outer->start_of(d->outer->user, start, e, want, cls, row);
	}
	if (start != KPNP_START_BASE || d->build.base == NULL) {
		return KPNP_EMPTY;
	}
	en = entry_find(d->build.base, e);
	if (en == NULL) {
		return KPNP_EMPTY;
	}
	c = sd_class_of(d, en->row->cls);
	if (c == NULL || kpnp_rowpack_unpack(c, block_span(en->row), d->start_row) != KPNP_OK) {
		return KPNP_E_STATE;
	}
	*cls = en->row->cls;
	*row = d->start_row;
	return KPNP_OK;
}

/* ---- the parts being built ---- */

static bool part_has(const sd_build *b, uint32_t p)
{
	return (b->have[p / 8u] & (1u << (p % 8u))) != 0u;
}

/* Gives up the blocks of the parts being built and forgets them; the number and state are the caller's. */
static void build_clear(kpnp_snapdec *d)
{
	sd_build *b = &d->build;
	uint32_t i;

	for (i = 0u; b->list != NULL && i < b->len; i++) {
		block_put(d, entries_of(b->list)[i].row);
	}
	block_put(d, b->list);
	block_put(d, b->player);
	block_put(d, b->vis);
	memset(b, 0, sizeof *b);
	b->last = NONE;
}

/* The row of the record just read (d->rec_row), packed into a block of the pool. */
static kpnp_result row_keep(kpnp_snapdec *d, kpnp_class_id id, sd_block **out)
{
	const kpnp_class *c = sd_class_of(d, id);
	size_t len = 0u;
	size_t kept;
	sd_block *b;
	kpnp_result r = c != NULL ? kpnp_rowpack_size(c, d->rec_row, &len) : KPNP_E_RANGE;

	if (r != KPNP_OK) {
		return r;
	}
	b = block_take(d, len);
	if (b == NULL) {
		return KPNP_E_NOMEM;
	}
	kpnp_rowpack_write(c, d->rec_row, kpnp_mspan_of(block_data(b), len));
	kept = kpnp_rowpack_kept_out(c);
	b->cls = id;
	b->event = kept != KPNP_ROWPACK_NONE ? d->rec_row[kept].v : 0u;
	d->stats.rows_live++;
	d->stats.rows_made++;
	*out = b;
	return KPNP_OK;
}

/* Appends en to the records of the parts being built, the list growing by doubling. */
static kpnp_result list_push(kpnp_snapdec *d, sd_entry en)
{
	sd_build *b = &d->build;

	if (b->len == b->cap) {
		uint32_t cap = b->cap == 0u ? LIST_FIRST : b->cap * 2u;
		sd_block *grown = b->cap <= UINT32_MAX / 2u ? block_take(d, (size_t)cap * sizeof(sd_entry)) : NULL;

		if (grown == NULL) {
			return KPNP_E_NOMEM;
		}
		if (b->list != NULL) {
			memcpy(block_data(grown), block_data(b->list), (size_t)b->len * sizeof(sd_entry));
		}
		block_put(d, b->list);
		b->list = grown;
		b->cap = cap;
	}
	entries_of(b->list)[b->len++] = en;
	return KPNP_OK;
}

static void rec_init(kpnp_record *rec)
{
	memset(rec, 0, sizeof *rec);
	rec->size = (uint32_t)sizeof *rec;
}

/* An entity record just read: a removal, or its row. */
static kpnp_result record_keep(kpnp_snapdec *d, const kpnp_record *rec)
{
	sd_entry en;
	kpnp_result r = KPNP_OK;

	en.e = rec->entity;
	en.fresh = 1u;
	en.row = NULL;
	if (!kpnp_bits_test(&rec->head, KPNP_REC_BIT_REMOVE)) {
		r = row_keep(d, rec->class_id, &en.row);
	}
	if (r == KPNP_OK) {
		r = list_push(d, en);
	}
	if (r != KPNP_OK) {
		block_put(d, en.row);
	}
	return r;
}

/* 8.1: part 0's input, player record and "vis". */
static kpnp_result part_zero(kpnp_snapdec *d, kpnp_body_iter *it, kpnp_snap_head *h)
{
	sd_build *b = &d->build;
	kpnp_record rec;
	kpnp_result r;

	rec_init(&rec);
	r = kpnp_snap_player(it, &d->ctx, h, &rec, d->rec_row);
	if (r == KPNP_OK) {
		r = row_keep(d, rec.class_id, &b->player);
	}
	if (r == KPNP_OK && h->vis.n > 0u) {
		b->vis = block_take(d, h->vis.n);
		if (b->vis == NULL) {
			return KPNP_E_NOMEM;
		}
		memcpy(block_data(b->vis), h->vis.p, h->vis.n);
	}
	b->input = h->input;
	return r;
}

/* 8.1, 8.2: the records of part p. */
static kpnp_result part_records(kpnp_snapdec *d, kpnp_body_iter *it, kpnp_snap_head *h, uint32_t p)
{
	sd_build *b = &d->build;
	kpnp_result r = KPNP_OK;

	b->seg_at[p] = b->len;
	if (p == 0u) {
		r = part_zero(d, it, h);
	}
	while (r == KPNP_OK) {
		kpnp_record rec;

		rec_init(&rec);
		r = kpnp_snap_next(it, &d->ctx, &rec, d->rec_row);
		if (r == KPNP_OK) {
			r = record_keep(d, &rec);
		}
	}
	b->seg_len[p] = b->len - b->seg_at[p];
	return r == KPNP_EMPTY ? KPNP_OK : r;
}

/* 8.4: the entity numbers of part p lie above those of every earlier part that came and below those of every
   later one. */
static bool part_in_order(const sd_build *b, uint32_t p)
{
	const sd_entry *en = b->list != NULL ? entries_of(b->list) : NULL;
	uint32_t lo;
	uint32_t hi;
	uint32_t q;

	if (b->seg_len[p] == 0u || en == NULL) {
		return true;
	}
	lo = en[b->seg_at[p]].e.v;
	hi = en[b->seg_at[p] + b->seg_len[p] - 1u].e.v;
	for (q = 0u; q <= b->top; q++) {
		if (q == p || !part_has(b, q) || b->seg_len[q] == 0u) {
			continue;
		}
		if ((q < p && en[b->seg_at[q] + b->seg_len[q] - 1u].e.v >= lo) || (q > p && hi >= en[b->seg_at[q]].e.v)) {
			return false;
		}
	}
	return true;
}

/* ---- a snapshot made complete ---- */

/* The next record of the parts being built, part by part; NULL after the last. */
static const sd_entry *record_next(const sd_build *b, uint32_t *part, uint32_t *k)
{
	while (*part <= b->last) {
		if (*k < b->seg_len[*part]) {
			return &entries_of(b->list)[b->seg_at[*part] + (*k)++];
		}
		(*part)++;
		*k = 0u;
	}
	return NULL;
}

/* 8.3: the entries of the snapshot made from the parts and the base: written to out (NULL: counted only, and no
   row taken). A record replaces the base's entry (a removal drops it); an entity without one shares the base's row. */
static size_t merge(kpnp_snapdec *d, sd_entry *out)
{
	const sd_build *b = &d->build;
	const sd_snap *base = b->base;
	const sd_entry *be = base != NULL ? entries_of(base->list) : NULL;
	size_t bn = be != NULL ? base->count : 0u;
	size_t bi = 1u;
	size_t n = 1u;
	uint32_t part = 0u;
	uint32_t k = 0u;
	const sd_entry *r = b->list != NULL ? record_next(b, &part, &k) : NULL;

	while (bi < bn || r != NULL) {
		if (r == NULL || (bi < bn && be[bi].e.v < r->e.v)) {
			if (out != NULL) {
				out[n] = be[bi];
				out[n].fresh = 0u;
				out[n].row->refs++;
				d->stats.rows_shared++;
			}
			n++;
			bi++;
			continue;
		}
		bi += bi < bn && be[bi].e.v == r->e.v ? 1u : 0u;
		if (r->row != NULL) {
			if (out != NULL) {
				out[n] = *r;
			}
			n++;
		}
		r = record_next(b, &part, &k);
	}
	return n;
}

/* 8.1: a held snapshot's area bits: its own, or else its base's, or else every area. */
static void snap_vis(kpnp_snapdec *d, sd_snap *s)
{
	sd_build *b = &d->build;

	if (b->vis != NULL) {
		s->vis = b->vis;
		b->vis = NULL;
	} else if (b->base != NULL) {
		s->vis = b->base->vis;
		s->vis_all = b->base->vis_all;
		if (s->vis != NULL) {
			s->vis->refs++;
		}
	} else {
		s->vis_all = true;
	}
}

/* 8.4: every part has come: the snapshot is made and held, and the parts being built give their rows to it. */
static kpnp_result snap_complete(kpnp_snapdec *d)
{
	sd_build *b = &d->build;
	size_t n = merge(d, NULL);
	sd_block *list;
	sd_entry *en;
	sd_snap *s;

	release_window(d);
	s = slot_free(d);
	list = s != NULL && n <= SIZE_MAX / sizeof(sd_entry) ? block_take(d, n * sizeof(sd_entry)) : NULL;
	if (list == NULL) {
		return KPNP_E_NOMEM;
	}
	en = entries_of(list);
	en[0].e = kpnp_entity_of(0u);
	en[0].fresh = 1u;
	en[0].row = b->player;
	(void)merge(d, en);
	s->used = true;
	s->num = b->num;
	s->base = b->base_num;
	s->tick = b->tick;
	s->input = b->input;
	s->list = list;
	s->count = n;
	snap_vis(d, s);
	b->player = NULL;
	b->len = 0u; /* the rows are the snapshot's now */
	block_put(d, b->list);
	b->list = NULL;
	b->cap = 0u;
	b->base = NULL;
	b->state = BUILD_DONE;
	return KPNP_OK;
}

/* ---- one SNAP ---- */

static kpnp_result refuse(kpnp_snapdec *d, kpnp_snapdec_out *out, uint32_t diag)
{
	d->failed = true;
	out->diag = diag;
	return KPNP_E_PROTOCOL;
}

/* Discarded without error: KPNP_EMPTY stops the reading, and the caller returns KPNP_OK. */
static kpnp_result discard(kpnp_snapdec_out *out, uint32_t diag)
{
	out->diag = diag;
	return KPNP_EMPTY;
}

/* 8.3: no room for the snapshot of the parts being built: given up as if lost, and its later parts discarded. Only
   one with no base, when nothing is held, is a fault. */
static kpnp_result no_room(kpnp_snapdec *d, kpnp_snapdec_out *out)
{
	bool fatal = d->build.base_num.v == 0u && held_count(d) == 0u;

	build_clear(d);
	d->build.num = d->highest;
	d->build.state = BUILD_DROPPED;
	release_window(d);
	out->diag = KPNP_DIAG_SNAP_NO_ROOM;
	if (fatal) {
		d->failed = true;
		return KPNP_E_CANNOT_HOLD;
	}
	return KPNP_OK;
}

/* 6.5, 8.1, 8.4: the level, the number and the base; a SNAP discarded by one of them is read no further. */
static kpnp_result read_ident(kpnp_snapdec *d, kpnp_span body, kpnp_snapdec_out *out, sd_snap **base)
{
	kpnp_level_serial level;
	kpnp_span rest;
	kpnp_snap_num num;
	kpnp_snap_num back;

	*base = NULL;
	if (kpnp_serial_body_read(body, &level, &rest) != KPNP_OK) {
		return refuse(d, out, KPNP_DIAG_SNAP_BAD);
	}
	if (level.v != d->cfg.level.v) {
		return discard(out, KPNP_DIAG_STALE_LEVEL);
	}
	if (kpnp_snap_base(body, &num, &back) != KPNP_OK) {
		return refuse(d, out, KPNP_DIAG_SNAP_BAD);
	}
	out->number = num;
	if (num.v < d->highest.v || (num.v == d->highest.v && d->build.state == BUILD_DROPPED)) {
		return discard(out, KPNP_DIAG_SNAP_DROPPED);
	}
	if (back.v == 0u) {
		return KPNP_OK;
	}
	*base = back.v < num.v ? slot_of(d, kpnp_snap_num_of(num.v - back.v)) : NULL;
	return *base != NULL ? KPNP_OK : discard(out, KPNP_DIAG_SNAP_NO_BASE);
}

/* 8.1, 8.4: the tick and part, then the part judged against those of its snapshot that came before; a part of a
   higher number begins a snapshot and gives up the parts being built. */
static kpnp_result part_join(kpnp_snapdec *d, const kpnp_snap_head *h, sd_snap *base, kpnp_snapdec_out *out)
{
	sd_build *b = &d->build;
	uint32_t p = (uint32_t)(h->pf >> 1);
	bool last = (h->pf & 1u) != 0u;
	uint64_t base_num = base != NULL ? base->num.v : 0u;

	if (h->number.v > d->highest.v) {
		out->gave_up = b->state == BUILD_PARTS;
		build_clear(d);
		b->state = BUILD_PARTS;
		b->num = h->number;
		b->base_num = kpnp_snap_num_of(base_num);
		b->base = base;
		b->tick = h->tick;
		d->highest = h->number;
		release_window(d); /* before its records take room; its base is pinned */
		return KPNP_OK;
	}
	if (b->state != BUILD_PARTS || b->base_num.v != base_num || b->tick.v != h->tick.v || part_has(b, p) ||
	    (b->last != NONE && (last || p > b->last)) || (last && b->got > 0u && b->top > p)) {
		return refuse(d, out, KPNP_DIAG_SNAP_PARTS);
	}
	return KPNP_OK;
}

/* 8.4: part p has come whole: its order against the others, and the snapshot complete when every part has. */
static kpnp_result part_mark(kpnp_snapdec *d, uint32_t p, bool last, kpnp_snapdec_out *out)
{
	sd_build *b = &d->build;

	if (!part_in_order(b, p)) {
		return refuse(d, out, KPNP_DIAG_SNAP_PARTS);
	}
	b->have[p / 8u] = (uint8_t)(b->have[p / 8u] | (1u << (p % 8u)));
	b->top = b->got == 0u || p > b->top ? p : b->top;
	b->got++;
	if (last) {
		b->last = p;
	}
	if (b->last == NONE || b->got != b->last + 1u) {
		return KPNP_OK;
	}
	out->complete = true;
	return snap_complete(d);
}

/* 6.2: the results of the reader that say the peer's bytes are wrong; any other is this side's fault. */
static bool from_peer(kpnp_result r)
{
	return r == KPNP_E_SHORT || r == KPNP_E_MALFORMED || r == KPNP_E_RANGE || r == KPNP_E_TRAILING ||
	       r == KPNP_E_LIMIT;
}

/* A SNAP whose base is held (or that has none): its head, its records, and what it completes. */
static kpnp_result part_take(kpnp_snapdec *d, kpnp_span body, sd_snap *base, kpnp_snapdec_out *out)
{
	kpnp_body_iter it;
	kpnp_snap_head h;
	uint32_t p;
	kpnp_result r;

	memset(&it, 0, sizeof it);
	memset(&h, 0, sizeof h);
	it.size = (uint32_t)sizeof it;
	h.size = (uint32_t)sizeof h;
	r = kpnp_snap_begin(&it, &h, body, d->cfg.max_parts);
	if (r != KPNP_OK) {
		/* number 0 was refused before: KPNP_E_RANGE is a part at or above max_parts */
		return refuse(d, out, r == KPNP_E_RANGE ? KPNP_DIAG_SNAP_PARTS : KPNP_DIAG_SNAP_BAD);
	}
	r = part_join(d, &h, base, out);
	if (r != KPNP_OK) {
		return r;
	}
	p = (uint32_t)(h.pf >> 1);
	r = part_records(d, &it, &h, p);
	if (r == KPNP_OK) {
		r = part_mark(d, p, (h.pf & 1u) != 0u, out);
	}
	if (r == KPNP_E_NOMEM) {
		out->complete = false;
		return no_room(d, out);
	}
	if (from_peer(r)) {
		return refuse(d, out, KPNP_DIAG_SNAP_BAD);
	}
	if (r != KPNP_OK) {
		d->failed = true;
		return r;
	}
	release_window(d);
	return KPNP_OK;
}

kpnp_result kpnp_snapdec_part(kpnp_snapdec *d, const kpnp_rec_ctx *ctx, kpnp_span body, kpnp_snapdec_out *out)
{
	sd_snap *base = NULL;
	kpnp_result r;

	if (d == NULL || ctx == NULL || out == NULL || !kpnp_span_valid(body) || kpnp_args_rec_ctx(ctx) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	memset(out, 0, sizeof *out);
	if (d->failed) {
		return KPNP_E_STATE;
	}
	r = read_ident(d, body, out, &base);
	if (r == KPNP_OK) {
		d->outer = ctx;
		d->ctx.input_class = ctx->input_class;
		r = part_take(d, body, base, out);
		d->outer = NULL;
	}
	return r == KPNP_EMPTY ? KPNP_OK : r;
}

/* ---- making and reading ---- */

static bool config_ok(const kpnp_snapdec_config *cfg)
{
	return cfg->level.v != 0u && cfg->max_entities >= 1u && cfg->max_entities <= KPNP_CLIENT_LIMIT_MAX &&
	       cfg->history >= 1u && cfg->history <= KPNP_HISTORY_MAX && cfg->max_parts >= 1u &&
	       cfg->max_parts <= KPNP_MAX_PARTS_MAX && (cfg->chunk_bytes == 0u || cfg->chunk_bytes >= CHUNK_MIN);
}

size_t kpnp_snapdec_fixed_need(uint32_t history)
{
	size_t self = sizeof(kpnp_snapdec) + _Alignof(kpnp_snapdec) - 1u;
	size_t slots = kpnp_size_mul((size_t)history + 2u, sizeof(sd_snap));

	return kpnp_size_add(self, kpnp_size_add(slots, _Alignof(sd_snap) - 1u));
}

kpnp_result kpnp_snapdec_create(kpnp_arena *a, const kpnp_snapdec_config *cfg, kpnp_snapdec **out)
{
	kpnp_arena_mark mark;
	kpnp_snapdec *d;
	void *p = NULL;
	kpnp_result r;

	if (a == NULL || cfg == NULL || out == NULL || !config_ok(cfg)) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	mark = kpnp_arena_mark_now(a);
	r = kpnp_arena_alloc(a, sizeof *d, _Alignof(kpnp_snapdec), &p);
	if (r != KPNP_OK) {
		return r;
	}
	d = p;
	r = kpnp_arena_alloc_array(a, (size_t)cfg->history + 2u, sizeof(sd_snap), _Alignof(sd_snap), &p);
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(a, mark);
		return r;
	}
	d->arena = a;
	d->cfg = *cfg;
	if (d->cfg.chunk_bytes == 0u) {
		d->cfg.chunk_bytes = KPNP_SNAPDEC_CHUNK;
	}
	d->slots = p;
	d->slot_count = (size_t)cfg->history + 2u;
	d->build.last = NONE;
	d->ctx.size = (uint32_t)sizeof d->ctx;
	d->ctx.max_entities = cfg->max_entities;
	d->ctx.user = d;
	d->ctx.class_of = sd_class_of;
	d->ctx.start_of = sd_start_of;
	*out = d;
	return KPNP_OK;
}

bool kpnp_snapdec_newest(const kpnp_snapdec *d, kpnp_snap_num *out)
{
	bool found = false;
	size_t i;

	for (i = 0u; d != NULL && out != NULL && i < d->slot_count; i++) {
		if (d->slots[i].used && (!found || d->slots[i].num.v > out->v)) {
			*out = d->slots[i].num;
			found = true;
		}
	}
	return found;
}

kpnp_result kpnp_snapdec_get(const kpnp_snapdec *d, kpnp_snap_num n, kpnp_snapdec_snap *out)
{
	const sd_snap *s;

	if (d == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	s = slot_of(d, n);
	if (s == NULL) {
		return KPNP_EMPTY;
	}
	memset(out, 0, sizeof *out);
	out->number = s->num;
	out->base = s->base;
	out->tick = s->tick;
	out->input = s->input;
	out->vis = s->vis != NULL ? block_span(s->vis) : kpnp_span_of(NULL, 0u);
	out->vis_all = s->vis_all;
	out->count = s->count - 1u;
	out->entries = entries_of(s->list);
	return KPNP_OK;
}

kpnp_result kpnp_snapdec_row_at(const kpnp_snapdec_snap *s, size_t i, kpnp_snapdec_row *out)
{
	const sd_entry *en;

	if (s == NULL || out == NULL || s->entries == NULL || i > s->count) {
		return KPNP_E_INVALID;
	}
	en = &s->entries[i];
	out->entity = en->e;
	out->cls = en->row->cls;
	out->packed = block_span(en->row);
	out->event = en->fresh != 0u ? en->row->event : 0u;
	return KPNP_OK;
}

void kpnp_snapdec_stats_get(const kpnp_snapdec *d, kpnp_snapdec_stats *out)
{
	if (d == NULL || out == NULL) {
		return;
	}
	*out = d->stats;
	out->snaps_held = held_count(d);
}
