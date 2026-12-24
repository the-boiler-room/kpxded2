/* SPDX-License-Identifier: GPL-2.0-or-later */
/* COMMAND and USERINFO (10): a client's sends, and a server's queue of the messages it may not act on at once. The
   server acts on stream 0 in its order, so a COMMAND or CEVENT whose "after" command is not applied yet holds back
   every COMMAND, USERINFO and CEVENT behind it, for at most one second (REQ-INPUT-008). A server limits the COMMAND
   messages it takes in a second (REQ-INPUT-007). */

#include "conn/kpnp_session_hold.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "conn/kpnp_session_events.h"
#include "conn/kpnp_session_impl.h"
#include "kpnp/codec/control.h"

_Static_assert(KPNP_SESSION_HOLD_TEXT >= KPNP_COMMAND_TEXT_MAX && KPNP_SESSION_HOLD_TEXT >= KPNP_USERINFO_MAX,
	"a hold slot takes the longest COMMAND and USERINFO text");
_Static_assert((KPNP_SESSION_HOLD + 2u) * KPNP_SESSION_HOLD_TEXT - 1u <= KPNP_SESSION_HOLD_BYTES,
	"the ring keeps every text that must stay when one is admitted (text_place)");

/* 10: the longest a server waits for the command a message comes after. */
static const kpnp_dur_us hold_wait = {1000000u};
/* 10, REQ-INPUT-007: the window KPNP_SESSION_CMD_PER_SEC counts in. */
static const kpnp_dur_us rate_window = {1000000u};

/* A COMMAND, USERINFO or CEVENT a server holds until it may act on it (10); its text is len bytes at off in bytes,
   or at ext for a CEVENT given at once (not copied). A CEVENT's text is count records. dropped: a CEVENT of a level
   that has ended, released as nothing. */
typedef struct hold_slot {
	kpnp_session_ev_kind kind;
	kpnp_cmd_num after;
	kpnp_time_us arrival;
	size_t off;
	size_t len;
	const uint8_t *ext;
	uint32_t count;
	bool dropped;
} hold_slot;

struct kpnp_session_hold {
	hold_slot slot[KPNP_SESSION_HOLD_SLOTS];
	uint32_t head;
	uint32_t n;
	size_t end;                                     /* where the latest held text ends in bytes */
	uint32_t force;                                 /* the slots from the head released whatever they wait for */
	kpnp_cmd_num applied;
	kpnp_time_us rate_at[KPNP_SESSION_CMD_PER_SEC]; /* the latest COMMAND admissions, oldest at rate_head */
	uint32_t rate_head;
	uint32_t rate_n;
	uint8_t bytes[KPNP_SESSION_HOLD_BYTES];
};

size_t kpnp_session_hold_need(const kpnp_params_config *cfg)
{
	if (cfg->side != KPNP_FROM_SERVER) {
		return 0u;
	}
	return sizeof(struct kpnp_session_hold) + _Alignof(struct kpnp_session_hold) - 1u;
}

kpnp_result kpnp_session_hold_create(kpnp_session *s)
{
	void *p = NULL;
	kpnp_result r;

	if (s->side != KPNP_FROM_SERVER) {
		return KPNP_OK;
	}
	r = kpnp_arena_alloc(s->conn_arena, sizeof *s->hold, _Alignof(struct kpnp_session_hold), &p);
	if (r == KPNP_OK) {
		s->hold = p;
		memset(s->hold, 0, sizeof *s->hold);
	}
	return r;
}

/* ---- the queue ---- */

static kpnp_time_us deadline_of(const hold_slot *h)
{
	kpnp_time_us end;

	return kpnp_time_add(h->arrival, hold_wait, &end) ? end : kpnp_time_never();
}

/* REQ-INPUT-008: the head may be acted on once its command is applied or its wait is over, or when a CEVENT given
   at once lets every message before it go. */
static bool head_due(const kpnp_session *s, const hold_slot *h)
{
	return s->hold->force > 0u || !kpnp_cmd_num_lt(s->hold->applied, h->after) ||
	       !kpnp_time_lt(s->now, deadline_of(h));
}

/* The head leaves the queue as an event, a CEVENT as the events area's cursor over its records; its text stays in
   the ring until a later call. */
