/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's front door (4.1 to 4.4, 5.6): a connect request answered, the pending connections, the identifiers
   and the quarantine of ended connections, and cancel.

   A request from the address and port of a pending or an active connection X (4.4):

     request                          level   X pending, same word   X pending, other    X active
     word with a common version       any     same answer, +5 s      X replaced          X replaced
     no word, or no common version    open    -                      X replaced (P32)    X replaced (P32)
     no word, or no common version    closed  -                      X replaced          X untouched

   A replaced X ends with KPNP_SEV_REPLACED (ev.conn the new id, or {0} when the request was not accepted as KPNP)
   and its identifier is quarantined from its network address only, so the protocol 32 client that may follow on
   that address and port is not discarded by 5.2 test 4. A refusal never ends an active connection.

   A request answered KPNP_ANS_ACCEPT or KPNP_ANS_P32 also lifts the address-and-port half of every quarantine
   entry of its address and port: the client there has started again, and its datagrams (protocol 32's, or the new
   connection's) are not discarded for a connection that ended there. The identifier half keeps its five seconds.
   A refusal, and a request the server cannot take (an error), lift nothing. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "endpoint/kpnp_server_impl.h"
#include "kpnp/codec/header.h"
#include "kpnp/codec/negotiate.h"

/* 4.3: the text for the user when the engine gives none. */
#define REFUSAL_DEFAULT "This server needs a newer client"

/* ---- the quarantine (5.2 test 4, 5.6) ---- */

static bool quar_live(const kpnp_srv_quar *q, kpnp_time_us now)
{
	return kpnp_time_lt(now, q->until);
}

static size_t quar_free(const kpnp_server *s)
{
	size_t n = 0u;
	size_t i;

	for (i = 0u; i < s->quar_cap; i++) {
		n += quar_live(&s->quar[i], s->now) ? 0u : 1u;
	}
	return n;
}

void kpnp_srv_quarantine(kpnp_server *s, const kpnp_srv_slot *x, bool port_too, kpnp_time_us until)
{
	size_t pick = 0u;
	size_t i;

	for (i = 0u; i < s->quar_cap; i++) {
		if (!quar_live(&s->quar[i], s->now)) {
			pick = i;
			break;
		}
		if (kpnp_time_lt(s->quar[i].until, s->quar[pick].until)) {
			pick = i; /* never taken: an entry is held back for every live slot */
		}
	}
	s->quar[pick].cid = x->cid;
	s->quar[pick].addr = x->addr;
	s->quar[pick].port_too = port_too;
	s->quar[pick].until = until;
}

/* The address-and-port half of the live entries of from, lifted (see the top of this file). */
static void quar_unport(kpnp_server *s, const kpnp_addr *from)
{
	size_t i;

	for (i = 0u; i < s->quar_cap; i++) {
		kpnp_srv_quar *q = &s->quar[i];

		if (quar_live(q, s->now) && q->port_too && kpnp_srv_addr_eq(&q->addr, from, true)) {
			q->port_too = false;
		}
	}
}

bool kpnp_srv_quarantined(const kpnp_server *s, const kpnp_addr *from, kpnp_span d)
{
	kpnp_conn_id cid = kpnp_conn_id_of(0u);
	bool shaped = kpnp_header_peek(d, &cid) == KPNP_OK;
	size_t i;

	for (i = 0u; i < s->quar_cap; i++) {
		const kpnp_srv_quar *q = &s->quar[i];

		if (!quar_live(q, s->now)) {
			continue;
		}
		if ((q->port_too && kpnp_srv_addr_eq(&q->addr, from, true)) ||
		    (shaped && kpnp_conn_id_eq(q->cid, cid) && kpnp_srv_addr_eq(&q->addr, from, false))) {
			return true;
		}
	}
	return false;
}

/* ---- identifiers (4.2) ---- */

/* A number given to a live connection, or quarantined (5.6). */
static bool cid_taken(const kpnp_server *s, kpnp_conn_id c)
{
	size_t i;

	for (i = 0u; i < s->n_slots; i++) {
		if (s->slot[i].state != KPNP_SLOT_FREE && kpnp_conn_id_eq(s->slot[i].cid, c)) {
			return true;
		}
	}
	for (i = 0u; i < s->quar_cap; i++) {
		if (quar_live(&s->quar[i], s->now) && kpnp_conn_id_eq(s->quar[i].cid, c)) {
			return true;
		}
	}
	return false;
}

/* REQ-ANSWER-002: an unpredictable number, never zero and never one taken; four bytes of the random port, least
   significant first, drawn again for a zero or a number taken. */
static kpnp_result cid_draw(const kpnp_server *s, kpnp_conn_id *out)
{
	uint32_t k;

	for (k = 0u; k < KPNP_SRV_CID_DRAWS; k++) {
		uint8_t b[4] = {0u, 0u, 0u, 0u};
		kpnp_reader rd;
		kpnp_conn_id c;

		if (s->random.fill(s->random.ctx, kpnp_mspan_of(b, sizeof b)) != KPNP_OK) {
			return KPNP_E_RANDOM;
		}
		kpnp_reader_init(&rd, kpnp_span_of(b, sizeof b));
		c = kpnp_conn_id_of(kpnp_read_u32le(&rd));
		if (kpnp_conn_id_valid(c) && !cid_taken(s, c)) {
			*out = c;
			return KPNP_OK;
		}
	}
	return KPNP_E_RANDOM;
}

/* ---- ending a pending or replaced connection ---- */

void kpnp_srv_expire_note(kpnp_server *s, kpnp_time_us due)
{
	if (kpnp_time_lt(due, s->expire_at)) {
		s->expire_at = due;
	}
}

/* When x is next due to end: a pending slot's deadline, a closing active one's end_due, never for any other. */
static kpnp_time_us due_of(const kpnp_srv_slot *x)
{
	return x->state == KPNP_SLOT_PENDING ? x->deadline : kpnp_srv_end_due(x);
}

static void expire_one(kpnp_server *s, kpnp_srv_slot *x)
{
	if (x->state == KPNP_SLOT_PENDING && !kpnp_time_lt(s->now, x->deadline)) {
		/* 4.4, REQ-XLOSS-002: no datagram five seconds after its last answer; it ended at that instant */
		kpnp_endclose end = {KPNP_CAUSE_TIMEOUT, {0u}, {NULL, 0u}, KPNP_DIAG_PENDING_TIMEOUT, x->deadline};

		kpnp_srv_quarantine(s, x, true, kpnp_endpump_hold_end(x->deadline));
		kpnp_srv_push_closed(s, x, &end);
	} else if (x->state == KPNP_SLOT_ACTIVE && !kpnp_time_lt(s->now, kpnp_srv_end_due(x))) {
		kpnp_srv_check_end(s, x);
	}
}

void kpnp_srv_expire(kpnp_server *s)
{
	size_t i;

	if (kpnp_time_lt(s->now, s->expire_at)) {
		return; /* nothing is due yet: every slot's due time is at or after expire_at */
	}
	s->expire_at = kpnp_time_never();
	for (i = 0u; i < s->n_slots; i++) {
		expire_one(s, &s->slot[i]);
		kpnp_srv_expire_note(s, due_of(&s->slot[i]));
	}
}

/* 4.4: X ends for a fresh attempt from its address and port; by is the new id, or {0}. */
static void end_replaced(kpnp_server *s, kpnp_srv_slot *x, kpnp_conn_id by)
{
	/* the summary's: ended now, by no diagnostic (REPLACED carries no cause, reason or text) */
	kpnp_endclose end = {0u, {0u}, {NULL, 0u}, 0u, s->now};
	kpnp_srv_event *e;

	kpnp_srv_quarantine(s, x, false, kpnp_endpump_hold_end(s->now));
	kpnp_srv_freeze(x, &end);
	e = kpnp_srv_push(s, x, KPNP_SEV_REPLACED, true);
	e->ev.conn = by;
	e->ev.u.replaced.summary = &x->sum.sum;
	e->ev.u.replaced.old_conn = x->cid;
	kpnp_srv_set_state(s, x, KPNP_SLOT_ENDED);
}

/* ---- the request (4.1, 4.2) ---- */

/* How a request reads: a well-formed word with a version this server implements, or not. */
typedef struct request {
	bool kpnp;
	kpnp_span word;
	kpnp_versions offered;
	kpnp_proto_ver version;
} request;

static void classify(const kpnp_server *s, kpnp_span bytes, request *q)
{
	memset(q, 0, sizeof *q);
	q->offered.size = (uint32_t)sizeof q->offered;
	if (kpnp_connect_word_find(bytes, &q->word) != KPNP_OK) {
		return;
	}
	/* REQ-CONNECT-007: a word off the grammar is absent */
	if (kpnp_connect_word_parse(q->word, &q->offered) != KPNP_OK) {
		return;
	}
	q->kpnp = kpnp_version_choose(&q->offered, &s->versions, &q->version) == KPNP_OK;
}

/* The pending or active connection at the request's address and port. */
static kpnp_srv_slot *slot_at(kpnp_server *s, const kpnp_addr *from)
{
	size_t i;

	for (i = 0u; i < s->n_slots; i++) {
		kpnp_srv_slot *x = &s->slot[i];

		if ((x->state == KPNP_SLOT_PENDING || x->state == KPNP_SLOT_ACTIVE) && kpnp_srv_addr_eq(&x->addr, from, true)) {
			return x;
		}
	}
	return NULL;
}

static kpnp_srv_slot *slot_free(kpnp_server *s)
{
	size_t i;

	for (i = 0u; i < s->n_slots; i++) {
		if (s->slot[i].state == KPNP_SLOT_FREE) {
			return &s->slot[i];
		}
	}
	return NULL;
}

/* Room for a new pending connection, with X (or NULL) ended: the pending table, the connection table, a free slot,
   and a quarantine entry for every live slot and for X. */
static bool room_for_new(kpnp_server *s, const kpnp_srv_slot *x)
{
	size_t pending = s->n_pending - (x != NULL && x->state == KPNP_SLOT_PENDING ? 1u : 0u);
	size_t active = s->n_active - (x != NULL && x->state == KPNP_SLOT_ACTIVE ? 1u : 0u);

	if (pending >= s->max_pending || active >= s->max_conn || slot_free(s) == NULL) {
		return false;
	}
	return quar_free(s) > s->n_pending + s->n_active;
}

/* ---- the answer (4.2, 4.3) ---- */

static void ans_set(kpnp_connect_ans *a, uint32_t kind, kpnp_conn_id c, kpnp_span text)
{
	a->kind = kind;
	a->conn = c;
	a->len = (uint32_t)text.n;
	memset(a->text, 0, sizeof a->text);
	if (text.n != 0u) {
		memcpy(a->text, text.p, text.n);
	}
}

static void ans_accept(kpnp_connect_ans *a, kpnp_proto_ver v, kpnp_conn_id c)
{
	uint8_t buf[KPNP_ACCEPT_TOKENS_MAX];
	size_t len = 0u;

	(void)kpnp_accept_write(v, c, kpnp_mspan_of(buf, sizeof buf), &len);
	ans_set(a, KPNP_ANS_ACCEPT, c, kpnp_span_of(buf, len));
}

/* 4.3: the refusal, never longer than the request; ans.text is what follows FF FF FF FF "print" and the line feed
   (the refusal-end included). No answer at all when even the refusal-end does not fit. */
static void ans_refuse(const kpnp_server *s, const kpnp_connect_req *req, kpnp_connect_ans *a)
{
	uint8_t buf[KPNP_REFUSAL_HEAD_LEN + KPNP_ANSWER_TEXT_MAX];
	const char *text = req->refusal_text != NULL ? req->refusal_text : REFUSAL_DEFAULT;
	size_t cap = req->request.n < sizeof buf ? req->request.n : sizeof buf;
	size_t len = 0u;
	kpnp_result r = kpnp_refusal_write(kpnp_span_of(text, strlen(text)), &s->versions, cap,
		kpnp_mspan_of(buf, sizeof buf), &len);

	if (r == KPNP_OK && len >= KPNP_REFUSAL_HEAD_LEN) {
		ans_set(a, KPNP_ANS_REFUSE, kpnp_conn_id_of(0u),
			kpnp_span_of(buf + KPNP_REFUSAL_HEAD_LEN, len - KPNP_REFUSAL_HEAD_LEN));
	} else {
		ans_set(a, KPNP_ANS_SILENT, kpnp_conn_id_of(0u), kpnp_span_of(NULL, 0u)); /* REQ-FALLBACK-017 */
	}
}

/* A new pending connection for q from from, X (or NULL) replaced; room and the id were found first. */
static void take_new(kpnp_server *s, kpnp_srv_slot *x, const request *q, const kpnp_addr *from, kpnp_conn_id cid)
{
	kpnp_srv_slot *n;

	if (x != NULL) {
		end_replaced(s, x, cid);
	}
	n = slot_free(s);
	n->cid = cid;
	n->addr = *from;
	n->opened = s->now;
	n->deadline = kpnp_endpump_hold_end(s->now);
	n->offered = q->offered;
	n->version = q->version;
	n->word_n = q->word.n;
	memcpy(n->word, q->word.p, q->word.n);
	kpnp_srv_set_state(s, n, KPNP_SLOT_PENDING);
	kpnp_srv_expire_note(s, n->deadline);
}

/* 4.2, 4.4: a request accepted as KPNP. */
static kpnp_result answer_kpnp(kpnp_server *s, kpnp_srv_slot *x, const request *q, const kpnp_addr *from,
	kpnp_connect_ans *ans)
{
	kpnp_conn_id cid = kpnp_conn_id_of(0u);
	kpnp_result r;

	if (x != NULL && x->state == KPNP_SLOT_PENDING && kpnp_span_eq(kpnp_span_of(x->word, x->word_n), q->word)) {
		/* REQ-XLOSS-001: one attempt, the same answer; the first answer lifted the quarantine already */
		x->deadline = kpnp_endpump_hold_end(s->now);
		ans_accept(ans, x->version, x->cid);
		return KPNP_OK;
	}
	if (!room_for_new(s, x)) {
		return KPNP_E_LIMIT;
	}
	r = cid_draw(s, &cid);
	if (r != KPNP_OK) {
		return r;
	}
	take_new(s, x, q, from, cid);
	quar_unport(s, from);
	ans_accept(ans, q->version, cid);
	return KPNP_OK;
}

/* 4.1-4.4 */
kpnp_result kpnp_server_connect(kpnp_server *s, const kpnp_connect_req *req, kpnp_time_us now, kpnp_connect_ans *ans)
{
	kpnp_srv_slot *x;
	request q;
	kpnp_result r;

	if (s == NULL || req == NULL || ans == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_connect_req(req);
	if (r == KPNP_OK) {
		r = kpnp_check_size(ans->size, sizeof *ans, sizeof *ans);
	}
	if (r == KPNP_OK) {
		r = kpnp_srv_enter(s, now);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (!s->have_level) {
		return KPNP_E_STATE;
	}
	kpnp_srv_expire(s);
	classify(s, req->request, &q);
	x = slot_at(s, req->from);
	if (q.kpnp) {
		return answer_kpnp(s, x, &q, req->from, ans);
	}
	if ((s->level.flags & KPNP_LEVEL_OPEN) != 0u) {
		if (x != NULL) {
			end_replaced(s, x, kpnp_conn_id_of(0u));
		}
		quar_unport(s, req->from);
		ans_set(ans, KPNP_ANS_P32, kpnp_conn_id_of(0u), kpnp_span_of(NULL, 0u));
		return KPNP_OK;
	}
	if (x != NULL && x->state == KPNP_SLOT_PENDING) {
		end_replaced(s, x, kpnp_conn_id_of(0u));
	}
	ans_refuse(s, req, ans);
	return KPNP_OK;
}

/* 4.2 */
kpnp_result kpnp_server_cancel(kpnp_server *s, kpnp_conn_id c)
{
	kpnp_srv_slot *x;

	if (s == NULL || !kpnp_conn_id_valid(c)) {
		return KPNP_E_INVALID;
	}
	kpnp_srv_settle(s);
	x = kpnp_srv_lookup(s, c);
	if (x == NULL || x->state == KPNP_SLOT_ENDED) {
		return KPNP_E_CLOSED;
	}
	if (x->state == KPNP_SLOT_ACTIVE) {
		return kpnp_srv_ending(x) ? KPNP_E_CLOSED : KPNP_E_STATE;
	}
	kpnp_srv_quarantine(s, x, true, kpnp_endpump_hold_end(s->now));
	kpnp_srv_set_state(s, x, KPNP_SLOT_FREE);
	return KPNP_OK;
}
