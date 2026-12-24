/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What both endpoints give of one connection besides its events (kpnp_endpump.h, kpnp/diag.h): the statistics a
   pull gives, the diagnostic events taken from delivery's queue, how the end reads publicly, and the summary that
   the ending event points to, frozen when that event is queued. */

#include <string.h>

#include "base/kpnp_diag.h"
#include "endpoint/kpnp_endpump.h"

/* The counts of a connection that never opened: none, or the one pending time-out that ended it. A client ended
   before its answer has nothing counted (its five seconds run from the answer, when it has a delivery). */
static const uint64_t counts_zero[KPNP_DIAG_LAST + 1u] = {0u};
static const uint64_t counts_pending[KPNP_DIAG_LAST + 1u] = {[KPNP_DIAG_PENDING_TIMEOUT] = 1u};

/* ---- statistics ---- */

/* The live statistics at the library's own size: delivery's, the session's overlay, the events the endpoint
   dropped, opened as given. */
static void live(const kpnp_endconn *c, kpnp_time_us opened, kpnp_conn_stats *src)
{
	memset(src, 0, sizeof *src);
	src->size = (uint32_t)sizeof *src;
	(void)kpnp_delivery_stats(c->d, src); /* the library's own size: never refused */
	kpnp_session_fill_stats(c->sess, src);
	src->events_dropped = c->events_dropped;
	src->opened = opened;
	src->age = kpnp_time_since(kpnp_delivery_now(c->d), opened);
}

kpnp_result kpnp_endpump_stats(const kpnp_endconn *c, kpnp_time_us opened, kpnp_conn_stats *out)
{
	kpnp_conn_stats src;

	live(c, opened, &src);
	return kpnp_stats_fill(out, &src, sizeof src, sizeof src);
}

kpnp_result kpnp_endpump_stats_none(kpnp_time_us opened, kpnp_time_us now, kpnp_conn_stats *out)
{
	kpnp_conn_stats src;

	memset(&src, 0, sizeof src);
	src.size = (uint32_t)sizeof src;
	src.opened = opened;
	src.age = kpnp_time_since(now, opened);
	return kpnp_stats_fill(out, &src, sizeof src, sizeof src);
}

kpnp_result kpnp_endpump_stats_frozen(const kpnp_endsum *s, kpnp_conn_stats *out)
{
	return kpnp_stats_fill(out, &s->stats, sizeof s->stats, sizeof s->stats);
}

/* ---- diagnostics ---- */

/* A code only the endpoint finds, which delivery never counted: a client's five seconds, this side's own fault, and
   a demo player's endings but a record of kind 4 too long (delivery's protocol error counts that one). (The pending
   time-out has no delivery: its counts are counts_pending.) */
static bool endpoint_found(uint32_t diag)
{
	switch (diag) {
	case KPNP_DIAG_CONNECT_TIMEOUT:
	case KPNP_DIAG_OWN_FAULT:
	case KPNP_DIAG_DEMO_CUT:
	case KPNP_DIAG_DEMO_BROKEN:
	case KPNP_DIAG_DEMO_REFUSED:
	case KPNP_DIAG_DEMO_EXT:
	case KPNP_DIAG_DEMO_LIMIT:
		return true;
	default:
		return false;
	}
}

/* Delivery's diagnostic as the event gives it; the text is the table's, which lives as long as the library. */
static void event_of(const kpnp_delivery_diag *g, kpnp_ev_diag *out)
{
	const kpnp_diag_info *i = kpnp_diag_info_of(g->diag);

	memset(out, 0, sizeof *out);
	out->diag = g->diag;
	out->code = g->code;
	out->msg_type = g->msg_type;
	out->has_msg_type = g->has_msg_type;
	out->text = i != NULL ? i->text : kpnp_span_of(NULL, 0u);
}

/* The ending one is kept for the summary (the first, should there be two); false for it. */
static bool keep_ending(kpnp_endconn *c, const kpnp_ev_diag *ev)
{
	if (!kpnp_diag_ends(ev->diag)) {
		return false;
	}
	if (c->ending.diag == 0u) {
		c->ending = *ev;
	}
	return true;
}

void kpnp_endpump_diags(kpnp_endconn *c, const kpnp_endring *ring, kpnp_endpump_diag_sink f, void *o)
{
	kpnp_delivery_diag g;
	kpnp_ev_diag ev;

	for (;;) {
		if (kpnp_endring_room(ring) < 1u) {
			c->diag_wait = true; /* kpnp/diag.h: one that finds no room waits in delivery's queue, in order */
			return;
		}
		if (kpnp_delivery_next_diag(c->d, &g) != KPNP_OK) {
			c->diag_wait = false;
			return;
		}
		event_of(&g, &ev);
		if (!keep_ending(c, &ev)) {
			f(o, &ev);
		}
	}
}

