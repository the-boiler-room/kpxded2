/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The snapshot encoder (8.1 to 8.5, 16): one client's next snapshot from the newest tick of the tick store
   (sm/kpnp_tickstore.h), written as the bodies of its SNAP parts and kept in the store as that client's snapshot.
   Level 2; it reads classes through the kpnp_rec_ctx it is given and the rest from plain numbers, and calls no
   other state machine but the tick store.

   The base (8.3). The snapshot the client acknowledged last is the base when the store still keeps it and its
   number is at most the client's "history" below this one; otherwise the snapshot has no base. Why a base is gone
   (kpnp_tickstore_take_mark) is the caller's to count.

   Records (8.2). Against the base, an entity of visible that the newest tick holds and whose class is acknowledged
   gets a record when it is new to the client (head bit 1, from zero), of another class than the base holds (head bit
   1), or changed (the fields that differ, from the base's row); an entity the base holds that the snapshot does not
   is removed. An entity whose row the base holds unchanged costs one comparison of row references, or of packed
   bytes once a tick for every client with the same base row, and no field is decoded: the record of a pair of rows
   is computed once a tick and shared by every client whose base holds the same row (kpnp_snapenc_stats). An entity
   of visible that the newest tick does not hold is not shown; one whose class is not acknowledged is left out.

   "event" (16). The field is kept out of the packed rows; an entity carries the newest "event" the tick store holds
   for it when that was given after the tick of the client's snapshot before in this level (the first snapshot of a
   level: given at the newest tick). An entity that is otherwise unchanged gets a record for it. A record that is
   left out loses its "event": it is never kept for a later snapshot.

   Parts (8.4). Each part's body is at most send.direct_max bytes; part 0 holds the head, "input", the player record
   and "vis", which are written whatever credit and room say (the player record is never held back). Records follow
   in rising entity order, a part after another, as long as the parts fit the credit (datagram bytes), the room
   (queue bytes) and out, and their count is at most the client's "max_parts" and, with a base,
   KPNP_SNAPENC_BASE_PARTS. A record that is not sent is held back (8.4): with a base the client keeps what the base
   holds for that entity, and so does the store; without a base the entity is not in the snapshot.

   Without a base the first record that does not fit ends the snapshot: it and every record above it are held back,
   and are neither computed nor judged, so that the same entities, the highest numbers, are left out each time.

   With a base, hold-back ranks (kpnp_snapenc_parts.c). The walk notes each entity in the work array without encoding
   a record: nothing to send, held (its class not acknowledged: kept as the base has it, its state kept), or a
   candidate. The candidates are encoded in rising order, each once, into the staging buffer, and when they all fit
   the budget (kpnp_snapenc_parts_budget, less the part ends' loss) they all go, as without a base. Otherwise they
   are taken in rank order while each fits: first an entity whose "event" is due; then one whose turn came while its
   base held its newest row; then one that is protected, its run (the consecutive snapshots that carried its newest
   row) shorter than g, the snapshots from the base to this one, since the base does not yet carry it and holding it
   back would undo at the client what it was sent; then the one that has waited the most snapshots; ties to the lower
   entity number. The first that does not fit ends the choice; the records taken are placed in rising order, and one
   its part has no room for after all is held back too. Each entity's state, two bytes an entity number at the start
   of the client's block in the tick store, is its run or its wait (kpnp_snapenc_impl.h). A snapshot whose base
   already holds the entity's newest row keeps its run or its wait going; a state of 0 stays 0. A wait in such a
   snapshot that ranks above a record the snapshot took by age is owed its turn (KPNP_SNAPENC_TURN), kept while it
   waits and cleared when it is taken. The rule without a base is used instead, counted in unranked, when the encoder
   has no work array (config.entities 0), the client's block does not hold the states, or the walk meets an entity
   number at or above config.entities.

   Bound. With the figures constant (U the budget, U' = U - cap x (the largest bound - 1) after the part ends' loss,
   C the candidates' bytes of in-part bounds, g the snapshots from the base to this one), every candidate is taken
   within ceil(C / U') x g snapshots, and the base holds it g snapshots later; this holds while every entity keeps
   changing. An entity that has stopped changing shows its last g sent values in turn (after a drop, its value from
   before its run) until its next turn, at most ceil(C / U') x g + g - 1 snapshots after it began to wait (U' less
   what due "events" take); every snapshot from that turn shows its last row. One that is released at the end of its
   run while it still changes shows values at most g - 1 snapshots older than its newest until its next turn, and one
   dropped while protected (displaced by a due "event", or by a record that grew) shows its value from before its run
   until then. Without a base the parts are packed to the last byte; with one, the choice is made against a
   conservative budget, so the first snapshot with a base can take fewer records than the one before it sent without
   one.

   Faults. KPNP_E_LIMIT with out->fault filled, and nothing kept: an entity number in visible at or above the
   client's "max_entities" (7.6), the value of an entity field (7.3, encoding 5) a record would send at or above it,
   or a record (the player record with "vis" in part 0, or an entity record in a part of its own) larger than
   direct_max (8.4, 7.6). A record is judged when it is computed: without a base in rising order up to the first
   that does not fit; with a base in rising order up to the first that does not fit, and then as its rank reaches
   it, so that a record never reached closes nothing. The caller closes the connection with reason 2; the fault
   names what and how many bytes. */

#ifndef KPNP_SNAPENC_H
#define KPNP_SNAPENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/codec/record.h"
#include "kpnp/types.h"
#include "sm/kpnp_tickstore.h"

#define KPNP_SNAPENC_BASE_PARTS 4u     /* the most parts of a snapshot with a base */
#define KPNP_SNAPENC_RECORD_MAX 65536u /* the most bytes one record is written into before it is measured */
#define KPNP_SNAPENC_SLOTS_MIN 16u

typedef struct kpnp_snapenc kpnp_snapenc; /* lives in its arena */

/* The records a tick remembers: slots, a power of two of at least KPNP_SNAPENC_SLOTS_MIN, of which three quarters
   are used, and pool_bytes for their bytes. When either is full a record is computed for each client again. Every
   user zeroes the struct before setting members, so that a member added later is 0. */
typedef struct kpnp_snapenc_config {
	size_t slots;
	size_t pool_bytes;
	size_t entities; /* the store's entity numbers: a work entry each, and the staging buffer, for hold-back with a
	                    base; 0: none (the snapshot is made by the rule with no base) */
} kpnp_snapenc_config;

/* What delivery allows the parts now, as the endpoint gives it: the three figures are in different units, and a
   part's body becomes each by the two per-part costs: datagram bytes = header + the SNAP framed (6.2), queue bytes
   = entry + the body. */
typedef struct kpnp_snapenc_room {
	uint64_t credit;   /* datagram bytes */
	uint64_t room;     /* queue bytes */
	size_t direct_max; /* body bytes of one part */
	size_t header;
	size_t entry;
} kpnp_snapenc_room;

/* One snapshot to make. */
typedef struct kpnp_snapenc_in {
	size_t client;                /* the client's slot in the tick store */
	kpnp_level_serial level;
	kpnp_snap_num number;         /* above the client's snapshots before */
	kpnp_snap_num acked;          /* the newest the client acknowledged (8.3); 0: none */
	uint64_t history;             /* the client's "history" */
	uint64_t max_parts;           /* the client's "max_parts", 1 to KPNP_MAX_PARTS_MAX */
	bool has_last;                /* a snapshot of this level was made for the client before */
	kpnp_tick last_tick;          /* and its tick, for "event" */
	kpnp_cmd_num input;           /* 8.1 */
	kpnp_tickstore_wire player;   /* the player row, judged already (kpnp_bind_from_row) */
	kpnp_span vis;
	const kpnp_entity *visible;   /* in rising order */
	size_t visible_count;
	const kpnp_rec_ctx *ctx;      /* class_of for every class; max_entities, the client's; start_of for baselines */
	uint32_t decl_acked;          /* declarations acknowledged up to this number */
	const uint32_t *decl_of;      /* the declaration number of class id c, for c below decl_count (0: none, so
	                                 not acknowledged); NULL: every class is acknowledged */
	size_t decl_count;
	const uint32_t *baseline_decl; /* the declaration number of entity e's baseline, for e below baseline_count
	                                  (0: none); NULL: no baselines; read by the baseline policy
	                                  (kpnp_snapenc_base.c) */
	size_t baseline_count;
	const uint32_t *baseline_most; /* the greatest entity field value of entity e's baseline, for e below
	                                  baseline_most_count (saturated at UINT32_MAX; 0: none); NULL: none */
	size_t baseline_most_count;
	kpnp_snapenc_room send;
	kpnp_mspan out;               /* the parts' bodies, one after the other */
} kpnp_snapenc_in;

/* What makes the connection close (header comment). */
enum {
	KPNP_SNAPENC_FAULT_NONE = 0,
	KPNP_SNAPENC_FAULT_ENTITY = 1, /* entity: a number of visible at or above max_entities */
	KPNP_SNAPENC_FAULT_FIELD = 2,  /* entity, cls: a record would send value, at or above max_entities */
	KPNP_SNAPENC_FAULT_RECORD = 3  /* entity (0: the player record and "vis"), cls: bytes, above direct_max, in
	                                  a part of its own; KPNP_SNAPENC_RECORD_MAX + 1 when it is larger still */
};

typedef struct kpnp_snapenc_fault {
	uint32_t what;
	kpnp_entity entity;
	kpnp_class_id cls;
	uint64_t value;
	size_t bytes;
	size_t limit; /* max_entities or direct_max */
} kpnp_snapenc_fault;

/* The snapshot made. Part i of the parts is out[part_end[i - 1], part_end[i]) (part_end[-1] being 0). */
typedef struct kpnp_snapenc_out {
	size_t parts;
	size_t part_end[KPNP_MAX_PARTS_MAX];
	kpnp_snap_num base;   /* 0: none */
	kpnp_tick tick;
	size_t records;       /* entity records written, removals included */
	size_t held;          /* records left out */
	size_t events;        /* records that carry "event" */
	kpnp_snapenc_fault fault;
} kpnp_snapenc_out;

/* Counts since the encoder was made: the work (rows, records computed, remembered, baseline rows) as it is done,
   the rest (snapshots to events, from_baseline, events_lost, unranked) for the snapshots kept only, not for one
   that faults. */
typedef struct kpnp_snapenc_stats {
	uint64_t snapshots;
	uint64_t parts;
	uint64_t rows_unpacked;        /* entity rows decoded into fields, base and new */
	uint64_t player_rows_unpacked; /* base player rows decoded */
	uint64_t records_encoded;      /* entity records computed (a remembered one is not computed again) */
	uint64_t records_remembered;   /* found among the tick's records */
	uint64_t not_remembered;       /* computed while the slots or the pool were full */
	uint64_t records_written;      /* into parts, removals included */
	uint64_t bytes_copied;         /* of records into parts */
	uint64_t held;
	uint64_t events;
	uint64_t from_baseline; /* records placed that start from a baseline (8.5) */
	uint64_t baseline_rows; /* baseline rows fetched through start_of */
	uint64_t events_lost;   /* records with a due "event" held back (16) */
	uint64_t unranked;      /* snapshots with a base made by the rule with no base */
	uint64_t records_staged; /* records encoded into the staging buffer for hold-back with a base: each once */
} kpnp_snapenc_stats;

/* The ages of hold-back with a base: one uint16_t for each of entities entity numbers, the first bytes of the tick
   store's client block (kpnp_tickstore_client_block, zeroed when a client's level begins). The encoder ranks only
   when the block holds at least this; a later tenant of the block follows them. 0 for entities 0 or past a
   size_t. */
size_t kpnp_snapenc_ages_bytes(size_t entities);

/* The bytes kpnp_snapenc_create takes from its arena for cfg, alignment included: the encoder, the slots, the pool,
   and with entities above 0 the work array (entities x KPNP_SNAPENC_WORK_ENTRY) and the staging buffer
   (KPNP_SNAPENC_STAGE_BYTES). 0 for a configuration it refuses, or a sum past a size_t. */
size_t kpnp_snapenc_bytes(const kpnp_snapenc_config *cfg);

/* An encoder in a. KPNP_E_INVALID: a NULL argument, slots not a power of two or below KPNP_SNAPENC_SLOTS_MIN, slots
   or pool_bytes past 2^31, entities past KPNP_TICKSTORE_ENTITIES_MAX; KPNP_E_NOMEM: a holds it not. */
kpnp_result kpnp_snapenc_create(kpnp_arena *a, const kpnp_snapenc_config *cfg, kpnp_snapenc **out);

/* Forgets the records of the tick and what it knows of classes: call it when the tick store is reset (a new level).
   A snapshot of another level than the one before (in->level) does the same, in case the call was missed. */
void kpnp_snapenc_level(kpnp_snapenc *enc);

/* Makes in->client's snapshot in->number of the newest tick of ts (header comment). KPNP_OK: out holds its parts, and
   the store keeps it as the client's snapshot. KPNP_E_LIMIT: a fault (out->fault). KPNP_E_INVALID: a NULL argument,
   a member out of range, visible not in rising order, or what kpnp_tickstore_snap_begin refuses; KPNP_E_STATE: no
   tick is kept, the player's class is not acknowledged, or the store is building a tick or snapshot;
   KPNP_E_BUFFER: out cannot hold part 0's head, player record and "vis"; KPNP_E_NOMEM: the store's. On any result
   but KPNP_OK the store keeps nothing of it. */
kpnp_result kpnp_snapenc_make(kpnp_snapenc *enc, kpnp_tickstore *ts, const kpnp_snapenc_in *in, kpnp_snapenc_out *out);

void kpnp_snapenc_stats_get(const kpnp_snapenc *enc, kpnp_snapenc_stats *out);

/* The entity numbers the encoder took a work entry for (kpnp_snapenc_config.entities; 0: none); 0 for NULL. */
size_t kpnp_snapenc_entities(const kpnp_snapenc *enc);

#endif /* KPNP_SNAPENC_H */
