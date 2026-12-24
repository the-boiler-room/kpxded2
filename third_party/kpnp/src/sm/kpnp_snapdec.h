/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's snapshot decoder (8.1 to 8.4, 16): the SNAP parts of one level, read into the snapshots the client
   holds. Level 2. It reads records through the codec (kpnp/codec/payload.h) and keeps their rows packed
   (codec/kpnp_rowpack.h); it converts nothing to a game's rows.

   A SNAP is read in this order, and not read beyond the field that discards it (6.2): its level serial (one of
   another level is discarded, 6.5); its number (a part of a snapshot numbered below the highest seen is
   discarded, as is one of a snapshot given up for room, 8.4); its base (a SNAP whose base is not held is
   discarded and has no other effect: it does not count as a part that has arrived, 8.3); then its tick and part,
   compared with the parts of the same snapshot that came before (8.4), and its records (8.2). A part of a higher
   number than any seen gives up the parts of the incomplete snapshot, if there is one: the decoder holds the parts
   of at most one incomplete snapshot. A snapshot is complete when every part from 0 to the one marked last has
   come, in any order; it is then held, and only then can it be acknowledged, read or used as a base (8.4).

   Held snapshots (8.3). A complete snapshot is kept until a SNAP of the level numbered more than "history" above it
   has been taken (one discarded is not counted), and then given up; the base of the incomplete snapshot is kept
   until that snapshot is complete or given up, so at most history + 2 are held. Each is a list of entries in
   rising entity order, entry 0 the player record, each naming a packed row. An entity that has no record in the
   snapshot shares the row of its base: rows are counted, and a row goes when no snapshot names it. The "event" of
   an entity class (16) is not in the packed row: an entry tells it only when the snapshot carried a record for the
   entity, and zero otherwise.

   The row pool. Rows, the lists of entries and the visibility bytes are blocks of a pool that grows in chunks
   taken from the arena it is given (the level's), up to the arena's budget and, when the configuration sets one,
   the pool's own. A block is never moved while it is held: the start rows that the record reader asks for during
   kpnp_snap_next point into the pool while the new rows are packed into it. A chunk whose blocks have all gone is
   used again; the arena does not free. When the pool has no room for a snapshot beside those 8.3 makes the client
   keep, the snapshot is dropped as if a part had been lost (KPNP_DIAG_SNAP_NO_ROOM) and the parts of it that come
   later are discarded; only a snapshot with no base that does not fit when no snapshot is held is a fault
   (KPNP_E_CANNOT_HOLD).

   Records go through the kpnp_rec_ctx the caller gives with each part: its class_of names the classes of the level
   and its start_of answers for baselines (KPNP_START_BASELINE); the decoder answers for the base itself. Every
   field of a record's class is read and kept, whatever its name; the binding that takes a row into a game's
   storage applies the fields it knows. A protocol error (KPNP_DIAG_SNAP_BAD, KPNP_DIAG_SNAP_PARTS) or a fault
   leaves the decoder refusing every later part (KPNP_E_STATE): the connection ends. The decoder lives in its
   arena and goes with it at the end of the level. */

#ifndef KPNP_SNAPDEC_H
#define KPNP_SNAPDEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/codec/record.h"
#include "kpnp/types.h"

#define KPNP_SNAPDEC_CHUNK 16384u /* the default size of a pool chunk, its head included */

typedef struct kpnp_snapdec kpnp_snapdec; /* lives in its arena */
struct kpnp_snapdec_entry;                /* one entity of a held snapshot (kpnp_snapdec_row_at reads it) */

typedef struct kpnp_snapdec_config {
	kpnp_level_serial level; /* the serial of the level whose SNAPs are read; not 0 */
	uint64_t max_entities;   /* the client's limit (4.5, 7.6): 1 to KPNP_CLIENT_LIMIT_MAX */
	uint32_t history;        /* the client's "history" (4.5, 8.3): 1 to KPNP_HISTORY_MAX */
	uint32_t max_parts;      /* the client's "max_parts" (4.5, 8.4): 1 to KPNP_MAX_PARTS_MAX */
	size_t budget;           /* the most bytes of chunks the pool takes; 0: the arena's budget alone */
	size_t chunk_bytes;      /* the size of a chunk; 0: KPNP_SNAPDEC_CHUNK. A larger block takes a multiple of it */
} kpnp_snapdec_config;

/* What one SNAP did. diag is 0 for a part taken; for one discarded without error, KPNP_DIAG_STALE_LEVEL,
   KPNP_DIAG_SNAP_DROPPED (a part of an older snapshot, or of one given up for room), KPNP_DIAG_SNAP_NO_BASE or
   KPNP_DIAG_SNAP_NO_ROOM (this part's snapshot was given up for room now); for a refusal, KPNP_DIAG_SNAP_BAD (8.2:
   a malformed body or record) or KPNP_DIAG_SNAP_PARTS (8.4: parts that do not agree). */
typedef struct kpnp_snapdec_out {
	uint32_t diag;
	bool gave_up;         /* the part began a newer snapshot and the parts of an incomplete one were dropped (8.4) */
	bool complete;        /* the part completed its snapshot, which is now held */
	kpnp_snap_num number; /* the SNAP's number; 0 when it was not read */
} kpnp_snapdec_out;

/* A held snapshot: valid until the next kpnp_snapdec_part. */
typedef struct kpnp_snapdec_snap {
	kpnp_snap_num number;
	kpnp_snap_num base;  /* the number of its base; 0: none */
	kpnp_tick tick;
	kpnp_cmd_num input;  /* 8.1: the newest command applied */
	kpnp_span vis;       /* 8.1: the area bits, the base's when the snapshot sent none */
	bool vis_all;        /* 8.1: no base and no bits sent: every area is visible */
	size_t count;        /* the entities held, the player record not counted */
	const struct kpnp_snapdec_entry *entries; /* count + 1 entries, for kpnp_snapdec_row_at */
} kpnp_snapdec_snap;

/* One entry of a held snapshot. */
typedef struct kpnp_snapdec_row {
	kpnp_entity entity; /* 0: the player record */
	kpnp_class_id cls;
	kpnp_span packed;   /* a packed row of the class cls (kpnp_rowpack_unpack) */
	uint64_t event;     /* 16: the "event" the snapshot carried; 0 for an entity without a record in it */
} kpnp_snapdec_row;

/* What the pool holds now, and counts since the decoder was made. */
typedef struct kpnp_snapdec_stats {
	size_t chunks;        /* chunks taken from the arena (in use or free) */
	size_t chunk_bytes;   /* their bytes */
	size_t rows_live;     /* rows held, each counted once however many snapshots name it */
	size_t blocks_live;   /* blocks held: rows, lists of entries, visibility bytes and the parts being built */
	size_t snaps_held;
	uint64_t rows_made;   /* rows packed from records */
	uint64_t rows_shared; /* entries that took the row of their base */
} kpnp_snapdec_stats;

/* A decoder in a, which must be initialised. It takes its fixed part (the struct, two rows of
   KPNP_CLASS_MAX_FIELDS values for the reader, and history + 2 snapshot slots) at once and its pool later, as parts
   come. KPNP_E_INVALID: a NULL argument or a configuration out of the ranges above; KPNP_E_NOMEM: the fixed part
   does not fit (the arena is then as it was). */
kpnp_result kpnp_snapdec_create(kpnp_arena *a, const kpnp_snapdec_config *cfg, kpnp_snapdec **out);

/* The bytes of the fixed part kpnp_snapdec_create takes for history, alignment included (saturating): what the
   arena holds beside the pool. */
size_t kpnp_snapdec_fixed_need(uint32_t history);

/* One SNAP body (its type and length read, the serial not yet), read with ctx (whose max_entities the decoder
   replaces with its own) as the order above says. *out tells what it did. KPNP_OK: taken or discarded;
   KPNP_E_PROTOCOL: a protocol error (diag says which); KPNP_E_CANNOT_HOLD: a snapshot with no base that the pool
   cannot hold when no snapshot is held (diag KPNP_DIAG_SNAP_NO_ROOM); KPNP_E_INVALID: a NULL argument, or ctx
   without its callbacks; KPNP_E_STATE: the decoder refused a part before, or failed (now or before: a class that
   no longer answers for a row it holds). Any other result is a callback's for a baseline, passed on as a fault;
   a KPNP_E_NOMEM from it is read as the pool's, and the snapshot is dropped for room. After every result but
   KPNP_E_INVALID the views of held snapshots taken before are no longer valid. */
kpnp_result kpnp_snapdec_part(kpnp_snapdec *d, const kpnp_rec_ctx *ctx, kpnp_span body, kpnp_snapdec_out *out);

/* The number of the newest snapshot held, which an INPUT acknowledges (8.3); false when none is held. */
bool kpnp_snapdec_newest(const kpnp_snapdec *d, kpnp_snap_num *out);

/* Held snapshot n into *out: KPNP_EMPTY when it is not held (never complete, or given up); KPNP_E_INVALID for a
   NULL argument. */
kpnp_result kpnp_snapdec_get(const kpnp_snapdec *d, kpnp_snap_num n, kpnp_snapdec_snap *out);

/* Entry i of a held snapshot: 0 is the player record, 1 to s->count the entities in rising order. KPNP_E_INVALID:
   a NULL argument or i past s->count. */
kpnp_result kpnp_snapdec_row_at(const kpnp_snapdec_snap *s, size_t i, kpnp_snapdec_row *out);

void kpnp_snapdec_stats_get(const kpnp_snapdec *d, kpnp_snapdec_stats *out);

#endif /* KPNP_SNAPDEC_H */
