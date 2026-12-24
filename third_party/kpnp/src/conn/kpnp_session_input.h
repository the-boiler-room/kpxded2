/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The input area of a session (kpnp_session_repl.h): INPUT (10) and the snapshots it acknowledges (8.3).

   Server. An INPUT of the current level is read whole and checked against the level's input class before anything
   of it is used; a fault is a protocol error (KPNP_DIAG_INPUT_BAD), a command on a level whose classes have no
   input class among them too, and so is a "snap" above the newest snapshot
   sent (KPNP_DIAG_ACK_AHEAD). The newest INPUT is the one of the newest datagram, and of two in one datagram the
   later (8.3); only its "snap" is the acknowledged snapshot, and an older one's "snap" is ignored and counted
   (KPNP_DIAG_INPUT_OLD). Once the client's ENTER of the level is read, each command numbered above the newest given
   so far is given as one KPNP_SESEV_INPUT event, oldest first, from a cursor over the message: its record starts
   from zero, so that it can be read alone, and lives in the area until the next kpnp_session_next_event. Giving a
   command applies it (10, REQ-INPUT-003): the held COMMAND messages that waited for it go after it
   (kpnp_session_hold_applied). The commands of an INPUT before the ENTER are ignored; the held messages waiting
   for a command below the first it carries (newest - count or an earlier one) go, since the client created it
   before and will not send it again, while those it carries may still come after the ENTER and be applied.
   What the commands need, a row of the input class and the room for one record, is taken from the level's block
   (kpnp_session_decl_block) at the first INPUT of the level that carries a command.

   Client. kpnp_session_input_command numbers each command from 1 across levels and sends it in an INPUT with the
   two before it when they fit (REQ-INPUT-002), before the level's ENTER with a count of zero (REQ-INPUT-014);
   kpnp_session_input_ack sends one that only acknowledges. Every INPUT's "snap" is the newest snapshot held
   complete (kpnp_session_snap_rx_newest). The commands of the level are kept in level_arena, taken at the first
   after ENTER. */

#ifndef KPNP_SESSION_INPUT_H
#define KPNP_SESSION_INPUT_H

#include <stdbool.h>
#include <stddef.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_repl.h"

/* The bytes create takes on either side, alignment included. */
#define KPNP_SESSION_INPUT_NEED 448u

/* 10: an INPUT still unsent this long after it was queued is dropped: the commands it carries go again in the next
   two, and its acknowledgement in the next. */
#define KPNP_SESSION_INPUT_LIFE_US UINT64_C(250000)

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_input_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_input_create(kpnp_session *s);
void kpnp_session_input_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* A server's INPUT of the current level, after its serial: KPNP_OK, or KPNP_E_PROTOCOL as above. For an INPUT that
   carries a command: KPNP_E_STATE when the level was taken without its classes or its block (the caller's fault,
   not the peer's), KPNP_E_NOMEM when the
   block cannot hold what the commands need; the message is then not taken. */
kpnp_result kpnp_session_input_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* The next KPNP_SESEV_INPUT event from the cursor over the latest INPUT: KPNP_OK, or KPNP_E_STATE when none
   waits. */
kpnp_result kpnp_session_input_next_event(kpnp_session *s, kpnp_session_event *out);

/* Whether the cursor has an event waiting. */
bool kpnp_session_input_waiting(const kpnp_session *s);

/* ---- a client's commands ---- */

/* 10: client: a movement command, row being its values (field_count entries of the current level's input class),
   sent in an INPUT as a SEND_DIRECT action; *num the number it was given. The body takes at most room->direct_max
   bytes and its queue entry (room->entry plus the body) at most room->room. KPNP_E_STATE before the first LEVEL is
   read or for a level with no input class; KPNP_E_INVALID from a server; KPNP_E_BUFFER when the queue has no room
   for it; KPNP_E_LIMIT when one command does not fit room->direct_max; KPNP_E_RANGE when the numbers have run out
   or a value does not pack; KPNP_E_NOMEM when level_arena cannot hold the commands kept. Nothing changes on a
   refusal; *num is written only on KPNP_OK. The common gate of kpnp_session_gate comes first; a NULL row, room or
   num is KPNP_E_INVALID. */
kpnp_result kpnp_session_input_command(kpnp_session *s, const kpnp_wval *row, const kpnp_session_send_room *room,
	kpnp_time_us now, kpnp_cmd_num *num);

/* 8.3: client: an INPUT that only acknowledges the newest snapshot held complete, sent as a SEND_DIRECT action;
   it creates no command ("newest" is the newest created). For a client that holds a new snapshot and has no
   command to send. The refusals of kpnp_session_input_command but those of the input class and the ring; a NULL
   room is KPNP_E_INVALID. */
kpnp_result kpnp_session_input_ack(kpnp_session *s, const kpnp_session_send_room *room, kpnp_time_us now);

/* ---- the seams ---- */

/* Server: the datagram of the newest INPUT taken (8.3), into *dgram: when kpnp_session_note_datagram was never
   called, a number the session gives each INPUT in the order taken; once it is called, the numbers given before
   no longer count and the next INPUT is the newest. false before the first. */
bool kpnp_session_input_newest(const kpnp_session *s, kpnp_seq *dgram);

/* Server: the newest snapshot of the current level the client has acknowledged complete, for the snapshots sent:
   the "snap" of the newest INPUT, false while that is 0 (8.3: send with no base) or before the first. */
bool kpnp_session_input_acked(const kpnp_session *s, kpnp_snap_num *out);

/* Server: the newest command given in a KPNP_SESEV_INPUT event, against which an event's "predicted" is judged;
   false for none. */
bool kpnp_session_input_given(const kpnp_session *s, kpnp_cmd_num *out);

/* Client: the "snap" of the newest INPUT queued on the current level (8.3), a command's or an acknowledgement's: the
   newest snapshot held complete when it was queued. false when no INPUT of the level has named a snapshot, and on a
   server. A client acknowledges a newer snapshot held (kpnp_session_input_ack) when this is below it. */
bool kpnp_session_input_snap_told(const kpnp_session *s, kpnp_snap_num *out);

/* Client: the newest snapshot held complete when the newest INPUT of the current level was queued, whether that
   INPUT named it or, while a snapshot with no base is wanted (kpnp_session_snap_rx_want_nobase), none. false when
   none was held then, and on a server. */
bool kpnp_session_input_snap_seen(const kpnp_session *s, kpnp_snap_num *out);

/* Server: snapshot n has been sent (8.3): an INPUT may name it, and a "snap" above the newest so noted is a protocol
   error. A lower n than before changes nothing. For the snapshot area, as it sends. */
void kpnp_session_input_note_sent(kpnp_session *s, kpnp_snap_num n);

#endif /* KPNP_SESSION_INPUT_H */
