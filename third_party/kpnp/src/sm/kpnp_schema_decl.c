/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A schema's declarations as a kpnp_decl_set (kpnp_schema.h): the walks the writer of 7.2, 7.5 and 8.5 reads the
   tables, the table values, the classes and the baselines through, and the rule that says which baselines a peer
   holds. A server writes the level it gives a connection from this, and a client's recorder the level it holds. */

#include <string.h>

#include "sm/kpnp_schema.h"

/* A walk is begun again when the writer asks for an item behind it. */
static void walk_from(kpnp_schema_cursor *c, size_t *next, size_t i)
{
	if (i < *next) {
		memset(c, 0, sizeof *c);
		*next = 0u;
	}
}

static kpnp_result walk_class_at(void *user, size_t i, const kpnp_class **out)
{
	kpnp_schema_walks *u = user;
	const kpnp_class *c = NULL;

	walk_from(&u->classes, &u->classes_i, i); /* then classes_i <= i */
	do {
		c = kpnp_schema_class_next(u->sc, &u->classes);
		u->classes_i++;
	} while (c != NULL && u->classes_i <= i);
	if (c == NULL) {
		return KPNP_E_INVALID; /* past the count */
	}
	*out = c;
	return KPNP_OK;
}

static kpnp_result walk_table_at(void *user, size_t i, kpnp_tabledef *out)
{
	kpnp_schema_walks *u = user;
	kpnp_result r = KPNP_OK;

	walk_from(&u->tables, &u->tables_i, i);
	while (r == KPNP_OK && u->tables_i <= i) {
		r = kpnp_schema_table_next(u->sc, &u->tables, out);
		u->tables_i++;
	}
	return r == KPNP_OK ? r : KPNP_E_INVALID; /* past the count */
}

static kpnp_result walk_value_at(void *user, size_t i, kpnp_tableset *out)
{
	kpnp_schema_walks *u = user;
	kpnp_result r = KPNP_OK;

	walk_from(&u->values, &u->values_i, i);
	while (r == KPNP_OK && u->values_i <= i) {
		r = kpnp_schema_value_next(u->sc, &u->values, out);
		u->values_i++;
	}
	return r == KPNP_OK ? r : KPNP_E_INVALID;
}

/* The baselines a peer of the walk's max_entities holds (kpnp_schema_baseline_held) only. */
static kpnp_result walk_baseline_at(void *user, size_t i, kpnp_baseline_item *out)
{
	kpnp_schema_walks *u = user;
	kpnp_result r = KPNP_OK;

	walk_from(&u->baselines, &u->baselines_i, i);
	while (r == KPNP_OK && u->baselines_i <= i) {
		r = kpnp_schema_baseline_next(u->sc, &u->baselines, out);
		u->baselines_i += r == KPNP_OK && kpnp_schema_baseline_held(u->sc, u->max_entities, out->entity) ? 1u : 0u;
	}
	return r == KPNP_OK ? r : KPNP_E_INVALID;
}

/* 7.2, 7.5, 8.5 */
void kpnp_schema_decl_set(const kpnp_schema *sc, void *owner, uint64_t max_entities, kpnp_schema_walks *u,
	kpnp_decl_set *set)
{
	memset(u, 0, sizeof *u);
	u->sc = sc;
	u->owner = owner;
	u->max_entities = max_entities;
	memset(set, 0, sizeof *set);
	set->size = (uint32_t)sizeof *set;
	set->user = u;
	set->table_count = kpnp_schema_table_count(sc);
	set->value_count = (size_t)kpnp_schema_value_count(sc); /* at most the entries of the tables taken */
	set->class_count = kpnp_schema_class_count(sc);
	set->baseline_count = kpnp_schema_baselines_held(sc, max_entities);
	set->table_at = walk_table_at;
	set->value_at = walk_value_at;
	set->class_at = walk_class_at;
	set->baseline_at = walk_baseline_at;
}
