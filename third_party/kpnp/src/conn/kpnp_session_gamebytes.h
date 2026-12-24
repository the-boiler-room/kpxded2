/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The gamebytes area of a session (kpnp_session_repl.h): LEGACY and GAMEDATA (9.2, 9.3), the game's own bytes.

   Server. kpnp_session_gamebytes_send takes one unit, the bytes the game module handed over in one send call. It
   tests the unit first (9.2, 9.3) and sends it as the send call asks: a reliable one on stream 0, an unreliable one
   direct (5.5), except before the client's ENTER (11.1). The units sent one way, up to the next kpnp_session_flush,
   are joined as the events area joins records (kpnp_session_events_unit): the units of one type in a row make one
   message, its body the level's serial and the units in the order of the calls, and a unit of the other type, or
   an event record, makes the body held go first. So the units sent in one way reach the client in the order of
   the calls (9.2, 9.3), and the bytes held until the flush are left out of every room figure.

   Client. A LEGACY or GAMEDATA of the current level gives one KPNP_SESEV_GAME_BYTES event, its record the body
   after the serial and its type the message's, from a cursor over the message: nothing is copied. The session
   cannot tell where one unit of a joined body ends (the host's protocol 32 reader does, 9.2), so the event carries
   the whole body. A body with no byte after the serial is valid and has no effect (9.2): it gives no event. */

#ifndef KPNP_SESSION_GAMEBYTES_H
#define KPNP_SESSION_GAMEBYTES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session.h"
#include "conn/kpnp_session_events.h"
#include "conn/kpnp_session_repl.h"

/* The bytes create takes on either side, alignment included. */
#define KPNP_SESSION_GAMEBYTES_NEED 96u

/* ---- the hooks (kpnp_session_repl.h) ---- */

size_t kpnp_session_gamebytes_need(const kpnp_params_config *cfg);
kpnp_result kpnp_session_gamebytes_create(kpnp_session *s);
void kpnp_session_gamebytes_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level);

/* A LEGACY or GAMEDATA of the current level, after its serial. */
kpnp_result kpnp_session_gamebytes_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

/* The KPNP_SESEV_GAME_BYTES event of the latest message: KPNP_OK, or KPNP_E_STATE when none waits. */
kpnp_result kpnp_session_gamebytes_next_event(kpnp_session *s, kpnp_session_event *out);

/* Whether an event waits. */
bool kpnp_session_gamebytes_waiting(const kpnp_session *s);

/* ---- the server's send ---- */

/* 9.2, 9.3, 9.4, 11.1: server: the unit u to the client, at now.
   *verdict, when verdict is not NULL, is set on every result to what the test below found (a KPNP_UNIT_* value of
   kpnp/codec/gamebytes.h): KPNP_UNIT_NEVER for a unit refused by it or never tested.
   In this order: the session's gate (kpnp_session_gate); KPNP_E_INVALID for a NULL u, a client, another type or
   invalid bytes. A unit of no byte is no unit (9.2): KPNP_OK, nothing sent.
   The test of the unit (9.2), on its first byte, and for GAMEDATA on the byte protocol 32 would have written first
   (9.3: the low eight bits of a first item of kind 1, 2 or 3; any other first item is a number 9.2 does not list).
   9 is KPNP_OK with KPNP_UNIT_CLOSE_FINISHED and 10 with KPNP_UNIT_CLOSE_RESTART, nothing sent, and the caller closes
   the connection with reason 0 or 6; a number 9.2 does not list is KPNP_E_INVALID with a KPNP_DIAG_UNIT_REFUSED
   action, the call taking its time. A GAMEDATA first item of kind 1 to 3 the reader refuses is KPNP_E_INVALID with
   nothing counted (9.3, REQ-GAMEDATA-008). Nothing past the first byte (for GAMEDATA, the first item) is read (9.2): a
   stuffed text is sent whatever it says.
   KPNP_E_STATE before READY of a level was sent. Before the client's ENTER of it a reliable unit goes on stream 0,
   behind READY, and an unreliable one is not sent: KPNP_OK with a KPNP_DIAG_NOT_ENTERED action.
   KPNP_E_LIMIT for a body (serial and unit) past the peer's max_message or the session's scratch. KPNP_E_BUFFER when
   u has no room for what the unit adds to the bytes held: stream 0 for a reliable unit and for an unreliable one
   going alone above u->direct_max (delivery moves that onto stream 0), else the direct queue (its free bytes only:
   a message of no group makes no part give way). Then the unit is joined as kpnp_session_events_unit says: held
   for the next kpnp_session_flush, which queues it as SEND_S0, or SEND_DIRECT dropped at the earliest u->expires of
   its body; a body that goes first, and a unit that goes alone, are the actions waiting. A refusal changes nothing
   but UNIT_REFUSED's and the close's. */
kpnp_result kpnp_session_gamebytes_send(kpnp_session *s, const kpnp_session_unit *u, kpnp_time_us now,
	uint32_t *verdict);

#endif /* KPNP_SESSION_GAMEBYTES_H */
