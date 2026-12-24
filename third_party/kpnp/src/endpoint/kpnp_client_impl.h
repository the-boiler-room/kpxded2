/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client endpoint's private struct and what its files share: kpnp_client.c (create, destroy, the argument
   checks and the calls of the later stages), kpnp_client_front.c (the connect word and the server's answer),
   kpnp_client_bind.c (the caller's bindings of classes), kpnp_client_conn.c (the connection's drive over the
   shared pump of kpnp_endpump.h: datagrams, poll, close and the messages the caller sends, the first datagram's
   five seconds and the end, the fields of a class read), kpnp_client_events.c (the event ring with its bytes,
   next_event and wake), and the calls of the replication areas, each in a file of its own: kpnp_client_input.c
   (commands), kpnp_client_snap.c (snapshots read, and the INPUT that acknowledges one), kpnp_client_send.c
   (client events), kpnp_client_files.c (the files the server's manifest names) and kpnp_client_demo.c (the
   recording of the connection, 13). kpnp_client_play.h is what a demo player calls, kpnp_client_play.c its
   functions.

   One attempt (kpnp/kpnp.h, Attempts): NEW until the connect word is given, WORD until an accepting answer is
   read, KPNP while the connection lives, ENDED once its CLOSED event is queued, OVER once an answer ended the
   attempt or the caller took the CLOSED event. Nothing goes back.

   Memory. Everything is taken at create, so no later call needs the allocator but for the bindings and the level:
   one block holds the struct, the event ring and its bytes (kpnp_endevents.h), the extension offers and the
   software text; a second block of
   conn_arena_budget bytes is the connection's fixed arena (delivery, session, receive copy, what CONNECTED points
   to); each kpnp_client_bind takes one block for its bindings; the level arena (level_arena_budget) takes its
   chunks from the allocator as a level declares what it holds; a recording takes one block of its budget at
   kpnp_client_demo_start. Nothing is given back before destroy but a recording's block, which the next start gives
   back too.

   Order. Every non-const call checks its arguments, then refuses with KPNP_E_CLOSED once the attempt is over,
   then (a call with now) refuses a now earlier than the client's and finds the first datagram's five seconds or
   the end of a close that are over, then judges the state. Between the CLOSED event's queueing and its taking,
   only poll (KPNP_EMPTY), next_event and the const calls work; kpnp_client_demo_take works until destroy, after the
   CLOSED event too. */

#ifndef KPNP_CLIENT_IMPL_H
#define KPNP_CLIENT_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "codec/kpnp_control.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_session.h"
#include "endpoint/kpnp_endmem.h"
#include "endpoint/kpnp_endpump.h"
#include "kpnp/arena.h"
#include "kpnp/codec/negotiate.h"
#include "kpnp/kpnp.h"
#include "sm/kpnp_params.h"

/* 4.1: the one version this library implements. */
#define KPNP_CLI_VERSION_IMPLEMENTED 1u

/* 8.3: the longest an INPUT that only acknowledges waits for a command INPUT to carry its acknowledgement: 25 ms,
   a command interval at 40 frames a second. The wait is used only when the next command is due within it
   (kpnp_client_snap.c). */
#define KPNP_CLI_ACK_HOLD_US 25000u

/* Where a LEVEL's texts lie in an event's inline text, one after the other at their longest: the map, the title,
   then the movement identifier. */
#define KPNP_CLI_MAP_AT 0u
#define KPNP_CLI_TITLE_AT (KPNP_CLI_MAP_AT + KPNP_MAP_MAX)
#define KPNP_CLI_MOVE_ID_AT (KPNP_CLI_TITLE_AT + KPNP_TITLE_MAX)
#define KPNP_CLI_LEVEL_TEXT (KPNP_CLI_MOVE_ID_AT + KPNP_MOVE_ID_MAX)
/* A CLOSE's text: the reader of CLOSE and the caller's check bound it. */
#define KPNP_CLI_CLOSE_TEXT (KPNP_CLOSE_TEXT_MAX + 1u)
/* The text an event carries inline: a CLOSE's, or a LEVEL's. */
#define KPNP_CLI_TEXT (KPNP_CLI_LEVEL_TEXT > KPNP_CLI_CLOSE_TEXT ? KPNP_CLI_LEVEL_TEXT : KPNP_CLI_CLOSE_TEXT)
/* Ring entries beyond the CLOSED event's and two steps. */
#define KPNP_CLI_RING_SPARE 8u
#define KPNP_CLI_RING (1u + 2u * KPNP_ENDPUMP_STEP + KPNP_CLI_RING_SPARE)

