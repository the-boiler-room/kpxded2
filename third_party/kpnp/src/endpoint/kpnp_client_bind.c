/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's bindings (7.2, 8.2; kpnp/kpnp.h, kpnp_field_bind and kpnp_class_bind): kpnp_client_bind and the
   blocks it takes. Each call takes one block, which holds a new table of every binding given so far and the
   elements of the call's own bindings; the new table replaces the one before only once every binding of the call
   has passed, so a call binds all it is given or nothing. Whether a binding holds a class is judged when the
   class's CLASSDEF is read: the session takes the table when the connection opens (kpnp_cli_open). */

#include <string.h>

#include "base/kpnp_names.h"
#include "endpoint/kpnp_bind_expand.h"
#include "endpoint/kpnp_client_impl.h"
#include "endpoint/kpnp_endargs.h"

/* Where the parts of a bind block lie. */
typedef struct bind_plan {
	kpnp_endmem_layout l;
	size_t table;
	size_t elems;
} bind_plan;

static void bind_at(const kpnp_class_bind *b, size_t i, kpnp_class_bind *out)
{
	kpnp_arg_load(out, sizeof *out, kpnp_strided_at(b, i));
}

/* The elements binding b expands to, an element of an array counting one. b passed kpnp_args_class_binds, so the
   sum is at most KPNP_CLASS_MAX_FIELDS. */
static size_t elems_of(const kpnp_class_bind *b)
{
	size_t n = 0u;
	size_t j;

	for (j = 0u; j < b->field_count; j++) {
		kpnp_field_bind f;

		kpnp_arg_load(&f, sizeof f, kpnp_strided_at(b->fields, j));
		n += f.count;
	}
	return n;
}

/* The block for the n bindings of b: its head, the table of the bindings before and these, and their elements. */
static void plan_of(const kpnp_client *c, const kpnp_class_bind *b, size_t n, bind_plan *p)
{
	size_t elems = 0u;
	size_t i;

	for (i = 0u; i < n; i++) {
		kpnp_class_bind one;

		bind_at(b, i, &one);
		elems += elems_of(&one);
	}
	memset(p, 0, sizeof *p);
	(void)kpnp_endmem_place(&p->l, 1u, sizeof(kpnp_cli_binds), _Alignof(kpnp_cli_binds));
	p->table = kpnp_endmem_place(&p->l, c->bind_n + n, sizeof(kpnp_session_class_bind),
		_Alignof(kpnp_session_class_bind));
	p->elems = kpnp_endmem_place(&p->l, elems, sizeof(kpnp_bind_elem), _Alignof(kpnp_bind_elem));
}

/* Binding b as the session takes it, its elements expanded into el: KPNP_E_INVALID for a class name off the names
   rules, and what the expander refuses. */
static kpnp_result bind_read(const kpnp_class_bind *b, kpnp_bind_elem *el, kpnp_session_class_bind *out)
{
	memset(out, 0, sizeof *out);
	out->kind = (kpnp_class_kind)b->kind; /* kpnp_args_class_binds took only a kind 7.2 defines */
	out->any_name = b->class_name == NULL;
	out->elems = el;
	out->row_size = b->row_size;
	if (!out->any_name && kpnp_name_from_cstr(b->class_name, &out->class_name) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	return kpnp_bind_expand_binds(b->fields, b->field_count, b->row_size, el, &out->count);
}

/* The table t: the bindings before, then the n of b, each read and none with the target of another. */
static kpnp_result table_fill(const kpnp_client *c, const kpnp_class_bind *b, size_t n, kpnp_session_class_bind *t,
	kpnp_bind_elem *el)
{
	size_t at = c->bind_n;
	size_t i;

	if (c->bind_n != 0u) {
		memcpy(t, c->binds, c->bind_n * sizeof *t);
	}
	for (i = 0u; i < n; i++, at++) {
		kpnp_class_bind one;
		kpnp_result r;
		size_t j;

		bind_at(b, i, &one);
		r = bind_read(&one, el, &t[at]);
		if (r != KPNP_OK) {
			return r;
		}
		el += t[at].count;
		for (j = 0u; j < at; j++) {
			if (kpnp_session_bind_same_target(&t[j], &t[at])) {
				return KPNP_E_INVALID; /* kpnp/kpnp.h: bound by an earlier call, or twice in this one */
			}
		}
	}
	return KPNP_OK;
}

/* 7.2, 8.2 */
kpnp_result kpnp_client_bind(kpnp_client *c, const kpnp_class_bind *b, size_t n)
{
	kpnp_cli_binds *blk;
	kpnp_session_class_bind *t;
	bind_plan p;
	kpnp_result r;

	if (c == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_class_binds(b, n);
	if (r == KPNP_OK) {
		r = kpnp_cli_live(c);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state != KPNP_CLI_NEW) {
		return KPNP_E_STATE; /* the connect word is given */
	}
	if (n == 0u) {
		return KPNP_OK;
	}
	plan_of(c, b, n, &p);
	blk = kpnp_endmem_block(&c->mem.alloc, &p.l);
	if (blk == NULL) {
		return KPNP_E_NOMEM;
	}
	t = kpnp_endmem_at(blk, p.table);
	r = table_fill(c, b, n, t, kpnp_endmem_at(blk, p.elems));
	if (r != KPNP_OK) {
		kpnp_endmem_free(&c->mem.alloc, blk, &p.l);
		return r;
	}
	blk->l = p.l;
	blk->next = c->bind_blocks;
	c->bind_blocks = blk;
	c->binds = t;
	c->bind_n += n;
	return KPNP_OK;
}

void kpnp_cli_binds_free(kpnp_client *c)
{
	kpnp_cli_binds *b = c->bind_blocks;

	while (b != NULL) {
		kpnp_cli_binds *next = b->next;
		kpnp_endmem_layout l = b->l;

		kpnp_endmem_free(&c->mem.alloc, b, &l);
		b = next;
	}
}
