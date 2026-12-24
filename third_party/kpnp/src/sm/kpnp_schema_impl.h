/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The schema's own struct (sm/kpnp_schema.h), shared by its two sources: kpnp_schema.c (classes, baselines, the
   record context) and kpnp_schema_tables.c (tables and values). Nothing else includes it. */

#ifndef KPNP_SCHEMA_IMPL_H
#define KPNP_SCHEMA_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sm/kpnp_schema.h"

/* The buckets a class or a baseline is found in by its number. */
#define KPNP_SCHEMA_CLASS_BUCKETS 64u
#define KPNP_SCHEMA_BASELINE_BUCKETS 256u

/* The link of a class or a baseline in its bucket, by number (a class number, an entity number). */
typedef struct kpnp_schema_link {
	struct kpnp_schema_link *next;
	uint32_t key;
} kpnp_schema_link;

/* The bytes of one entry's value, in a schema that keeps them: a block of cap bytes, NULL before the first value;
   a longer value takes a block of twice the size (at most the table's length), a value that fits reuses it. */
typedef struct kpnp_schema_vblock {
	uint8_t *p;
	uint32_t cap;
} kpnp_schema_vblock;

/* A table, with the length of the value set in each of its entries (NULL when it has none), and the bytes of each
   in a schema that keeps them (NULL until the first value set in the table). */
typedef struct kpnp_schema_tnode {
	struct kpnp_schema_tnode *next;
	kpnp_tabledef def;
	uint32_t *len;
	kpnp_schema_vblock *val;
	uint32_t decl;
} kpnp_schema_tnode;

struct kpnp_schema {
	kpnp_arena *level;
	kpnp_schema_limits lim;
	kpnp_schema_link *classes[KPNP_SCHEMA_CLASS_BUCKETS];
	struct kpnp_schema_cnode *first; /* in the order of declaration */
	struct kpnp_schema_cnode *last;
	size_t class_n;
	kpnp_schema_tnode *tables;       /* in the order of declaration */
	kpnp_schema_tnode *tables_last;
	size_t table_n;
	uint64_t entries;                /* of every table */
	uint64_t bytes;                  /* of every value set */
	uint64_t values;                 /* the entries whose value is not empty */
	bool keep_values;                /* the bytes of the values too (kpnp_schema_keep_values) */
	size_t values_held;              /* the arena's bytes the values took (kpnp_schema_values_held) */
	kpnp_schema_link **baselines;    /* KPNP_SCHEMA_BASELINE_BUCKETS, taken with the first baseline */
	struct kpnp_schema_bnode *bfirst; /* the baselines in the order of declaration */
	struct kpnp_schema_bnode *blast;
	kpnp_wval *start;                /* KPNP_CLASS_MAX_FIELDS, the row a baseline is given in, taken with it */
	size_t baseline_n;
	kpnp_table_env env;
	kpnp_rec_ctx ctx;
};

/* Sets the schema's kpnp_table_env over its tables (kpnp_schema_tables.c). */
void kpnp_schema_tables_init(kpnp_schema *sc);

#endif /* KPNP_SCHEMA_IMPL_H */
