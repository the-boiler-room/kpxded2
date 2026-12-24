/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's tick store (8.1, 8.3, 16): the ticks of a level as packed rows (codec/kpnp_rowpack.h) that every
   client shares, the newest "event" of each entity, and for each client the snapshots it may yet use as a delta
   base. Level 2. It converts nothing: the caller gives each row as wire values, and reads rows back as packed
   bytes.

   Ticks. A tick is built row by row and then kept or dropped whole (kpnp_tickstore_tick_begin, _tick_row,
   _tick_end): a tick that is refused leaves the newest as it was. Only the newest tick can be read by entity number;
   an older tick lives on only through the history entries that refer to its rows, and is given up when none does.
   The field "event" (16) is kept out of the row: the store keeps, for each entity, the value and tick of its newest
   non-zero "event" of the level.

   Histories (8.3). For each client slot, its snapshots by number, at most min(history, KPNP_TICKSTORE_HISTORY_MAX)
   of them: each is its player row (entity 0, packed into the newest tick) and a list of (entity, row reference) in
   rising entity order, where the reference names the newest tick's row of the entity or a row an older snapshot
   holds (an entity held back, 8.4). An acknowledgement of n drops the client's snapshots below n
   (kpnp_tickstore_drop_below); a new snapshot beyond the history drops the oldest when it is kept. Neither is an
   eviction. A row reference is good while the newest tick or a kept snapshot holds the row (or the snapshot being
   built, which takes it at kpnp_tickstore_snap_add); once neither does, it may name another row or none, so a
   reference is read again from a snapshot or the newest tick, never kept across calls that drop.

   Memory. Everything comes from one arena, the caller's, whose budget is tick_store_budget, and which the store
   owns from kpnp_tickstore_create on: the fixed part first, then pages of one size taken as they are needed and
   kept on a free list (the arena does not free). Rows go into pages one after the other, tick after tick, never
   across a page's end; a page goes back to the free list when no tick that wrote into it is kept. A snapshot's
   entries lie in one page of its client's own pages; a page goes back when no snapshot in it is kept.

   Eviction (8.3, REQ-BASE-001). When no page or tick slot can be had, the store gives up the oldest tick kept that
   is not the newest: in slot order, every snapshot that refers to it is dropped, and this repeats until the
   allocation succeeds. Whether a client has a base is answered by kpnp_tickstore_get on the number of its last
   acknowledgement: KPNP_EMPTY means the base is lost (never made, beyond the history, or evicted) and the next
   snapshot goes with no base. The mark only says why, for KPNP_DIAG_BASE_EVICTED: it is set when eviction drops the
   client's base, read and cleared by kpnp_tickstore_take_mark, and cleared too when a later acknowledgement names a
   snapshot the store still keeps. Only what an empty store cannot hold is refused: a tick, KPNP_E_NOMEM at
   kpnp_tickstore_tick_row; a snapshot, KPNP_E_NOMEM at kpnp_tickstore_snap_begin.

   The budget. kpnp_tickstore_default_budget gives each client slot KPNP_TICKSTORE_CLIENT_BUDGET and each entity
   number KPNP_TICKSTORE_TICKS_HELD rows of KPNP_TICKSTORE_ROW_BUDGET bytes: with no eviction it holds acknowledgements
   up to 4 ticks late at intervals up to 3 ticks with entries held back up to 8 ticks (and three snapshots lost in a
   row), every entity number present at rows of up to 304 bytes stored, and a client of up to 256 KiB (K below:
   V up to 682 visible with a history of 32 and the default page). More, larger rows, or a budget set lower reach the
   ceiling: the store evicts as above, and only then refuses.

   The byte formula. For a level whose entity rows pack to R bytes (kpnp_rowpack_size) and whose player rows to Rp,
   with P entities present, C client slots each seeing V entities, a history H = min(history, 32), E entity numbers,
   a page of G bytes (KPNP_TICKSTORE_PAGE_MIN, at least (E + 1) x 8) and a level block of B bytes a client:
     a stored row          r  = KPNP_TICKSTORE_ROW_HEAD + R             (player rows likewise, rp = 16 + Rp)
     a tick                T  = P x r, in pages of G that lose less than one row at their end
     a history entry           KPNP_TICKSTORE_ENTRY_BYTES (8)
     a snapshot's entries  s  = 8 x (V + 1), at most floor(G / s) snapshots in one of its client's pages
     one client, n held    K  = B + (ceil(n / floor(G / s)) + 1) x G + n x rp, n up to H + 1 (the one built)
     the fixed part        F  = kpnp_tickstore_fixed_bytes: the store, the page directory, 32 x E for the newest
                                and the building tick's indexes and the events, a tick slot of 32 bytes for each of
                                C x 32 + 2 ticks, and C x (B + the client slot)
     in all                F + (ticks kept) x T + C x K, each page with its arena chunk's head.
   A tick is kept while a snapshot refers to it: with acknowledgements d ticks late at a snapshot interval i, and
   entries held back up to h ticks, about d + 2 x i + h ticks; with none, up to 32 x i ticks, and then the budget
   evicts. "Beyond the shared ticks" a client costs K, the per-client figure of kpnp_tickstore_stats; K grows with V
   (entries) and with Rp, and passes 256 KiB from V = 683 at n = 33, B = 17408, rp = 632 and G = 16392. */

