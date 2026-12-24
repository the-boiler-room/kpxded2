/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The files area of a session (kpnp_session_repl.h): MANIFEST, FILEREQ and FILEDATA (12.1-12.4) over the files
   component (sm/kpnp_files.h), which reads and writes their bodies. The area keeps the level's table (a client's
   own, in level_arena; a server's given by its endpoint), the connection's one transfer, and on a client the first
   entry with KPNP_MANIFEST_NEEDED it has lost. Its _rx takes the whole body, the serial included: a body that does
   not read is a protocol error whatever its serial (12.3).

   Client. The first MANIFEST of a level creates the table in level_arena, of the client's max_manifest; each
   MANIFEST adds its entries. A MANIFEST before the first LEVEL, or one the table refuses (malformed, past
   max_manifest, a path repeated), is a protocol error (KPNP_DIAG_MANIFEST_BAD); KPNP_E_NOMEM when level_arena cannot
   hold it, nothing of it kept. Each entry is offered once, in order, with a KPNP_SESEV_FILE_WANT event given from a
   cursor that holds no span into a message. The caller answers each (have, skip, fetch). Entries to fetch are
   fetched one at a time by kpnp_session_files_fetch_step: over HTTP with KPNP_SESEV_FILE_HTTP (url, the index of
   kpnp_params_http_url_at), a resumed in-band fetch first with KPNP_SESEV_FILE_RESUME for the held part, in-band
   with a FILEREQ on stream 0. A FILEDATA gives KPNP_SESEV_FILE_DATA (its data a span into the body), and the end of
   a fetch KPNP_SESEV_FILE_DONE or KPNP_SESEV_FILE_FAILED with its cause. An entry with KPNP_MANIFEST_NEEDED that
   ends SKIPPED or FAILED is lost (kpnp_session_files_lost): the endpoint closes with reason 5 (12.2).

   Server. The endpoint gives the table of the level it runs before each kpnp_session_send_level
   (kpnp_session_files_set_table) and drops it with the transfer when it begins another level
   (kpnp_session_files_drop). A FILEREQ is judged against that table and the serial this connection was sent the
   level with; until it is sent the running level the serial is none, and every FILEREQ is discarded (12.3).
   kpnp_session_files_send_step writes the refusal of a request, or asks the game for bytes with
   KPNP_SESEV_FILE_NEED; the game's bytes and its failure go on stream 1 as FILEDATA. Stream 1 carries nothing else
   and its window is fixed at HELLO, so its room does not fall between an ask and the game's answer.

   Rooms are the framed bytes (6.2) a stream of the endpoint takes now, the peer's window counted on stream 1. The
   area turns one into the body bytes of one message: the largest body whose framed size fits, no more than the
   peer's max_message and the session's scratch, and 0 when the room is below the frame's own head.

   Diagnostics. A FILEREQ or FILEDATA body that does not read, a FILEREQ of the running level for an entry not in the
   manifest or an offset past its size: a protocol error (KPNP_DIAG_FILEREQ_BAD, KPNP_DIAG_FILEDATA_BAD). A FILEREQ
   of another level: KPNP_DIAG_STALE_LEVEL. A FILEDATA the newest request does not lead the client to expect:
   KPNP_DIAG_FILEDATA_STALE, counted only.

   Gates. The client's answers and fetch calls take kpnp_session_gate_files: they pass while offers wait in the
   cursor; KPNP_E_BUFFER, nothing changed, while the event ring has fewer than KPNP_SESSION_FILES_EVENTS entries free
   (the caller takes events and calls again). Both steps take kpnp_session_gate. The server's send_bytes and
   send_fail take kpnp_session_gate_send: they write only the scratch and one action, and queue no event. set_table
   and drop are legal at any time and queue nothing. */

#ifndef KPNP_SESSION_FILES_H
#define KPNP_SESSION_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"
#include "sm/kpnp_files.h"