static void release_head(kpnp_session *s)
{
	struct kpnp_session_hold *q = s->hold;
	const hold_slot *h = &q->slot[q->head];
	kpnp_span text = kpnp_span_of(h->ext != NULL ? h->ext : q->bytes + h->off, h->len);

	if (h->kind == KPNP_SESEV_CEVENT) {
		if (!h->dropped) {
			kpnp_session_events_cevent_start(s, h->after, text, h->count, h->ext != NULL);
		}
	} else {
		kpnp_session_event *e = kpnp_session_event_push(s, h->kind);

		e->after = h->after;
		e->text = text;
	}
	q->head = (q->head + 1u) % KPNP_SESSION_HOLD_SLOTS;
	q->n--;
	if (q->force > 0u) {
		q->force--;
	}
}

void kpnp_session_hold_release(kpnp_session *s)
{
	if (s->hold == NULL || s->dead) {
		return;
	}
	while (s->hold->n > 0u && !kpnp_session_events_waiting(s) && head_due(s, &s->hold->slot[s->hold->head])) {
		release_head(s);
	}
}

void kpnp_session_hold_applied(kpnp_session *s, kpnp_cmd_num applied)
{
	if (s->hold == NULL) {
		return;
	}
	if (kpnp_cmd_num_lt(s->hold->applied, applied)) {
		s->hold->applied = applied;
	}
	kpnp_session_hold_release(s);
}

kpnp_time_us kpnp_session_wake(const kpnp_session *s)
{
	if (s == NULL || s->hold == NULL || s->dead || s->hold->n == 0u) {
		return kpnp_time_never();
	}
	return deadline_of(&s->hold->slot[s->hold->head]);
}

/* Where a text of len bytes goes in the ring: after the latest held text, or at the start when it would pass the
   end. When a text is admitted, the older texts that must stay are at most KPNP_SESSION_HOLD: the messages held
   (at most KPNP_SESSION_HOLD - 1 once a full queue has let its head go) and that head, whose event the endpoint
   has still to take; the texts of releases in earlier calls were taken before this call (Draining). Those texts
   and the new one were placed one after another, each at most KPNP_SESSION_HOLD_TEXT bytes, with at most one
   wrap leaving less than one text's room unused: at most (KPNP_SESSION_HOLD + 2) x KPNP_SESSION_HOLD_TEXT - 1
   bytes in all, which the ring holds (the assert above), so the new text ends before the oldest of them begins.
   A held CEVENT is one text like the others: its records, at most KPNP_SESSION_HOLD_TEXT bytes, which the cursor
   its release starts reads until no event waits, so before the next call too; one given at once takes no room in
   the ring. At most one text is admitted in a call, since a call reads one message. */
static size_t text_place(const struct kpnp_session_hold *q, size_t len)
{
	return len <= KPNP_SESSION_HOLD_BYTES - q->end ? q->end : 0u;
}

/* 10: a message joins the end of the queue. A full queue lets its head go early (a wait shorter than one second),
   so nothing is dropped. The new slot is never the one a release of this call freed (KPNP_SESSION_HOLD_SLOTS). */
static hold_slot *hold_admit(kpnp_session *s, kpnp_session_ev_kind kind, kpnp_cmd_num after, kpnp_span text)
{
	struct kpnp_session_hold *q = s->hold;
	hold_slot *h;

	if (q->n == KPNP_SESSION_HOLD) {
		release_head(s);
	}
	h = &q->slot[(q->head + q->n) % KPNP_SESSION_HOLD_SLOTS];
	q->n++;
	memset(h, 0, sizeof *h);
	h->kind = kind;
	h->after = after;
	h->arrival = s->now;
	h->off = text_place(q, text.n);
	h->len = text.n;
	if (text.n > 0u) {
		memcpy(q->bytes + h->off, text.p, text.n);
	}
	q->end = h->off + text.n;
	return h;
}

void kpnp_session_hold_cevent(kpnp_session *s, kpnp_cmd_num after, kpnp_span records, uint32_t count)
{
	hold_admit(s, KPNP_SESEV_CEVENT, after, records)->count = count;
}

void kpnp_session_hold_cevent_now(kpnp_session *s, kpnp_cmd_num after, kpnp_span records, uint32_t count)
{
	struct kpnp_session_hold *q = s->hold;
	hold_slot *h = hold_admit(s, KPNP_SESEV_CEVENT, after, kpnp_span_of(NULL, 0u));

	h->len = records.n;
	h->ext = records.p;
	h->count = count;
	q->force = q->n; /* every message held, and then this one */
}