#ifndef KPNP_TICKSTORE_H
#define KPNP_TICKSTORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "codec/kpnp_layout.h"
#include "kpnp/arena.h"
#include "kpnp/types.h"

#define KPNP_TICKSTORE_HISTORY_MAX 32u      /* the most snapshots kept for one client (8.3 bounds it from above) */
#define KPNP_TICKSTORE_PAGE_MIN 16384u       /* the least page size */
#define KPNP_TICKSTORE_ROW_HEAD 16u          /* the bytes a stored row takes before its packed bytes */
#define KPNP_TICKSTORE_ENTRY_BYTES 8u        /* one history entry */
#define KPNP_TICKSTORE_CLIENT_BUDGET 262144u /* the default budget gives this much to each client slot */
#define KPNP_TICKSTORE_TICKS_HELD 28u        /* and this many ticks of each entity number */
#define KPNP_TICKSTORE_ROW_BUDGET 320u       /* at this many bytes a row, its head and a page's end included */
#define KPNP_TICKSTORE_BUDGET_MIN 4194304u   /* and never less than this in all */
#define KPNP_TICKSTORE_PAGE_MAX ((size_t)1u << 24) /* the largest page_bytes */
#define KPNP_TICKSTORE_PAGE_UNIT 8u          /* a page is a multiple of this */
#define KPNP_TICKSTORE_ENTITIES_MAX ((size_t)2097151u) /* the most entities: (E + 1) x 8 fits the largest page */

typedef struct kpnp_tickstore kpnp_tickstore; /* lives in its arena */

/* A row the store keeps: 0 names none. A value type of the store, compared with kpnp_tickstore_ref_eq. */
typedef struct kpnp_tickstore_ref {
	uint32_t h;
} kpnp_tickstore_ref;

static inline bool kpnp_tickstore_ref_eq(kpnp_tickstore_ref a, kpnp_tickstore_ref b)
{
	return a.h == b.h;
}

/* One entity of a snapshot: entity 0 is the player row. */
typedef struct kpnp_tickstore_entry {
	kpnp_entity e;
	kpnp_tickstore_ref ref;
} kpnp_tickstore_entry;

/* A row as kept: its class, the tick it was given at, and its packed bytes (valid while the row is kept). */
typedef struct kpnp_tickstore_row {
	kpnp_class_id cls;
	kpnp_tick tick;
	kpnp_span packed;
} kpnp_tickstore_row;

/* A row given as wire values: its class, and a row of kpnp_wval for every field of it. */
typedef struct kpnp_tickstore_wire {
	const kpnp_class *cls;
	const kpnp_wval *row;
} kpnp_tickstore_wire;

/* A snapshot as kept: the newest tick when it was made, and its entries (player first, then rising entity numbers),
   valid until the next call that can drop it (any call that takes memory, drops or resets). */
typedef struct kpnp_tickstore_snap {
	kpnp_snap_num num;
	kpnp_tick tick;
	const kpnp_tickstore_entry *entries;
	size_t count;
} kpnp_tickstore_snap;

typedef struct kpnp_tickstore_config {
	size_t budget;       /* the arena's budget: the store sizes its page directory from it */
	size_t clients;      /* client slots, 0 to clients - 1 */
	size_t entities;     /* entity numbers 0 to entities - 1 a tick may hold */
	size_t client_block; /* bytes of each client's level block (kpnp_tickstore_client_block); may be 0 */
	size_t page_bytes;   /* 0: the default, max(KPNP_TICKSTORE_PAGE_MIN, (entities + 1) x 8), to a multiple of 8 */
} kpnp_tickstore_config;

/* What the store holds now, and counts since it was created. Bytes are of pages and the fixed part, not of the
   arena's chunk heads (the arena's held bytes are those plus the heads). */
