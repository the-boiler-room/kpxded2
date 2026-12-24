/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An endpoint's memory from the caller's allocator (kpnp_endmem.h). */

#include "endpoint/kpnp_endmem.h"

#include <string.h>

#include "base/kpnp_arith.h"

static kpnp_mspan source_take(void *ctx, size_t min_bytes)
{
	const kpnp_allocator *a = ctx;
	void *p;

	if (min_bytes == 0u || min_bytes > KPNP_ALLOC_MAX) {
		return kpnp_mspan_of(NULL, 0u);
	}
	p = a->allocate(a->ctx, min_bytes, KPNP_ALIGN_MAX);
	return p != NULL ? kpnp_mspan_of(p, min_bytes) : kpnp_mspan_of(NULL, 0u);
}

static void source_give_back(void *ctx, kpnp_mspan chunk)
{
	const kpnp_allocator *a = ctx;

	a->release(a->ctx, chunk.p, chunk.n);
}

void kpnp_endmem_init(kpnp_endmem *m, const kpnp_allocator *a)
{
	memset(m, 0, sizeof *m);
	m->alloc = *a;
	m->source.size = (uint32_t)sizeof m->source;
	m->source.ctx = &m->alloc;
	m->source.take = source_take;
	m->source.give_back = source_give_back;
}

size_t kpnp_endmem_place(kpnp_endmem_layout *l, size_t count, size_t elem, size_t align)
{
	size_t at;

	if (l->total == SIZE_MAX) {
		return SIZE_MAX;
	}
	at = l->total % align == 0u ? l->total : kpnp_size_add(l->total, align - l->total % align);
	if (count != 0u) {
		l->total = kpnp_size_add(at, kpnp_size_mul(count, elem));
	}
	return at;
}

void *kpnp_endmem_at(void *block, size_t offset)
{
	return (uint8_t *)block + offset;
}

void *kpnp_endmem_block(const kpnp_allocator *a, const kpnp_endmem_layout *l)
{
	void *p;

	if (l->total == 0u || l->total > KPNP_ALLOC_MAX) {
		return NULL;
	}
	p = a->allocate(a->ctx, l->total, KPNP_ALIGN_MAX);
	if (p != NULL) {
		memset(p, 0, l->total);
	}
	return p;
}

void kpnp_endmem_free(const kpnp_allocator *a, void *block, const kpnp_endmem_layout *l)
{
	if (block != NULL) {
		a->release(a->ctx, block, l->total);
	}
}

kpnp_result kpnp_endmem_arena(kpnp_endmem *m, kpnp_arena *a, size_t budget)
{
	kpnp_arena_config c;

	if (budget == 0u) {
		return KPNP_E_INVALID;
	}
	memset(&c, 0, sizeof c);
	c.size = (uint32_t)sizeof c;
	c.budget = budget;
	c.source = &m->source;
	memset(a, 0, sizeof *a);
	a->size = (uint32_t)sizeof *a;
	return kpnp_arena_init(a, &c);
}

kpnp_result kpnp_endmem_arena_fixed(kpnp_arena *a, kpnp_mspan block)
{
	kpnp_arena_config c;

	memset(&c, 0, sizeof c);
	c.size = (uint32_t)sizeof c;
	c.first = block;
	memset(a, 0, sizeof *a);
	a->size = (uint32_t)sizeof *a;
	return kpnp_arena_init(a, &c);
}
