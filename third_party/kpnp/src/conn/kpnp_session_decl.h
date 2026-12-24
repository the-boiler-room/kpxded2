/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The decl area of a session (kpnp_session_repl.h): the declarations of a level (7.2, 7.5, 7.6, 8.5) and the one
   home of its classes on either side. A client keeps what its CLASSDEF, TABLEDEF, TABLESET and BASELINE messages
   declare in the level's schema (sm/kpnp_schema.h), each class with the binding it is judged against, and builds
   the kpnp_rec_ctx and kpnp_table_env over it; a server is given both by its endpoint (kpnp_session_set_level_ctx)
   with the memory of the level (kpnp_session_level_block) and the numbers of the level batch
   (kpnp_session_decl_set_batch), sends the declarations made after READY (kpnp_session_decl_send), and answers
   which of them the client has acknowledged. Every other area reads classes through kpnp_session_decl_rec_ctx and
   kpnp_session_decl_tables. The area has two sources: kpnp_session_decl.c (the client's declarations and the
   seams) and kpnp_session_decl_tx.c (a server's numbers, its sends after READY and their acknowledgement). */

#ifndef KPNP_SESSION_DECL_H
#define KPNP_SESSION_DECL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"
#include "kpnp/codec/class.h"
#include "kpnp/codec/record.h"
#include "sm/kpnp_schema.h"

/* The bytes create takes on either side for the area's struct, alignment included. */
#define KPNP_SESSION_DECL_NEED 1024u
/* 7.6: the staging scratch a receiving side takes besides, alignment included, in which it reads the fields of a
   CLASSDEF before its class is compiled into level_arena, and a BASELINE's values, so that nothing of a message
   stays there; a client's (and a demo player's) only, never a server's. */
#define KPNP_SESSION_DECL_STAGE (KPNP_SCHEMA_STAGE + KPNP_SCHEMA_STAGE_ALIGN - 1u)

/* 7.2: the kind of a declared class; a kind this document does not define is KPNP_KIND_NONE, which no binding
   names and READY does not count. */
kpnp_class_kind kpnp_session_class_kind_of(const kpnp_classdef *d);

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_decl_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_decl_create(kpnp_session *s);
void kpnp_session_decl_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* A client's CLASSDEF (7.2), TABLEDEF, TABLESET (7.5) and BASELINE (8.5), whole bodies, each taken into the
   level's schema with a KPNP_SESEV_CLASS, _TABLE, _TABLE_SET or _BASELINE event (the record of the last three the
   body). One before the first LEVEL, one the schema refuses as a rule broken (KPNP_DIAG_CLASS_BAD, TABLE_BAD,
   BASELINE_BAD) and one past a limit the client stated (KPNP_DIAG_DECL_LIMIT, 7.6) are protocol errors;
   KPNP_E_NOMEM when level_arena cannot hold it (for a class of kind 3 a binding matches by kind and name, with the
   scratch row of its records, kpnp_session_decl_event_row), with nothing of it kept. */
kpnp_result kpnp_session_decl_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* ---- the seams ---- */

/* The classes of the current level (and through them the input class). A server's are those given by
   kpnp_session_set_level_ctx for it, NULL when none were given (a server area's call then refuses with
   KPNP_E_STATE); a client's are its own, over the classes it has read, before its first LEVEL too. */
const kpnp_rec_ctx *kpnp_session_decl_rec_ctx(const kpnp_session *s);

/* The tables of the current level, as kpnp_session_decl_rec_ctx; a client's are those it has read. */
const kpnp_table_env *kpnp_session_decl_tables(const kpnp_session *s);

/* Client: the binding of class id of the current level, and the size of its rows in *row_size (which may be NULL):
   what turns a record of the class into the caller's row. NULL, and 0, for a class with no binding or not
   declared, and on a server. */
const kpnp_binding *kpnp_session_decl_binding(const kpnp_session *s, kpnp_class_id id, size_t *row_size);

/* 7.2, 7.5, 8.5: client: the current level's schema, as its declarations made it; NULL before the level's first
   declaration and on a server. Valid until the next LEVEL. */
const kpnp_schema *kpnp_session_decl_schema(const kpnp_session *s);

/* 7.5, 13: client: the schema of each level from the next declaration on keeps the bytes of the table values too
   (kpnp_schema_keep_values), so that a recording started in a level can write them; the endpoint calls it when
   the connection opens, and its level arena counts the room the values take (kpnp_schema_values_need). A server's
   call does nothing. */
void kpnp_session_decl_keep_values(kpnp_session *s);