/* The bytes create takes on either side, alignment included. */
#define KPNP_SESSION_FILES_NEED 288u

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_files_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_files_create(kpnp_session *s);
void kpnp_session_files_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* MANIFEST (a client's), FILEREQ (a server's) and FILEDATA (a client's), whole bodies, once the frame rule has
   passed them. KPNP_OK when taken or discarded; KPNP_E_PROTOCOL with a PROTO_ERROR action; KPNP_E_NOMEM (MANIFEST)
   when level_arena cannot hold it. */
kpnp_result kpnp_session_files_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* The next KPNP_SESEV_FILE_WANT of the cursor: KPNP_OK, or KPNP_E_STATE when every entry taken has been offered. */
kpnp_result kpnp_session_files_next_event(kpnp_session *s, kpnp_session_event *out);

/* Whether an entry waits to be offered. */
bool kpnp_session_files_waiting(const kpnp_session *s);

/* ---- a client's ---- */

/* 12.1: entry e of the current level as its MANIFEST gave it. KPNP_E_INVALID: no table, e not below the count, or a
   server. */
kpnp_result kpnp_session_files_item(const kpnp_session *s, kpnp_entry_ix e, kpnp_manifest_item *out);

/* 12.1: client: the entries of the current level's manifest taken so far, each read with kpnp_session_files_item;
   0 with no table and on a server. */
size_t kpnp_session_files_count(const kpnp_session *s);

/* 12.2-12.5: the caller's answer to entry e of the level serial. In this order: the files gate; KPNP_E_INVALID for
   a server; KPNP_E_STATE for another serial than the current level's; then kpnp_files_have, _skip or _queue (urls:
   kpnp_params_http_url_count) and their results. An entry FAILED by the answer (cause PATH or NO_SOURCE) gives
   KPNP_SESEV_FILE_FAILED. A needed entry SKIPPED or FAILED is lost. */
kpnp_result kpnp_session_files_have(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now);
kpnp_result kpnp_session_files_skip(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now);
kpnp_result kpnp_session_files_fetch(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_file_off from,
	kpnp_time_us now);

/* 12.4, 12.5: bytes the caller fetched over HTTP, or the held part of a resume, after the files gate:
   kpnp_files_fetch_bytes and its results (KPNP_DISCARDED: that source is over). What follows is given as events:
   the next base URL (KPNP_SESEV_FILE_HTTP), or the end; an in-band request goes at the next step. */
kpnp_result kpnp_session_files_bytes(kpnp_session *s, const kpnp_files_piece *p, kpnp_time_us now);

/* 12.4: the caller's HTTP fetch of (serial, e) ended whole, or failed (or, answering FILE_RESUME, the held part
   cannot be read): kpnp_files_fetch_http_done, _http_fail and their results after the files gate; what follows as
   kpnp_session_files_bytes. */
kpnp_result kpnp_session_files_http_done(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now);
kpnp_result kpnp_session_files_http_fail(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, kpnp_time_us now);

/* 12.3, 12.4: client, after the gate: when no fetch is in progress the next entry to fetch begins (its event, or an
   end at once, the next after it while the call stays within KPNP_SESSION_FILES_EVENTS events), and a FILEREQ due
   is queued as SEND_S0 when room (stream 0) holds it, else it waits for a later step. KPNP_OK when something was
   done, KPNP_EMPTY when nothing was; KPNP_E_INVALID from a server. */
kpnp_result kpnp_session_files_fetch_step(kpnp_session *s, uint64_t room, kpnp_time_us now);

/* 12.2: whether an entry with KPNP_MANIFEST_NEEDED of the current level is lost, and *path the first such entry's
   (path may be NULL). False on a server, and once a LEVEL begins another level. */
bool kpnp_session_files_lost(const kpnp_session *s, kpnp_manifest_path *path);

/* ---- a server's ---- */

/* The table of the level the server runs (NULL: none), for the FILEREQs judged from the next level this connection
   is sent on. Legal at any time; changes no transfer. A client's call does nothing. */
void kpnp_session_files_set_table(kpnp_session *s, const kpnp_files_table *t);

/* 11.2, 12.3: the server begins another level: no table and no serial until the next is sent, and the transfer
   ended. Legal at any time. A client's call does nothing. */
void kpnp_session_files_drop(kpnp_session *s);

/* 12.3: server, after the gate: a refusal due is queued as SEND_S1 when room (stream 1) holds it; an active transfer
   asks the game (one KPNP_SESEV_FILE_NEED, max_bytes within room). KPNP_OK when something was done, KPNP_EMPTY when
   nothing was due or room held nothing; KPNP_E_INVALID from a client. */
kpnp_result kpnp_session_files_send_step(kpnp_session *s, uint64_t room, kpnp_time_us now);

/* 12.3: the game's bytes for the transfer, as one FILEDATA on stream 1 (one SEND_S1 action). The send gate's
   results; KPNP_E_INVALID for a NULL p or a client; then kpnp_files_send_bytes's (KPNP_E_STATE: not the transfer's
   next piece; KPNP_E_INVALID; KPNP_E_BUFFER: more than the ask allowed). */
kpnp_result kpnp_session_files_send_bytes(kpnp_session *s, const kpnp_files_piece *p, uint64_t room,
	kpnp_time_us now);

/* 12.3: the game cannot read (serial, e): a FILEDATA of status 1 on stream 1. The send gate's results, then
   kpnp_files_send_fail's (KPNP_E_BUFFER when room does not hold it: called again later). */
kpnp_result kpnp_session_files_send_fail(kpnp_session *s, kpnp_level_serial serial, kpnp_entry_ix e, uint64_t room,
	kpnp_time_us now);

#endif /* KPNP_SESSION_FILES_H */
