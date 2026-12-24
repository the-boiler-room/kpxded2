/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The table of sm/kpnp_files.h as its two source files and its white-box tests see it. Not for other components.

   Entries are kept in pages of KPNP_FILES_PAGE records, found through a directory of page pointers that doubles as
   it fills; entry e is page e / KPNP_FILES_PAGE, slot e % KPNP_FILES_PAGE. Links between entries (the tree's two
   and the queue's) are the entry's number plus one, 0 for none. The paths form an AA tree (insert only), ordered
   by their bytes with A-Z folded to a-z and then by length, so that a duplicate is found in O(log n) comparisons;
   its height stays at most 2 x floor(log2(n + 1)). */

#ifndef KPNP_FILES_IMPL_H
#define KPNP_FILES_IMPL_H

#include <stddef.h>
#include <stdint.h>

#include "sm/kpnp_files.h"

/* Entry records a page holds. */
#define KPNP_FILES_PAGE 64u
/* Page pointers of the first directory. */
#define KPNP_FILES_DIR_FIRST 4u
/* Slots of the tree's descent: more than the height of a tree of 2^32 entries. */
#define KPNP_FILES_DEPTH 64u

/* One entry. */
typedef struct kpnp_files_rec {
	kpnp_sha256 hash;
	uint64_t size;
	uint64_t from;        /* QUEUED: what the caller holds of an earlier in-band fetch */
	const uint8_t *path;  /* len bytes in the arena; NULL for the empty path */
	uint32_t left;        /* the tree: entry + 1, 0 for none */
	uint32_t right;
	uint32_t next;        /* the queue */
	uint8_t len;
	uint8_t flags;        /* KPNP_MANIFEST_NEEDED and KPNP_MANIFEST_IN_BAND only */
	uint8_t level;        /* the AA tree's level, 1 for a leaf */
	uint8_t state;        /* a kpnp_files_state */
	uint8_t cause;        /* a kpnp_files_cause */
} kpnp_files_rec;

struct kpnp_files_page {
	kpnp_files_rec rec[KPNP_FILES_PAGE];
};

struct kpnp_files_table {
	uint64_t cap;                    /* max_manifest */
	uint64_t tally;                  /* bytes of MANIFEST bodies (client) or of entries in them (server) */
	struct kpnp_files_page **dir;
	size_t dir_slots;
	size_t count;
	uint32_t root;                   /* the tree: entry + 1 */
	uint32_t offered;                /* the first entry not offered */
	uint32_t head;                   /* the queue: entry + 1 */
	uint32_t tail;
};

/* Entry e, which is below the count. */
static inline kpnp_files_rec *kpnp_files_rec_at(const kpnp_files_table *t, size_t e)
{
	return &t->dir[e / KPNP_FILES_PAGE]->rec[e % KPNP_FILES_PAGE];
}

/* Entry e, or NULL for a NULL table and for e not below the count. */
static inline kpnp_files_rec *kpnp_files_rec_get(const kpnp_files_table *t, kpnp_entry_ix e)
{
	return t != NULL && e.v < t->count ? kpnp_files_rec_at(t, e.v) : NULL;
}

/* 12.5, kpnp_files_xfer.c: every end of a fetch goes through here: the entry is DONE (cause NONE) or FAILED with
   its cause. */
void kpnp_files_end(kpnp_files_table *t, kpnp_entry_ix e, kpnp_files_cause cause);

/* The first QUEUED entry, taken off the queue; false when there is none. */
bool kpnp_files_dequeue(kpnp_files_table *t, kpnp_entry_ix *e);

#endif /* KPNP_FILES_IMPL_H */
