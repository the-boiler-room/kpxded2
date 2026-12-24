/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Between the files of the snapshot encoder (sm/kpnp_snapenc.h), and nobody else: the part writer and its policy of
   what fits (kpnp_snapenc_parts.c), and the baseline policy (kpnp_snapenc_base.c). */

#ifndef KPNP_SNAPENC_IMPL_H
#define KPNP_SNAPENC_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/payload.h"
#include "sm/kpnp_snapenc.h"
#include "sm/kpnp_tickstore.h"

/* Hold-back with a base: the bytes of one entry of the work array, a note of each entity of the walk
   (kpnp_snapenc_note: its uint64_t rank key among them; no pointer), and of the staging buffer, where records are
   encoded once each before they are placed, one after the other: twice the most a snapshot with a base sends, for
   those of the rising pass and those the rank then reaches. kpnp_snapenc_bytes counts both. */
#define KPNP_SNAPENC_WORK_ENTRY 32u
#define KPNP_SNAPENC_STAGE_BYTES (2u * KPNP_SNAPENC_BASE_PARTS * KPNP_MTU_MAX)

/* The parts of one snapshot being written into out. The caller zeroes it and sets head (level, number, base_back,
   tick and input; size set), send, out, cap and part_end, then opens part 0. */
typedef struct kpnp_snapenc_parts {
	kpnp_snap_head head;
	kpnp_snapenc_room send;
	kpnp_mspan out;
	size_t cap;            /* the most parts (kpnp_snapenc_parts_cap) */
	size_t *part_end;      /* cap entries: where each part ends in out */
	size_t count;          /* parts begun */
	size_t at;             /* where the current part begins in out */
	kpnp_body_writer w;    /* the current part */
	uint64_t credit_used;  /* by the parts before the current one */
	uint64_t room_used;
	bool full;             /* a record did not fit: every later one is left out */
} kpnp_snapenc_parts;

/* The most parts of the snapshot: the client's max_parts, and with a base no more than KPNP_SNAPENC_BASE_PARTS. */
size_t kpnp_snapenc_parts_cap(const kpnp_snapenc_in *in, bool base);

/* Part 0: the head, then player (the player record's bytes) and vis. KPNP_E_LIMIT when they pass direct_max (*need
   is then the bytes they take); KPNP_E_BUFFER when out cannot hold them; they are written whatever credit and room
   say (8.4: the player record is never held back). */
kpnp_result kpnp_snapenc_parts_open(kpnp_snapenc_parts *p, kpnp_span player, kpnp_span vis, size_t *need);

/* The body bytes of a later part that holds the record of entity e alone, its bytes after "step" being len. */
size_t kpnp_snapenc_parts_alone(const kpnp_snapenc_parts *p, kpnp_entity e, size_t len);

/* Places the record of entity e (its bytes after "step"), above the entity before, in the current part or a new
   one. False when it does not fit: the snapshot is full and every later record is refused too. *copied is the
   bytes written. */
bool kpnp_snapenc_parts_put(kpnp_snapenc_parts *p, kpnp_entity e, kpnp_span rec, size_t *copied);

/* Marks the current part the last and gives the count of parts. */
size_t kpnp_snapenc_parts_close(kpnp_snapenc_parts *p);

/* The body bytes the records of a snapshot with a base can take, part 0 opened: what is left of part 0, then each
   further part up to the cap, each the least of direct_max, out, credit and room, its head and per-part costs taken
   off once a part. */
uint64_t kpnp_snapenc_parts_budget(const kpnp_snapenc_parts *p);

/* ---- hold-back with a base: an entry of the work array for each entity the walk meets ---- */

enum {
	KPNP_SNAPENC_NOTE_SAME = 1,  /* nothing to send: the snapshot holds row n */
	KPNP_SNAPENC_NOTE_HELD = 2,  /* its class not acknowledged: held as the base has it, its age kept */
	KPNP_SNAPENC_NOTE_CAND = 3,  /* a record to send (a removal when n is none): held back unless taken */
	KPNP_SNAPENC_NOTE_TAKEN = 4  /* a candidate taken: its record is staged */
};

/* An entity's state in the client's block (two bytes): with KPNP_SNAPENC_RUN set, the run r of consecutive
   snapshots kept that carried its newest row (its record placed, or a base that already holds the row); clear, the
   snapshots w since it began to wait with a record to send, and with KPNP_SNAPENC_TURN its turn came in a snapshot
   whose base already held its row. 0 is neither: not in the snapshot, or nothing to send with no run or wait
   before. A snapshot whose base holds the row keeps a run or a wait going, so a wait left by an entity whose row
   returns to what every base holds keeps rising: least recently served first. Either saturates at
   KPNP_SNAPENC_STATE_MAX. */
#define KPNP_SNAPENC_RUN 0x8000u
#define KPNP_SNAPENC_TURN 0x4000u /* a wait whose turn came while its base held its row */
#define KPNP_SNAPENC_STATE_MAX 0x3FFFu