typedef enum kpnp_cli_state {
	KPNP_CLI_NEW = 0,   /* created; no connect word given */
	KPNP_CLI_WORD,      /* the connect word given; waiting for the answer */
	KPNP_CLI_KPNP,      /* accepted: delivery and the session live */
	KPNP_CLI_ENDED,     /* the CLOSED event is queued */
	KPNP_CLI_OVER       /* the attempt is over: every call but destroy is KPNP_E_CLOSED */
} kpnp_cli_state;

/* An event waiting in the ring, with its text inline; ending for the CLOSED event, which takes the entry held for
   it. An event of a unit (GAME_BYTES), a table entry (TABLE_SET) or a record (EVENT, record set) holds its bytes in
   the store (has_bytes, bytes), given when it is taken; a record becomes the caller's row then. kind 0: an event
   dropped untaken, which next_event steps over. */
typedef struct kpnp_cli_event {
	kpnp_client_event ev;
	bool ending;
	bool record;
	bool has_bytes;
	kpnp_endev_ref bytes;
	uint8_t text[KPNP_CLI_TEXT];
} kpnp_cli_event;

/* The block of one kpnp_client_bind call: the table of every binding given so far, then the elements of this
   call's bindings. The blocks form a list, newest first; none is given back before destroy, because the table of
   an earlier block points to the elements of its own call. */
typedef struct kpnp_cli_binds {
	struct kpnp_cli_binds *next;
	kpnp_endmem_layout l;
} kpnp_cli_binds;

/* 10: the caller's binding of the current level's input class, as the session's decl area compiled it, found at
   each command (kpnp_client_input.c). */
typedef struct kpnp_cli_input {
	const kpnp_binding *binding;     /* NULL: the caller's binding does not hold the class */
	size_t row_size;
	size_t fields;                   /* the class's field count */
} kpnp_cli_input;

/* 12.2-12.4: what the client endpoint keeps of the files (kpnp_client_files.c). */
typedef struct kpnp_cli_files {
	kpnp_level_serial serial;    /* the FILE_HTTP or FILE_RESUME event the caller took last: its serial */
	kpnp_entry_ix entry;         /* and its entry */
	bool given;                  /* that fetch is open; false: none, or ended (KPNP_DISCARDED, done, fail, a level) */
	bool lost_closed;            /* the close for a lost needed entry is queued */
	uint32_t url;                /* the open FILE_HTTP's url, 1 to 4; 0: a FILE_RESUME */
} kpnp_cli_files;

/* What the client states in its HELLO and its connect word (4.1, 4.5, 4.7). */
typedef struct kpnp_cli_offer {
	kpnp_param_limits own;
	kpnp_versions versions;          /* the connect word's list, preferred first */
	kpnp_param_ext *ext;             /* the extensions offered, their bytes in the client's block */
	size_t ext_n;
	kpnp_span software;              /* in the client's block */
} kpnp_cli_offer;

/* 13: what the client keeps for a recording from its connection's start: its own HELLO body as it went (written at
   the open, before any PARAM) and the server's as it came (the tap). */
typedef struct kpnp_cli_hellos {
	uint8_t own[KPNP_HELLO_BODY_CLIENT_MAX];
	uint8_t peer[KPNP_HELLO_BODY_MAX];
	size_t own_n;
	size_t peer_n;
} kpnp_cli_hellos;

/* 13: a recording (kpnp_client_demo.c): its block, the records waiting and the SNAP parts held. */
typedef struct kpnp_cli_demo kpnp_cli_demo;

