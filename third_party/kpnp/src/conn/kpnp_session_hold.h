/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A server's hold queue (10): the COMMAND, USERINFO and CEVENT messages it may not act on at once, in stream 0's
   order, each held until the command its "after" names is applied or its wait of one second is over
   (REQ-INPUT-008), and the COMMAND rate (REQ-INPUT-007). Its struct is kpnp_session_hold.c's; the session holds a
   pointer to it, NULL on a client. A held message's text is a span into one ring of bytes the queue owns; a held
   CEVENT's text is the records of it that passed its class's allowance (9.5), released through the events area's
   cursor (kpnp_session_events.h), one event a record, and nothing behind it is released until that cursor ends. */

#ifndef KPNP_SESSION_HOLD_H
#define KPNP_SESSION_HOLD_H

#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session.h"

/* The longest text a held message carries: > KPNP_COMMAND_TEXT_MAX and KPNP_USERINFO_MAX, and the most bytes of a
   CEVENT's records that are held (a larger one is given at once, kpnp_session_hold_cevent_now). */
#define KPNP_SESSION_HOLD_TEXT 1024u
/* The slots: one more than the messages held, so the slot a release frees is reused only by a later call. */
#define KPNP_SESSION_HOLD_SLOTS (KPNP_SESSION_HOLD + 1u)
/* The bytes the held texts share: when a text is admitted, at most KPNP_SESSION_HOLD older texts must stay (those
   held, and the one a full queue let go in this call), and the room at the ring's end a text does not fit in is
   less than one text (see kpnp_session_hold.c). */
#define KPNP_SESSION_HOLD_BYTES ((KPNP_SESSION_HOLD + 2u) * KPNP_SESSION_HOLD_TEXT)

/* The bytes create takes from conn_arena for cfg's side, alignment included: the queue on a server, 0 on a
   client. */
size_t kpnp_session_hold_need(const kpnp_params_config *cfg);

/* A server's queue, empty, taken from conn_arena within its need; nothing on a client. */
kpnp_result kpnp_session_hold_create(kpnp_session *s);

/* A server's COMMAND and USERINFO, whole bodies. */
kpnp_result kpnp_session_rx_command(kpnp_session *s, kpnp_msg_type t, kpnp_span body);
kpnp_result kpnp_session_rx_userinfo(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* 9.5, 10: server: count records of a CEVENT, records (at most KPNP_SESSION_HOLD_TEXT bytes, read whole and
   judged by the events area), joins the end of the queue as a COMMAND does, copied, after "after". A full queue
   lets its head go early, so nothing is dropped. */
void kpnp_session_hold_cevent(kpnp_session *s, kpnp_cmd_num after, kpnp_span records, uint32_t count);

/* 9.5, 10: server: a CEVENT whose records are larger than a held text: every message held goes first, in order,
   and then it, at once (a server stops waiting after a time of its own choosing), so that stream 0's order holds.
   records stays in the message kpnp_session_recv was given, uncopied, which lives until no event waits; count of
   them are given, as the events area's counts say. */
void kpnp_session_hold_cevent_now(kpnp_session *s, kpnp_cmd_num after, kpnp_span records, uint32_t count);

/* 7.1: server: a level begins: the CEVENTs held of the level before are dropped untaken (their classes are the
   level before's). None is being given then (the session's gate). */
void kpnp_session_hold_level(kpnp_session *s);

/* 10, REQ-INPUT-008: releases, in order, the held messages whose wait is over at the session's now, or whose
   command is applied, each as an event; a CEVENT as the events area's cursor, after which nothing more is
   released until that cursor ends (the events area calls this again then). */
void kpnp_session_hold_release(kpnp_session *s);

/* 10: server: the newest command applied is now applied (a lower one than before changes nothing), and the held
   messages waiting for it are released. For an area inside a call that has passed the session's gate (the input
   area, as it gives a command's event); kpnp_session_note_applied is the endpoint's. Nothing on a client. */
void kpnp_session_hold_applied(kpnp_session *s, kpnp_cmd_num applied);

#endif /* KPNP_SESSION_HOLD_H */
