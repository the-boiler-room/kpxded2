/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The schema of a level (7.2, 7.5, 7.6, 8.5): what one side keeps of the declarations of the current level, in that
   level's memory. Level 2: a session gives it the level's arena and the declarations, and reads its classes, tables
   and baselines through the kpnp_rec_ctx and kpnp_table_env it builds; the next level is a new schema in a reset
   arena (REQ-LEVEL-006).

   It keeps the classes by number, in the order they were declared, each with the binding the caller gives it (none
   at first) and its declaration number; the tables, each with the length of the value set in each entry (and, in
   a schema that keeps them, the value's bytes: a server's, which sends them again), the entries of all tables and
   the bytes of all values set; and one baseline an entity, kept as a packed row (codec/kpnp_rowpack.h) of its
   class, with its declaration number. A declaration number is the caller's: the place of the declaration in the
   order the server sent them (7.5, 8.5: what stream 0's acknowledgement covers), 0 for none. Cursors give the
   tables, the values set and the baselines back in the order a server sends them (kpnp/codec/decl.h).

   The rules across messages are the schema's: a class number or a class name twice, a second class of kind 4
   (7.2); a table number twice (7.5); a second baseline for an entity (8.5); and the limits the client stated
   (7.6): its max_classes, max_tables, max_table_entries (the entries of every table of the level, added) and
   max_table_bytes (the bytes of every value set at one time). A declaration that breaks a rule of the protocol is
   KPNP_E_PROTOCOL, one that passes a limit KPNP_E_LIMIT, one the level's arena cannot hold KPNP_E_NOMEM; after any
   of them the schema is as it was, and the arena too. A declaration the schema took is never taken back, except
   classes the caller forgets at once (kpnp_schema_classes_keep).

   Staging. A receiver reads the fields of a CLASSDEF into a stage arena it keeps apart from the level's
   (kpnp_classdef_take), so that only the compiled class goes into the level's arena and nothing of the message
   stays there; KPNP_SCHEMA_STAGE bytes hold the largest. The schema reads a BASELINE's values in the same stage,
   which is as it was after the call. */

#ifndef KPNP_SCHEMA_H
#define KPNP_SCHEMA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "codec/kpnp_bind.h"
#include "kpnp/arena.h"
#include "kpnp/codec/class.h"
#include "kpnp/codec/decl.h"
#include "kpnp/codec/record.h"
#include "kpnp/types.h"

/* The bytes of a stage arena that holds what one declaration stages: the fields of the largest CLASSDEF, or a row
   of the largest class; its block aligned to KPNP_SCHEMA_STAGE_ALIGN. */
#define KPNP_SCHEMA_STAGE ((size_t)KPNP_CLASS_MAX_FIELDS * sizeof(kpnp_fielddef))
#define KPNP_SCHEMA_STAGE_ALIGN ((size_t)_Alignof(kpnp_fielddef))

typedef struct kpnp_schema kpnp_schema;

/* 7.6: what the client stated it can hold (4.5), each 1 to KPNP_CLIENT_LIMIT_MAX. */
typedef struct kpnp_schema_limits {
	uint64_t max_entities;
	uint64_t max_classes;
	uint64_t max_tables;
	uint64_t max_table_entries;
	uint64_t max_table_bytes;
} kpnp_schema_limits;

/* An empty schema in level, which holds it and everything it takes for the level. KPNP_E_INVALID for a NULL
   argument or a limit of 0; KPNP_E_NOMEM when it does not fit, with level as it was. */
kpnp_result kpnp_schema_create(kpnp_arena *level, const kpnp_schema_limits *lim, kpnp_schema **out);

/* ---- classes (7.2) ---- */

/* A class to add: its declaration (a CLASSDEF the caller read with its fields in its stage, or the server's own),
   its declaration number, and the binding it is judged against (NULL for none). */
typedef struct kpnp_schema_class_in {
	const kpnp_classdef *d;
	uint32_t decl;
	const kpnp_bind_src *bind;
} kpnp_schema_class_in;

/* The class added, compiled; its binding, NULL when none was given or the binding compiler refused the class; and
   that compiler's result (KPNP_OK when none was given), a refusal that leaves the class unbound and is not an error
   of the declaration (the caller's binding cannot hold it). */
typedef struct kpnp_schema_class_out {
	const kpnp_class *cls;
	const kpnp_binding *binding;
	kpnp_result bind_result;
} kpnp_schema_class_out;

/* The class in->d declares, compiled into the level's arena with the tables declared so far, and bound when a
   binding is given. None of the rules above broken and within max_classes; kpnp_class_compile's refusals (among
   them a table that is not declared, REQ-FORM-005) are KPNP_E_PROTOCOL; KPNP_E_NOMEM from the binding compiler
   takes nothing either. KPNP_E_INVALID for a NULL argument. */
kpnp_result kpnp_schema_class_add(kpnp_schema *sc, const kpnp_schema_class_in *in, kpnp_schema_class_out *out);

/* The class declared with number id; NULL for none. */
const kpnp_class *kpnp_schema_class(const kpnp_schema *sc, kpnp_class_id id);

/* The classes declared, and the one at place i of the order they were declared in (NULL past the last; i steps). */
size_t kpnp_schema_class_count(const kpnp_schema *sc);
const kpnp_class *kpnp_schema_class_at(const kpnp_schema *sc, size_t i);

/* The class of kind 4, or NULL. */
const kpnp_class *kpnp_schema_input_class(const kpnp_schema *sc);

/* Forgets every class declared after the first n (a larger n changes nothing), as if they had not been declared:
   for a caller that declares several classes as one and refuses them all. The memory they took is the caller's to
   rewind (kpnp_arena_rewind of the level's arena to a mark from before them). */
void kpnp_schema_classes_keep(kpnp_schema *sc, size_t n);

/* The declaration number of class id; 0 for none. */
uint32_t kpnp_schema_class_decl(const kpnp_schema *sc, kpnp_class_id id);

/* The binding of class id and the size of its rows in *row_size (which may be NULL); NULL, and 0, for a class with
   none or not declared. */
const kpnp_binding *kpnp_schema_binding(const kpnp_schema *sc, kpnp_class_id id, size_t *row_size);

/* ---- tables (7.5) ---- */

/* From now on the schema keeps the bytes of every value set, beside its length, in the level's arena: a server's,
   which sends them to each client it gives the level, and a client's that records (13: a recording started in a
   level writes the values it holds). KPNP_E_INVALID for NULL; KPNP_E_STATE once a table is declared. */
kpnp_result kpnp_schema_keep_values(kpnp_schema *sc);

/* 7.6: the most bytes of the level's arena the values of a schema of lim that keeps them take, when the arena
   writes block_extra bytes of its own beside each block it takes (a chunk's record): each table's array of blocks,
   and each entry's blocks, which double from its first value's length to less than twice its longest (so less
   than four times that, in at most 2 + log2 of it blocks), and stay until the level ends. It holds every level
   whose entries' longest values, summed over the entries, stay within max_table_bytes; long values given to many
   entries in turn take more. SIZE_MAX when that passes what a size_t holds. */
size_t kpnp_schema_values_need(const kpnp_schema_limits *lim, size_t block_extra);

/* The bytes of the level's arena the values have taken so far (blocks and their arrays); 0 in a schema that keeps
   lengths only. */
size_t kpnp_schema_values_held(const kpnp_schema *sc);

/* The table t declares: its number not declared before (and 1 to 65535), within max_tables, and its entries within
   what max_table_entries leaves. Every entry is empty. */
kpnp_result kpnp_schema_table_add(kpnp_schema *sc, const kpnp_tabledef *t, uint32_t decl);

/* The table of a TABLEDEF body into *t (which may be NULL): a body the reader refuses is KPNP_E_PROTOCOL, and the
   rest is kpnp_schema_table_add's. */
kpnp_result kpnp_schema_table_read(kpnp_schema *sc, kpnp_span body, uint32_t decl, kpnp_tabledef *t);

/* Forgets every table declared after the first n (a larger n changes nothing) with its entries, as
   kpnp_schema_classes_keep forgets classes: for tables declared together in one call, none of whose entries is
   set and none of which a class names yet. */
void kpnp_schema_tables_keep(kpnp_schema *sc, size_t n);

/* The table declared with number id into *out (the caller sets out->size): KPNP_OK, or KPNP_EMPTY for none. */
kpnp_result kpnp_schema_table(const kpnp_schema *sc, kpnp_table_id id, kpnp_tabledef *out);

/* The tables declared, the entries of all of them, the bytes of every value set, and the entries whose value is not
   empty. */
size_t kpnp_schema_table_count(const kpnp_schema *sc);
uint64_t kpnp_schema_entries(const kpnp_schema *sc);
uint64_t kpnp_schema_value_bytes(const kpnp_schema *sc);
uint64_t kpnp_schema_value_count(const kpnp_schema *sc);

/* The length of the value set in entry index of table id; 0 for an empty entry, an entry past the table's and a
   table not declared. */
uint64_t kpnp_schema_value_len(const kpnp_schema *sc, kpnp_table_id id, kpnp_table_ix index);

/* The bytes of the value set in entry index of table id, in a schema that keeps them (kpnp_schema_keep_values),
   valid until the entry is set again; an empty span for an empty entry, one past the table's, a table not
   declared, and a schema that keeps lengths only. */
kpnp_span kpnp_schema_value(const kpnp_schema *sc, kpnp_table_id id, kpnp_table_ix index);

/* The value m sets (kpnp_tableset_read's rules: the table declared, the index below its entries, the value no
   longer than its length and with no zero byte), the bytes of every value set then within max_table_bytes. An
   empty value clears the entry. A schema that keeps the values copies the bytes into the entry's block, which a
   later value of the entry reuses when it fits (kpnp_schema_impl.h): KPNP_E_NOMEM when a larger block does not fit
   the level's arena, with the old value, the totals and the arena kept. */
kpnp_result kpnp_schema_set(kpnp_schema *sc, const kpnp_tableset *m);

/* The value of a TABLESET body into *m (which may be NULL; its value points into body): a body the reader refuses is
   KPNP_E_PROTOCOL, and the rest is kpnp_schema_set's. */
kpnp_result kpnp_schema_set_read(kpnp_schema *sc, kpnp_span body, kpnp_tableset *m);

/* The tables as a kpnp_table_env, which lives as long as the schema and answers the tables declared at each call. */
const kpnp_table_env *kpnp_schema_table_env(const kpnp_schema *sc);

/* ---- baselines (8.5) ---- */

/* The baseline of entity e of class id, row (its values, a row of the class): e not 0 and below max_entities, the
   class declared and of kind 1, no baseline of e before; a value the packed row cannot keep is KPNP_E_PROTOCOL. */
kpnp_result kpnp_schema_baseline_add(kpnp_schema *sc, kpnp_entity e, kpnp_class_id id, const kpnp_wval *row,
	uint32_t decl);

/* The baseline of a BASELINE body, its values read in stage, its record into *rec (which may be NULL: its entity
   and class): a body the reader refuses is KPNP_E_PROTOCOL, and the rest is kpnp_schema_baseline_add's. */
kpnp_result kpnp_schema_baseline_read(kpnp_schema *sc, kpnp_span body, kpnp_arena *stage, uint32_t decl,
	kpnp_record *rec);

/* The baseline of entity e: KPNP_OK with its class in *id and its values in *row (a row of the class, valid until
   the next call of this function, kpnp_schema_baseline_next or kpnp_schema_baseline_add), KPNP_EMPTY when e has
   none. */
kpnp_result kpnp_schema_baseline(const kpnp_schema *sc, kpnp_entity e, kpnp_class_id *id, const kpnp_wval **row);

/* The baselines kept, and the declaration number of e's (0 for none). */
size_t kpnp_schema_baseline_count(const kpnp_schema *sc);
uint32_t kpnp_schema_baseline_decl(const kpnp_schema *sc, kpnp_entity e);

/* 8.5, 7.6: whether a peer of max_entities holds the baseline of entity e: e, and the greatest entity field value of
   its row (kept with the baseline when it was added), below the limit. A baseline is optional (8.5), so one that
   passes the limit is left out, where a snapshot with such a value closes the connection. False when e has none.
   The rule the server and a recorder share. */
bool kpnp_schema_baseline_held(const kpnp_schema *sc, uint64_t max_entities, kpnp_entity e);

/* The baselines a peer of max_entities holds (kpnp_schema_baseline_held); 0 for NULL. */
size_t kpnp_schema_baselines_held(const kpnp_schema *sc, uint64_t max_entities);

/* ---- cursors ---- */

/* A place in the classes, the tables, the values or the baselines of one schema: all zero (memset) is before the
   first. It is valid while the schema takes no declaration of what it walks (a class, a table, a value, a
   baseline). */
typedef struct kpnp_schema_cursor {
	const struct kpnp_schema_cnode *cls;
	const struct kpnp_schema_tnode *table;
	const struct kpnp_schema_bnode *baseline;
	uint64_t index;
	bool started;
} kpnp_schema_cursor;

/* The next class in the order of declaration (kpnp_schema_class_at's), or NULL past the last or for NULL. */
const kpnp_class *kpnp_schema_class_next(const kpnp_schema *sc, kpnp_schema_cursor *c);

/* The next table in the order of declaration into *out (the caller sets out->size): KPNP_OK, or KPNP_EMPTY past
   the last. KPNP_E_INVALID for NULL. */
kpnp_result kpnp_schema_table_next(const kpnp_schema *sc, kpnp_schema_cursor *c, kpnp_tabledef *out);

/* The next entry whose value is not empty, the tables in the order of declaration and each table's entries by
   index, into *out (the caller sets out->size; out->value points at the schema's bytes, valid as
   kpnp_schema_value's): KPNP_OK, or KPNP_EMPTY past the last. KPNP_E_STATE in a schema that keeps lengths only;
   KPNP_E_INVALID for NULL. */
kpnp_result kpnp_schema_value_next(const kpnp_schema *sc, kpnp_schema_cursor *c, kpnp_tableset *out);

/* The next baseline in the order of declaration into *out (the caller sets out->size): its entity, its class and
   its values (a row valid as kpnp_schema_baseline's); KPNP_OK, or KPNP_EMPTY past the last. KPNP_E_INVALID for
   NULL. */
kpnp_result kpnp_schema_baseline_next(const kpnp_schema *sc, kpnp_schema_cursor *c, kpnp_baseline_item *out);

/* ---- records ---- */

/* The classes as a kpnp_rec_ctx, which lives as long as the schema: class_of the classes declared, input_class the
   class of kind 4, max_entities the limit, and start_of the baselines (KPNP_START_BASELINE; KPNP_EMPTY for any
   other start: a schema holds no snapshot). */
const kpnp_rec_ctx *kpnp_schema_rec_ctx(const kpnp_schema *sc);

/* ---- the declarations as a kpnp_decl_set ---- */

/* The walks a kpnp_decl_set reads a schema through (the writer asks for each list in order: a walk goes on from the
   index asked for last, and begins again for one behind it). owner is the caller's, for the accessors it sets
   itself (the manifest), which reach it through set->user: that is this struct. */
typedef struct kpnp_schema_walks {
	const kpnp_schema *sc;
	void *owner;
	uint64_t max_entities;
	kpnp_schema_cursor classes;
	size_t classes_i;
	kpnp_schema_cursor tables;
	size_t tables_i;
	kpnp_schema_cursor values;
	size_t values_i;
	kpnp_schema_cursor baselines;
	size_t baselines_i;
} kpnp_schema_walks;

/* 7.2, 7.5, 8.5: the schema's tables, table values, classes (in kpnp_schema_class_at's order) and the baselines a
   peer of max_entities holds (kpnp_schema_baseline_held) as *set, over u, which lives as long as set is used. The
   schema keeps its values (kpnp_schema_keep_values): one that keeps lengths only gives a set whose values do not
   read. The level, the manifest, max_message and max_manifest are the caller's to set. */
void kpnp_schema_decl_set(const kpnp_schema *sc, void *owner, uint64_t max_entities, kpnp_schema_walks *u,
	kpnp_decl_set *set);

#endif /* KPNP_SCHEMA_H */
