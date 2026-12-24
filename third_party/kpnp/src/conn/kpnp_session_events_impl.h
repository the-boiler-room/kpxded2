/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The events area's struct and what its two source files share: kpnp_session_events.c (the hooks, the level's
   memory, the EVENT and CEVENT read and the cursor) and kpnp_session_events_tx.c (a server's events and units
   joined and flushed, a client's events sent). */

#ifndef KPNP_SESSION_EVENTS_IMPL_H
#define KPNP_SESSION_EVENTS_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_session_events.h"
#include "sm/kpnp_events.h"

/* A server's two ways: stream 0, and direct. */
#define KPNP_SESSION_WAY_S0 0u
#define KPNP_SESSION_WAY_DIRECT 1u
#define KPNP_SESSION_WAYS 2u

/* A class of the current level the area keeps state for: a server's allowance, and how many records of a CEVENT
   given at once it still gives; a client's window. In the level's memory. */
typedef struct kpnp_session_ev_class {
	struct kpnp_session_ev_class *next;
	kpnp_class_id id;
	uint32_t pass;
	uint64_t rate;
	kpnp_events_allowance allowance;
	kpnp_events_window window;
} kpnp_session_ev_class;

struct kpnp_session_events {
	kpnp_session_ev_class *classes;              /* level memory */
	kpnp_wval *row;                              /* level memory: KPNP_CLASS_MAX_FIELDS values a record is read into */
	kpnp_events_body body[KPNP_SESSION_WAYS];    /* server: the bodies being joined, their buffers in level memory */
	kpnp_msg_type type[KPNP_SESSION_WAYS];       /* server: each body's type: EVENT, LEGACY or GAMEDATA */
	size_t entry;                                /* server: the queue bytes of a direct message beside its body */
	bool cursor_on;                              /* records wait in cur */
	bool at_once;                                /* server: a CEVENT given at once: each class's pass says how many */
	uint32_t left;                               /* the records the cursor still gives */
	kpnp_cmd_num after;                          /* server: the CEVENT's "after" */
	kpnp_events_cursor cur;
	bool has_info;                               /* client: info is the latest KPNP_SESEV_EVENT event's */
	kpnp_session_event_info info;
};

/* The area of s's side. */
struct kpnp_session_events *kpnp_session_events_of(const kpnp_session *s);

/* The state of class cls (numbered id, of kind 5), made at its first need of the level: the allowance full, the
   window empty. KPNP_E_STATE when the level has no memory or no such class; KPNP_E_NOMEM when its memory cannot
   hold it. */
kpnp_result kpnp_session_events_class(const kpnp_session *s, struct kpnp_session_events *ev, const kpnp_class *cls,
	kpnp_class_id id, kpnp_session_ev_class **out);

/* The class numbered id of the current level when it is of kind, else NULL. */
const kpnp_class *kpnp_session_events_kind(const kpnp_rec_ctx *ctx, kpnp_class_id id, uint64_t kind);

#endif /* KPNP_SESSION_EVENTS_IMPL_H */