void kpnp_endpump_end_of(const kpnp_endconn *c, const kpnp_delivery_end_info *e, kpnp_endclose *out)
{
	out->cause = c->faulted ? (uint32_t)KPNP_CAUSE_FAULT : (uint32_t)e->cause;
	out->reason = e->reason;
	out->text = e->text;
	out->diag = c->faulted ? (uint32_t)KPNP_DIAG_OWN_FAULT : e->diag;
	out->when = e->when;
}

/* ---- the summary ---- */

/* The members every summary has, counts the array it points to. */
static void summary(const kpnp_endinfo *i, const kpnp_endclose *end, const uint64_t *counts, kpnp_endsum *out)
{
	out->sum.size = (uint32_t)sizeof out->sum;
	out->sum.closed = end->when;
	out->sum.stats = &out->stats;
	out->sum.peer = i->peer;
	out->sum.diag_counts = counts;
	out->sum.diag_code_count = (size_t)KPNP_DIAG_LAST + 1u;
	out->sum.version = i->version;
	out->sum.close_diag = end->diag;
}

/* The ending diagnostic event of code diag (0: none): the table's text, and the result and message type delivery
   gave it, or for this side's own fault the result the library could not get past. c is NULL for a connection
   that never opened. */
static void end_event(const kpnp_endconn *c, uint32_t diag, kpnp_endsum *out)
{
	const kpnp_diag_info *i = kpnp_diag_info_of(diag);

	if (i == NULL) {
		return;
	}
	out->end.diag = diag;
	out->end.text = i->text;
	out->end.code = i->code;
	if (c != NULL && c->ending.diag == diag) {
		out->end.code = c->ending.code;
		out->end.msg_type = c->ending.msg_type;
		out->end.has_msg_type = c->ending.has_msg_type;
	} else if (c != NULL && diag == KPNP_DIAG_OWN_FAULT) {
		out->end.code = c->fault_code;
	}
	out->end_due = true;
}

void kpnp_endpump_freeze(kpnp_endconn *c, const kpnp_endinfo *i, const kpnp_endclose *end, kpnp_endsum *out)
{
	kpnp_delivery_diag g;
	kpnp_ev_diag ev;
	kpnp_ev_hello h;
	/* kpnp_diag_count() + 1 entries, which is KPNP_DIAG_LAST + 1 (kpnp_diag.c holds them equal) */
	const uint64_t *counts = kpnp_delivery_diag_counts(c->d, NULL);

	while (kpnp_delivery_next_diag(c->d, &g) == KPNP_OK) {
		event_of(&g, &ev);
		(void)keep_ending(c, &ev); /* the others are dropped at the end; their counts stay */
	}
	memset(out, 0, sizeof *out);
	live(c, i->opened, &out->stats);
	memcpy(c->diag_counts, counts, ((size_t)KPNP_DIAG_LAST + 1u) * sizeof counts[0]);
	if (endpoint_found(end->diag)) {
		c->diag_counts[end->diag]++;
		out->stats.diagnostics++;
	}
	summary(i, end, c->diag_counts, out);
	kpnp_endpump_hello(c, &h); /* the CONNECTED event's storage, filled again with the same values */
	out->sum.ext = h.ext;
	out->sum.ext_count = h.ext_count;
	out->sum.software = h.software;
	end_event(c, end->diag, out);
}

void kpnp_endpump_freeze_none(const kpnp_endinfo *i, const kpnp_endclose *end, uint64_t *counts, kpnp_endsum *out)
{
	bool timed_out = end->diag == KPNP_DIAG_PENDING_TIMEOUT;
	const uint64_t *given = timed_out ? counts_pending : counts_zero;

	if (counts != NULL) {
		memset(counts, 0, ((size_t)KPNP_DIAG_LAST + 1u) * sizeof counts[0]);
		if (timed_out || endpoint_found(end->diag)) {
			counts[end->diag] = 1u;
		}
		given = counts;
	}
	memset(out, 0, sizeof *out);
	out->stats.size = (uint32_t)sizeof out->stats;
	out->stats.opened = i->opened;
	out->stats.age = kpnp_time_since(end->when, i->opened);
	out->stats.diagnostics = end->diag <= KPNP_DIAG_LAST ? given[end->diag] : 0u;
	summary(i, end, given, out);
	out->sum.software = kpnp_span_of(NULL, 0u);
	end_event(NULL, end->diag, out);
}

bool kpnp_endpump_end_diag(kpnp_endsum *s, kpnp_ev_diag *out)
{
	if (!s->end_due) {
		return false;
	}
	*out = s->end;
	s->end_due = false;
	return true;
}
