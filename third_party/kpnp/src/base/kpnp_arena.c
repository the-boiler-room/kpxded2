/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The arena (interface header kpnp/arena.h). Memory comes only from the caller's first block and the chunks of the
   caller's source; this file calls no allocator.

   A chunk taken from the source starts with a record of three words: the chunk before it, its own length and the
   bytes handed out in the chunks before it. The record is read and written with memcpy, so a chunk needs no
   alignment. The first block, which is the caller's and is never given back, has no record: it ends the chain.

   Marks. A point of the arena has a position: the lengths of the chunks before its chunk, plus its offset in its
   chunk. Positions grow strictly along the chain (a taken chunk's first block starts after its record), and a
   point below the present one keeps its position for as long as no rewind goes below it. gen counts the rewinds
   (a reset is a rewind to position 0). For each rewind the arena keeps (its number, its position) while no later
   rewind went to that position or below: the kept positions rise with the numbers. A mark taken when gen was g
   at position q is valid while no rewind numbered above g went below q, that is while the last kept rewind below
   q is numbered g or less. When KPNP_ARENA_CUTS are kept, the two lowest are merged into one with the lower
   position and the higher number, which only refuses more. */

#include "kpnp/arena.h"

#include <string.h>

#define ALIGN_MAX 16u

typedef struct chunk_record {
	uint8_t *prev;
	size_t len;
	size_t used_before;
} chunk_record;

#define RECORD_BYTES sizeof(chunk_record)

static void record_read(const uint8_t *base, chunk_record *rec)
{
	memcpy(rec, base, sizeof *rec);
}

static void record_write(uint8_t *base, const chunk_record *rec)
{
	memcpy(base, rec, sizeof *rec);
}

static bool align_ok(size_t align)
{
	return align != 0u && align <= ALIGN_MAX && (align & (align - 1u)) == 0u;
}

/* Where the first byte of a block can go in the chunk: after the record in a taken chunk, at the start in the
   first block. */
static size_t chunk_floor(const kpnp_arena *a, const uint8_t *chunk)
{
	return chunk == a->rsv_first_base ? 0u : RECORD_BYTES;
}

static bool arena_ready(const kpnp_arena *a)
{
	return a != NULL && a->rsv_ready != 0u;
}

/* The sizes of a, cfg and the source, then the configuration itself, pads included. */
static kpnp_result check_config(const kpnp_arena *a, const kpnp_arena_config *cfg)
{
	kpnp_result r = kpnp_check_size(a->size, sizeof(kpnp_arena), sizeof(kpnp_arena));

	if (r == KPNP_OK) {
		r = kpnp_check_size(cfg->size, sizeof(kpnp_arena_config), sizeof(kpnp_arena_config));
	}
	if (r == KPNP_OK && cfg->source != NULL) {
		r = kpnp_check_size(cfg->source->size, sizeof(kpnp_chunk_source), sizeof(kpnp_chunk_source));
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (cfg->pad != 0u || (cfg->first.p == NULL && cfg->first.n != 0u)) {
		return KPNP_E_INVALID;
	}
	if (cfg->source != NULL) {
		const kpnp_chunk_source *src = cfg->source;

		if (src->pad != 0u || src->take == NULL || src->give_back == NULL || cfg->first.n > cfg->budget) {
			return KPNP_E_INVALID;
		}
	}
	return KPNP_OK;
}

/* 7.1 */
kpnp_result kpnp_arena_init(kpnp_arena *a, const kpnp_arena_config *cfg)
{
	kpnp_result r;

	if (a == NULL || cfg == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_config(a, cfg);
	if (r != KPNP_OK) {
		return r;
	}
	memset(a, 0, sizeof *a);
	a->size = (uint32_t)sizeof *a;
	if (cfg->source != NULL) {
		a->rsv_ctx = cfg->source->ctx;
		a->rsv_take = cfg->source->take;
		a->rsv_give_back = cfg->source->give_back;
		a->rsv_budget = cfg->budget;
		a->rsv_chunk_bytes = cfg->chunk_bytes;
	}
	a->rsv_held = cfg->first.n;
	a->rsv_first_base = cfg->first.p;
	a->rsv_first_len = cfg->first.n;
	a->rsv_cur_base = cfg->first.p;
	a->rsv_cur_len = cfg->first.n;
	a->rsv_ready = 1u;
	return KPNP_OK;
}

/* Bytes handed out so far, padding included. */
static size_t used_now(const kpnp_arena *a)
{
	return a->rsv_used_before + (a->rsv_cur_off - chunk_floor(a, a->rsv_cur_base));
}

/* Puts the block in the current chunk when it fits there. */
static bool place(kpnp_arena *a, size_t bytes, size_t align, void **out)
{
	uint8_t *start;
	size_t left;
	size_t pad;
	size_t off_align;

	if (a->rsv_cur_base == NULL) {
		return false;
	}
	start = a->rsv_cur_base + a->rsv_cur_off;
	left = a->rsv_cur_len - a->rsv_cur_off;
	off_align = (uintptr_t)start & (align - 1u);
	pad = off_align == 0u ? 0u : align - off_align;
	if (pad > left || bytes > left - pad) {
		return false;
	}
	memset(start + pad, 0, bytes);
	a->rsv_cur_off += pad + bytes;
	*out = start + pad;
	return true;
}

/* The size to ask the source for a block: the record, the worst-case padding and the bytes; false when that
   passes the budget. */
static bool chunk_request(const kpnp_arena *a, size_t bytes, size_t align, size_t *want)
{
	size_t need;
	size_t room = a->rsv_budget - a->rsv_held;

	if (bytes > SIZE_MAX - RECORD_BYTES - (align - 1u)) {
		return false;
	}
	need = RECORD_BYTES + (align - 1u) + bytes;
	if (need > room) {
		return false;
	}
	*want = a->rsv_chunk_bytes > need && a->rsv_chunk_bytes <= room ? a->rsv_chunk_bytes : need;
	return true;
}

/* Takes a chunk that holds the block and makes it the current one. */
static bool grow(kpnp_arena *a, size_t bytes, size_t align)
{
	size_t want;
	kpnp_mspan span;
	chunk_record rec;

	if (a->rsv_take == NULL || !chunk_request(a, bytes, align, &want)) {
		return false;
	}
	span = a->rsv_take(a->rsv_ctx, want);
	if (span.p == NULL || span.n == 0u) {
		return false;
	}
	if (span.n < want || span.n > a->rsv_budget - a->rsv_held) {
		a->rsv_give_back(a->rsv_ctx, span);
		return false;
	}
	rec.prev = a->rsv_cur_base;
	rec.len = span.n;
	rec.used_before = used_now(a);
	record_write(span.p, &rec);
	a->rsv_held += span.n;
	a->rsv_used_before = rec.used_before;
	a->rsv_cur_base = span.p;
	a->rsv_cur_len = span.n;
	a->rsv_cur_off = RECORD_BYTES;
	return true;
}

/* A block from the current chunk, or from a new one. */
kpnp_result kpnp_arena_alloc(kpnp_arena *a, size_t bytes, size_t align, void **out)
{
	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (a == NULL || bytes == 0u || !align_ok(align)) {
		return KPNP_E_INVALID;
	}
	if (!arena_ready(a)) {
		return KPNP_E_STATE;
	}
	if (place(a, bytes, align, out) || (grow(a, bytes, align) && place(a, bytes, align, out))) {
		return KPNP_OK;
	}
	return KPNP_E_NOMEM;
}

/* A product past the largest size_t asks for SIZE_MAX bytes, which never fits. */
kpnp_result kpnp_arena_alloc_array(kpnp_arena *a, size_t count, size_t elem, size_t align, void **out)
{
	size_t bytes = elem != 0u && count > SIZE_MAX / elem ? SIZE_MAX : count * elem;

	return kpnp_arena_alloc(a, bytes, align, out);
}

/* The present point. */
kpnp_arena_mark kpnp_arena_mark_now(const kpnp_arena *a)
{
	kpnp_arena_mark m;

	m.gen = UINT64_MAX;
	m.chunk = NULL;
	m.used = 0u;
	if (arena_ready(a)) {
		m.gen = a->rsv_gen;
		m.chunk = a->rsv_cur_base;
		m.used = a->rsv_cur_off;
	}
	return m;
}

/* What the chain says about one chunk. */
typedef struct chunk_info {
	uint8_t *prev;
	size_t len;
	size_t used_before;
	size_t held_before; /* the lengths of the chunks before it: its position starts here */
} chunk_info;

static void describe(const kpnp_arena *a, const uint8_t *chunk, chunk_info *info)
{
	chunk_record rec;

	if (chunk == a->rsv_first_base) {
		info->prev = NULL;
		info->len = a->rsv_first_len;
		info->used_before = 0u;
		return;
	}
	record_read(chunk, &rec);
	info->prev = rec.prev;
	info->len = rec.len;
	info->used_before = rec.used_before;
}

/* Finds the chunk that starts at target in the chain from the current one back to the first block. */
static bool find_chunk(const kpnp_arena *a, const uint8_t *target, chunk_info *info)
{
	const uint8_t *p = a->rsv_cur_base;
	size_t from_here = a->rsv_held; /* the lengths of p and of the chunks after it */

	describe(a, p, info);
	while (p != target) {
		if (p == a->rsv_first_base) {
			return false;
		}
		from_here -= info->len;
		p = info->prev;
		describe(a, p, info);
	}
	info->held_before = from_here - info->len;
	return true;
}

/* The number of the last kept rewind below position pos; 0 when there is none. */
static uint64_t last_cut_below(const kpnp_arena *a, size_t pos)
{
	uint64_t gen = 0u;
	size_t cuts = (size_t)a->rsv_cuts;
	size_t i;

	for (i = 0; i < cuts && a->rsv_cut_pos[i] < pos; i++) {
		gen = a->rsv_cut_gen[i];
	}
	return gen;
}

/* Keeps a rewind to position pos: the kept ones at pos or above are dropped, and the two lowest are merged when
   there is no room. gen counts in 64 bits, which no number of rewinds reaches. */
static void keep_cut(kpnp_arena *a, size_t pos)
{
	size_t cuts = (size_t)a->rsv_cuts;
	size_t i;

	a->rsv_gen++;
	while (cuts > 0u && a->rsv_cut_pos[cuts - 1u] >= pos) {
		cuts--;
	}
	if (cuts == KPNP_ARENA_CUTS) {
		a->rsv_cut_gen[0] = a->rsv_cut_gen[1];
		for (i = 1; i + 1u < KPNP_ARENA_CUTS; i++) {
			a->rsv_cut_gen[i] = a->rsv_cut_gen[i + 1u];
			a->rsv_cut_pos[i] = a->rsv_cut_pos[i + 1u];
		}
		cuts--;
	}
	a->rsv_cut_gen[cuts] = a->rsv_gen;
	a->rsv_cut_pos[cuts] = pos;
	a->rsv_cuts = (uint64_t)cuts + 1u;
}

/* Whether the mark is valid by the rule of kpnp_arena_rewind; info then describes its chunk. */
static bool mark_valid(const kpnp_arena *a, kpnp_arena_mark m, chunk_info *info)
{
	const uint8_t *chunk = m.chunk;

	if (m.gen > a->rsv_gen || !find_chunk(a, chunk, info)) {
		return false;
	}
	if (m.used < chunk_floor(a, chunk) || m.used > info->len || (chunk == a->rsv_cur_base && m.used > a->rsv_cur_off)) {
		return false;
	}
	return last_cut_below(a, info->held_before + m.used) <= m.gen;
}

/* Gives back the current chunk and makes the one before it current. */
static void pop_chunk(kpnp_arena *a)
{
	chunk_record rec;

	record_read(a->rsv_cur_base, &rec);
	a->rsv_give_back(a->rsv_ctx, kpnp_mspan_of(a->rsv_cur_base, rec.len));
	a->rsv_held -= rec.len;
	a->rsv_cur_base = rec.prev;
}

/* Back to offset off of the chunk that info describes, which is in the chain. */
static void rewind_to(kpnp_arena *a, const uint8_t *chunk, size_t off, const chunk_info *info)
{
	while (a->rsv_cur_base != chunk) {
		pop_chunk(a);
	}
	a->rsv_cur_len = info->len;
	a->rsv_used_before = info->used_before;
	a->rsv_cur_off = off;
	keep_cut(a, info->held_before + off);
}

/* 7.1 */
kpnp_result kpnp_arena_rewind(kpnp_arena *a, kpnp_arena_mark m)
{
	chunk_info info;

	if (a == NULL) {
		return KPNP_E_INVALID;
	}
	if (!arena_ready(a)) {
		return KPNP_E_STATE;
	}
	if (!mark_valid(a, m, &info)) {
		return KPNP_E_INVALID;
	}
	rewind_to(a, m.chunk, m.used, &info);
	return KPNP_OK;
}

/* 7.1 */
void kpnp_arena_reset(kpnp_arena *a)
{
	chunk_info info;

	if (!arena_ready(a)) {
		return;
	}
	describe(a, a->rsv_first_base, &info);
	info.held_before = 0u;
	rewind_to(a, a->rsv_first_base, 0u, &info);
}

/* 7.1 */
void kpnp_arena_release(kpnp_arena *a)
{
	if (arena_ready(a)) {
		kpnp_arena_reset(a);
		a->rsv_ready = 0u;
	}
}

/* Bytes handed out. */
size_t kpnp_arena_used(const kpnp_arena *a)
{
	return arena_ready(a) ? used_now(a) : 0u;
}

/* Bytes of chunks held. */
size_t kpnp_arena_held(const kpnp_arena *a)
{
	return arena_ready(a) ? a->rsv_held : 0u;
}