void kpnp_session_hold_level(kpnp_session *s)
{
	struct kpnp_session_hold *q = s->hold;
	uint32_t i;

	if (q == NULL) {
		return;
	}
	for (i = 0u; i < q->n; i++) {
		hold_slot *h = &q->slot[(q->head + i) % KPNP_SESSION_HOLD_SLOTS];

		h->dropped = h->dropped || h->kind == KPNP_SESEV_CEVENT;
	}
}

/* REQ-INPUT-007: whether a COMMAND may be taken now, with at most KPNP_SESSION_CMD_PER_SEC in any one second: the
   oldest of the latest that many must be at least a second old, and it is then replaced. A time past the end of
   the clock keeps the cap on. */
static bool rate_take(kpnp_session *s)
{
	struct kpnp_session_hold *q = s->hold;
	kpnp_time_us end;

	if (q->rate_n < KPNP_SESSION_CMD_PER_SEC) {
		q->rate_at[(q->rate_head + q->rate_n) % KPNP_SESSION_CMD_PER_SEC] = s->now;
		q->rate_n++;
		return true;
	}
	if (!kpnp_time_add(q->rate_at[q->rate_head], rate_window, &end) || kpnp_time_lt(s->now, end)) {
		return false;
	}
	q->rate_at[q->rate_head] = s->now;
	q->rate_head = (q->rate_head + 1u) % KPNP_SESSION_CMD_PER_SEC;
	return true;
}

/* ---- a server's receive ---- */

kpnp_result kpnp_session_rx_command(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	kpnp_command m;

	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	if (kpnp_command_read(body, &m) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_CONTROL_BAD, t);
	}
	if (!rate_take(s)) {
		kpnp_session_note(s, KPNP_DIAG_COMMAND_RATE, t);
		return KPNP_OK;
	}
	(void)hold_admit(s, KPNP_SESEV_COMMAND, m.after, m.text);
	return KPNP_OK;
}

kpnp_result kpnp_session_rx_userinfo(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	kpnp_span text = kpnp_span_of(NULL, 0u);

	if (kpnp_userinfo_read(body, &text) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_CONTROL_BAD, t);
	}
	(void)hold_admit(s, KPNP_SESEV_USERINFO, kpnp_cmd_num_of(0u), text);
	return KPNP_OK;
}

kpnp_result kpnp_session_note_applied(kpnp_session *s, kpnp_cmd_num applied, kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->side != KPNP_FROM_SERVER) {
		return KPNP_E_INVALID;
	}
	s->now = now;
	kpnp_session_hold_applied(s, applied);
	return KPNP_OK;
}

/* ---- a client's sends ---- */

/* 4.5, REQ-HELLO-016: a client's COMMAND or USERINFO goes after its HELLO. */
static kpnp_result client_gate(kpnp_session *s, kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->side != KPNP_FROM_CLIENT) {
		return KPNP_E_INVALID;
	}
	return kpnp_signon_own_hello_sent(s->signon) ? KPNP_OK : KPNP_E_STATE;
}

kpnp_result kpnp_session_send_command(kpnp_session *s, kpnp_cmd_num after, kpnp_span text, kpnp_time_us now)
{
	kpnp_command m;
	size_t len = 0u;
	kpnp_result r = client_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	m.after = after;
	m.text = text;
	r = kpnp_command_write(&m, kpnp_session_scratch(s), &len);
	if (r != KPNP_OK) {
		return r;
	}
	s->now = now;
	kpnp_session_send_scratch(s, kpnp_msg_type_of(KPNP_MSG_COMMAND), len);
	return KPNP_OK;
}

kpnp_result kpnp_session_send_userinfo(kpnp_session *s, kpnp_span text, kpnp_time_us now)
{
	size_t len = 0u;
	kpnp_result r = client_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	r = kpnp_userinfo_write(text, kpnp_session_scratch(s), &len);
	if (r != KPNP_OK) {
		return r;
	}
	s->now = now;
	kpnp_session_send_scratch(s, kpnp_msg_type_of(KPNP_MSG_USERINFO), len);
	return KPNP_OK;
}
