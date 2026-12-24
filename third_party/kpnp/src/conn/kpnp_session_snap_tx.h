/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The snap_tx area of a session (kpnp_session_repl.h): a server's SNAP (8). kpnp_session_snap_tx_begin makes the
   connection's next snapshot with the endpoint's encoder (sm/kpnp_snapenc.h) into the endpoint's part buffer; its
   parts then go out as actions, one a kpnp_session_next_action call after the level batch's bodies, so that neither
   the action ring nor the scratch grows. The send figures come from the endpoint, since the session does not
   include delivery.

   What the area keeps, for the connection's lifetime: the number of the newest snapshot made (numbers run on across
   levels, 8.1); and for the current level, whether a snapshot of it was made and the tick of the last one made
   (never the one acknowledged), forgotten at each level.

   The base (8.3). The newest snapshot the client acknowledged (kpnp_session_input_acked) counts only when it is of
   the current level: a number at or below the newest made before the level began names a snapshot of a level
   before, and is no acknowledgement here. Before a snapshot is made, the client's snapshots below the one
   acknowledged are dropped from the tick store (kpnp_tickstore_drop_below). A snapshot made with no base when an
   acknowledgement existed counts KPNP_DIAG_SNAP_NO_BASE, and KPNP_DIAG_BASE_EVICTED too when the store gave up the
   base at its budget (kpnp_tickstore_take_mark); each is a DIAG action.

   Parts (8.4). Each part is checked before it is given, against what is left of the figures the snapshot was made
   with: its datagram (header + the SNAP framed, 6.2) against the credit, and its queue entry (entry + its body)
   against the room. The encoder writes part 0 whatever they say, so part 0 may not fit; the first part that does
   not fit is not given, and neither is any after it: they are forgotten, counted in snaps_dropped, and one DIAG
   action KPNP_DIAG_SNAP_DROPPED stands for them. Once the last part is given or forgotten the area keeps no
   pointer into the endpoint's memory. */

#ifndef KPNP_SESSION_SNAP_TX_H
#define KPNP_SESSION_SNAP_TX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"
#include "sm/kpnp_snapenc.h"
#include "sm/kpnp_tickstore.h"

/* The bytes create takes on a server, alignment included; a client takes none. */
#define KPNP_SESSION_SNAP_TX_NEED 192u

/* kpnp_session_send_room is in kpnp_session_repl.h. */

/* One snapshot to make, as the endpoint gives it. out and made are the endpoint's and stay as they are until the
   parts are taken (kpnp_session_snap_tx_waiting false). */
typedef struct kpnp_session_snap_in {
	const kpnp_session_send_room *room; /* the figures the parts are made and checked against */
	kpnp_snapenc *enc;
	kpnp_tickstore *ts;                 /* holding the current level's newest tick */
	size_t client;                      /* the connection's slot in ts, begun for the level */
	kpnp_tickstore_wire player;         /* the player row, judged already */
	kpnp_cmd_num input;                 /* 8.1 */
	kpnp_span vis;
	const kpnp_entity *visible;         /* in strictly rising order */
	size_t visible_count;
	const uint32_t *class_decl;         /* the declaration number of each class by id; NULL with class_count 0:
	                                       every class of the level batch, which is acknowledged (ready) */
	size_t class_count;
	const uint32_t *baseline_decl;      /* the declaration number of each entity's baseline; NULL: none */
	size_t baseline_count;
	const uint32_t *baseline_most;      /* as kpnp_snapenc_in; NULL: none */
	size_t baseline_most_count;
	kpnp_dur_us interval;               /* the snapshot interval: each part expires this long after it is queued */
	kpnp_mspan out;                     /* the parts' bodies */
	kpnp_snapenc_out *made;             /* the snapshot made: its parts, base, records held back, and the fault */
} kpnp_session_snap_in;

/* What the area counts on a connection, for the tests and the statistics. */
typedef struct kpnp_session_snap_counts {
	uint64_t made;     /* snapshots made */
	uint64_t sent;     /* snapshots whose part 0 was given */
	uint64_t dropped;  /* parts not given, and parts of older snapshots replaced in delivery's queue */
	uint64_t held;     /* records held back (8.4) */
	uint64_t no_base;  /* snapshots made with no base after an acknowledgement (KPNP_DIAG_SNAP_NO_BASE) */
	uint64_t evicted;  /* of those, the ones whose base the store gave up at its budget */
} kpnp_session_snap_counts;

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_snap_tx_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_snap_tx_create(kpnp_session *s);
void kpnp_session_snap_tx_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* Server: the area's counters into st (snaps_sent, snaps_dropped); the other members are left as they are. */
void kpnp_session_snap_tx_stats(const kpnp_session *s, kpnp_conn_stats *st);

/* ---- the calls ---- */

/* 11.1, 7.2, REQ-CLASS-015: server: whether a snapshot may be made: the client's ENTER of the current level is read
   and it has acknowledged the level batch's declarations (kpnp_session_decl_acked above 0). */
bool kpnp_session_snap_tx_ready(const kpnp_session *s);

/* Server: whether a snapshot of the current level has been made for the connection. */
bool kpnp_session_snap_tx_made(const kpnp_session *s);

/* 8.1, 4.6: server: whether a snapshot is due at the newest tick: ready, and either none of the level has been made
   or newest is at least interval ticks after the tick of the last one made. KPNP_E_INVALID for a NULL argument or a
   client, *due then false when due is not NULL. */
kpnp_result kpnp_session_snap_tx_due(const kpnp_session *s, kpnp_tick newest, uint64_t interval, bool *due);

/* 8.1 to 8.4: server: makes the connection's next snapshot (the header comment); its parts follow as actions. The
   session's send gate (kpnp_session_gate_send), then KPNP_E_INVALID for a client or a NULL or out-of-range member
   of in; KPNP_E_STATE when not ready or when the level was taken without its classes; then kpnp_snapenc_make's
   results: KPNP_OK (in->made holds the snapshot, which the store keeps as the client's), KPNP_E_LIMIT
   (in->made->fault says what; the endpoint closes the connection with reason 2), KPNP_E_NOMEM (none is made; the
   connection stays), and its other refusals. On a refusal nothing changes but the store's drop of the snapshots
   acknowledged. */
kpnp_result kpnp_session_snap_tx_begin(kpnp_session *s, const kpnp_session_snap_in *in, kpnp_time_us now);

/* The next part of the snapshot being sent as a SEND_DIRECT action in *out (its group the snapshot's number), or
   the DIAG action that stands for the parts forgotten; KPNP_E_STATE when none waits. */
kpnp_result kpnp_session_snap_tx_next(kpnp_session *s, kpnp_session_action *out);

/* Whether a part waits. */
bool kpnp_session_snap_tx_waiting(const kpnp_session *s);

/* 8.4: server: n parts of older snapshots gave way in delivery's queue to the parts just given; counted in
   snaps_dropped. */
void kpnp_session_snap_tx_note_dropped(kpnp_session *s, uint64_t n);

/* Server: the area's counts into *out (zeros on a client). */
void kpnp_session_snap_tx_counts(const kpnp_session *s, kpnp_session_snap_counts *out);

#endif /* KPNP_SESSION_SNAP_TX_H */
