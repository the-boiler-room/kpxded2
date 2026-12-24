/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Events and client events (9.1, 9.5). Level 2, beside the session that drives it on both sides; it reads classes
   only through kpnp_rec_ctx and the class codec, and takes time and numbers as arguments.

   Joining (9.1). A server puts the event records of one tick into one EVENT. A body being joined is a head (the
   level's serial and the tick) and the records after it, in a buffer of the caller's; kpnp_events_place_of says
   whether the next record joins it, needs a new body, or goes alone because it does not fit an empty one.

   Cursors (9.1, 9.5). A walk over the records of an EVENT or CEVENT body after its serial (the head's one varint
   read at begin), or over records alone; each next gives the record's class and bytes.

   The client's window (9.5). A client sends at most "rate" records of a class in any one second. Its window counts
   the records it sent in buckets of KPNP_EVENTS_BUCKET_US, KPNP_EVENTS_BUCKETS of them, so the memory of a class
   is fixed whatever its rate. A bucket the second ending at now only touches is counted whole: the window may refuse
   a record the rule would just allow, never the reverse. The count is compared with the rate; the rate is never
   multiplied.

   The server's allowance (9.5). Records sent in different seconds can arrive together after a stream repair, so a
   server measures a class's records with an allowance that grows by "rate" records a second and holds
   KPNP_EVENTS_ALLOWANCE_S seconds' worth, full when the class is declared. It counts in millionths of a record
   (one record costs KPNP_EVENTS_RECORD_COST), so that a microsecond adds "rate" of them and nothing is rounded;
   the products saturate in 64 bits. */

#ifndef KPNP_EVENTS_H
#define KPNP_EVENTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/codec/class.h"
#include "kpnp/codec/payload.h"
#include "kpnp/codec/record.h"
#include "kpnp/types.h"

/* 9.1: the most bytes an EVENT's head takes: the serial and the tick, two varints. */
#define KPNP_EVENTS_HEAD_MAX 20u

/* 9.5: one second, the span the rate of a client event class counts in. */
#define KPNP_EVENTS_SECOND_US UINT64_C(1000000)
/* 9.5: the client's window: buckets of this many microseconds, ... */
#define KPNP_EVENTS_BUCKET_US UINT64_C(125000)
/* ... a second's worth of them and the one the second's start falls in, which may be counted whole. */
#define KPNP_EVENTS_BUCKETS 9u

/* 9.5: the server's allowance holds this many seconds' worth of a class's records, ... */
#define KPNP_EVENTS_ALLOWANCE_S 4u
/* ... counted in millionths of a record. */
#define KPNP_EVENTS_RECORD_COST UINT64_C(1000000)

/* ---- joining ---- */

/* An EVENT body being joined, in a buffer of the caller's: len bytes (0: none held), the records of tick; an
   unreliable one is dropped unsent at expires (the earliest of its records'). */
typedef struct kpnp_events_body {
	uint8_t *buf;
	size_t len;
	kpnp_tick tick;
	kpnp_time_us expires;
} kpnp_events_body;

/* Where the next record goes. */
typedef enum kpnp_events_place {
	KPNP_EVENTS_JOIN = 1,     /* at the end of the body held */
	KPNP_EVENTS_NEW = 2,      /* into a new body: the one held, if any, goes first */
	KPNP_EVENTS_ALONE = 3     /* in a message of its own, which an empty body of cap bytes cannot take */
} kpnp_events_place;

/* 9.1: a record of rec bytes for tick, against b and the most bytes a body may take (cap); head is the size of a
   new body's head. */
kpnp_events_place kpnp_events_place_of(const kpnp_events_body *b, kpnp_tick tick, size_t head, size_t rec,
	size_t cap);

/* 9.1: an EVENT's head, the serial and the tick, into out (at least KPNP_EVENTS_HEAD_MAX bytes); *len its size. */
kpnp_result kpnp_events_head(kpnp_level_serial serial, kpnp_tick tick, kpnp_mspan out, size_t *len);

/* 9.5: a CEVENT's head, the serial and "after", as kpnp_events_head. */
kpnp_result kpnp_events_chead(kpnp_level_serial serial, kpnp_cmd_num after, kpnp_mspan out, size_t *len);

/* 9.1, 9.5: one record of cls (kind 3 or 5) whose values are row, written into out, *len its size: an event from
   its class's default row with "cmd" when cmd is not 0, a client event from zero (cmd must be 0). KPNP_E_INVALID
   for another kind or a "cmd" in a client event; the record writer's refusals (KPNP_E_BUFFER when out is too
   short). */
kpnp_result kpnp_events_record(const kpnp_class *cls, const kpnp_wval *row, kpnp_cmd_num cmd, kpnp_mspan out,
	size_t *len);

/* 9.1, 7.3: whether every entity number in row (a field of encoding 5) is below max_entities, the client's limit
   its reader judges such a value by. */
bool kpnp_events_refs_ok(const kpnp_class *cls, const kpnp_wval *row, uint64_t max_entities);

/* ---- cursors ---- */

/* A walk over event or client event records. */
typedef struct kpnp_events_cursor {
	kpnp_body_iter it;
	uint32_t shape;           /* KPNP_SHAPE_EVENT or KPNP_SHAPE_CEVENT */
	uint64_t head;            /* the body's varint after the serial: an EVENT's tick, a CEVENT's "after" */
} kpnp_events_cursor;

/* 9.1, 9.5: the walk over body (an EVENT, shape KPNP_SHAPE_EVENT, or a CEVENT, KPNP_SHAPE_CEVENT, after its
   serial), its head read: KPNP_OK, or the varint reader's refusal. */
kpnp_result kpnp_events_cursor_begin(kpnp_events_cursor *c, uint32_t shape, kpnp_span body);

/* The walk over records alone, of shape, with no head. */
void kpnp_events_cursor_records(kpnp_events_cursor *c, uint32_t shape, kpnp_span records);

/* The next record into rec (its class, head and "cmd") and row (KPNP_CLASS_MAX_FIELDS entries), *bytes the record
   as it lies in the body: KPNP_OK, KPNP_EMPTY after the last, or the record reader's refusal (KPNP_E_RANGE for a
   class ctx does not hold of the shape's kind, a head that breaks the rules; KPNP_E_SHORT; ...). */
kpnp_result kpnp_events_cursor_next(kpnp_events_cursor *c, const kpnp_rec_ctx *ctx, kpnp_wval *row,
	kpnp_record *rec, kpnp_span *bytes);

/* 9.1: whether rec, read by a cursor, carries "cmd" (head bit 1). */
bool kpnp_events_has_cmd(const kpnp_record *rec);

/* ---- the client's window ---- */

/* 9.5: the records of one class sent in the latest buckets: n[i % KPNP_EVENTS_BUCKETS] for the buckets i (time /
   KPNP_EVENTS_BUCKET_US) in (last - KPNP_EVENTS_BUCKETS, last]. Zero is a window with nothing sent. */
typedef struct kpnp_events_window {
	uint64_t last;
	uint32_t n[KPNP_EVENTS_BUCKETS];
} kpnp_events_window;

/* 9.5: whether one more record at now keeps the records of every second ending at now at most rate. now is not
   before the latest kpnp_events_window_take's. */
bool kpnp_events_window_allows(const kpnp_events_window *w, uint64_t rate, kpnp_time_us now);

/* Counts one record sent at now (not before the latest). */
void kpnp_events_window_take(kpnp_events_window *w, kpnp_time_us now);

/* ---- the server's allowance ---- */

/* 9.5: a class's allowance: units millionths of a record at the time at. */
typedef struct kpnp_events_allowance {
	uint64_t units;
	kpnp_time_us at;
} kpnp_events_allowance;

/* Full at now: KPNP_EVENTS_ALLOWANCE_S seconds of rate. */
void kpnp_events_allowance_full(kpnp_events_allowance *a, uint64_t rate, kpnp_time_us now);

/* 9.5: one record arriving at now (not before a->at): the allowance grows by rate a second to its cap, and the
   record takes KPNP_EVENTS_RECORD_COST of it; false, with nothing taken, when it holds less. */
bool kpnp_events_allowance_take(kpnp_events_allowance *a, uint64_t rate, kpnp_time_us now);

#endif /* KPNP_EVENTS_H */
