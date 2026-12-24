/* SPDX-License-Identifier: MIT */
/*
 * Copyright (c) 2026 the libkpnp authors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef KPNP_ARENA_H
#define KPNP_ARENA_H

/* The arena: the one place the library's own memory comes from. An arena hands out zeroed blocks from chunks and
   frees them all at once (reset), or back to a mark (rewind). Chunks come from a source the caller supplies, up
   to a budget; with no source the arena is fixed over one block the caller gives. The library never calls an
   allocator itself. */

#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where an arena gets more chunks. Set up by an endpoint over the caller's allocator; the lower levels never see
   it. Set size to sizeof(kpnp_chunk_source) and pad to zero. */
typedef struct kpnp_chunk_source {
	uint32_t size;
	uint32_t pad;
	void *ctx;
	/* A chunk of at least min_bytes, or an empty span when there is none. A chunk larger than asked counts in
	   full against the arena's budget. The arena writes its bookkeeping into the first bytes of a chunk, reading
	   and writing it as bytes, so the chunk needs no particular alignment; blocks handed out are aligned by
	   address. */
	kpnp_mspan (*take)(void *ctx, size_t min_bytes);
	/* Exactly a span that take returned, once. */
	void (*give_back)(void *ctx, kpnp_mspan chunk);
} kpnp_chunk_source;

/* Set size to sizeof(kpnp_arena_config) and pad to zero. */
typedef struct kpnp_arena_config {
	uint32_t size;
	uint32_t pad;
	size_t budget;                    /* most bytes of chunks held at once, the first included; used only with a source */
	size_t chunk_bytes;               /* usual size asked of the source; 0 asks for no more than a block needs */
	kpnp_mspan first;                 /* the caller's block, never given back; may be empty */
	const kpnp_chunk_source *source;  /* NULL: a fixed arena over first */
} kpnp_arena_config;

/* How many rewind points an arena remembers to judge a mark (kpnp_arena_rewind). */
#define KPNP_ARENA_CUTS 16u

/* The caller owns the storage and sets size to sizeof(kpnp_arena) before kpnp_arena_init. Every member after size is
   reserved, as its prefix rsv_ says: it is the library's own state, which a caller never reads or writes. A later
   version may add, remove or change reserved members; size tells the library which version the caller's storage
   is. */
typedef struct kpnp_arena {
	uint32_t size;
	uint32_t rsv_ready;
	uint64_t rsv_gen;
	uint64_t rsv_cuts;
	uint64_t rsv_cut_gen[KPNP_ARENA_CUTS];
	void *rsv_ctx;
	kpnp_mspan (*rsv_take)(void *ctx, size_t min_bytes);
	void (*rsv_give_back)(void *ctx, kpnp_mspan chunk);
	size_t rsv_budget;
	size_t rsv_chunk_bytes;
	size_t rsv_held;
	uint8_t *rsv_first_base;
	size_t rsv_first_len;
	uint8_t *rsv_cur_base;
	size_t rsv_cur_len;
	size_t rsv_cur_off;
	size_t rsv_used_before;
	size_t rsv_cut_pos[KPNP_ARENA_CUTS];
} kpnp_arena;

/* A point in an arena: the generation (how many rewinds and resets the arena had made when the mark was taken),
   the chunk that was current and the offset in it. A value type; the rule for its use is at kpnp_arena_rewind. */
typedef struct kpnp_arena_mark {
	uint64_t gen;
	const void *chunk;
	size_t used;
} kpnp_arena_mark;

/* 7.1: KPNP_E_INVALID for a NULL argument, a pad of cfg or the source that is not zero, a source without take or
   give_back, a first block that is a NULL pointer with a length, or a first block larger than the budget when
   there is a source; KPNP_E_STRUCT_SIZE for
   a size member of a, cfg or the source that the library does not accept. An arena that holds chunks must be
   released before it is initialised again. */
KPNP_API kpnp_result kpnp_arena_init(kpnp_arena *a, const kpnp_arena_config *cfg);

/* A zeroed block of bytes bytes whose address is a multiple of align. bytes must be at least 1 and align a power
   of two from 1 to 16, else KPNP_E_INVALID; KPNP_E_STATE for an arena that is not initialised; KPNP_E_NOMEM when
   the block does not fit (a fixed arena is full, the budget is reached, or the source has no chunk), and then
   the arena is as it was and still usable. *out is NULL on every result but KPNP_OK.
   Pass _Alignof of the type as align. */
KPNP_API kpnp_result kpnp_arena_alloc(kpnp_arena *a, size_t bytes, size_t align, void **out);

/* The same for count blocks of elem bytes, with the same results; a product that passes the largest size_t is
   KPNP_E_NOMEM (on an initialised arena). */
KPNP_API kpnp_result kpnp_arena_alloc_array(kpnp_arena *a, size_t count, size_t elem, size_t align, void **out);

/* The arena's present point. For an arena that is not initialised, a mark that every rewind refuses. */
KPNP_API kpnp_arena_mark kpnp_arena_mark_now(const kpnp_arena *a);

/* Back to a mark: drops every block handed out after it and gives back every chunk taken after it; the next
   block then starts where the first block handed out after the mark started.
   The rule: a mark stays valid until the arena is rewound to a point before it, or reset (a reset is a rewind to
   the start). Rewinding to a mark, or to a point after it, keeps it valid, so marks nest: an inner mark may be
   rewound to many times, and then an outer one. A mark is no longer valid once a rewind or reset has gone past
   it, even when the arena has since grown past its point again, and even when the source has since handed out
   the memory of a chunk given back then as a new chunk.
   Results: KPNP_OK; KPNP_E_INVALID for a NULL arena, and for a mark that is no longer valid or that does not
   describe a point of this arena's present chain of chunks: the arena is then left as it was, so no block that
   is still live is ever dropped; KPNP_E_STATE for an arena that is not initialised.
   The arena keeps up to KPNP_ARENA_CUTS rewind points, one for each level of marks nested inside one another
   that has been rewound to; with more levels it may refuse a mark that is still valid, and it never accepts one
   that is not. A mark belongs to one initialisation of one arena: a mark of another arena, or of the same arena
   before it was released and initialised again, is the caller's error. */
KPNP_API kpnp_result kpnp_arena_rewind(kpnp_arena *a, kpnp_arena_mark m);

/* Empties the arena: every chunk taken is given back (7.1: at a level change), and every mark taken before is
   no longer valid, except a mark of the start. Nothing for a NULL arena or one that is not initialised. */
KPNP_API void kpnp_arena_reset(kpnp_arena *a);

/* Resets; the arena may then only be initialised again. */
KPNP_API void kpnp_arena_release(kpnp_arena *a);

/* Bytes handed out, padding for alignment included. */
KPNP_API size_t kpnp_arena_used(const kpnp_arena *a);

/* Bytes of chunks held; at most the budget when there is a source. */
KPNP_API size_t kpnp_arena_held(const kpnp_arena *a);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_ARENA_H */
