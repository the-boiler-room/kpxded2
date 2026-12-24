/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Level sign-on state machine (4.5, 7.1, 7.2, 11.1): the HELLO order on stream 0, LEVEL succession, the classes
   READY needs, and READY and ENTER ordering. Level 2.

   Sides. The server sends LEVEL and READY and receives ENTER; the client receives LEVEL and READY and sends ENTER.
   So on the server kpnp_signon_on_level and kpnp_signon_on_ready mean "sent" and kpnp_signon_on_enter "received";
   on the client the other way round. A received message that breaks a rule gives KPNP_E_PROTOCOL with *diag set
   (REQ-TERM-001). The caller checks the kpnp_signon_may_send_* gates before its own sends, so this side's own send
   is never a protocol error: one that breaks a rule gives KPNP_E_INVALID (a wrong serial or game directory) or
   KPNP_E_STATE (out of order, or READY without its classes), *diag naming the rule where one has a code. A call
   that does not return KPNP_OK or KPNP_DISCARDED changes nothing. */

#ifndef KPNP_SIGNON_H
#define KPNP_SIGNON_H

#include <stdbool.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/registry.h"
#include "kpnp/types.h"

/* 11.1: per-connection sign-on phase for the current level. */
typedef enum kpnp_signon_phase {
	KPNP_PHASE_INIT = 0,       /* before the HELLO exchange completes */
	KPNP_PHASE_CONNECTED = 1,  /* HELLO exchanged; no level yet (serial 0) */
	KPNP_PHASE_DECLARING = 2,  /* LEVEL seen or sent; awaiting READY */
	KPNP_PHASE_READY = 3,      /* READY seen or sent; awaiting ENTER */
	KPNP_PHASE_PLAYING = 4     /* ENTER seen or sent for the current serial */
} kpnp_signon_phase;

typedef struct kpnp_signon kpnp_signon;

/* 11.1: creates the sign-on state for side (KPNP_FROM_CLIENT or KPNP_FROM_SERVER, else KPNP_E_INVALID) inside
   arena a; KPNP_E_NOMEM, with nothing taken and *out NULL, when it does not fit. */
kpnp_result kpnp_signon_create(kpnp_arena *a, kpnp_reg_from side, kpnp_signon **out);

/* The bytes kpnp_signon_create takes from an arena, alignment included. */
size_t kpnp_signon_need(void);

/* 4.5: a message of type t received on stream 0. Before the peer's HELLO, any type but HELLO is KPNP_E_PROTOCOL
   with *diag KPNP_DIAG_HELLO_FIRST (REQ-HELLO-017); after it, HELLO is KPNP_E_PROTOCOL with *diag
   KPNP_DIAG_HELLO_SECOND (REQ-HELLO-019). */
kpnp_result kpnp_signon_rx_s0_check(const kpnp_signon *s, kpnp_msg_type t, uint32_t *diag);

/* 4.5, 11.1: the peer's HELLO arrived; a second one is kpnp_signon_rx_s0_check's KPNP_E_PROTOCOL,
   KPNP_DIAG_HELLO_SECOND (REQ-HELLO-019). Once both HELLOs are done the phase is CONNECTED. */
kpnp_result kpnp_signon_on_peer_hello(kpnp_signon *s, uint32_t *diag);

/* 4.5, 11.1: this side's HELLO was queued; KPNP_E_STATE the second time. */
kpnp_result kpnp_signon_on_own_hello(kpnp_signon *s);

/* 7.1, 11.1: a LEVEL was sent (server) or received (client). Its serial is one more than the current one, the
   first being 1 (KPNP_DIAG_LEVEL_SERIAL, REQ-LEVEL-007); its game directory that of every earlier LEVEL
   (KPNP_DIAG_LEVEL_GAMEDIR, REQ-LEVEL-014). KPNP_E_STATE before the HELLO exchange is done. On KPNP_OK the phase
   is DECLARING and the class counts start again. */
kpnp_result kpnp_signon_on_level(kpnp_signon *s, kpnp_level_serial serial, const kpnp_gamedir *game, uint32_t *diag);

/* 7.1: kpnp_signon_on_level's judgement of a LEVEL, with its results, and nothing changed. */
kpnp_result kpnp_signon_level_check(const kpnp_signon *s, kpnp_level_serial serial, const kpnp_gamedir *game,
	uint32_t *diag);

/* 7.2: a class of kind was declared for the current level; only kinds 2 and 4 are counted. */
void kpnp_signon_note_class(kpnp_signon *s, kpnp_class_kind kind);

/* 7.2, 11.1: a READY was sent (server) or received (client). Received, it gives KPNP_OK (the phase is READY),
   KPNP_DISCARDED with *diag KPNP_DIAG_STALE_SIGNON when its serial is not the current one, tested first
   (REQ-SIGNON-005), or when it repeats, or KPNP_E_PROTOCOL with *diag KPNP_DIAG_READY_CLASSES when the level has
   no kind 4 class or no kind 2 class (REQ-CLASS-018). No serial is current before the first LEVEL (6.5: no level
   has the serial zero), so a READY then is discarded, and a server's own is KPNP_E_INVALID. KPNP_E_STATE before
   the HELLO exchange is done. */
kpnp_result kpnp_signon_on_ready(kpnp_signon *s, kpnp_level_serial serial, uint32_t *diag);

/* 11.1: an ENTER was sent (client) or received (server). Received, it gives KPNP_OK (the phase is PLAYING),
   KPNP_DISCARDED with *diag KPNP_DIAG_STALE_SIGNON when its serial is not the current one (REQ-SIGNON-006) or
   when it repeats, or KPNP_E_PROTOCOL with *diag KPNP_DIAG_ENTER_EARLY when it comes before READY was sent
   (REQ-SIGNON-007). No serial is current before the first LEVEL, so an ENTER then is discarded, and a client's own
   is KPNP_E_INVALID. KPNP_E_STATE before the HELLO exchange is done. */
kpnp_result kpnp_signon_on_enter(kpnp_signon *s, kpnp_level_serial serial, uint32_t *diag);

/* 11.1, REQ-SIGNON-003: true iff READY of the current level has been read and serial is its serial. */
bool kpnp_signon_may_send_enter(const kpnp_signon *s, kpnp_level_serial serial);

/* 7.2, 11.1, REQ-CLASS-017, REQ-CLASS-018: whether a level that declares kind2 classes of kind 2 and kind4 of
   kind 4 may be READY: a class of kind 4 and at least one of kind 2. The one rule for the READY this side reads and
   for the level a server checks before it sends one (two classes of kind 4 are refused before, REQ-CLASS-009). */
bool kpnp_signon_classes_ready(uint64_t kind2, uint64_t kind4);

/* 4.5, REQ-HELLO-016: true once this side's HELLO was queued; nothing else goes on stream 0 before it. */
bool kpnp_signon_own_hello_sent(const kpnp_signon *s);

/* 11.1: the current phase. */
kpnp_signon_phase kpnp_signon_phase_of(const kpnp_signon *s);

/* 7.1: the current level serial (0 before any level). */
kpnp_level_serial kpnp_signon_serial(const kpnp_signon *s);

/* 7.1: number of levels seen on this connection. */
uint64_t kpnp_signon_levels_count(const kpnp_signon *s);

/* 13: a demo reader's sign-on: the first LEVEL's serial is taken as it stands, any but zero; later LEVELs follow
   7.1. KPNP_E_STATE once a LEVEL has been taken. */
kpnp_result kpnp_signon_set_reader(kpnp_signon *s);

#endif /* KPNP_SIGNON_H */