struct kpnp_client {
	kpnp_endmem mem;
	kpnp_endmem_layout block;        /* the block this struct heads */
	kpnp_cli_offer offer;
	const kpnp_session_class_bind *binds; /* 7.2: the table of the newest bind block; the session's */
	size_t bind_n;
	kpnp_cli_binds *bind_blocks;     /* the newest first */
	kpnp_delivery_limits own_d;
	uint8_t word[KPNP_WORD_MAX];     /* the connect word, written at create */
	size_t word_n;
	bool word_omitted;               /* the latest kpnp_client_connect_word left the word out */
	kpnp_cli_state state;
	kpnp_conn_id cid;                /* the accepting answer's */
	kpnp_proto_ver version;
	kpnp_time_us now;
	kpnp_time_us answered;           /* the accepting answer; the first datagram is due five seconds after */
	bool got_dgram;                  /* a datagram was received on the connection */
	bool connected;                  /* the CONNECTED event is queued */
	kpnp_cmd_num cmd_sent;           /* 10: the newest movement command sent; a console command follows it */
	kpnp_time_us cmd_at;             /* 10: when the newest movement command was queued; valid once a command is sent */
	kpnp_dur_us cmd_gap;             /* the time between the two newest commands queued; 0: fewer than two */
	kpnp_time_us ack_end;            /* 8.3: when an acknowledgement waiting for a command INPUT is sent alone; valid when
	                                    ack_held */
	bool ack_held;
	size_t conn_budget;
	size_t s0_queue;                 /* stream 0's send queue: what the budget leaves */
	uint8_t *conn_block;             /* conn_budget bytes: conn_arena's one fixed block */
	kpnp_arena conn_arena;
	kpnp_arena level_arena;
	size_t level_budget;             /* level_arena's budget, which the session's snapshots take part of (each
	                                    connection's session is given it when it opens) */
	size_t values_budget;            /* the part of it kept for the table values (keep_table_values); 0: none kept */
	kpnp_endconn conn;
	kpnp_cli_event *ev;              /* KPNP_CLI_RING entries */
	kpnp_endring ring;               /* their counters; one entry held for the CLOSED event */
	kpnp_endevents store;            /* the bytes they carry, in the block */
	kpnp_wval *wire;                 /* KPNP_CLASS_MAX_FIELDS, in the block: a record read */
	kpnp_cli_input input;            /* 10: the binding of the level's input class */
	kpnp_cli_files files;            /* 12.2-12.4: the files */
	uint32_t close_cause;            /* the KPNP_CAUSE_* of this side's close when it is not delivery's; 0: delivery's */
	kpnp_cli_hellos hellos;          /* 13: the two HELLO bodies, kept for a recording */
	kpnp_cli_demo *demo;             /* 13: NULL: never recorded */
	kpnp_dur_us play_time;           /* a player's client: the demo time; 0 otherwise */
	bool player;                     /* inside a demo player: no peer, nothing polled */
	kpnp_endsum sum;                 /* ENDED: what the CLOSED event points to */
	uint64_t counts_none[KPNP_DIAG_LAST + 1u]; /* ENDED before the answer: the summary's counts */
};

/* ---- kpnp_client.c ---- */

/* 4.2, 4.5, 7.2: the connection of the accepting answer (cid, the version chosen): its delivery and its started
   session, whose HELLO is carried into stream 0 and which then takes the client's bindings; in the connection's
   arena, which holds them (KPNP_E_NOMEM is not expected). */
kpnp_result kpnp_cli_open(kpnp_client *c, kpnp_conn_id cid, kpnp_proto_ver chosen);

/* 4.2, 4.5, 7.2: as kpnp_cli_open, with the limits, extensions and versions of offer (the client's own, or those of
   a demo's record of kind 1). kpnp_cli_open is this with &c->offer. */
kpnp_result kpnp_cli_open_with(kpnp_client *c, kpnp_conn_id cid, kpnp_proto_ver chosen, const kpnp_cli_offer *offer);

/* ---- kpnp_client_bind.c ---- */

/* Gives back every bind block; for destroy, which uses the client no more. */
void kpnp_cli_binds_free(kpnp_client *c);

/* ---- kpnp_client_conn.c ---- */

/* The checks every non-const call with now makes after its arguments: KPNP_E_CLOSED once the attempt is over,
   KPNP_E_INVALID for a now earlier than the client's; then the client's now is now and what is due at it is found
   (kpnp_cli_expire). */
kpnp_result kpnp_cli_call_ok(kpnp_client *c, kpnp_time_us now);

/* KPNP_E_CLOSED for an ended or over attempt, else KPNP_OK. */
kpnp_result kpnp_cli_live(const kpnp_client *c);

/* 4.4: an accepted connection that has received no datagram five seconds after the answer ends (KPNP_CEV_CLOSED,
   KPNP_CAUSE_TIMEOUT, reason 0, no CLOSE), unless a close is under way; and 5.6: an end that is due is queued. */
void kpnp_cli_expire(kpnp_client *c);

/* kpnp/diag.h: hands the connection's waiting diagnostics to the ring as KPNP_CEV_DIAGNOSTIC events while it has
   room; then 5.6: queues KPNP_CEV_CLOSED for the connection once it has ended (kpnp_endpump_end_ready). */
