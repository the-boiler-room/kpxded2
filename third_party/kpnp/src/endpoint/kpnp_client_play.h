/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What a demo player calls of the client (13): the client inside the player, kept in kpnp_client.c and
   kpnp_client_play.c. The player is the demo component and reaches the client only through this header. */

#ifndef KPNP_CLIENT_PLAY_H
#define KPNP_CLIENT_PLAY_H

#include <stdbool.h>
#include <stdint.h>

#include "conn/kpnp_delivery.h"
#include "kpnp/kpnp.h"

/* The player's datagram numbers: the server's HELLO has this one, and each later record one more than the one
   before, as the datagrams of a connection that began in the second wrap are numbered (5.3). */
#define KPNP_CLI_PLAY_SEQ_HELLO UINT64_C(65536)

/* The longest stream 0 message a player plays when its configuration's max_message is 0: the larger of the table
   and manifest bytes its limits allow, within these; and the most a non-zero max_message may be. */
#define KPNP_CLI_PLAY_MESSAGE_FLOOR UINT64_C(65536)
#define KPNP_CLI_PLAY_MESSAGE_CEIL UINT64_C(16777216)

/* 13: the longest stream 0 message the player of cfg plays (cfg->max_message, or the default above): what a record
   of kind 1 may state as its "max_message", what the player's buffer and its client's event store are sized by. A
   configuration that passed its checks gives a figure within KPNP_MAX_MESSAGE_MIN and KPNP_CLI_PLAY_MESSAGE_CEIL. In
   kpnp_client.c. */
size_t kpnp_cli_player_message(const kpnp_demo_player_config *cfg);

/* 13: the client inside a demo player, from the player's configuration (checked by the caller): no random port,
   player set, state NEW, its event store sized by kpnp_cli_player_message. On failure *out is NULL and nothing is
   held. In kpnp_client.c. */
kpnp_result kpnp_cli_player_create(const kpnp_demo_player_config *cfg, kpnp_client **out);

/* 13, 4.5: the records of kind 2 and 1 at the recording's time now: the server's body names the version; the
   connection opens with the limits and extensions of the client's body; the server's body is given
   (KPNP_CEV_CONNECTED), and *max_message is the client body's "max_message". KPNP_E_LIMIT: a limit of the client's
   body above the player's own (its "max_message" above kpnp_cli_player_message); KPNP_E_PROTOCOL: a body the client
   refuses (play ends); an extension the library lacks ends play (cause DEMO). */
kpnp_result kpnp_cli_play_hello(kpnp_client *c, kpnp_span client_hello, kpnp_span server_hello, kpnp_time_us now,
	uint64_t *max_message);

/* 13, 6.5: one message of a record (place S0 for kind 3, D for kind 4, seq the player's) by the rules of 6.3 and
   6.5: a CLOSE ends play as a peer's close; any other through kpnp_endpump_give. kpnp_session_recv's result, or
   KPNP_E_CLOSED once play has ended. KPNP_E_PROTOCOL ends play. */
kpnp_result kpnp_cli_play_msg(kpnp_client *c, const kpnp_delivery_msg *m, kpnp_time_us now);

/* 13: play ended without a message to blame: the one KPNP_CEV_CLOSED. Cause KPNP_CAUSE_DEMO, reason 0 and by_peer 0
   for diag 0 (kind 5), KPNP_DIAG_DEMO_CUT, _BROKEN, _EXT or _LIMIT; cause KPNP_CAUSE_PROTOCOL, reason 1, for a diag
   the table calls a protocol error (KPNP_DIAG_DEMO_REFUSED, _DGRAM, the framing codes). Once; nothing after a close
   already queued, the one the client's own end check pushes included. */
void kpnp_cli_play_end(kpnp_client *c, uint32_t diag, kpnp_time_us now);

/* Whether the client can take the events of one more message: a step's entries in its ring, no backlog, and no
   KPNP_CEV_SNAPSHOT event, nor KPNP_CEV_EVENT of a record, waiting untaken. */
bool kpnp_cli_play_room(const kpnp_client *c);

#endif /* KPNP_CLIENT_PLAY_H */
