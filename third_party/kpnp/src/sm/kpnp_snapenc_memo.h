/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The records of one tick, remembered for every client (kpnp_snapenc_memo.c), and nobody else's: a table of slots
   keyed by what a record is of, and the pool that holds the bytes of the records. The encoder (kpnp_snapenc.c) owns
   one and says when to forget it. */

#ifndef KPNP_SNAPENC_MEMO_H
#define KPNP_SNAPENC_MEMO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/types.h"

/* A record of the tick: entity e from row b (0: from start) to row n, carrying ev as "event" (0: none). */
typedef struct kpnp_snapenc_memo_key {
	uint32_t e;
	uint32_t b;
	uint32_t n;
	uint32_t start;
	uint64_t ev;
} kpnp_snapenc_memo_key;

/* A slot of the table: opaque. */
typedef struct kpnp_snapenc_memo_slot kpnp_snapenc_memo_slot;

typedef struct kpnp_snapenc_memo {
	kpnp_snapenc_memo_slot *slot;
	uint8_t *pool;       /* NULL with pool_bytes 0 */
	size_t slots;        /* a power of two */
	size_t pool_bytes;
	size_t pool_used;
	size_t slots_used;
	uint32_t gen;        /* a slot is of this tick when its gen is this; 0 is never one */
	bool have_tick;      /* the memo is of the level and tick the encoder last made a snapshot of */
} kpnp_snapenc_memo;

/* The bytes the table of slots takes; SIZE_MAX when they overflow. */
size_t kpnp_snapenc_memo_slots_bytes(size_t slots);

/* Takes the slots, then the pool, from a; the memo is empty. KPNP_E_NOMEM when a holds them not (what it took stays taken: the caller rewinds). */
kpnp_result kpnp_snapenc_memo_alloc(kpnp_snapenc_memo *m, kpnp_arena *a, size_t slots, size_t pool_bytes);

/* Forgets every remembered record: a new generation, the slots cleared when the count wraps. */
void kpnp_snapenc_memo_forget(kpnp_snapenc_memo *m);

/* The slot of k: one that holds it, or the empty one where it would go; NULL when the table is too full to add. */
kpnp_snapenc_memo_slot *kpnp_snapenc_memo_find(kpnp_snapenc_memo *m, const kpnp_snapenc_memo_key *k);

/* True when s (from kpnp_snapenc_memo_find) holds a record of this tick: its bytes (valid until the next kpnp_snapenc_memo_forget)
   and the greatest entity field value it sends. */
bool kpnp_snapenc_memo_hit(const kpnp_snapenc_memo *m, const kpnp_snapenc_memo_slot *s, kpnp_span *bytes, uint64_t *ent_max);

/* Keeps a record just computed in s (from kpnp_snapenc_memo_find, which did not hit). False when the slots or the
   pool are too full to keep it. */
bool kpnp_snapenc_memo_put(kpnp_snapenc_memo *m, kpnp_snapenc_memo_slot *s, const kpnp_snapenc_memo_key *k,
                           kpnp_span bytes, uint64_t ent_max);

#endif /* KPNP_SNAPENC_MEMO_H */
