/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The records of one tick remembered for every client (kpnp_snapenc_memo.h). */

#include "sm/kpnp_snapenc_memo.h"

#include <string.h>

#include "base/kpnp_arith.h"

#define ALIGN 8u

/* A remembered record: its bytes after "step" in the pool, or none (len 0: the rows are the same). */
struct kpnp_snapenc_memo_slot {
	kpnp_snapenc_memo_key k;
	uint64_t ent_max;
	uint32_t off;
	uint32_t len;
	uint32_t gen;
	uint32_t pad;
};

size_t kpnp_snapenc_memo_slots_bytes(size_t slots)
{
	return kpnp_size_mul(slots, sizeof(kpnp_snapenc_memo_slot));
}

kpnp_result kpnp_snapenc_memo_alloc(kpnp_snapenc_memo *m, kpnp_arena *a, size_t slots, size_t pool_bytes)
{
	void *table = NULL;
	void *pool = NULL;

	if (kpnp_arena_alloc_array(a, slots, sizeof(kpnp_snapenc_memo_slot), ALIGN, &table) != KPNP_OK ||
	    (pool_bytes != 0u && kpnp_arena_alloc(a, pool_bytes, ALIGN, &pool) != KPNP_OK)) {
		return KPNP_E_NOMEM;
	}
	memset(m, 0, sizeof *m);
	m->slot = (kpnp_snapenc_memo_slot *)table;
	m->pool = (uint8_t *)pool;
	m->slots = slots;
	m->pool_bytes = pool_bytes;
	m->gen = 1u;
	return KPNP_OK;
}

void kpnp_snapenc_memo_forget(kpnp_snapenc_memo *m)
{
	m->gen++;
	if (m->gen == 0u) {
		memset(m->slot, 0, m->slots * sizeof(kpnp_snapenc_memo_slot));
		m->gen = 1u;
	}
	m->pool_used = 0u;
	m->slots_used = 0u;
}

static size_t key_hash(const kpnp_snapenc_memo_key *k, size_t mask)
{
	uint64_t h = (uint64_t)k->e * UINT64_C(0x9E3779B97F4A7C15);

	h ^= ((uint64_t)k->b << 32 | k->n) * UINT64_C(0xC2B2AE3D27D4EB4F);
	h ^= (k->ev + k->start) * UINT64_C(0x165667B19E3779F9);
	h ^= h >> 29;
	return (size_t)h & mask;
}

static bool key_eq(const kpnp_snapenc_memo_key *a, const kpnp_snapenc_memo_key *b)
{
	return a->e == b->e && a->b == b->b && a->n == b->n && a->start == b->start && a->ev == b->ev;
}

kpnp_snapenc_memo_slot *kpnp_snapenc_memo_find(kpnp_snapenc_memo *m, const kpnp_snapenc_memo_key *k)
{
	size_t mask = m->slots - 1u;
	size_t i = key_hash(k, mask);
	size_t probes;

	for (probes = 0u; probes < m->slots; probes++) {
		kpnp_snapenc_memo_slot *s = &m->slot[i];

		if (s->gen != m->gen || key_eq(&s->k, k)) {
			return s;
		}
		i = (i + 1u) & mask;
	}
	return NULL;
}

bool kpnp_snapenc_memo_hit(const kpnp_snapenc_memo *m, const kpnp_snapenc_memo_slot *s, kpnp_span *bytes, uint64_t *ent_max)
{
	if (s == NULL || s->gen != m->gen) {
		return false;
	}
	*bytes = kpnp_span_of(m->pool + s->off, s->len);
	*ent_max = s->ent_max;
	return true;
}

bool kpnp_snapenc_memo_put(kpnp_snapenc_memo *m, kpnp_snapenc_memo_slot *s, const kpnp_snapenc_memo_key *k,
                           kpnp_span bytes, uint64_t ent_max)
{
	if (s == NULL || m->slots_used + 1u > m->slots / 4u * 3u || bytes.n > m->pool_bytes - m->pool_used) {
		return false;
	}
	s->k = *k;
	s->gen = m->gen;
	s->ent_max = ent_max;
	s->off = (uint32_t)m->pool_used;
	s->len = (uint32_t)bytes.n;
	if (bytes.n != 0u) {
		memcpy(m->pool + m->pool_used, bytes.p, bytes.n);
	}
	m->pool_used += bytes.n;
	m->slots_used++;
	return true;
}
