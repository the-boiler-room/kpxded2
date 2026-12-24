/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What both endpoints do with one connection (4.5, 4.6, 5.1, 5.5, 5.6): the configuration the levels below take,
   the connection's objects in its own arena, the pump between delivery and the session, the end of the
   connection, and the counters of an event ring. The server keeps one per promoted connection, the client one for
   its attempt. The endpoint owns its events: the pump hands each event of the session to the endpoint's sink.

   A refusal from delivery while the session's actions are carried out cannot come from the peer: the rooms are
   checked before. It closes the connection with reason 1 (a fault of this side's own, KPNP_CAUSE_FAULT), and a
   connection that is already closing refuses with KPNP_E_CLOSED, which is no fault. So does a session that a call
   leaves dead without a protocol error of the peer's to report.

   Diagnostics (kpnp/diag.h). Delivery keeps the diagnostics found on the connection in its own queue. The
   endpoint takes those that do not end the connection while its ring has room beyond the reserve, and leaves the
   rest there for a later call; the one that ends the connection is not queued as an entry of its own but kept
   with the connection's summary, and next_event gives it just before the closed event.

   Room. The pump takes an event of the session only while the endpoint has room for it: an entry of its ring and
   the bytes of the largest event in its store (kpnp_endevents.h). An event that finds none stays in the session,
   with every one after it, and the connection is backlogged: the message those events come from (whose bytes
   the session's spans point into) stays where delivery handed it up, since a backlogged connection takes no
   datagram while they wait, and the next feed takes the events first. Messages that wait in delivery for room in
   the ring, with no event waiting, let a datagram in that delivery can carry beside them (kpnp_endpump_can_carry):
   6.4 asks for stream bytes to be accepted whatever the engine's progress, and a burst of declarations whose
   first datagram fills the ring would otherwise be discarded and sent again. Any other datagram is discarded while
   the connection is backlogged (5.1: no effect). */

#ifndef KPNP_ENDPUMP_H
#define KPNP_ENDPUMP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/kpnp_diag.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"
#include "endpoint/kpnp_endevents.h"
#include "endpoint/kpnp_endmem.h"
#include "kpnp/arena.h"
#include "kpnp/kpnp.h"
#include "sm/kpnp_params.h"

/* 4.4, 5.6: a pending connection lives five seconds after its last answer, a client waits five seconds for the
   first datagram, an ended connection's address and identifier are quarantined for five seconds, and this side's
   CLOSE datagrams go first for at most five seconds. */
#define KPNP_ENDPUMP_HOLD_US UINT64_C(5000000)
/* The largest UDP payload: a connection copies each datagram it is given (its direct messages are handed up from
   the copy), and a longer one cannot have arrived over UDP. */
#define KPNP_ENDPUMP_DGRAM_MAX 65535u
/* Ring entries one step of a connection may fill: every event one session call can give, and two over. */
#define KPNP_ENDPUMP_STEP (KPNP_SESSION_EVENTS + 2u)
/* 4.6: the room a PARAM takes in stream 0, its type and length included (two varints of at most ten bytes and
   their identifiers). */
#define KPNP_ENDPUMP_PARAM_ROOM 32u

/* What a connection holds in its own arena once it has its objects. */
typedef struct kpnp_endconn {
	kpnp_delivery *d;
	kpnp_session *sess;
	uint8_t *rx;                /* KPNP_ENDPUMP_DGRAM_MAX bytes: the copy of the datagram being handed up */
	kpnp_limits *peer;          /* the CONNECTED event's limits */
	kpnp_ext_info *peer_ext;    /* KPNP_PARAMS_MAX_EXT entries: its extensions */
	uint64_t *diag_counts;      /* KPNP_DIAG_LAST + 1 entries: the counts its summary gives, frozen at its end */
	kpnp_span fault_text;       /* 5.6: the text of a CLOSE for a fault of this side's own */
	kpnp_ev_diag ending;        /* the diagnostic delivery gave that ends the connection; diag 0 until one */
	kpnp_result fault_code;     /* what a fault of this side's own could not get past */
	uint64_t events_dropped;    /* kpnp_conn_stats.events_dropped: events of a row dropped untaken */
	bool faulted;               /* closed for a fault of this side's own (kpnp_endpump_fault) */
	bool backlog;               /* messages wait in delivery, or events in the session, for room in the ring */
	bool events_wait;           /* events wait in the session for room (see Room above) */
	bool diag_wait;             /* diagnostics may wait in delivery for room in the event ring */
} kpnp_endconn;

/* A connection's summary (kpnp_conn_summary) with what it points to that the connection does not hold elsewhere:
   its statistics as they stood when the ending event was queued, and the diagnostic event that ends it, which
   next_event gives just before the closed event (end_due until then). */
typedef struct kpnp_endsum {
	kpnp_conn_summary sum;
	kpnp_conn_stats stats;
	kpnp_ev_diag end;
	bool end_due;
} kpnp_endsum;

/* How a connection ended, for its closed event and its summary: the cause (KPNP_CAUSE_*), the reason and text of
   the event, the KPNP_DIAG_* code that ended it (0: none) and when it ended (the summary's closed). */
typedef struct kpnp_endclose {
	uint32_t cause;
	kpnp_close_reason reason;
	kpnp_span text;
	uint32_t diag;
	kpnp_time_us when;
} kpnp_endclose;

/* What a summary records besides the connection's own counters and how it ended (its kpnp_endclose): when the
   connection was opened (its first answer), the peer's address (NULL on a client) and the version. */
typedef struct kpnp_endinfo {
	kpnp_time_us opened;
	const kpnp_addr *peer;
	kpnp_proto_ver version;
} kpnp_endinfo;

/* The counters of an event ring of cap entries. reserve entries are held back for the events that end a
   connection (one per connection that can end); msgs counts the waiting entries that are not such events. The
   pump reads them through a const pointer while the sink it calls, which pushes, changes them. */
typedef struct kpnp_endring {
	size_t cap;
	size_t head;
	size_t n;
	size_t msgs;
	size_t reserve;
} kpnp_endring;

/* Takes one event of the session, at the endpoint (owner). Called only while its kpnp_endsink has room for it. */
typedef void (*kpnp_endpump_sink)(void *owner, const kpnp_session_event *v);

/* Sees each message the pump hands to the session, after kpnp_session_recv and before the drain, with its result
   (KPNP_E_PROTOCOL and KPNP_E_CLOSED included), at now; then, with m NULL, when every message of the datagram
   received last has been handed up (possibly more than once). m->body is valid during the call only. */
typedef void (*kpnp_endpump_tap)(void *owner, const kpnp_delivery_msg *m, kpnp_result r, kpnp_time_us now);

/* Where a pump hands the session's events: f, called with owner, while ring has an entry free and store the bytes
   of the largest event (see Room above). */
typedef struct kpnp_endsink {
	kpnp_endpump_sink f;
	void *owner;
	const kpnp_endring *ring;
	const kpnp_endevents *store;
	kpnp_endpump_tap tap; /* called with owner; NULL: none */
} kpnp_endsink;

/* Takes one diagnostic event that does not end the connection, at the endpoint (owner). Called only while the
   ring has room for one more entry beyond its reserve. */
typedef void (*kpnp_endpump_diag_sink)(void *owner, const kpnp_ev_diag *g);

/* ---- configuration (kpnp_endconf.c) ---- */

/* 4.5: the endpoint's limits as the parameter state (p) and delivery (d) take them. */
void kpnp_endpump_own_limits(const kpnp_limits *l, kpnp_param_limits *p, kpnp_delivery_limits *d);

/* 4.5: the peer's limits as the parameter state read them, into the public struct (its size set). */
void kpnp_endpump_peer_limits(const kpnp_param_limits *p, kpnp_limits *out);

/* 4.7: the extension offers as the parameter state takes them, in out (KPNP_PARAMS_MAX_EXT entries), their bytes
   the caller's; KPNP_E_INVALID for more than KPNP_PARAMS_MAX_EXT or a name off the syntax of 4.7. What the
   parameter state refuses of them (a name twice, KP_DRAFT_HASHFETCH_1 with a block) is kpnp_params_config_check's
   to judge. The offers passed kpnp_args_ext_offers. */
kpnp_result kpnp_endpump_exts_read(const kpnp_ext_offer *ext, size_t n, kpnp_param_ext *out);

/* An endpoint's offers as its configuration gives them: the n extensions of ext (their bytes the caller's) and
   the software text (or NULL). */
typedef struct kpnp_endoffers_in {
	const kpnp_param_ext *ext;
	size_t n;
	const char *software;
} kpnp_endoffers_in;

/* Where an endpoint's offers lie in its block: the extensions, then their bytes and the software text. */
typedef struct kpnp_endoffers {
	size_t ext;
	size_t bytes;
} kpnp_endoffers;

/* Places the offers of in in the layout l. */
void kpnp_endpump_offers_place(kpnp_endmem_layout *l, const kpnp_endoffers_in *in, kpnp_endoffers *at);

/* Copies them into block, placed at at: *ext_out the copies, their bytes in the block; the copy of the software
   text (empty for NULL or ""). */
kpnp_span kpnp_endpump_offers_copy(void *block, const kpnp_endoffers *at, const kpnp_endoffers_in *in,
	kpnp_param_ext **ext_out);

/* The delivery of a connection of side (KPNP_FROM_SERVER or KPNP_FROM_CLIENT) with identifier cid: this side's
   values, stream 0's queue of s0 bytes, and the rate not applied to a local peer (4.8). */
kpnp_delivery_config kpnp_endpump_delivery_config(kpnp_reg_from side, kpnp_conn_id cid,
	const kpnp_delivery_limits *own, size_t s0, bool local);

/* The bytes of the level arena a class of KPNP_CLASS_MAX_FIELDS bound fields with the longest names can take, at
   this version's sizes: the compiled class, its binding and its node, with the chunk records and alignment of the
   arena around them. It leaves room above what such a class takes on a server and on a client, and a test on each
   side holds the worst case within it. */
#define KPNP_ENDPUMP_CLASS_COST ((size_t)131072u)
/* The classes a server's default level budget holds at their largest. */
#define KPNP_ENDPUMP_SERVER_CLASSES ((size_t)64u)

/* 7.6: the level arena's budget: given when it is not 0; else the library default: the largest tables
   (l->max_table_bytes), a full manifest (kpnp_files_table_need(l->max_manifest) and the arena's record of each of
   its blocks), classes classes at KPNP_ENDPUMP_CLASS_COST, and room bytes (kpnp_endpump_arena_room): the table values
   a side keeps and, on a client, the snapshot pool's room, SIZE_MAX when that passes what a size_t holds. A budget is a
   ceiling: the arena takes chunks as a level needs them. */
size_t kpnp_endpump_level_budget(const kpnp_limits *l, size_t classes, size_t room, size_t given);

/* 7.5, 13: the part of a client's level arena the table values take when its schema keeps them
   (kpnp_schema_values_need over l's table limits, with the arena's record of each block): what the default level
   budget adds, and what a non-zero one holds beside the floor (kpnp_args_arena). */
size_t kpnp_endpump_values_budget(const kpnp_limits *l);

/* 8.3: the room a client's level arena holds beside the tables and the manifest so that its first snapshot has a
   pool: the decoder's fixed part for l->history, the reserve the pool leaves for later declarations at its least
   (KPNP_SCHEMA_STAGE), one pool chunk (KPNP_SNAPDEC_CHUNK) and the arena's record of each. Whatever the level has
   declared by then (its classes, its tables' blocks) takes from it; kpnp.h says what that leaves. */
size_t kpnp_endpump_pool_room(const kpnp_limits *l);

/* Whose level arena: a server's (it keeps the table values), a client's or a demo player's (a snapshot pool), a
   client's that keeps the table values too. */
typedef enum kpnp_room_kind { KPNP_ROOM_SERVER, KPNP_ROOM_CLIENT, KPNP_ROOM_CLIENT_KEEPING } kpnp_room_kind;

/* What kpnp_args_arena holds beside max_table_bytes + max_manifest, and the default level budget grows by: for a
   server the table values (kpnp_schema_values_need, for the protocol's default entries and tables, at most max_table_bytes entries); for a
   client the snapshot pool's room (kpnp_endpump_pool_room), with the table values (kpnp_endpump_values_budget)
   when it keeps them. */
size_t kpnp_endpump_arena_room(const kpnp_limits *l, kpnp_room_kind kind);

/* What a connection's arena needs besides stream 0's queue, for a session of probe. */
size_t kpnp_endpump_conn_fixed(kpnp_reg_from side, const kpnp_delivery_limits *own, const kpnp_params_config *probe);

/* ---- the connection (kpnp_endpump.c) ---- */

/* The bytes of a connection's arena besides delivery and the session, before the arena's own slack: the parts
   kpnp_endpump_open takes, from the same list. */
size_t kpnp_endpump_conn_extra(void);

/* Takes the connection's parts from conn (sized by kpnp_endpump_conn_fixed), creates its delivery and its session
   (its level state in level) and starts it: a client's session queues its HELLO, which the caller drains. Bindings
   are given to the session after this, before its first LEVEL. KPNP_E_NOMEM when conn does not hold them; the
   caller releases conn on any failure. */
kpnp_result kpnp_endpump_open(kpnp_endconn *c, kpnp_arena *conn, kpnp_arena *level, const kpnp_delivery_config *d,
	const kpnp_params_config *p, kpnp_time_us now);

/* 5.1: the datagram dg to delivery, from the connection's own copy (dg is at most KPNP_ENDPUMP_DGRAM_MAX bytes);
   kpnp_delivery_datagram's result. What it acknowledged of stream 0 is noted to the session
   (kpnp_session_note_s0_acked). */
kpnp_result kpnp_endpump_receive(kpnp_endconn *c, kpnp_span dg, kpnp_time_us now);

/* 6.4: whether the backlogged connection takes dg (Room above): no event waits in the session and delivery can
   carry it beside the messages waiting (kpnp_delivery_can_carry). The endpoint gives it to kpnp_endpump_receive
   then (dg within KPNP_ENDPUMP_DGRAM_MAX bytes, as there), and discards it otherwise. */
bool kpnp_endpump_can_carry(const kpnp_endconn *c, kpnp_span dg);

/* Takes every action and every event the session has waiting (the session's draining rule), each event to k while
   k has room for it; the events that find none wait (backlog and events_wait set). A session found dead without a
   protocol error of the peer's (a level batch that could not be written to its end) is a fault. */
void kpnp_endpump_drain(kpnp_endconn *c, kpnp_time_us now, const kpnp_endsink *k);

/* Hands the connection's waiting events, then its waiting messages, to the endpoint and its session while k's ring
   has room for a step (the sink fills it); each message's datagram is noted to the session first
   (kpnp_session_note_datagram). Sets or clears the backlog. The first of: KPNP_E_PROTOCOL when a message broke the protocol (the connection closes
   with reason 1), KPNP_E_NOMEM when the level arena could not hold what a message declares (a fault: it closes
   with reason 1 too); else KPNP_OK. */
kpnp_result kpnp_endpump_feed(kpnp_endconn *c, kpnp_time_us now, const kpnp_endsink *k);

/* One message for the session, as kpnp_endpump_feed gives each: its datagram noted (kpnp_session_note_datagram),
   kpnp_session_recv, the tap when k sets one, then the drain (a refusal that cannot come from the peer is a fault
   named by it). kpnp_session_recv's result. A demo player's client gives its records' messages through it, each
   with a seq of its own. */
kpnp_result kpnp_endpump_give(kpnp_endconn *c, const kpnp_delivery_msg *m, kpnp_time_us now, const kpnp_endsink *k);

/* 5.5: the next datagram into out, or KPNP_EMPTY; tick: the ring has room for the session's timer work, which
   then runs first, its events to k. The records the session joins go out first (kpnp_session_flush). KPNP_E_BUFFER: out->buf is below what delivery needs, out->len set to it. */
kpnp_result kpnp_endpump_poll(kpnp_endconn *c, kpnp_time_us now, bool tick, kpnp_outgoing *out,
	const kpnp_endsink *k);

/* A refusal or a dead session that only this side can have caused (code: the result it could not get past): the
   connection closes with reason 1 and the fault text, and its end reads as KPNP_CAUSE_FAULT. A connection already
   closing is left as it is, its cause, code and counts too: the first fault names it. */
void kpnp_endpump_fault(kpnp_endconn *c, kpnp_result code, kpnp_time_us now);

/* Room figures. The four below (kpnp_endpump_send_room, kpnp_endpump_s0_room, kpnp_endpump_s1_room,
   kpnp_endpump_ungrouped_room) are the only send room an endpoint call gives an area or judges a message of a
   server's by: each leaves out the bytes the session holds for its next flush (kpnp_session_flush_held), so that
   what was given before keeps its place; the session holds nothing for stream 1. */

/* 8.4: what delivery allows the direct messages an area sends at now, in the units kpnp_session_repl.h states
   (kpnp_session_send_room): the rate's credit (UINT64_MAX while the rate is ignored), the direct queue's room less
   the direct bytes held (0 at least), the largest direct body, and the header and queue entry each part costs
   beside its body. */
void kpnp_endpump_send_room(const kpnp_endconn *c, kpnp_time_us now, kpnp_session_send_room *out);

/* The bytes stream 0's send queue takes now, less the stream-0 bytes held (0 at least). */
uint64_t kpnp_endpump_s0_room(const kpnp_endconn *c);

/* The framed bytes one message on stream 1 can take now: the send queue's room, and no more than the peer's window
   allows past what is queued (kpnp_delivery_stream_room); 0 once the connection is closing. */
uint64_t kpnp_endpump_s1_room(const kpnp_endconn *c);

/* The queue bytes the direct queue takes now for a message of no group (one that makes no other give way), less
   the direct bytes held (0 at least). */
uint64_t kpnp_endpump_ungrouped_room(const kpnp_endconn *c);

/* 4.5, 4.7: what the CONNECTED event points to, in the connection's arena. */
void kpnp_endpump_hello(const kpnp_endconn *c, kpnp_ev_hello *h);

/* 4.6: a PARAM as the session read it, as the event gives it. */
void kpnp_endpump_param(const kpnp_param_update *u, kpnp_ev_param *out);

/* t copied into dst (cap bytes: the caller's static asserts prove that every text fits); the copy. */
kpnp_span kpnp_endpump_copy(uint8_t *dst, size_t cap, kpnp_span t);

/* The connection has ended or is closing: its delivery is no longer open. */
bool kpnp_endpump_closing(const kpnp_endconn *c);

/* 5.6: whether the event that ends the connection is due at now, *e how it ended: at once for a peer's CLOSE or a
   giving up, once this side's CLOSE datagrams are given (or five seconds after the close) when this side closed;
   never while messages before the end wait for room. */
bool kpnp_endpump_end_ready(const kpnp_endconn *c, kpnp_time_us now, kpnp_delivery_end_info *e);

/* The time a closing connection's ending event is due if poll has not given its CLOSE datagrams by then;
   kpnp_time_never() when this side did not close it. */
kpnp_time_us kpnp_endpump_end_due(const kpnp_endconn *c);

/* The earliest time the connection has work: delivery's, the session's and its end's; the end is left out while
   messages wait for room in the event ring, since only next_event can move them. */
kpnp_time_us kpnp_endpump_wake(const kpnp_endconn *c);

/* t + 5 s, or kpnp_time_never() when that passes the end of time. */
kpnp_time_us kpnp_endpump_hold_end(kpnp_time_us t);

/* ---- statistics, diagnostics and the summary (kpnp_endsum.c) ---- */

/* The live statistics into out by the input rule (kpnp_stats_fill): delivery's with the session's levels and
   level, opened as given and age from it to delivery's latest now. */
kpnp_result kpnp_endpump_stats(const kpnp_endconn *c, kpnp_time_us opened, kpnp_conn_stats *out);

/* A connection that never opened (a pending one): zeros, opened, and age from opened to now. */
kpnp_result kpnp_endpump_stats_none(kpnp_time_us opened, kpnp_time_us now, kpnp_conn_stats *out);

/* The statistics a summary froze, into out by the input rule. */
kpnp_result kpnp_endpump_stats_frozen(const kpnp_endsum *s, kpnp_conn_stats *out);

/* 5.6: how the end that delivery gives (e) reads publicly: delivery's cause and diagnostic, or KPNP_CAUSE_FAULT
   with KPNP_DIAG_OWN_FAULT when this side's own fault closed it; its reason, text and time as delivery gives
   them. */
void kpnp_endpump_end_of(const kpnp_endconn *c, const kpnp_delivery_end_info *e, kpnp_endclose *out);

/* Hands delivery's waiting diagnostics that do not end the connection to f while ring has room for one more
   entry; the one that ends it is kept in the connection for its summary. diag_wait is set when it stopped for
   room, cleared when delivery had no more. */
void kpnp_endpump_diags(kpnp_endconn *c, const kpnp_endring *ring, kpnp_endpump_diag_sink f, void *o);

/* Freezes the summary of a connection that ended as end says (its when and diag) into out: the statistics, the
   counts copied into the connection's own array (end->diag counted when only the endpoint found it: a client's
   five seconds, or this side's own fault), the peer's extensions and software, and the ending diagnostic event
   when end->diag is not 0. What delivery still holds of its diagnostics is taken: the ending one is kept, the
   others are dropped (their counts stay). */
void kpnp_endpump_freeze(kpnp_endconn *c, const kpnp_endinfo *i, const kpnp_endclose *end, kpnp_endsum *out);

/* The summary of a connection that never opened (a pending one, or a client before its answer): zero counters,
   no extensions, and end->diag counted once when it is KPNP_DIAG_PENDING_TIMEOUT or a code the endpoint finds
   alone (a demo player's endings among them), in counts (KPNP_DIAG_LAST + 1 entries, the caller's, which live as
   long as out) when it is not NULL; with counts NULL only KPNP_DIAG_PENDING_TIMEOUT is counted. */
void kpnp_endpump_freeze_none(const kpnp_endinfo *i, const kpnp_endclose *end, uint64_t *counts, kpnp_endsum *out);

/* The ending diagnostic event of s into out, once, while it is due (next_event gives it before the closed event);
   false when there is none or it was given. */
bool kpnp_endpump_end_diag(kpnp_endsum *s, kpnp_ev_diag *out);

/* ---- the ring's counters ---- */

/* Entries free for message events: the capacity less the reserve and less the message events waiting. */
size_t kpnp_endring_room(const kpnp_endring *r);

/* Counts one entry more; the index it takes. An ending event takes an entry of the reserve. */
size_t kpnp_endring_push(kpnp_endring *r, bool ending);

/* The index of the oldest entry (the ring holds one). */
size_t kpnp_endring_front(const kpnp_endring *r);

/* Counts the oldest entry taken. */
void kpnp_endring_pop(kpnp_endring *r, bool ending);

#endif /* KPNP_ENDPUMP_H */
