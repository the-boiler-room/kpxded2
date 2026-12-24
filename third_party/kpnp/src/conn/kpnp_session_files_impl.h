/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The files area's struct, for its two source files (kpnp_session_files.c: the hooks and a client's side;
   kpnp_session_files_srv.c: a server's). Not for other components. */

#ifndef KPNP_SESSION_FILES_IMPL_H
#define KPNP_SESSION_FILES_IMPL_H

#include "conn/kpnp_session_files.h"
#include "conn/kpnp_session_impl.h"

struct kpnp_session_files {
	kpnp_files_table *table;       /* client: the level's entries, in level_arena; NULL before the first MANIFEST */
	const kpnp_files_table *given; /* server: the table of the level it runs, the endpoint's; NULL: none */
	kpnp_level_serial serial;      /* server: the level this connection was sent; none until then */
	kpnp_files_fetch fetch;        /* client: the one fetch */
	kpnp_files_send send;          /* server: the one send */
	uint32_t offered;              /* client: the entries given as FILE_WANT, the first in the table's order */
	uint32_t lost;                 /* client: the first lost entry that has KPNP_MANIFEST_NEEDED, plus one; 0: none */
};

_Static_assert(sizeof(struct kpnp_session_files) + _Alignof(struct kpnp_session_files) - 1u <=
	               KPNP_SESSION_FILES_NEED,
	"the files area within its need");

static inline struct kpnp_session_files *files_of(const kpnp_session *s)
{
	if (s == NULL) {
		return NULL;
	}
	if (s->srv != NULL) {
		return s->srv->files;
	}
	return s->cli != NULL ? s->cli->files : NULL;
}

/* Queues an event of kind for entry e of the level serial. */
static inline kpnp_session_event *ev_push(kpnp_session *s, kpnp_session_ev_kind kind, kpnp_level_serial serial,
	kpnp_entry_ix e)
{
	kpnp_session_event *ev = kpnp_session_event_push(s, kind);

	ev->serial = serial;
	ev->entry = e;
	return ev;
}

/* 12.3: a server's FILEREQ (kpnp_session_files_srv.c), judged against the table and serial of the connection. */
kpnp_result kpnp_session_files_rx_filereq(kpnp_session *s, kpnp_msg_type t, kpnp_span body);

#endif /* KPNP_SESSION_FILES_IMPL_H */
