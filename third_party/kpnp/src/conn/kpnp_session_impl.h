/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Private struct layout for conn/kpnp_session.h, and what its core source files share: kpnp_session.c (create,
   start, the rings, the tick, sends of PARAM and ENTER, close reasons, accessors, the replication half's need and
   creation), kpnp_session_rx.c (the receive dispatch, HELLO, PARAM, READY, ENTER and the level prefix),
   kpnp_session_level.c (a client's LEVEL, a server's level batch) and kpnp_session_hold.c (COMMAND
   and USERINFO, and the wake time of the messages a server holds). The replication areas (kpnp_session_repl.h)
   include it to reach their own struct. */

#ifndef KPNP_SESSION_IMPL_H
#define KPNP_SESSION_IMPL_H

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"

#define KPNP_SESSION_ACTIONS 8u
#define KPNP_SESSION_BODY_CLIENT KPNP_HELLO_BODY_MAX
#define KPNP_SESSION_BODY_SERVER 32768u              /* >= the largest CLASSDEF (255 x 104 + 102 = 26622) */
#define KPNP_SESSION_MAP_BYTES (KPNP_MAP_MAX + 1u)
#define KPNP_SESSION_TITLE_BYTES (KPNP_TITLE_MAX + 1u)
#define KPNP_SESSION_MOVE_ID_BYTES (KPNP_MOVE_ID_MAX + 1u)

/* A server's level being sent: the caller's set with the peer's limits, and where the writer is in it. */
typedef struct kpnp_session_batch {
	bool on;
	bool ready_left;
	kpnp_decl_set set;
	kpnp_decl_cursor cur;
} kpnp_session_batch;

struct kpnp_session {
	kpnp_arena *conn_arena;
	kpnp_arena *level_arena;
	kpnp_params *params;
	kpnp_signon *signon;
	kpnp_reg_from side;
	kpnp_param_limits own;
	kpnp_time_us opened;
	kpnp_time_us now;
	bool started;
	bool dead;
	uint8_t *scratch;                 /* the body of the latest SEND action */
	size_t scratch_cap;
	kpnp_session_action act[KPNP_SESSION_ACTIONS];
	uint32_t act_head;
	uint32_t act_n;
	kpnp_session_event ev[KPNP_SESSION_EVENTS];
	uint32_t ev_head;
	uint32_t ev_n;
	kpnp_session_action act_lost;     /* where an action goes when its ring is full; never read */
	kpnp_session_event ev_lost;       /* the same for an event */
	kpnp_session_batch batch;
	kpnp_stream_off s0_end;           /* the stream-0 bytes of every SEND_S0 action taken, each framed (6.2) */
	struct kpnp_session_srv *srv;     /* the replication half: a server's, and cli NULL, */
	struct kpnp_session_cli *cli;     /* or a client's, and srv NULL (kpnp_session_repl.h) */
	kpnp_level level;                 /* the client's current level; its spans point at the three arrays below */
	uint8_t map[KPNP_SESSION_MAP_BYTES];
	uint8_t title[KPNP_SESSION_TITLE_BYTES];
	uint8_t move_id[KPNP_SESSION_MOVE_ID_BYTES];
	struct kpnp_session_hold *hold;   /* server only: the hold queue (kpnp_session_hold.h); NULL on a client */
};

/* ---- kpnp_session.c ---- */

/* Whether an action, an event or a batch waits to be taken (see Draining). */
bool kpnp_session_waiting(const kpnp_session *s);

/* The common gate of a non-const call that takes a time: KPNP_E_INVALID for a NULL session or an earlier now,
   KPNP_E_CLOSED when dead, KPNP_E_STATE before start or while something waits. It changes nothing: the call sets
   the session's now once it has passed its own refusals. */
kpnp_result kpnp_session_gate(const kpnp_session *s, kpnp_time_us now);

/* The gate of a server's send of a declaration or a snapshot (see Draining): as kpnp_session_gate, but KPNP_E_STATE
   only before start, while an action or the level's batch waits, or while a snapshot's parts are being given;
   events, and messages whose events are being given, may wait. */
kpnp_result kpnp_session_gate_send(const kpnp_session *s, kpnp_time_us now);

/* The gate of a client's file calls (kpnp_session_files.h, Gates): as kpnp_session_gate, but what waits in an area's
   cursor does not count: KPNP_E_STATE while an action or a batch waits; KPNP_E_BUFFER while the event ring has fewer
   than KPNP_SESSION_FILES_EVENTS entries free. It changes nothing. */
kpnp_result kpnp_session_gate_files(const kpnp_session *s, kpnp_time_us now);

/* Queues an action of kind with the type t (has_msg_type true). The ring always has room (see Draining); were it
   full, the action would be lost and the session dead, nothing queued overwritten. */
kpnp_session_action *kpnp_session_act(kpnp_session *s, kpnp_session_action_kind kind, kpnp_msg_type t);

/* Queues an event of kind, as kpnp_session_act queues an action. */
kpnp_session_event *kpnp_session_event_push(kpnp_session *s, kpnp_session_ev_kind kind);

/* REQ-TERM-001: the message of type t broke the protocol (diag): a PROTO_ERROR action, the session dead. */
kpnp_result kpnp_session_fail(kpnp_session *s, uint32_t diag, kpnp_msg_type t);

/* A fault the session survives or only counts (diag), found in a message of type t: a DIAG action, whose code is
   that of the diag's info. */
kpnp_session_action *kpnp_session_note(kpnp_session *s, uint32_t diag, kpnp_msg_type t);

/* Queues a SEND_S0 of type t whose len-byte body is in the scratch. */
void kpnp_session_send_scratch(kpnp_session *s, kpnp_msg_type t, size_t len);

/* The scratch as an output span. */
kpnp_mspan kpnp_session_scratch(const kpnp_session *s);

/* ---- kpnp_session_rx.c: one handler for each type that is read ---- */

typedef kpnp_result (*kpnp_session_rx_fn)(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* ---- kpnp_session_level.c ---- */

kpnp_result kpnp_session_rx_level(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* The next body of a server's level batch as an action in *out: KPNP_OK, or KPNP_E_STATE when no batch is on. A
   body the writer refuses ends the batch and leaves the session dead: KPNP_E_CLOSED. */
kpnp_result kpnp_session_batch_next(kpnp_session *s, kpnp_session_action *out);

/* ---- kpnp_session.c: the replication half ---- */

/* Every area's struct, in conn_arena, within kpnp_session_repl_need. */
kpnp_result kpnp_session_repl_create(kpnp_session *s);

/* Every area of the session's side begins the level serial (see kpnp_session_repl.h): the decl area first, which
   on a server takes the block given for the level that the others then take their state from; on a client they
   take it from level_arena. */
void kpnp_session_repl_on_level(kpnp_session *s, kpnp_level_serial serial);

/* The next event an area gives from a cursor over a message (after the ring's): KPNP_OK, or KPNP_E_STATE when
   none waits. */
kpnp_result kpnp_session_repl_next_event(kpnp_session *s, kpnp_session_event *out);

/* Whether an area has an event or an action waiting (see Draining). */
bool kpnp_session_repl_waiting(const kpnp_session *s);

#endif /* KPNP_SESSION_IMPL_H */