void kpnp_cli_check_end(kpnp_client *c);

/* The pumps of kpnp_endpump.h with the client's sink, for a connection in KPNP; feed gives what
   kpnp_endpump_feed gives. */
void kpnp_cli_drain(kpnp_client *c);
kpnp_result kpnp_cli_feed(kpnp_client *c);

/* ---- kpnp_client_snap.c ---- */

/* 8.3: at a poll, before the pump's: an INPUT that only acknowledges the newest snapshot held, when it is above the
   one the newest INPUT queued named (kpnp_session_input_snap_told); at most one a poll. One the direct queue has no
   room for (KPNP_E_BUFFER) waits for a later poll. While commands flow it waits up to KPNP_CLI_ACK_HOLD_US for a
   command INPUT to name the snapshot (kpnp_cli_snap_wake gives when). For a connection in KPNP. */
void kpnp_cli_snap_poll(kpnp_client *c, kpnp_time_us now);

/* The time a held acknowledgement is sent alone, or kpnp_time_never() when none is held. */
kpnp_time_us kpnp_cli_snap_wake(const kpnp_client *c);

/* ---- kpnp_client_demo.c ---- */

/* 13: at the open, once the session has started: the client's own HELLO body kept. */
void kpnp_cli_demo_open(kpnp_client *c);

/* 13: the pump's tap, owner the client: the server's HELLO kept; while a recording runs, its records. Idempotent at
   the end of a datagram. */
void kpnp_cli_demo_tap(void *owner, const kpnp_delivery_msg *m, kpnp_result r, kpnp_time_us now);

/* 13: the connection ended (kpnp_cli_push_closed): a running recording ends with its record of kind 5. */
void kpnp_cli_demo_closed(kpnp_client *c);

/* Gives back a recording's block; for destroy. */
void kpnp_cli_demo_free(kpnp_client *c);

/* ---- kpnp_client_files.c ---- */

/* 12.2, 12.4: the session's file events (FILE_WANT .. FILE_FAILED) as the client's: the sink calls it for each. */
void kpnp_cli_files_event(kpnp_client *c, const kpnp_session_event *v);

/* 7.1: a LEVEL was read: what the endpoint held of the files of the level before is gone (the guard of
   kpnp_cli_files, lost_closed). */
void kpnp_cli_files_level(kpnp_client *c);

/* 12.4, 12.3: next_event gave ev: a KPNP_CEV_FILE_HTTP or KPNP_CEV_FILE_RESUME is recorded as the fetch the caller
   answers next. */
void kpnp_cli_files_given(kpnp_client *c, const kpnp_client_event *ev);

/* 12.2: after the pump has drained or fed the session: a needed entry the client has lost closes the connection
   (reason 5, KPNP_CAUSE_FILE), once. */
void kpnp_cli_files_after(kpnp_client *c);

/* 12.3, 12.4: at a poll, before the pump's: the next entry to fetch begins, and a FILEREQ due goes out when stream 0
   has room. */
void kpnp_cli_files_poll(kpnp_client *c, kpnp_time_us now);

/* ---- kpnp_client_events.c ---- */

/* The sink of the session's events: CONNECTED, PARAM, LEVEL (its texts copied into the entry; the events of a
   record of the level before dropped), CLASS, READY, TABLE, TABLE_SET, BASELINE, SNAPSHOT, EVENT and GAME_BYTES
   (their bytes copied into the store) and the file events (kpnp_cli_files_event) as the client's events. */
void kpnp_cli_sink(void *owner, const kpnp_session_event *v);

/* An event of kind whose bytes go into the store, given when it is taken: its entry, with the bytes copied in. NULL,
   with the event dropped and counted (events_dropped), when they do not fit (more than any message the client
   takes). */
kpnp_cli_event *kpnp_cli_push_bytes(kpnp_client *c, uint32_t kind, kpnp_span bytes);

/* Queues an event of kind; the entry, zeroed but for size and kind. The ring has room (kpnp_endring_room, or the
   entry held for the CLOSED event when ending). */
kpnp_cli_event *kpnp_cli_push(kpnp_client *c, uint32_t kind, bool ending);

/* Ends the connection with its one KPNP_CEV_CLOSED event as end gives it, its summary frozen first (zero
   counters and version 0 before the accepting answer). The attempt is ENDED. */
void kpnp_cli_push_closed(kpnp_client *c, const kpnp_endclose *end);

#endif /* KPNP_CLIENT_IMPL_H */
