/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The manifest table of a level and the client's answers to its entries (sm/kpnp_files.h; the layout is
   sm/kpnp_files_impl.h). Memory comes only from the arena each call is given. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "base/kpnp_names.h"
#include "kpnp/codec/decl.h"
#include "sm/kpnp_files.h"
#include "sm/kpnp_files_impl.h"

/* 12.1: the flag bits a receiver keeps. */
#define KNOWN_FLAGS (KPNP_MANIFEST_NEEDED | KPNP_MANIFEST_IN_BAND)

/* ---- the order of paths ---- */

static kpnp_span rec_path(const kpnp_files_rec *r)
{
	return kpnp_span_of(r->path, r->len);
}

/* 12.1: the order of the tree is the names component's order of paths (kpnp_path_span_cmp_nocase): 0 exactly when the
   two paths are equal when ASCII letter case is ignored. */
static int path_cmp(kpnp_span a, const kpnp_files_rec *b)
{
	return kpnp_path_span_cmp_nocase(a, rec_path(b));
}

/* ---- the tree ---- */

/* The way down from the root to where a path goes. */
typedef struct descent {
	uint32_t node[KPNP_FILES_DEPTH];
	uint8_t right[KPNP_FILES_DEPTH];
	size_t depth;
} descent;

typedef enum seek_result { SEEK_FREE, SEEK_DUP, SEEK_DEEP } seek_result;

/* Where path goes in the tree; SEEK_DUP when an entry's path equals it when ASCII letter case is ignored. A
   descent that reaches the last slot is SEEK_DEEP: the height bound says it never does. */
static seek_result seek(const kpnp_files_table *t, kpnp_span path, descent *d)
{
	uint32_t cur = t->root;

	d->depth = 0u;
	while (cur != 0u) {
		const kpnp_files_rec *r = kpnp_files_rec_at(t, cur - 1u);
		int c;

		if (d->depth >= KPNP_FILES_DEPTH - 1u) {
			return SEEK_DEEP;
		}
		c = path_cmp(path, r);
		if (c == 0) {
			return SEEK_DUP;
		}
		d->node[d->depth] = cur;
		d->right[d->depth] = c > 0 ? 1u : 0u;
		d->depth++;
		cur = c > 0 ? r->right : r->left;
	}
	return SEEK_FREE;
}

static kpnp_files_rec *node(const kpnp_files_table *t, uint32_t id)
{
	return kpnp_files_rec_at(t, id - 1u);
}

/* AA tree: a left child on the node's level is turned to the right. */
static uint32_t skew(const kpnp_files_table *t, uint32_t n)
{
	kpnp_files_rec *r = node(t, n);
	uint32_t l = r->left;

	if (l == 0u || node(t, l)->level != r->level) {
		return n;
	}
	r->left = node(t, l)->right;
	node(t, l)->right = n;
	return l;
}

/* AA tree: two right children on the node's level lift the middle one. */
static uint32_t split(const kpnp_files_table *t, uint32_t n)
{
	kpnp_files_rec *r = node(t, n);
	uint32_t m = r->right;

	if (m == 0u || node(t, m)->right == 0u || node(t, node(t, m)->right)->level != r->level) {
		return n;
	}
	r->right = node(t, m)->left;
	node(t, m)->left = n;
	node(t, m)->level++;
	return m;
}

/* Entry id (number + 1) as a leaf where d ended, then the way back up balanced. */
static void link_leaf(kpnp_files_table *t, uint32_t id, const descent *d)
{
	kpnp_files_rec *leaf = node(t, id);
	uint32_t child = id;
	size_t i;

	leaf->left = 0u;
	leaf->right = 0u;
	leaf->level = 1u;
	for (i = d->depth; i > 0u; i--) {
		uint32_t p = d->node[i - 1u];

		if (d->right[i - 1u] != 0u) {
			node(t, p)->right = child;
		} else {
			node(t, p)->left = child;
		}
		child = split(t, skew(t, p));
	}
	t->root = child;
}

/* ---- memory ---- */

/* The directory's slots after it grows from slots. */
static size_t dir_next(size_t slots)
{
	return slots == 0u ? KPNP_FILES_DIR_FIRST : kpnp_size_mul(slots, 2u);
}

