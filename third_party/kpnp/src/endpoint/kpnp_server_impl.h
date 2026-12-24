/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server endpoint's private struct and what its files share: kpnp_server.c (create, destroy, the calls of the
   later stages), kpnp_server_args.c (the argument checks), kpnp_server_front.c (connect requests, pending
   connections, identifiers and the quarantine), kpnp_server_demux.c (the tests of 5.2 and a pending connection's
   first datagram), kpnp_server_conn.c (a connection's drive over the shared pump of kpnp_endpump.h, its end,
   poll, close and param), kpnp_server_events.c (the event ring with its bytes, next_event, wake and the slots),
   kpnp_server_level.c (the level and its classes), kpnp_server_level_conn.c (a level sent to a connection with
   its replication context, and the level before dropped from its direct queue), and the calls of the replication
   areas, each in a file of its own: kpnp_server_decl.c (tables, entries and baselines, the declaration numbers of
   the level, the client's limits, and a declaration sent to the connections that have the level),
   kpnp_server_tick.c (the ticks and the tick store), kpnp_server_snap.c (the snapshots),
   kpnp_server_send.c (events), kpnp_server_bytes.c (the game's bytes) and kpnp_server_files.c (the manifest and
   the files the game gives).

   Memory. One block from the allocator at create holds the struct, the slots, the quarantine, the event ring and
   the scratch a class is built in. The level arena (level_arena_budget, from the allocator in chunks) holds the
   declarations of the current level (its schema, sm/kpnp_schema.h, which keeps the values set too, and the
   classes' bindings), their numbers and the scratch row a record is turned into. The event ring's bytes
   (kpnp_endevents.h) are in the block. A connection takes one block of conn_arena_budget bytes, a fixed arena over it
   (delivery, session, its receive copy and what its CONNECTED event points to), when it is promoted, at the first
   datagram it receives, so a forged connect request costs a pending slot and no more (4.2). Its slot gives the
   arena back when the caller has taken the event that ends it. Each level sent to a connection gives its session
   a level block (kpnp_session_level_block), an arena over chunks from the allocator of block_budget bytes
   (kpnp_srv_level_block); a slot has two, the one of the level its session is on and the one of the level being
   sent, since a level the session refuses leaves it on the one before. The tick store (kpnp_server_tick.c) has an
   arena of its own, made at the first tick; tick_store_budget holds it and every connection's two level blocks.

   Order. Every non-const call checks its arguments, then refuses a now earlier than the server's (one time for the
   whole server), then releases the slot whose ending event the caller took last, then looks up the connection.
   Slots are visited in index order, never in address order, so a run is the same on every platform. */

#ifndef KPNP_SERVER_IMPL_H
#define KPNP_SERVER_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "codec/kpnp_bind.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_session.h"
#include "conn/kpnp_session_decl.h"
#include "endpoint/kpnp_endmem.h"
#include "endpoint/kpnp_endpump.h"
#include "kpnp/arena.h"
#include "kpnp/codec/negotiate.h"
#include "kpnp/codec/record.h"
#include "kpnp/kpnp.h"
#include "sm/kpnp_files.h"
#include "sm/kpnp_params.h"
#include "sm/kpnp_schema.h"
#include "sm/kpnp_snapenc.h"
#include "sm/kpnp_tickstore.h"

/* 4.2: draws of a fresh identifier before the server gives up with KPNP_E_RANDOM. */
#define KPNP_SRV_CID_DRAWS 16u
/* Ring entries beyond one per slot and two steps. */
#define KPNP_SRV_RING_SPARE 8u
/* The text an event carries inline: a COMMAND's (the longest), a USERINFO's, a CLOSE's. */
#define KPNP_SRV_TEXT (KPNP_COMMAND_TEXT_MAX + 1u)
/* A connection's level block when tick_store_budget is 0 (the library default), and the most it is otherwise. */
#define KPNP_SRV_LEVEL_BLOCK ((size_t)65536u)

typedef enum kpnp_srv_state {
	KPNP_SLOT_FREE = 0,
	KPNP_SLOT_PENDING,  /* answered; no datagram received yet (4.4) */
	KPNP_SLOT_ACTIVE,   /* promoted: it has its arena, delivery and session */
	KPNP_SLOT_ENDED     /* its ending event is queued or taken; the id is dead to every call */
} kpnp_srv_state;

/* The replication context of one level a connection is sent (7.2, 7.5, 8.5): the classes, tables and baselines its
   session reads records through, which answer for that level only (gen, the server's level_gen when it was sent;
   a level begun since leaves them with no class, no table and no baseline), and its level block. */
typedef struct kpnp_srv_lvl {
	const kpnp_server *s;
	uint64_t gen;
	kpnp_rec_ctx ctx;
	kpnp_table_env tables;
	kpnp_arena block;
	bool has_block;             /* block is started over the server's chunk source */
} kpnp_srv_lvl;

typedef struct kpnp_srv_slot {
	kpnp_srv_state state;
	kpnp_conn_id cid;
	kpnp_addr addr;             /* the port moves with 5.2 test 3 */
	kpnp_time_us opened;        /* its first answer; an answer repeated for the same word keeps it */
	kpnp_time_us deadline;      /* pending: its last answer + 5 s */
	kpnp_versions offered;      /* the client's connect word as read */
	kpnp_proto_ver version;     /* the version chosen */
	uint8_t word[KPNP_WORD_MAX];
	size_t word_n;
	bool has_mem;               /* the arenas below are initialised, and block is held */
	uint8_t *block;             /* conn_budget bytes from the allocator: conn_arena's one fixed block */
	bool connected;             /* its CONNECTED event is queued */
	uint64_t level_gen;         /* the server's level_gen when this connection was sent its level; 0: none */
	kpnp_srv_lvl lvl[2];        /* lvl[lvl_cur]: the level its session is on; the other: the next one sent */
	unsigned lvl_cur;
	uint32_t close_cause;       /* the KPNP_CAUSE_* of this side's close when it is not delivery's; 0: delivery's */
	kpnp_arena conn_arena;
	kpnp_arena level_arena;     /* a server session never uses it: a fixed arena over no memory */
	kpnp_endconn conn;
	kpnp_endsum sum;            /* ENDED: what its ending event points to */
} kpnp_srv_slot;

/* A class of the current level, in the level arena, in the order it was declared: the binding index over the
   schema's classes (cls and binding are the schema's). */
typedef struct kpnp_srv_class {
	struct kpnp_srv_class *next;
	const kpnp_class *cls;
	const kpnp_binding *binding;   /* where its fields live in the server's rows */
	size_t row_size;
} kpnp_srv_class;

/* An ended connection's identifier and address (5.2 test 4, 5.6): until the time until, a datagram with the
   identifier from the network address, or from the address and port when port_too, is discarded, and the
   identifier is given to no other connection. Free once until has passed. */
typedef struct kpnp_srv_quar {
	kpnp_conn_id cid;
	kpnp_addr addr;
	bool port_too;
	kpnp_time_us until;
} kpnp_srv_quar;

/* An event waiting in the ring, with its text inline. slot is the slot an ending event releases once taken
   (SIZE_MAX: none). An event of a record (INPUT, CEVENT) holds the record's bytes in the store (bytes), read as
   shape for the level gen of the connection in slot from; its row is made when it is given. kind 0: an event
   dropped untaken, which next_event steps over. */
typedef struct kpnp_srv_event {
	kpnp_server_event ev;
	size_t slot;
	bool record;
	uint32_t shape;
	size_t from;
	uint64_t gen;
	kpnp_endev_ref bytes;
	uint8_t text[KPNP_SRV_TEXT];
} kpnp_srv_event;

struct kpnp_server {
	kpnp_endmem mem;
	kpnp_random random;
	kpnp_endmem_layout block;        /* the block this struct heads */
	kpnp_param_limits own;
	kpnp_delivery_limits own_d;
	kpnp_param_ext *ext;             /* the extensions offered, their bytes in the block */
	size_t ext_n;
	kpnp_span software;              /* in the block */
	kpnp_versions versions;          /* the versions this library implements */
	size_t max_conn;
	size_t max_pending;
	size_t conn_budget;
	size_t s0_queue;                 /* stream 0's send queue: what the budget leaves */
	kpnp_srv_slot *slot;             /* max_conn + max_pending */
	size_t n_slots;
	size_t n_pending;
	size_t n_active;                 /* slots in state ACTIVE */
	size_t n_mem;                    /* slots that hold a connection's arena */
	kpnp_srv_quar *quar;
	size_t quar_cap;
	kpnp_srv_event *ev;              /* the event ring's entries */
	kpnp_endring ring;               /* its counters; its reserve is n_slots, one ending event a slot */
	kpnp_endevents store;            /* the bytes of its events of a record, in the block */
	kpnp_wval *wire;                 /* KPNP_CLASS_MAX_FIELDS, in the block: a record read at next_event */
	uint8_t *row;                    /* row_cap bytes in the level arena: the row it is turned into */
	size_t row_cap;
	size_t block_budget;             /* a connection's level block */
	size_t handed;                   /* the slot whose ending event was taken last, or SIZE_MAX */
	kpnp_time_us expire_at;          /* no slot is due before this (kpnp_srv_expire_note); 0: scan at the next call */
	bool catch_up_due;               /* a connection may have messages or diagnostics waiting for room */
	kpnp_time_us now;
	kpnp_arena level_arena;          /* the declarations of the current level */
	bool have_level;
	uint64_t level_gen;              /* raised by every level begun */
	bool level_sent;                 /* a connection was sent the current level */
	kpnp_level level;                /* the current level; serial and player are each connection's */
	uint8_t map[KPNP_MAP_MAX];
	uint8_t title[KPNP_TITLE_MAX];
	uint8_t move_id[KPNP_MOVE_ID_MAX];
	kpnp_srv_class *first;           /* the classes of the current level */
	kpnp_srv_class *last;
	size_t class_n;
	size_t kind2;                    /* classes of kind 2 */
	size_t kind4;                    /* classes of kind 4: 0 or 1 */
	kpnp_schema *schema;             /* in level_arena: the level's declarations, taken with its first; or NULL */
	kpnp_files_table *files;         /* in level_arena: the current level's manifest, created by its first
	                                    kpnp_server_manifest; NULL: none */
	uint32_t decl_n;                 /* the level's newest declaration number; its LEVEL is 1 */
	uint32_t *class_decl;            /* in level_arena: the number of each class by class id, class_decl_n of them */
	size_t class_decl_n;
	uint32_t *base_decl;             /* in level_arena: the number of each entity's baseline, base_decl_n of them */
	size_t base_decl_n;
	uint32_t *base_most;             /* in level_arena: the greatest entity field value of each entity's baseline
	                                    (saturated), base_most_n of them; NULL until a baseline has one */
	size_t base_most_n;
	kpnp_bind_elem *el;              /* KPNP_CLASS_MAX_FIELDS each, in the block: one class being declared */
	kpnp_fielddef *fd;
	size_t tick_budget;              /* tick_store_budget as configured; 0: the library default */
	kpnp_arena tick_arena;           /* the tick store's own, started with it (tick_on) */
	bool tick_on;
	kpnp_tickstore *ts;              /* in tick_arena; NULL before the first tick */
	kpnp_snapenc *enc;               /* in tick_arena beside ts; NULL with it */
	kpnp_mspan snap_out;             /* in tick_arena: the parts of the snapshot being made, 8 x KPNP_MTU_MAX */
	uint64_t ts_level;               /* the level_gen whose ticks it holds */
	size_t ts_entities;              /* the entity numbers it was made for */
	size_t ts_page;                  /* its page */
	bool ts_fixed;                   /* a tick of the level is stored, and ts_count is the level's count */
	size_t ts_count;                 /* kpnp_rows.count of the level's first stored tick */
};

/* ---- kpnp_server.c ---- */

/* 4.5: the parameter state of slot x's session: this server's values and offers, and the client's connect word. */
void kpnp_srv_session_config(const kpnp_server *s, const kpnp_srv_slot *x, kpnp_params_config *out);

/* ---- kpnp_server_args.c ---- */

kpnp_result kpnp_srv_check_addr(const kpnp_addr *a);
kpnp_result kpnp_srv_check_config(const kpnp_server_config *cfg);
kpnp_result kpnp_srv_check_connect_req(const kpnp_connect_req *q);
kpnp_result kpnp_srv_check_classes(const kpnp_class_desc *c, size_t n);
kpnp_result kpnp_srv_check_table_desc(const kpnp_table_desc *t);
kpnp_result kpnp_srv_check_manifest_entry(const kpnp_manifest_entry *e);
kpnp_result kpnp_srv_check_level_desc(const kpnp_level_desc *d);
kpnp_result kpnp_srv_check_rows(const kpnp_rows *w);
kpnp_result kpnp_srv_check_view(const kpnp_view *v);
kpnp_result kpnp_srv_check_event_out(const kpnp_event_out *e);
kpnp_result kpnp_srv_check_game_bytes(const kpnp_game_bytes *g);

/* ---- kpnp_server_level.c ---- */

/* The class of the current level numbered id, or NULL. */
const kpnp_srv_class *kpnp_srv_class_of(const kpnp_server *s, kpnp_class_id id);

/* ---- kpnp_server_decl.c ---- */

/* 7.2, 8.5: the declaration number of each class (by class id) and of each entity's baseline (by entity number) of
   the current level, numbered for the whole server from 1 at each kpnp_server_level_begin, in the order the
   declare calls took them; 0: none. Valid until the next declare call or level. A declaration is acknowledged by a
   connection when its number is not 0 and at most kpnp_session_decl_acked. Both NULL (counts 0) while the server
   keeps none (the level batch only): a declaration is then acknowledged when kpnp_session_decl_acked is above 0. */
typedef struct kpnp_srv_decl_nums {
	const uint32_t *class_decl;
	size_t class_count;
	const uint32_t *baseline_decl;
	size_t baseline_count;
	const uint32_t *baseline_most; /* of each baseline, 7.6: its greatest entity field value; NULL: none has one */
	size_t baseline_most_count;
} kpnp_srv_decl_nums;

/* The declaration numbers of the current level into *out: the LEVEL is 1, each declaration the next number; the
   arrays grow by doubling, the classes' to 65536 entries at most, the baselines' to above the highest entity
   given one. Both NULL before the level's first class. */
void kpnp_srv_decl_nums_of(const kpnp_server *s, kpnp_srv_decl_nums *out);

/* Whether n more declarations can be numbered in the current level (the last number is UINT32_MAX). */
bool kpnp_srv_decl_left(const kpnp_server *s, size_t n);

/* The level's schema, taken with its first declaration: KPNP_E_NOMEM when level_arena_budget cannot hold it. It
   judges the rules across declarations; each connection's limits are kpnp_srv_limits_need's. */
kpnp_result kpnp_srv_schema(kpnp_server *s);

/* Grows *nums (*n entries, from the level arena, by doubling from 16) to hold index i; the old entries are copied
   and the old array is left in the arena. KPNP_E_NOMEM, with both as they were, when it does not fit. */
kpnp_result kpnp_srv_decl_hold(kpnp_server *s, uint32_t **nums, size_t *n, size_t i);

/* 7.6: the limit of a connection the level's declarations would pass, and what they need of it. */
typedef struct kpnp_srv_need {
	const char *what;               /* "classes", "tables", "table entries", "table bytes"; NULL: none named */
	uint64_t needed;
	uint64_t limit;
} kpnp_srv_need;

/* The level's classes, tables, entries and value bytes (all of them: every connection that has the level was given
   every declaration) against the limits peer states (NULL: none known): KPNP_OK, or KPNP_E_LIMIT with the first
   limit passed in *need (always set). */
kpnp_result kpnp_srv_limits_need(const kpnp_server *s, const kpnp_param_limits *peer, kpnp_srv_need *need);

/* 5.6, 7.6: kpnp_srv_close_limits with the text saying what need names, or for one that names none that the
   level needs more than the client's limits. */
void kpnp_srv_close_need(kpnp_server *s, kpnp_srv_slot *x, const kpnp_srv_need *need);

/* 7.2, 7.5, 8.5: d, a declaration the current level has taken, to every connection that has the level (in index
   order), each on its stream 0 after its READY: a connection whose limits the level now passes is closed with
   reason 2, as is one whose max_message the body passes; one whose stream 0 cannot take the body now is closed
   for a fault of this side (reason 1, KPNP_CAUSE_FAULT); a baseline of an entity, or with an entity field value, at
   or above a connection's max_entities is not sent to it (8.5: a baseline is optional; 7.6). The connections given
   it are drained. */
void kpnp_srv_decl_to_conns(kpnp_server *s, const kpnp_session_decl_out *d);

/* The level's declarations as *set for a connection of max_entities (its level left NULL for the caller), over u,
   which lives as long as set is used: the schema's walks (sm/kpnp_schema.h), whose owner is the server. */
void kpnp_srv_decl_set(kpnp_server *s, kpnp_schema_walks *u, uint64_t max_entities, kpnp_decl_set *set);

/* ---- kpnp_server_files.c ---- */

/* 11.2, 12.3: a level begins: the server's table is gone with the level arena's reset, and every connection that holds
   a connection arena drops the table and the transfer it had (kpnp_session_files_drop). */
void kpnp_srv_files_level_begin(kpnp_server *s);

/* 12.3: the level about to be sent to slot x judges its FILEREQs against the server's table
   (kpnp_session_files_set_table). */
void kpnp_srv_files_to_conn(const kpnp_server *s, kpnp_srv_slot *x);

/* 12.1: the level's manifest as the writer of the declarations reads it (the entries' count and accessor of set). */
void kpnp_srv_files_decl_set(const kpnp_server *s, kpnp_decl_set *set);

/* 12.3: the session of slot x asks the game for the bytes of a file (KPNP_SESEV_FILE_NEED): KPNP_SEV_FILE_NEED. */
void kpnp_srv_files_event(kpnp_server *s, kpnp_srv_slot *x, const kpnp_session_event *v);

/* 12.3: at a poll of slot x, before the pump's: the refusal of a request, or the ask for the game's bytes, when stream
   1 has room. */
void kpnp_srv_files_poll(kpnp_server *s, kpnp_srv_slot *x);

/* ---- kpnp_server_tick.c ---- */

/* A connection's level block for a tick_store_budget (0: the default) and max_connections: two a connection are
   taken from the budget, and the tick store has the rest (kpnp_server_tick.c, "The budget"). */
size_t kpnp_srv_level_block(size_t tick_store_budget, size_t max_connections);

/* The tick store when it holds the ticks of the current level (the first kpnp_server_tick of a level resets it),
   else NULL: no tick of this level has been stored. */
kpnp_tickstore *kpnp_srv_ticks(kpnp_server *s);

/* Begins slot x's history in the tick store for the current level, at most min(history, 32) snapshots kept
   (kpnp_tickstore_client_reset): for a connection's first snapshot of a level. KPNP_E_STATE when no tick of the
   current level is stored. */
kpnp_result kpnp_srv_tick_client(kpnp_server *s, const kpnp_srv_slot *x, uint32_t history);

/* Gives back the tick store's memory (kpnp_server_destroy); the next tick makes it again. */
void kpnp_srv_tick_release(kpnp_server *s);

/* ---- kpnp_server_front.c ---- */

/* 4.4: pending connections whose five seconds are over end (KPNP_SEV_CLOSED, KPNP_CAUSE_TIMEOUT), and 5.6:
   connections this side closed five seconds ago end, whether poll gave their CLOSE datagrams or not. */
void kpnp_srv_expire(kpnp_server *s);

/* A slot may be due at due: expire looks again from then on, not before (its scan is skipped until now reaches the
   earliest due noted). Called by every path that can bring a due time earlier: a new pending slot, and
   kpnp_srv_check_end and kpnp_srv_drain for a close or fault of an active one. */
void kpnp_srv_expire_note(kpnp_server *s, kpnp_time_us due);

/* 5.6: quarantines an ended connection's identifier (and its address and port when port_too) until until. A
   free entry is always there: one is held back for every live slot. */
void kpnp_srv_quarantine(kpnp_server *s, const kpnp_srv_slot *x, bool port_too, kpnp_time_us until);

/* 5.2 test 4: the datagram d from from belongs to a connection ended less than five seconds ago. */
bool kpnp_srv_quarantined(const kpnp_server *s, const kpnp_addr *from, kpnp_span d);

/* ---- kpnp_server_demux.c ---- */

/* 5.2: the same network address (family, ip, scope_id), and the same port when with_port. */
bool kpnp_srv_addr_eq(const kpnp_addr *a, const kpnp_addr *b, bool with_port);

/* ---- kpnp_server_conn.c ---- */

/* A slot whose connection has ended or is closing: not active, or its delivery no longer open. */
bool kpnp_srv_ending(const kpnp_srv_slot *x);

/* The connection c, pending or active and open (not closing), in *out; KPNP_E_CLOSED for any other, *out then the
   slot or NULL. */
kpnp_result kpnp_srv_open_conn(kpnp_server *s, kpnp_conn_id c, kpnp_srv_slot **out);

/* A refusal or a dead session that only this server can have caused: the connection closes with reason 1. A
   connection already closing is left as it is. */
void kpnp_srv_fault(const kpnp_server *s, kpnp_srv_slot *x);

/* 5.6, 7.6: the client's limits cannot hold what this side would send: x closes with reason 2
   (KPNP_CAUSE_CANNOT_HOLD) and the CLOSE text text, or with reason 1 when the CLOSE cannot be queued (a fault of
   this side). */
void kpnp_srv_close_limits(kpnp_server *s, kpnp_srv_slot *x, kpnp_span text);

/* Takes every action and event the connection's session has waiting (the session's draining rule). A session
   found dead without a protocol error of the peer's (a level batch that could not be written to its end) is a
   fault. */
void kpnp_srv_drain(kpnp_server *s, kpnp_srv_slot *x);

/* Hands the connection's waiting messages to its session while the event ring has room for a step; sets or
   clears its backlog. */
void kpnp_srv_feed(kpnp_server *s, kpnp_srv_slot *x);

/* kpnp/diag.h: hands an active connection's waiting diagnostics to the ring as KPNP_SEV_DIAGNOSTIC events while
   it has room; then 5.6: queues KPNP_SEV_CLOSED for one that has ended: at once for a peer's CLOSE or a giving up,
   once its CLOSE datagrams are given (or five seconds after the close) when this side closed. */
void kpnp_srv_check_end(kpnp_server *s, kpnp_srv_slot *x);

/* The time a closing connection's ending event is due if poll has not given its CLOSE datagrams by then;
   kpnp_time_never() for any other slot. */
kpnp_time_us kpnp_srv_end_due(const kpnp_srv_slot *x);

/* ---- kpnp_server_events.c ---- */

/* The time check of a non-const call that takes now, then the release of the slot whose ending event was taken;
   the server's now is now. KPNP_E_INVALID for an earlier now. */
kpnp_result kpnp_srv_enter(kpnp_server *s, kpnp_time_us now);

/* The release of the slot whose ending event was taken, for a call without now. */
void kpnp_srv_settle(kpnp_server *s);

/* The slot of a live id (pending, active or ended with its event not yet taken), or NULL. Called after the
   release of the slot whose ending event was taken (kpnp_srv_enter, kpnp_srv_settle), so that one is FREE. */
kpnp_srv_slot *kpnp_srv_lookup(kpnp_server *s, kpnp_conn_id c);

/* The slot of a live id as kpnp_srv_lookup, for a const call, which releases nothing: the slot whose ending event
   was taken is dead already. */
const kpnp_srv_slot *kpnp_srv_find(const kpnp_server *s, kpnp_conn_id c);

/* Moves a slot to state st, keeping the counts. */
void kpnp_srv_set_state(kpnp_server *s, kpnp_srv_slot *x, kpnp_srv_state st);

/* Gives back a slot's arena, if it has one. */
void kpnp_srv_slot_unmem(kpnp_server *s, kpnp_srv_slot *x);

/* Queues an event of kind for slot x (conn is its id); the entry, zeroed but for kind, conn and slot. Ending
   events take the entry held for the slot. */
kpnp_srv_event *kpnp_srv_push(kpnp_server *s, const kpnp_srv_slot *x, uint32_t kind, bool ending);

/* 9.5, 10: an event of the session that carries a record (INPUT, CEVENT), for slot x: queued with the record's
   bytes in the store, or dropped and counted (events_dropped) when the level it belongs to has ended. The pump
   calls the sink only while the ring and the store have room. */
void kpnp_srv_record_in(kpnp_server *s, kpnp_srv_slot *x, const kpnp_session_event *v);

/* kpnp/kpnp.h, "The end of a level": the events of a record of every level before the current one are dropped
   untaken and counted on their connections. */
void kpnp_srv_drop_records(kpnp_server *s);

/* t as the text of ring entry e: copied into its inline text (the text maxima fit, see kpnp_server_events.c). */
kpnp_span kpnp_srv_text(kpnp_srv_event *e, kpnp_span t);

/* Freezes the summary of slot x, pending or active, as it ends as end says (its when and diag; 0: none). */
void kpnp_srv_freeze(kpnp_srv_slot *x, const kpnp_endclose *end);

/* Ends slot x with a KPNP_SEV_CLOSED event as end gives it, its summary frozen first. */
void kpnp_srv_push_closed(kpnp_server *s, kpnp_srv_slot *x, const kpnp_endclose *end);

#endif /* KPNP_SERVER_IMPL_H */
