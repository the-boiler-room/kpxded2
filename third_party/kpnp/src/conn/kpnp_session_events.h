/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The events area of a session (kpnp_session_repl.h): EVENT (9.1) and CEVENT (9.5).

   Server. kpnp_session_events_send writes one event record and joins it into the EVENT of its way (sm/kpnp_events.h):
   one body on stream 0 and one direct, each of the records of one tick, at most the largest direct body
   (direct_max) and the peer's max_message, held in the level's block until kpnp_session_flush queues them; a record
   that no empty body takes goes alone. The game's units (kpnp_session_gamebytes.h) are joined into the same two
   bodies, a body holding one type: a record or unit of another type than the body held makes it go first. Order
   is kept within each way. A CEVENT of the current level is read whole
   (REQ-CEVENT-005 to -007, -011); a fault is a protocol error (KPNP_DIAG_CEVENT_BAD). Its records are measured by
   their class's allowance (9.5), and those beyond it are discarded (KPNP_DIAG_CEVENT_RATE, once a message), never a
   close. The rest wait in the hold queue (kpnp_session_hold.h) behind its "after" as a COMMAND does (10), and are
   given one KPNP_SESEV_CEVENT event a record from a cursor when it is released. A CEVENT whose records do not fit a
   held text is given at once, after every message held (kpnp_session_hold_cevent_now). What a server keeps of a
   level (the bodies, each class's allowance, the row records are read into) is taken from the level's block at the
   first call that needs it.

   Client. An EVENT of the current level is read whole (REQ-EVENT-004 to -008); a fault is a protocol error
   (KPNP_DIAG_EVENT_BAD). Then each record of a class a binding holds is given as one KPNP_SESEV_EVENT event, from a
   cursor over the message; a record of a class no binding holds is stepped over (9.1). kpnp_session_events_cevent
   sends one client event in a CEVENT of its own, within the class's rate (9.5). What a client keeps of a level is
   taken from level_arena at the first call that needs it. */

#ifndef KPNP_SESSION_EVENTS_H
#define KPNP_SESSION_EVENTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"

/* The bytes create takes on either side, alignment included. */
#define KPNP_SESSION_EVENTS_NEED 256u

/* 9.5: a client's unreliable CEVENT still unsent this long after it was queued is dropped. */
#define KPNP_SESSION_CEVENT_LIFE_US UINT64_C(250000)

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_events_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_events_create(kpnp_session *s);
void kpnp_session_events_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* A client's EVENT or a server's CEVENT of the current level, after its serial: KPNP_OK, or KPNP_E_PROTOCOL as
   above. For one that carries a record: a server's KPNP_E_STATE when the level was taken without its classes or
   its block (the caller's fault, not the peer's), and KPNP_E_NOMEM when the block or level_arena cannot hold what
   reading it needs; the message is then not taken. A server's CEVENT whose classes the level's context no longer
   answers (a level after it has begun) is discarded. */
kpnp_result kpnp_session_events_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* The next KPNP_SESEV_EVENT or KPNP_SESEV_CEVENT event from the cursor over the latest message, or over a CEVENT
   the hold queue released: KPNP_OK, or KPNP_E_STATE when none waits. When a released CEVENT's cursor ends, the hold
   queue releases what waits behind it. */
kpnp_result kpnp_session_events_next_event(kpnp_session *s, kpnp_session_event *out);

/* Whether the cursor (over a client's EVENT, or a server's CEVENT the hold queue released) has an event waiting. */
bool kpnp_session_events_waiting(const kpnp_session *s);

/* What a KPNP_SESEV_EVENT event gives beyond kpnp_session_event (9.1): the tick of the record and its "predicted"
   (0: none). */
typedef struct kpnp_session_event_info {
	kpnp_tick tick;
	kpnp_cmd_num predicted;
} kpnp_session_event_info;

/* Client: what the latest KPNP_SESEV_EVENT event gives, valid until the next kpnp_session_next_event; false when no
   such event is being given, and on a server. */
bool kpnp_session_events_info(const kpnp_session *s, kpnp_session_event_info *out);

/* Server: the bytes held for the next kpnp_session_flush (records, and units joined with them): on stream 0 as
   framed bytes (s0), and in the direct queue as each message's entry and body (direct). Every room figure the
   endpoint gives an area leaves them free. */
typedef struct kpnp_session_held {
	uint64_t s0;
	uint64_t direct;
} kpnp_session_held;

/* The bytes held now into *out; zeros on a client. */
void kpnp_session_flush_held(const kpnp_session *s, kpnp_session_held *out);

/* ---- the server's events ---- */

/* One event record for a server to send (9.1): its class and values (a wire row of the class, judged already by
   the caller's binding), its tick and "predicted" (0: none), and the way the call asked for. acked: the client
   has acknowledged the class's CLASSDEF; an unreliable record of a class it has not goes on stream 0, behind the
   CLASSDEF (REQ-CLASS-015). What it may take now, as the endpoint's delivery gives it, less what is held: s0 the
   framed bytes stream 0 can still queue, direct the queue bytes a direct message of no group takes, direct_max
   the largest direct body, entry the queue bytes each direct message takes beside its body; and when an
   unreliable record still unsent is dropped. */
typedef struct kpnp_session_event_out {
	kpnp_class_id cls;
	const kpnp_wval *row;
	kpnp_tick tick;
	kpnp_cmd_num predicted;
	bool reliable;
	bool acked;
	uint64_t s0;
	uint64_t direct;
	size_t direct_max;
	size_t entry;
	kpnp_time_us expires;
} kpnp_session_event_out;

/* 9.1, 11.1: server: the record e at now. In this order: the session's gate (kpnp_session_gate); KPNP_E_INVALID for
   a NULL e or a client; KPNP_E_STATE before READY of a level was sent, or for a level taken without its classes or
   its block; KPNP_E_INVALID for a class the level does not declare as kind 3, and for a "predicted" above the
   newest command given in a KPNP_SESEV_INPUT event (kpnp_session_input_given; none given: any "predicted" but 0);
   KPNP_E_RANGE for an entity number at or above the peer's max_entities (its reader would refuse it). Before the
   client's ENTER a reliable record is joined on stream 0, behind READY, and an unreliable one is not sent: KPNP_OK
   with a KPNP_DIAG_NOT_ENTERED action. KPNP_E_NOMEM when the level's block cannot hold the bodies being joined.
   KPNP_E_LIMIT for a record that alone, with its head, passes the peer's max_message or the session's scratch.
   KPNP_E_BUFFER when e has no room for what the record adds to the bytes held (stream 0 for a reliable record and
   for one that goes alone, which delivery moves onto stream 0; else the direct queue). A record that does not join
   the body held makes that body's action wait first; one that goes alone is then the action waiting. A refusal
   changes nothing. */
kpnp_result kpnp_session_events_send(kpnp_session *s, const kpnp_session_event_out *e, kpnp_time_us now);

/* ---- the server's units ---- */

/* One unit for a server to send: its type (KPNP_MSG_LEGACY or KPNP_MSG_GAMEDATA), its bytes and the way its send
   call (kpnp_session_gamebytes_send) asked for; what it may take now, as the endpoint's delivery gives it (the
   session does not include delivery), less what the session holds for its next flush
   (kpnp_session_flush_held); and when an unreliable one still unsent is dropped. */
typedef struct kpnp_session_unit {
	kpnp_msg_type type;
	kpnp_span bytes;
	bool reliable;
	uint64_t s0;              /* framed bytes (6.2) stream 0 can still queue */
	uint64_t direct;          /* queue bytes the direct queue takes now */
	size_t direct_max;        /* the largest body one direct message carries; a larger one goes on stream 0 */
	size_t entry;             /* queue bytes each direct message takes beside its body */
	kpnp_time_us expires;     /* an unreliable unit still unsent then is dropped */
} kpnp_session_unit;

/* 9.2, 9.3: server: the unit u (not empty, judged and its body of len bytes, the serial with it, within the limits
   by kpnp_session_gamebytes_send), at now, joined on its way (stream 0 for a reliable unit, else direct) as a
   record is: to the body held there when it is of u's type and the body stays within the largest direct body, the
   peer's max_message and its buffer; else into a new body, the one held going first; else alone, as is every unit
   when the level's block cannot hold the bodies (a unit then goes as it would with no body to join). KPNP_E_BUFFER
   when u's room has no place for what the unit adds to the bytes held (stream 0 for a reliable unit and for an
   unreliable one alone above u->direct_max, which delivery moves onto stream 0; else the direct queue), and
   nothing changes. Else KPNP_OK: an unreliable unit's body is dropped unsent at the earliest u->expires it holds. */
kpnp_result kpnp_session_events_unit(kpnp_session *s, const kpnp_session_unit *u, size_t len,
	kpnp_time_us now);

/* ---- the client's events ---- */

/* One client event record for a client to send (9.5): its class and values (a wire row, judged already by the
   caller's binding), "after" (the newest command the client has created, or 0), the way the call asked for, and
   its room, as kpnp_session_event_out has it. */
typedef struct kpnp_session_cevent_out {
	kpnp_class_id cls;
	const kpnp_wval *row;
	kpnp_cmd_num after;
	bool reliable;
	uint64_t s0;
	uint64_t direct;
	size_t direct_max;
	size_t entry;
} kpnp_session_cevent_out;

/* 9.5: client: one CEVENT of the record e at now: SEND_S0 for a reliable one and for one above e->direct_max
   (delivery moves that onto stream 0), else SEND_DIRECT, dropped unsent after KPNP_SESSION_CEVENT_LIFE_US. In this
   order: the session's gate; KPNP_E_INVALID for a NULL e or a server; KPNP_E_STATE before the first LEVEL is read
   or for a class the level has not declared as kind 5 (9.5: it may be sent from the moment its CLASSDEF is read,
   before ENTER too); KPNP_E_NOMEM when level_arena cannot hold the class's window; KPNP_E_LIMIT when the record
   would pass the class's rate in the second ending at now (sm/kpnp_events.h: the window may refuse a record the rule
   would just allow, never the reverse), and for a body past the peer's max_message or the session's scratch;
   KPNP_E_BUFFER when e has no room for it. A refusal sends nothing and counts nothing in the window; the class's
   state, once made, stays for the level. */
kpnp_result kpnp_session_events_cevent(kpnp_session *s, const kpnp_session_cevent_out *e, kpnp_time_us now);

/* ---- the seams of the hold queue (kpnp_session_hold.h) ---- */

/* Server: the hold queue released a CEVENT: its count records (held: every one is given; at_once: in the message,
   and of each class the number its allowance let through, the first ones) are given from the cursor, after
   "after", until it ends. */
void kpnp_session_events_cevent_start(kpnp_session *s, kpnp_cmd_num after, kpnp_span records, uint32_t count,
	bool at_once);

#endif /* KPNP_SESSION_EVENTS_H */