/* The page entry number count goes to, taken when it is not there yet; the directory doubles when it is full. */
static kpnp_result page_for_next(kpnp_files_table *t, kpnp_arena *a)
{
	size_t p = t->count / KPNP_FILES_PAGE;
	void *mem = NULL;
	kpnp_result r;

	if (p >= t->dir_slots) {
		size_t slots = dir_next(t->dir_slots);

		r = kpnp_arena_alloc_array(a, slots, sizeof *t->dir, _Alignof(struct kpnp_files_page *), &mem);
		if (r != KPNP_OK) {
			return r;
		}
		if (t->dir_slots != 0u) {
			memcpy(mem, t->dir, t->dir_slots * sizeof *t->dir);
		}
		t->dir = (struct kpnp_files_page **)mem;
		t->dir_slots = slots;
	}
	if (t->dir[p] != NULL) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc(a, sizeof(struct kpnp_files_page), _Alignof(struct kpnp_files_page), &mem);
	if (r == KPNP_OK) {
		t->dir[p] = (struct kpnp_files_page *)mem;
	}
	return r;
}

/* The refusals of keep: a client's are protocol errors, a server's its own (12.1). */
static kpnp_result refusal(bool server, seek_result s)
{
	if (!server) {
		return KPNP_E_PROTOCOL;
	}
	return s == SEEK_DUP ? KPNP_E_INVALID : KPNP_E_LIMIT;
}

/* 12.1: item as the next entry: the duplicate search before any memory, then the page and the path's bytes. */
static kpnp_result keep(kpnp_files_table *t, kpnp_arena *a, const kpnp_manifest_item *item, bool server)
{
	descent d;
	seek_result s;
	void *path = NULL;
	kpnp_files_rec *r;
	kpnp_result res;

	if (t->count >= UINT32_MAX) {
		return refusal(server, SEEK_DEEP);
	}
	s = seek(t, kpnp_manifest_path_span(&item->path), &d);
	if (s != SEEK_FREE) {
		return refusal(server, s);
	}
	res = page_for_next(t, a);
	if (res == KPNP_OK && item->path.len != 0u) {
		res = kpnp_arena_alloc(a, item->path.len, 1u, &path);
	}
	if (res != KPNP_OK) {
		return res;
	}
	r = kpnp_files_rec_at(t, t->count);
	memset(r, 0, sizeof *r);
	if (path != NULL) {
		memcpy(path, item->path.text, item->path.len);
	}
	r->hash = item->hash;
	r->size = item->file_size;
	r->path = (const uint8_t *)path;
	r->len = item->path.len;
	r->flags = (uint8_t)(item->flags & KNOWN_FLAGS);
	r->state = (uint8_t)KPNP_FILES_LISTED;
	t->count++;
	link_leaf(t, (uint32_t)t->count, &d);
	return KPNP_OK;
}

/* ---- the table ---- */

/* Bytes of count blocks of elem bytes, each with the padding its alignment may need. */
static size_t blocks_need(size_t count, size_t elem, size_t align)
{
	return kpnp_size_mul(count, kpnp_size_add(elem, align - 1u));
}

/* Every directory up to the one that holds pages pointers, each with its padding. */
static size_t dirs_need(size_t pages)
{
	size_t slots = dir_next(0u);
	size_t n = 0u;

	for (;;) {
		n = kpnp_size_add(n, blocks_need(1u, kpnp_size_mul(slots, sizeof(struct kpnp_files_page *)),
			_Alignof(struct kpnp_files_page *)));
		if (slots >= pages || slots == SIZE_MAX) {
			return n;
		}
		slots = dir_next(slots);
	}
}

/* 12.1: at most cap / 35 entries; each stores a record and its path, which took 35 bytes and more in a body, so
   records and paths take at most n x (record - 34) + cap; plus the pages rounded up, the directories and the
   head. */