/* Client: the scratch row in which the record of an EVENT is made into the caller's row (9.1), in level_arena: as
   large as the rows of the largest class of kind 3 of the current level that a binding matches by kind and name,
   taken with that class's CLASSDEF (kpnp_session_decl_rx), so that a record never needs memory when it is given.
   No bytes (NULL, 0) before such a class, and on a server. */
kpnp_mspan kpnp_session_decl_event_row(const kpnp_session *s);

/* Server: the block given for the current level (kpnp_session_level_block), or NULL when none was (a server
   area's call that needs it then refuses with KPNP_E_STATE); a client's NULL. */
kpnp_arena *kpnp_session_decl_block(const kpnp_session *s);

/* Server: the bytes of the level batch just taken end on stream 0 at end; its declarations are those
   kpnp_session_decl_set_batch numbered (none when it was not called). */
void kpnp_session_decl_on_batch(kpnp_session *s, kpnp_stream_off end);

/* Server: the declarations of the level about to be sent (kpnp_session_send_level) are numbered 1 to batch_max,
   the numbers of the server's whole level (above 0): taken with the level, as kpnp_session_set_level_ctx's. The
   numbers of the declarations sent after READY follow them (kpnp_session_decl_send). KPNP_E_INVALID for a NULL
   session, a client's and a batch_max of 0. */
kpnp_result kpnp_session_decl_set_batch(kpnp_session *s, uint32_t batch_max);

/* Server: the declarations of the current level the client has acknowledged: those numbered 1 to the result; 0
   until stream 0 is acknowledged to the end of the level batch, and on a client. Past the batch it is the highest
   number sent after READY whose bytes stream 0 has acknowledged. The offsets of those not yet acknowledged are kept
   in a ring of KPNP_SESSION_DECL_RING; a full ring gives its newest entry the newest number and offset, so that one
   number is answered late, never early. */
uint32_t kpnp_session_decl_acked(const kpnp_session *s);

/* ---- a server's declarations after READY (7.2, 7.5, 8.5) ---- */

#define KPNP_SESSION_DECL_RING 16u

/* One declaration of the current level for a client that has the level: a class, an entry set or a baseline, with
   its number (above the batch's and every number sent before) and the room stream 0 has now (the endpoint's
   figure, which leaves held bytes out). */
typedef struct kpnp_session_decl_out {
	kpnp_msg_type type;             /* KPNP_MSG_CLASSDEF, KPNP_MSG_TABLESET or KPNP_MSG_BASELINE */
	const kpnp_class *cls;          /* CLASSDEF: the class; BASELINE: the entity's class */
	const kpnp_tableset *value;     /* TABLESET */
	kpnp_entity entity;             /* BASELINE */
	const kpnp_wval *row;           /* BASELINE: the values, a row of cls */
	uint32_t number;
	uint64_t room;                  /* stream 0's bytes, framed (6.2) */
} kpnp_session_decl_out;

/* Writes d's body into the scratch and queues it on stream 0 (one SEND_S0 action to drain), noting its number with
   the offset where its bytes end (kpnp_session_decl_acked). The send gate's results (kpnp_session_gate_send);
   KPNP_E_INVALID for a NULL d, a type of another message, a missing member or a number not above the last;
   KPNP_E_STATE before the level's batch is written, or with no level block; KPNP_E_LIMIT for a body above the
   client's max_message (7.6: the connection cannot take it); KPNP_E_NOMEM for a body the scratch cannot hold, or a
   ring the level block cannot; KPNP_E_BUFFER when room is short. Nothing is queued and nothing noted on a refusal. */
kpnp_result kpnp_session_decl_send(kpnp_session *s, const kpnp_session_decl_out *d, kpnp_time_us now);

/* ---- the send side's own struct (kpnp_session_decl_tx.c), for kpnp_session_decl.c ---- */

struct kpnp_session_decl_tx;

/* The bytes the send side's struct takes in conn_arena, alignment included, within KPNP_SESSION_DECL_NEED. */
#define KPNP_SESSION_DECL_TX_BYTES 128u

/* A server's send side, from conn_arena, at the area's create. */
kpnp_result kpnp_session_decl_tx_create(kpnp_session *s, struct kpnp_session_decl_tx **out);

/* The send side of s, a server's session; NULL on a client (kpnp_session_decl.c). */
struct kpnp_session_decl_tx *kpnp_session_decl_tx_of(const kpnp_session *s);

/* A level begins: the numbers given for it taken, nothing sent after READY, the ring forgotten with the level block
   before; the batch is not acknowledged until stream 0 passes end, as kpnp_session_decl_on_batch then sets it. */
void kpnp_session_decl_tx_on_level(struct kpnp_session_decl_tx *tx, kpnp_stream_off end);

#endif /* KPNP_SESSION_DECL_H */
