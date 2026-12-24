/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The replication half of a session (7, 8, 9, 10): one struct a side, each a set of opaque areas. A server's
   session holds struct kpnp_session_srv, a client's struct kpnp_session_cli, and the other is NULL. Each area's
   struct is defined by its own source file, which alone reads it:

     area       file                         server  client  what it keeps
     input      kpnp_session_input.c         yes     yes     INPUT (10): the order of datagrams, the commands
     decl       kpnp_session_decl.c          yes     yes     the declarations of a level (7): classes, tables
     snap_tx    kpnp_session_snap_tx.c       yes     -       SNAP sent (8)
     snap_rx    kpnp_session_snap_rx.c       -       yes     SNAP read (8)
     events     kpnp_session_events.c        yes     yes     EVENT and CEVENT (9.1, 9.5)
     gamebytes  kpnp_session_gamebytes.c     yes     yes     LEGACY and GAMEDATA (9.2, 9.3)
     files      kpnp_session_files.c         yes     yes     MANIFEST, FILEREQ, FILEDATA (12): the table, the transfer
                kpnp_session_files_srv.c     yes     -       its server's side: FILEREQ read, FILEDATA sent (12.3)

   Every area exports the same hooks, which the session core calls and nothing else does:
     kpnp_session_<area>_need(cfg)     the most bytes its create takes from conn_arena for cfg's side, a constant
                                       of its header (0 for a side it is not on);
     kpnp_session_<area>_create(s)     from kpnp_session_create, after the session's own parts: takes its struct
                                       from conn_arena, within its need;
     kpnp_session_<area>_on_level(s, serial, level)
                                       when a level begins: a client's LEVEL read, after level_arena is reset (level
                                       is level_arena); a server's level taken by kpnp_session_send_level (level is
                                       the block kpnp_session_level_block gave for it, or NULL). The area drops every
                                       pointer it kept into the level before's block or level_arena. It cannot fail:
                                       an area takes nothing there that might not fit, and takes what might not fit
                                       when it reads the message that needs it;
     kpnp_session_<area>_rx(s, t, b)   from the receive dispatch for the types it reads, once the frame rule and,
                                       for a level-prefixed type, the serial have passed (b is then what follows
                                       the serial).
   snap_tx reads no message and has no _rx. The files area's _rx takes the whole body, its serial included (12.3).

   A server area whose call needs the level's classes (kpnp_session_decl_rec_ctx) or block, and finds none given
   for the level, refuses at that call with KPNP_E_STATE.

   Bodies and cursors. An area that gives the events of a message from a cursor (input, events, gamebytes) keeps
   spans into the body kpnp_session_recv was given, which stays valid and unchanged until no event waits; each
   event's spans last until the next kpnp_session_next_event. What an event gives beyond kpnp_session_event comes
   through calls of the area's header, valid as long. The files area's cursor (FILE_WANT) holds no span into a
   message; a client's file calls pass while it waits (kpnp_session_gate_files).

   Applied commands. The input area gives a command's event inside kpnp_session_next_event, where the endpoint's
   kpnp_session_note_applied would be refused (the session's gate): it raises the applied command and releases what
   waited for it with kpnp_session_hold_applied (kpnp_session_hold.h). An area reaches its own struct through s->srv or s->cli, and another
   area only through the calls that area's header declares. Every area reads classes through the decl area's
   kpnp_rec_ctx and kpnp_table_env (kpnp_session_decl.h), on both sides. */

#ifndef KPNP_SESSION_REPL_H
#define KPNP_SESSION_REPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/types.h"
#include "sm/kpnp_params.h"

struct kpnp_session_input;
struct kpnp_session_decl;
struct kpnp_session_snap_tx;
struct kpnp_session_snap_rx;
struct kpnp_session_events;
struct kpnp_session_gamebytes;
struct kpnp_session_files;

/* A server's replication half. */
struct kpnp_session_srv {
	struct kpnp_session_input *input;
	struct kpnp_session_decl *decl;
	struct kpnp_session_snap_tx *snap_tx;
	struct kpnp_session_events *events;
	struct kpnp_session_gamebytes *gamebytes;
	struct kpnp_session_files *files;
};

/* A client's replication half. */
struct kpnp_session_cli {
	struct kpnp_session_input *input;
	struct kpnp_session_decl *decl;
	struct kpnp_session_snap_rx *snap_rx;
	struct kpnp_session_events *events;
	struct kpnp_session_gamebytes *gamebytes;
	struct kpnp_session_files *files;
};

/* What the endpoint's delivery allows the direct messages an area sends now (a snapshot's parts, an INPUT). The three figures are in different units, and none
   of them is body bytes; the two per-part costs turn a part's body into each:
     a part's datagram bytes = header + its framed size (type, length and body, 6.2), each part its own datagram;
     a part's queue bytes    = entry + its body length. */
typedef struct kpnp_session_send_room {
	uint64_t credit;     /* datagram bytes the rate allows now. It does not count what is already queued (direct
	                        messages and stream 0), which goes out of the same credit first */
	uint64_t room;       /* queue bytes the direct queue takes now */
	size_t direct_max;   /* body bytes: the largest body one direct message carries at the peer's mtu */
	size_t header;       /* datagram bytes of the header, per part */
	size_t entry;        /* queue bytes for each queued message beside its body */
} kpnp_session_send_room;

/* The bytes kpnp_session_create takes for the replication half of cfg's side, alignment included: its struct and
   every area's need; SIZE_MAX for NULL. */
size_t kpnp_session_repl_need(const kpnp_params_config *cfg);

#endif /* KPNP_SESSION_REPL_H */