size_t kpnp_files_table_need(uint64_t cap)
{
	size_t bytes = (size_t)cap;
	size_t n = bytes / KPNP_MANIFEST_ENTRY_MIN;
	size_t pages = n / KPNP_FILES_PAGE + 1u;
	size_t total;

	if (cap == 0u || cap > KPNP_CLIENT_LIMIT_MAX || (uint64_t)bytes != cap) {
		return SIZE_MAX;
	}
	total = kpnp_size_add(kpnp_size_mul(n, sizeof(kpnp_files_rec) - (KPNP_MANIFEST_ENTRY_MIN - 1u)), bytes);
	total = kpnp_size_add(total, blocks_need(1u, sizeof(struct kpnp_files_page), _Alignof(struct kpnp_files_page)));
	total = kpnp_size_add(total, kpnp_size_mul(pages, _Alignof(struct kpnp_files_page) - 1u));
	total = kpnp_size_add(total, dirs_need(pages));
	return kpnp_size_add(total, blocks_need(1u, sizeof(kpnp_files_table), _Alignof(kpnp_files_table)));
}

kpnp_result kpnp_files_table_create(kpnp_arena *a, uint64_t cap, kpnp_files_table **out)
{
	void *mem = NULL;
	kpnp_result r;

	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (a == NULL || cap == 0u || cap > KPNP_CLIENT_LIMIT_MAX) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arena_alloc(a, sizeof(kpnp_files_table), _Alignof(kpnp_files_table), &mem);
	if (r == KPNP_OK) {
		*out = (kpnp_files_table *)mem;
		(*out)->cap = cap;
	}
	return r;
}

