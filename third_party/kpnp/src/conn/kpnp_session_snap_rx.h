/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The snap_rx area of a session (kpnp_session_repl.h): a client's SNAP (8): its parts, the snapshots it holds and
   the newest of them held complete, which the client's INPUT acknowledges.

   The decoder (sm/kpnp_snapdec.h) of the current level is made in level_arena at the level's first SNAP, with the
   client's own max_entities, history and max_parts, and a pool budget that leaves part of what the level arena has
   left for the level's later declarations (kpnp_session_snap_rx_budget). Each SNAP of the current level is read
   with the decl area's kpnp_rec_ctx, which answers for the baselines; the decoder answers for the base. A SNAP that
   breaks 8.2 or 8.4 is a protocol error with the decoder's diagnostic; one discarded without error (a part of an
   older snapshot, a base not held, a snapshot dropped for room) is counted only. A SNAP that completes its snapshot
   gives one KPNP_SESEV_SNAPSHOT event: its number, the entities it holds and, as the event's record, its "vis" (the
   area bits, valid until the next SNAP or LEVEL). A snapshot with no base that the pool cannot hold when nothing is
   held, and a decoder that level_arena cannot hold, are this side's fault: KPNP_E_NOMEM, which closes the
   connection with reason 1 (kpnp/kpnp.h, the client's configuration). The decoder goes with the level, and a
   snapshot it was still building is counted incomplete. */

#ifndef KPNP_SESSION_SNAP_RX_H
#define KPNP_SESSION_SNAP_RX_H

#include <stdbool.h>
#include <stddef.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"
#include "sm/kpnp_snapdec.h"

/* The bytes create takes on a client, alignment included; a server takes none. */
#define KPNP_SESSION_SNAP_RX_NEED 64u

/* The part of what the level arena has left that the snapshot pool leaves for the level's later declarations (a
   class, a table or an entry declared mid-level): one part in this many, and never less than the staging a
   declaration takes (KPNP_SCHEMA_STAGE). The bytes of table values a client's schema keeps are not taken from it:
   they have their own part of the level arena (kpnp_session_snap_rx_set_budget). */
#define KPNP_SESSION_SNAP_RX_RESERVE_DIV 4u

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_snap_rx_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_snap_rx_create(kpnp_session *s);
void kpnp_session_snap_rx_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* A client's SNAP of the current level, after its serial (the dispatch has read the serial and found it the
   current level's): KPNP_OK, KPNP_E_PROTOCOL (8.2, 8.4) or KPNP_E_NOMEM as above; any other result is a fault of
   this side. */
kpnp_result kpnp_session_snap_rx_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* Client: the area's counters into st: snaps_received (snapshots held complete) and snaps_incomplete (snapshots
   given up before they were complete: for a newer one, for room, or at a LEVEL); the other members are left as
   they are. */
void kpnp_session_snap_rx_stats(const kpnp_session *s, kpnp_conn_stats *st);

/* ---- the seams ---- */

/* Client: the bytes of the level arena the endpoint gives the connection's levels (its budget), less the part it
   keeps for the table values when the schema keeps them (kpnp_session_decl_keep_values), from which the decoder's
   pool budget is found when a level's first SNAP makes it: the values held then are not counted against it. 0, as
   before the first call: the pool is bounded by the level arena alone. */
void kpnp_session_snap_rx_set_budget(kpnp_session *s, size_t level_budget);

/* The pool budget of a decoder made when the level arena, of level_budget bytes, holds held bytes: what is left less
   the reserve above, saturating. 0 for a level_budget of 0 (the level arena alone bounds the pool); 1 when nothing
   is left beside the reserve, which gives the pool no room (a budget of 0 would give it the whole arena). */
size_t kpnp_session_snap_rx_budget(size_t level_budget, size_t held);

/* What a KPNP_SESEV_SNAPSHOT event gives beyond kpnp_session_event (8.1): the tick of the snapshot, its "input" (the
   newest command the server applied), the number of its base (0: none) and the class of the player's row. Its
   visible entities ("vis") are the
   event's record span. */
typedef struct kpnp_session_snap_info {
	kpnp_tick tick;
	kpnp_cmd_num input;
	kpnp_snap_num base;
	kpnp_class_id player_class;
} kpnp_session_snap_info;

/* Client: what the latest KPNP_SESEV_SNAPSHOT event gives: true from the SNAP that completed its snapshot until the
   next SNAP or LEVEL is read, and so while its event is given; false otherwise, and on a server. */
bool kpnp_session_snap_rx_info(const kpnp_session *s, kpnp_session_snap_info *out);

/* What the latest SNAP of the current level did (8.3, 8.4), for a recorder that holds the parts of a snapshot as
   the decoder does. */
typedef enum kpnp_session_snap_did {
	KPNP_SESSION_SNAP_NONE = 0,      /* no SNAP since the last LEVEL, a refused one, and on a server */
	KPNP_SESSION_SNAP_DISCARDED = 1, /* discarded: another level, an older snapshot, a base not held, a snapshot
	                                    given up for room; the snapshot being built, if any, is as it was or gone */
	KPNP_SESSION_SNAP_TAKEN = 2,     /* a part of a snapshot not yet complete, held; one of a newer snapshot than
	                                    the one being built gives that one up (the decoder builds one at a time) */
	KPNP_SESSION_SNAP_COMPLETE = 3   /* it completed its snapshot (kpnp_session_snap_rx_info) */
} kpnp_session_snap_did;

/* Client: what the latest SNAP did, until the next SNAP or LEVEL is read. */
kpnp_session_snap_did kpnp_session_snap_rx_did(const kpnp_session *s);

/* Client: the newest snapshot of the current level held complete (8.3), which an INPUT names as its "snap"; false
   for none, and on a server. */
bool kpnp_session_snap_rx_newest(const kpnp_session *s, kpnp_snap_num *out);

/* 8.3, 13: client: from now until a snapshot with no base is complete, every INPUT acknowledges none (zero), so
   that the server sends snapshots with no base. A snapshot being built now neither ends the want nor is one of
   a recording (kpnp_session_snap_rx_recordable): its earlier parts came before the want. A LEVEL keeps the want:
   the new level's first snapshot ends it. A server's call does nothing. */
void kpnp_session_snap_rx_want_nobase(kpnp_session *s);

/* Client: a snapshot with no base is wanted and none has been completed since; false on a server. */
bool kpnp_session_snap_rx_nobase_wanted(const kpnp_session *s);

/* 13, 8.3: client: whether the latest SNAP, of snapshot num with base `base`, belongs in a recording that wanted a
   snapshot with no base: true when none is wanted any more (none was, or this SNAP completed the one wanted), and
   while one is wanted, for a snapshot with no base begun after the want. */
bool kpnp_session_snap_rx_recordable(const kpnp_session *s, kpnp_snap_num num, kpnp_snap_num base);

/* 8.3: client: the snapshot an INPUT acknowledges: the newest held complete (kpnp_session_snap_rx_newest), false
   while a snapshot with no base is wanted, and false on a server. */
bool kpnp_session_snap_rx_ack(const kpnp_session *s, kpnp_snap_num *out);

/* Client: held snapshot n of the current level (kpnp_snapdec_get), its view valid until the next SNAP or LEVEL the
   session reads: KPNP_OK, or KPNP_EMPTY when it is not held (never complete, given up, of no SNAP yet), and on a
   server. */
kpnp_result kpnp_session_snap_rx_get(const kpnp_session *s, kpnp_snap_num n, kpnp_snapdec_snap *out);

#endif /* KPNP_SESSION_SNAP_RX_H */