typedef struct kpnp_tickstore_stats {
	size_t fixed_bytes;       /* the fixed part: kpnp_tickstore_fixed_bytes */
	size_t page_bytes;        /* G */
	size_t pages;             /* pages taken from the arena (in use or free) */
	size_t row_bytes;         /* pages holding rows, in bytes */
	size_t history_bytes;     /* pages holding history entries, in bytes */
	size_t ticks_kept;        /* the newest included */
	size_t ticks_peak;
	size_t snaps_kept;        /* over every client */
	size_t client_peak;       /* the most one client has held: its level block, entry pages and player rows */
	uint64_t evictions;       /* snapshots dropped at the budget */
	uint64_t rows_packed;     /* rows packed, player rows included */
	uint64_t row_bytes_packed;
	uint64_t bytes_compared;  /* by kpnp_tickstore_same */
	uint64_t entries_written; /* history entries, player rows included */
} kpnp_tickstore_stats;

/* The default tick_store_budget for max_connections client slots and entities entity numbers ("The budget" above):
   max_connections x KPNP_TICKSTORE_CLIENT_BUDGET + entities x KPNP_TICKSTORE_TICKS_HELD x KPNP_TICKSTORE_ROW_BUDGET,
   at least KPNP_TICKSTORE_BUDGET_MIN; the largest size_t when that passes it. */
size_t kpnp_tickstore_default_budget(size_t max_connections, size_t entities);

/* The page size and the fixed part a configuration gives (the formula above); 0 for a configuration create would
   refuse. */
size_t kpnp_tickstore_page_bytes(const kpnp_tickstore_config *cfg);
size_t kpnp_tickstore_fixed_bytes(const kpnp_tickstore_config *cfg);

/* A store in a, which must be initialised, empty, with cfg->budget as its budget, and used by nothing else until it
   is reset. KPNP_E_INVALID: a NULL argument, no client slot, fewer than 2 entity numbers or more than 2^31, or a
   page_bytes below the default's floor or past 2^24, or a fixed part past the largest size_t. KPNP_E_NOMEM: the fixed part does not fit, or the budget
   holds fewer than two pages beside it; the arena is then as it was. entities is at most 2^21 - 1 (2097151) on 32-bit
   and 64-bit builds alike, so that a snapshot of every entity, (E + 1) x 8 bytes, fits the largest page (2^24); the
   wire sets no ceiling (entity numbers are varints), so a map of more entities than a classic level is held as long
   as the fixed part (about 32 bytes an entity number, beside the level blocks) and the pages fit the budget, every
   size checked against the largest size_t. */
kpnp_result kpnp_tickstore_create(kpnp_arena *a, const kpnp_tickstore_config *cfg, kpnp_tickstore **out);

/* 7.1: a new level. Every tick, event and snapshot goes, every client slot is cleared (kpnp_tickstore_client_reset
   begins it again) and its level block zeroed, and every page goes back to the arena. The counts of
   kpnp_tickstore_stats stay. */
void kpnp_tickstore_reset(kpnp_tickstore *ts);

/* ---- ticks ---- */

/* Starts building tick t. KPNP_E_INVALID: t is not above the newest; KPNP_E_STATE: a tick or a snapshot is being
   built. */
kpnp_result kpnp_tickstore_tick_begin(kpnp_tickstore *ts, kpnp_tick t);

/* Entity e of the tick being built: its class and its wire values (a row of kpnp_wval for every field of c). The
   row is packed without "event"; a non-zero "event" becomes e's newest when the tick is kept. KPNP_E_INVALID: e is
   0, at or past the configured entities, or given twice in this tick, or the row is refused by kpnp_rowpack_size;
   KPNP_E_RANGE: a form 2 value too long to pack; KPNP_E_STATE: no tick is being built; KPNP_E_NOMEM: the row is
   larger than a page, or the store holds nothing else and still has no room. After any refusal the tick being
   built can still be kept or dropped. */
kpnp_result kpnp_tickstore_tick_row(kpnp_tickstore *ts, kpnp_entity e, const kpnp_class *c, const kpnp_wval *row);

/* Keeps the tick being built as the newest (keep), or drops it and every row given for it. KPNP_E_STATE: no tick is
   being built. */
kpnp_result kpnp_tickstore_tick_end(kpnp_tickstore *ts, bool keep);

/* The newest tick: KPNP_EMPTY when none is kept in this level. */
kpnp_result kpnp_tickstore_newest(const kpnp_tickstore *ts, kpnp_tick *t);

/* The newest tick's row of entity e: KPNP_EMPTY when that tick does not hold e (or there is none). */
kpnp_result kpnp_tickstore_row_of(const kpnp_tickstore *ts, kpnp_entity e, kpnp_tickstore_ref *out);

/* The row ref names, if it is kept: KPNP_E_INVALID otherwise. */
kpnp_result kpnp_tickstore_row_get(const kpnp_tickstore *ts, kpnp_tickstore_ref ref, kpnp_tickstore_row *out);