/* 12.1, REQ-MANIFEST-002, REQ-MANIFEST-008, REQ-MANIFEST-009: the whole body, or nothing. */
kpnp_result kpnp_files_table_take(kpnp_files_table *t, kpnp_arena *a, kpnp_span body)
{
	kpnp_files_mark m;
	kpnp_manifest_iter it;
	kpnp_manifest_item item;
	uint64_t tally;
	kpnp_result r;

	if (t == NULL || a == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	tally = t->tally;
	memset(&it, 0, sizeof it);
	it.size = (uint32_t)sizeof it;
	if (kpnp_manifest_tally(&tally, body, t->cap) != KPNP_OK || kpnp_manifest_begin(&it, body) != KPNP_OK) {
		return KPNP_E_PROTOCOL;
	}
	m = kpnp_files_table_mark(t, a);
	for (;;) {
		memset(&item, 0, sizeof item);
		item.size = (uint32_t)sizeof item;
		r = kpnp_manifest_next(&it, &item);
		if (r == KPNP_EMPTY) {
			t->tally = tally;
			return KPNP_OK;
		}
		r = r == KPNP_OK ? keep(t, a, &item, false) : KPNP_E_PROTOCOL;
		if (r != KPNP_OK) {
			(void)kpnp_files_table_rewind(t, a, &m);
			return r;
		}
	}
}

/* 12.1: the bytes the entry takes in a MANIFEST body. */
static uint64_t entry_bytes(const kpnp_manifest_item *item)
{
	return (uint64_t)kpnp_varint_size(item->path.len) + item->path.len + kpnp_varint_size(item->file_size) +
	       sizeof item->hash.b + kpnp_varint_size(item->flags);
}

kpnp_result kpnp_files_table_add(kpnp_files_table *t, kpnp_arena *a, const kpnp_manifest_item *item)
{
	uint64_t bytes;
	kpnp_result r;

	if (t == NULL || a == NULL || item == NULL || item->path.len > KPNP_PATH_MAX ||
	    (item->flags & ~(uint64_t)KNOWN_FLAGS) != 0u) {
		return KPNP_E_INVALID;
	}
	bytes = entry_bytes(item);
	if (t->tally > t->cap || bytes > t->cap - t->tally) {
		return KPNP_E_LIMIT;
	}
	r = keep(t, a, item, true);
	if (r == KPNP_OK) {
		t->tally += bytes;
	}
	return r;
}

kpnp_files_mark kpnp_files_table_mark(const kpnp_files_table *t, const kpnp_arena *a)
{
	kpnp_files_mark m;

	memset(&m, 0, sizeof m);
	m.arena = kpnp_arena_mark_now(a);
	if (t != NULL) {
		m.tally = t->tally;
		m.count = t->count;
		m.dir = t->dir;
	}
	return m;
}

/* The fewest slots a directory of the table could have had with count entries: it held their pages. Fewer than it
   had only makes the next page grow it sooner. */
static size_t dir_slots_for(const kpnp_files_mark *m)
{
	size_t pages = (m->count + KPNP_FILES_PAGE - 1u) / KPNP_FILES_PAGE;
	size_t slots = dir_next(0u);

	if (m->dir == NULL) {
		return 0u;
	}
	while (slots < pages) {
		slots = dir_next(slots);
	}
	return slots;
}

/* The queue without the entries past the count. */
static void queue_trim(kpnp_files_table *t)
{
	uint32_t cur = t->head;
	uint32_t last = 0u;

	t->head = 0u;
	while (cur != 0u) {
		uint32_t next = node(t, cur)->next;

		if (cur <= t->count) {
			node(t, cur)->next = 0u;
			if (last == 0u) {
				t->head = cur;
			} else {
				node(t, last)->next = cur;
			}
			last = cur;
		}
		cur = next;
	}
	t->tail = last;
}

/* The tree again over the entries kept: no memory, O(n log n). */
static void tree_rebuild(kpnp_files_table *t)
{
	descent d;
	size_t e;

	t->root = 0u;
	for (e = 0u; e < t->count; e++) {
		const kpnp_files_rec *r = kpnp_files_rec_at(t, e);

		if (seek(t, rec_path(r), &d) == SEEK_FREE) {
			link_leaf(t, (uint32_t)(e + 1u), &d);
		}
	}
}

kpnp_result kpnp_files_table_rewind(kpnp_files_table *t, kpnp_arena *a, const kpnp_files_mark *m)
{
	size_t p;

	if (t == NULL || a == NULL || m == NULL || m->count > t->count) {
		return KPNP_E_INVALID;
	}
	t->count = m->count;
	queue_trim(t);
	t->tally = m->tally;
	t->dir = m->dir;
	t->dir_slots = dir_slots_for(m);
	for (p = (t->count + KPNP_FILES_PAGE - 1u) / KPNP_FILES_PAGE; p < t->dir_slots; p++) {
		t->dir[p] = NULL;
	}
	if (t->offered > t->count) {
		t->offered = (uint32_t)t->count;
	}
	tree_rebuild(t);
	return kpnp_arena_rewind(a, m->arena);
}

size_t kpnp_files_table_count(const kpnp_files_table *t)
{
	return t == NULL ? 0u : t->count;
}

kpnp_result kpnp_files_table_item(const kpnp_files_table *t, kpnp_entry_ix e, kpnp_manifest_item *out)
{
	const kpnp_files_rec *r = kpnp_files_rec_get(t, e);

	if (r == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	memset(out, 0, sizeof *out);
	out->size = (uint32_t)sizeof *out;
	out->file_size = r->size;
	out->flags = r->flags;
	out->hash = r->hash;
	return kpnp_manifest_path_parse(rec_path(r), &out->path);
}

/* ---- entries on a client ---- */

kpnp_result kpnp_files_offer_next(kpnp_files_table *t, kpnp_entry_ix *e)
{
	if (e == NULL) {
		return KPNP_E_INVALID;
	}
	if (t == NULL || t->offered >= t->count) {
		return KPNP_EMPTY;
	}
	kpnp_files_rec_at(t, t->offered)->state = (uint8_t)KPNP_FILES_OFFERED;
	*e = kpnp_entry_ix_of(t->offered);
	t->offered++;
	return KPNP_OK;
}

static void fail(kpnp_files_rec *r, kpnp_files_cause cause)
{
	r->state = (uint8_t)KPNP_FILES_FAILED;
	r->cause = (uint8_t)cause;
}

/* 12.5, REQ-CHECK-001, REQ-CHECK-010: the path may be used for content. */
static bool path_usable(const kpnp_files_rec *r)
{
	kpnp_manifest_path mp;
	kpnp_path p;

	return kpnp_manifest_path_parse(rec_path(r), &mp) == KPNP_OK && kpnp_path_check(&mp, &p) == KPNP_OK;
}

/* Entry e for an answer: KPNP_E_INVALID or KPNP_E_STATE as kpnp_files_have says, else the entry in *out. */
static kpnp_result answerable(kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_rec **out)
{
	kpnp_files_rec *r = kpnp_files_rec_get(t, e);

	if (r == NULL) {
		return KPNP_E_INVALID;
	}
	if (r->state != (uint8_t)KPNP_FILES_OFFERED) {
		return KPNP_E_STATE;
	}
	*out = r;
	return KPNP_OK;
}

kpnp_result kpnp_files_have(kpnp_files_table *t, kpnp_entry_ix e)
{
	kpnp_files_rec *r = NULL;
	kpnp_result res = answerable(t, e, &r);

	if (res != KPNP_OK) {
		return res;
	}
	if (path_usable(r)) {
		r->state = (uint8_t)KPNP_FILES_HELD;
	} else {
		fail(r, KPNP_FILES_CAUSE_PATH);
	}
	return KPNP_OK;
}

kpnp_result kpnp_files_skip(kpnp_files_table *t, kpnp_entry_ix e)
{
	kpnp_files_rec *r = NULL;
	kpnp_result res = answerable(t, e, &r);

	if (res == KPNP_OK) {
		r->state = (uint8_t)KPNP_FILES_SKIPPED;
	}
	return res;
}

kpnp_result kpnp_files_queue(kpnp_files_table *t, kpnp_entry_ix e, kpnp_file_off from, uint32_t urls)
{
	kpnp_files_rec *r = kpnp_files_rec_get(t, e);
	kpnp_result res;

	if (r == NULL || from.v > r->size || urls > KPNP_HASHFETCH_URLS_MAX) {
		return KPNP_E_INVALID;
	}
	res = answerable(t, e, &r);
	if (res != KPNP_OK) {
		return res;
	}
	if (!path_usable(r)) {
		fail(r, KPNP_FILES_CAUSE_PATH);
	} else if (urls == 0u && (r->flags & KPNP_MANIFEST_IN_BAND) == 0u) {
		fail(r, KPNP_FILES_CAUSE_NO_SOURCE);
	} else {
		r->state = (uint8_t)KPNP_FILES_QUEUED;
		r->from = from.v;
		r->next = 0u;
		if (t->tail == 0u) {
			t->head = e.v + 1u;
		} else {
			node(t, t->tail)->next = e.v + 1u;
		}
		t->tail = e.v + 1u;
	}
	return KPNP_OK;
}

kpnp_result kpnp_files_state_get(const kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_state *out)
{
	const kpnp_files_rec *r = kpnp_files_rec_get(t, e);

	if (r == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = (kpnp_files_state)r->state;
	return KPNP_OK;
}

kpnp_result kpnp_files_cause_get(const kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_cause *out)
{
	const kpnp_files_rec *r = kpnp_files_rec_get(t, e);

	if (r == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = (kpnp_files_cause)r->cause;
	return KPNP_OK;
}

bool kpnp_files_lost_needed(const kpnp_files_table *t, kpnp_entry_ix e)
{
	const kpnp_files_rec *r = kpnp_files_rec_get(t, e);

	return r != NULL && (r->flags & KPNP_MANIFEST_NEEDED) != 0u &&
	       (r->state == (uint8_t)KPNP_FILES_SKIPPED || r->state == (uint8_t)KPNP_FILES_FAILED);
}

/* ---- for the fetch (kpnp_files_impl.h) ---- */

void kpnp_files_end(kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_cause cause)
{
	kpnp_files_rec *r = kpnp_files_rec_get(t, e);

	if (r == NULL) {
		return;
	}
	if (cause == KPNP_FILES_CAUSE_NONE) {
		r->state = (uint8_t)KPNP_FILES_DONE;
		r->cause = (uint8_t)KPNP_FILES_CAUSE_NONE;
	} else {
		fail(r, cause);
	}
}

bool kpnp_files_dequeue(kpnp_files_table *t, kpnp_entry_ix *e)
{
	kpnp_files_rec *r;
	uint32_t id;

	if (t == NULL || t->head == 0u) {
		return false;
	}
	id = t->head;
	r = node(t, id);
	t->head = r->next;
	if (t->head == 0u) {
		t->tail = 0u;
	}
	r->next = 0u;
	*e = kpnp_entry_ix_of(id - 1u);
	return true;
}
