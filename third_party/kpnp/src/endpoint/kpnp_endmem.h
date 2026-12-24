/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An endpoint's memory from the caller's allocator (port K2, kpnp/ports.h): the one block an endpoint takes at
   create, laid out piece by piece, and the chunk source its arenas take their chunks from. Only the endpoints
   (level 4) call the allocator; every level below takes an arena. */

#ifndef KPNP_ENDMEM_H
#define KPNP_ENDMEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/ports.h"

/* The caller's allocator, copied at create, and a chunk source over it. The source points at the copy, so the
   struct stays where it was set up (inside the endpoint's own block) for as long as an arena uses it. */
typedef struct kpnp_endmem {
	kpnp_allocator alloc;
	kpnp_chunk_source source;
} kpnp_endmem;

/* The layout of one block: each piece at an offset aligned for it, in the order they are placed. total is the
   bytes the block needs; SIZE_MAX once a piece passes what a size_t holds, which no allocator gives. */
typedef struct kpnp_endmem_layout {
	size_t total;
} kpnp_endmem_layout;

/* Copies the allocator a (checked by the caller) and sets up the source over the copy. */
void kpnp_endmem_init(kpnp_endmem *m, const kpnp_allocator *a);

/* Places count pieces of elem bytes aligned to align (a power of two up to KPNP_ALIGN_MAX) after what the layout
   holds; the offset of the first. Nothing is placed for count 0, and the offset is then the layout's end. */
size_t kpnp_endmem_place(kpnp_endmem_layout *l, size_t count, size_t elem, size_t align);

/* The piece at offset (from kpnp_endmem_place) of a block of the layout, as void *: the caller assigns it to the
   piece's own type, which the placing aligned it for. */
void *kpnp_endmem_at(void *block, size_t offset);

/* A zeroed block of the layout's total bytes from a, aligned to KPNP_ALIGN_MAX; NULL when the allocator has none
   (or the total is 0 or SIZE_MAX). */
void *kpnp_endmem_block(const kpnp_allocator *a, const kpnp_endmem_layout *l);

/* Gives back a block kpnp_endmem_block gave for the same layout; NULL is accepted. */
void kpnp_endmem_free(const kpnp_allocator *a, void *block, const kpnp_endmem_layout *l);

/* Starts a, which the caller has set to sizeof(kpnp_arena), over the source: at most budget bytes of chunks, each
   chunk no larger than the block that asks for it. KPNP_E_INVALID for a budget of 0. */
kpnp_result kpnp_endmem_arena(kpnp_endmem *m, kpnp_arena *a, size_t budget);

/* Starts a, which the caller has set to sizeof(kpnp_arena), as a fixed arena over block (the caller's, given back
   by the caller after kpnp_arena_release); an empty block makes every allocation KPNP_E_NOMEM. */
kpnp_result kpnp_endmem_arena_fixed(kpnp_arena *a, kpnp_mspan block);

#endif /* KPNP_ENDMEM_H */