/* The rank key of a candidate, highest first: its "event" due, then its turn owed (KPNP_SNAPENC_TURN), then
   protected (a run shorter than g, the snapshots between the base and this one: the base does not yet carry the
   entity's run, and to hold it back would undo at the client what it was sent), then its age field (r when
   protected, w when waiting, 0 for a run that is no longer protected), then the lower entity number. A key below
   KPNP_SNAPENC_KEY_RUN ranks by age alone. */
#define KPNP_SNAPENC_KEY_EVENT (UINT64_C(1) << 49)
#define KPNP_SNAPENC_KEY_TURN (UINT64_C(1) << 48)
#define KPNP_SNAPENC_KEY_RUN (UINT64_C(1) << 47)

typedef struct kpnp_snapenc_note {
	uint64_t key;           /* a candidate's (kpnp_snapenc_key) */
	kpnp_entity e;
	kpnp_tickstore_ref b;   /* the base's row; none: the base does not hold e */
	kpnp_tickstore_ref n;   /* the newest tick's row; none: a removal */
	uint32_t order;         /* a slot of the rank heap (kpnp_snapenc_select) */
	uint16_t at;            /* the staged record: at in the staging buffer, len bytes after "step" (0: none) */
	uint16_t len;
	uint8_t what;           /* KPNP_SNAPENC_NOTE_* */
	uint8_t start;          /* the record's start (KPNP_START_*) */
	uint8_t pad[2];
} kpnp_snapenc_note;

_Static_assert(sizeof(kpnp_snapenc_note) <= KPNP_SNAPENC_WORK_ENTRY, "a note fits a work entry");
_Static_assert(KPNP_SNAPENC_STAGE_BYTES <= 65535u, "a staged record's place fits its note");

static inline uint64_t kpnp_snapenc_key(bool due, uint16_t state, uint64_t g, kpnp_entity e)
{
	uint64_t n = state & KPNP_SNAPENC_STATE_MAX;
	bool run = (state & KPNP_SNAPENC_RUN) != 0u;
	bool protect = run && n < g;
	bool turn = !run && (state & KPNP_SNAPENC_TURN) != 0u;

	return (due ? KPNP_SNAPENC_KEY_EVENT : 0u) | (turn ? KPNP_SNAPENC_KEY_TURN : 0u) |
	       (protect ? KPNP_SNAPENC_KEY_RUN : 0u) |
	       (protect || !run ? n : 0u) << 32 | (uint64_t)(UINT32_MAX - e.v);
}

/* Encodes candidate t's record into room (its bytes after "step"; *len), judging it as it does (a fault: its
   result); KPNP_E_BUFFER when room holds it not. t->start is set to the start used; nothing to send after all sets
   t->what to KPNP_SNAPENC_NOTE_SAME. */
typedef kpnp_result (*kpnp_snapenc_stage_fn)(void *user, kpnp_snapenc_note *t, kpnp_mspan room, size_t *len);

/* The selection of one snapshot with a base. The caller sets notes (rising entity order), count, stage, budget,
   cap, stage_fn and user, the rest zeroed. */
typedef struct kpnp_snapenc_sel {
	kpnp_snapenc_note *notes;
	size_t count;
	kpnp_mspan stage;
	uint64_t budget;
	size_t cap;
	kpnp_snapenc_stage_fn stage_fn;
	void *user;
	size_t used;   /* staging bytes used */
	size_t staged; /* records staged: each encoded once */
	bool ranked;   /* the candidates did not all fit, and were ranked */
} kpnp_snapenc_sel;

/* Marks the candidates taken (KPNP_SNAPENC_NOTE_TAKEN), each staged: in rising order while all fit; at the first
   that does not, by rank (heap order of the keys) while each fits with those taken before it: the taken records'
   in-part bounds (the entity number's varint and the record) plus (cap - 1) x (the largest bound - 1) for the part
   ends, within the budget. A candidate is encoded when it is reached, and once; the first that does not fit ends
   the selection. Any result but KPNP_OK is stage_fn's fault. */
kpnp_result kpnp_snapenc_select(kpnp_snapenc_sel *s);

/* The states after a snapshot with a base is kept: a candidate taken runs on (r + 1, or 1 after a wait; the turn
   mark cleared), one held back waits on (w + 1, its mark kept, or 1 after a run), one whose base holds its row keeps
   its run or its wait going (0 stays 0), and a wait among those is marked KPNP_SNAPENC_TURN when its key ranks
   above a record the snapshot took by age; one whose class is not acknowledged is kept, and every other entity
   number below entities is 0. */
void kpnp_snapenc_ages_write(uint16_t *ages, size_t entities, const kpnp_snapenc_note *notes, size_t count);

/* The start of a record that does not start from the base (head bit 1): KPNP_START_BASELINE when the client has
   acknowledged entity e's baseline, else KPNP_START_ZERO. Whether that baseline is of e's class, and whether the
   record is shorter from it, the encoder judges (kpnp_snapenc_base.c). */
uint32_t kpnp_snapenc_fresh_start(const kpnp_snapenc_in *in, kpnp_entity e);

#endif /* KPNP_SNAPENC_IMPL_H */