/* Whether two kept rows hold the same values: the same reference, else the same class and packed bytes (counted in
   bytes_compared). A reference that names no kept row is the same as no other. */
bool kpnp_tickstore_same(kpnp_tickstore *ts, kpnp_tickstore_ref a, kpnp_tickstore_ref b);

/* 16: entity e's newest non-zero "event" of the level and the tick it was given at; KPNP_EMPTY when it had none. */
kpnp_result kpnp_tickstore_event(const kpnp_tickstore *ts, kpnp_entity e, uint64_t *value, kpnp_tick *t);

/* ---- histories ---- */

/* A client slot begins (a connection takes it, or its level begins): its snapshots go, its mark is cleared, its
   level block zeroed, and it keeps at most min(history, KPNP_TICKSTORE_HISTORY_MAX) snapshots. KPNP_E_INVALID: no
   such slot, or a history of 0; KPNP_E_STATE: a snapshot is being built. */
kpnp_result kpnp_tickstore_client_reset(kpnp_tickstore *ts, size_t client, uint32_t history);

/* The client's level block (cfg.client_block bytes, zeroed by the resets), or NULL for no such slot or no block. */
void *kpnp_tickstore_client_block(kpnp_tickstore *ts, size_t client);

/* The bytes of each client's level block, as configured (cfg.client_block); 0 for NULL. */
size_t kpnp_tickstore_client_block_bytes(const kpnp_tickstore *ts);

/* Starts the client's snapshot n of the newest tick, with its player row, and room for count entities after it: the
   number of entities this snapshot will add with kpnp_tickstore_snap_add (the client's visible entities the newest
   tick holds, at most entities - 1); its entries are reserved in one page. A client already holding its history
   drops its oldest snapshot when this one is kept (kpnp_tickstore_snap_end), so the base stays while it is built.
   KPNP_E_INVALID: no such slot, a slot not begun, n not above the client's newest snapshot, count at or past the
   configured entities, or a player row kpnp_rowpack_size refuses; KPNP_E_STATE: no tick is kept, or a tick or
   snapshot is being built; KPNP_E_NOMEM: the store holds nothing else and has still no room. Eviction may drop this
   client's own snapshots: read the base only after this call. */
kpnp_result kpnp_tickstore_snap_begin(kpnp_tickstore *ts, size_t client, kpnp_snap_num n, kpnp_tickstore_wire player,
                                      size_t count);

/* The player row of the snapshot being built, to compare with the base's (kpnp_tickstore_same) before
   kpnp_tickstore_snap_end; none (0) when no snapshot is being built. */
kpnp_tickstore_ref kpnp_tickstore_snap_player(const kpnp_tickstore *ts);

/* The next entity of the snapshot being built and the row the client will hold for it: the newest tick's row
   (kpnp_tickstore_row_of) or a row an older snapshot holds. Takes no memory. KPNP_E_INVALID: e is not above the
   entity before (or is 0), the room given at begin is full, or ref names no kept row; KPNP_E_STATE: no snapshot is
   being built. */
kpnp_result kpnp_tickstore_snap_add(kpnp_tickstore *ts, kpnp_entity e, kpnp_tickstore_ref ref);

/* Keeps the snapshot being built (keep), or drops it. KPNP_E_STATE: none is being built. */
kpnp_result kpnp_tickstore_snap_end(kpnp_tickstore *ts, bool keep);

/* The client's snapshot n: KPNP_EMPTY when it is not kept (never made, dropped, evicted); KPNP_E_INVALID for no
   such slot. */
kpnp_result kpnp_tickstore_get(const kpnp_tickstore *ts, size_t client, kpnp_snap_num n, kpnp_tickstore_snap *out);

/* 8.3: the client acknowledged n: its snapshots below n go, and n becomes its base; when the store keeps snapshot
   n, the client's mark is cleared. An n at or below its base before changes nothing. KPNP_E_INVALID: no such slot; KPNP_E_STATE: a snapshot is being built. */
kpnp_result kpnp_tickstore_drop_below(kpnp_tickstore *ts, size_t client, kpnp_snap_num n);

/* Whether eviction dropped the client's base since the last call or the last acknowledgement of a kept snapshot,
   for KPNP_DIAG_BASE_EVICTED; the mark is cleared. False for no such slot. The test for a base is
   kpnp_tickstore_get. */
bool kpnp_tickstore_take_mark(kpnp_tickstore *ts, size_t client);

/* What the store holds and counts; the bytes one client holds now (kpnp_tickstore_client_bytes). */
void kpnp_tickstore_stats_get(const kpnp_tickstore *ts, kpnp_tickstore_stats *out);
size_t kpnp_tickstore_client_bytes(const kpnp_tickstore *ts, size_t client);

#endif /* KPNP_TICKSTORE_H */
