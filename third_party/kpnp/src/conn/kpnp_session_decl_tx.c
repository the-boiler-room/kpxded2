/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The decl area's send side (kpnp_session_decl.h), a server's: the numbers of a level's declarations, the
   declarations sent after READY (7.2, 7.5, 8.5), and what of them stream 0's acknowledgement covers.

   Numbers. The endpoint numbers every declaration of its level once, for all its connections (kpnp_session_decl.h);
   a connection's batch holds 1 to batch_max, and a declaration sent after READY carries a number above every one
   before it, so that one number k answers "acknowledged up to k" (8.5, REQ-CLASS-015). Stream 0 is in order: the
   bytes of a later declaration end after those of an earlier one, and the ring of offsets not yet acknowledged
   empties from its oldest entry. */

#include <string.h>

#include "base/kpnp_bytes.h"
#include "codec/kpnp_decl_private.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_impl.h"
#include "kpnp/codec/decl.h"

/* A declaration sent after READY: its number and the stream-0 offset its bytes end at. */
typedef struct decl_mark {
	kpnp_stream_off end;
	uint32_t number;
} decl_mark;

struct kpnp_session_decl_tx {
	uint32_t next_batch;     /* given for the next level (kpnp_session_decl_set_batch); 0: none */
	uint32_t batch_max;      /* the current level's batch holds 1 to it */
	uint32_t sent_max;       /* the newest number sent after READY; 0: none */
	uint32_t acked_max;      /* the newest number sent after READY that stream 0 has acknowledged; 0: none */
	kpnp_stream_off batch_end; /* where the batch's bytes end on stream 0 */
	kpnp_stream_off s0_acked;  /* stream 0 is acknowledged below it */
	decl_mark *ring;         /* KPNP_SESSION_DECL_RING, in the level block, taken at the first send */
	uint32_t head;
	uint32_t n;
};

_Static_assert(sizeof(struct kpnp_session_decl_tx) + _Alignof(struct kpnp_session_decl_tx) - 1u <=
	KPNP_SESSION_DECL_TX_BYTES, "the send side within its bytes");

kpnp_result kpnp_session_decl_tx_create(kpnp_session *s, struct kpnp_session_decl_tx **out)
{
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof **out, _Alignof(struct kpnp_session_decl_tx), &p);

	*out = p;
	return r;
}

void kpnp_session_decl_tx_on_level(struct kpnp_session_decl_tx *tx, kpnp_stream_off end)
{
	if (tx == NULL) {
		return;
	}
	tx->batch_max = tx->next_batch;
	tx->next_batch = 0u;
	tx->sent_max = 0u;
	tx->acked_max = 0u;
	tx->batch_end = end;
	tx->ring = NULL; /* in the block of the level before */
	tx->head = 0u;
	tx->n = 0u;
}

kpnp_result kpnp_session_decl_set_batch(kpnp_session *s, uint32_t batch_max)
{
	if (s == NULL || s->srv == NULL || batch_max == 0u) {
		return KPNP_E_INVALID;
	}
	kpnp_session_decl_tx_of(s)->next_batch = batch_max;
	return KPNP_OK;
}

void kpnp_session_decl_on_batch(kpnp_session *s, kpnp_stream_off end)
{
	kpnp_session_decl_tx_of(s)->batch_end = end;
}

/* ---- acknowledgement ---- */

/* The entries whose bytes stream 0 has acknowledged leave the ring, oldest first. */
static void ring_acked(struct kpnp_session_decl_tx *tx)
{
	while (tx->n != 0u && !kpnp_stream_off_lt(tx->s0_acked, tx->ring[tx->head].end)) {
		tx->acked_max = tx->ring[tx->head].number;
		tx->head = (tx->head + 1u) % KPNP_SESSION_DECL_RING;
		tx->n--;
	}
}

kpnp_result kpnp_session_note_s0_acked(kpnp_session *s, kpnp_stream_off off)
{
	struct kpnp_session_decl_tx *tx;

	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	tx = kpnp_session_decl_tx_of(s);
	if (tx != NULL && kpnp_stream_off_lt(tx->s0_acked, off)) {
		tx->s0_acked = off;
		ring_acked(tx);
	}
	return KPNP_OK;
}

/* The batch's declarations share the offset where the batch ends; those sent after READY each have their own. */
uint32_t kpnp_session_decl_acked(const kpnp_session *s)
{
	const struct kpnp_session_decl_tx *tx = s->srv != NULL ? kpnp_session_decl_tx_of(s) : NULL;

	if (tx == NULL || kpnp_stream_off_lt(tx->s0_acked, tx->batch_end)) {
		return 0u;
	}
	return tx->acked_max > tx->batch_max ? tx->acked_max : tx->batch_max;
}

/* ---- sends after READY ---- */

/* The ring, from the level block at the first send. */
static kpnp_result ring_ready(kpnp_session *s, struct kpnp_session_decl_tx *tx)
{
	kpnp_arena *block = kpnp_session_decl_block(s);
	void *p = NULL;
	kpnp_result r;

	if (tx->ring != NULL) {
		return KPNP_OK;
	}
	if (block == NULL) {
		return KPNP_E_STATE;
	}
	r = kpnp_arena_alloc_array(block, KPNP_SESSION_DECL_RING, sizeof *tx->ring, _Alignof(decl_mark), &p);
	tx->ring = p;
	return r;
}

/* number, whose bytes end at end, joins the ring; in a full ring it takes the newest entry's place, which is then
   acknowledged with it. */
static void ring_put(struct kpnp_session_decl_tx *tx, uint32_t number, kpnp_stream_off end)
{
	uint32_t at;

	if (tx->n == KPNP_SESSION_DECL_RING) {
		at = (tx->head + tx->n - 1u) % KPNP_SESSION_DECL_RING;
	} else {
		at = (tx->head + tx->n) % KPNP_SESSION_DECL_RING;
		tx->n++;
	}
	tx->ring[at].number = number;
	tx->ring[at].end = end;
}

/* 8.5: a BASELINE body, its head naming the fields whose values differ from the zero start. */
static kpnp_result baseline_body(const kpnp_session_decl_out *d, kpnp_mspan out, size_t *len)
{
	kpnp_record rec;
	kpnp_result r;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_BASELINE;
	rec.start = KPNP_START_ZERO;
	rec.entity = d->entity;
	r = kpnp_record_diff(&rec, d->cls, NULL, d->row, &rec.head);
	return r == KPNP_OK ? kpnp_baseline_write(&rec, d->cls, d->row, out, len) : r;
}

/* d's body into the scratch: KPNP_E_INVALID for a type it cannot be or a member it lacks; the writer's results. */
static kpnp_result decl_body(const kpnp_session *s, const kpnp_session_decl_out *d, size_t *len)
{
	kpnp_mspan out = kpnp_session_scratch(s);

	switch (d->type.v) {
	case KPNP_MSG_CLASSDEF:
		return d->cls != NULL ? kpnp_class_write(d->cls, out, len) : KPNP_E_INVALID;
	case KPNP_MSG_TABLESET:
		return d->value != NULL ? kpnp_tableset_write(d->value, out, len) : KPNP_E_INVALID;
	case KPNP_MSG_BASELINE:
		return d->cls != NULL && d->row != NULL ? baseline_body(d, out, len) : KPNP_E_INVALID;
	default:
		return KPNP_E_INVALID;
	}
}

/* The checks of a send that look at nothing but the session: the gate, the level's batch written, a number above
   the last. */
static kpnp_result send_gate(const kpnp_session *s, const kpnp_session_decl_out *d, kpnp_time_us now)
{
	const struct kpnp_session_decl_tx *tx;
	kpnp_signon_phase ph;
	kpnp_result r = kpnp_session_gate_send(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (d == NULL || s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	tx = kpnp_session_decl_tx_of(s);
	ph = kpnp_signon_phase_of(s->signon);
	if (ph != KPNP_PHASE_READY && ph != KPNP_PHASE_PLAYING) {
		return KPNP_E_STATE;
	}
	return d->number > tx->batch_max && d->number > tx->sent_max ? KPNP_OK : KPNP_E_INVALID;
}

kpnp_result kpnp_session_decl_send(kpnp_session *s, const kpnp_session_decl_out *d, kpnp_time_us now)
{
	struct kpnp_session_decl_tx *tx;
	size_t len = 0u;
	uint64_t framed;
	kpnp_result r = send_gate(s, d, now);

	if (r != KPNP_OK) {
		return r;
	}
	tx = kpnp_session_decl_tx_of(s);
	r = decl_body(s, d, &len);
	if (r == KPNP_E_BUFFER) { /* above the scratch: above max_message too when that is no larger */
		return kpnp_params_peer_limits(s->params)->max_message <= s->scratch_cap ? KPNP_E_LIMIT : KPNP_E_NOMEM;
	}
	if (r != KPNP_OK) {
		return r;
	}
	if ((uint64_t)len > kpnp_params_peer_limits(s->params)->max_message) {
		return KPNP_E_LIMIT;
	}
	framed = kpnp_framed_size(d->type, len);
	if (framed > d->room) {
		return KPNP_E_BUFFER;
	}
	r = ring_ready(s, tx);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_session_send_scratch(s, d->type, len);
	ring_put(tx, d->number, kpnp_stream_off_of(s->s0_end.v + framed));
	tx->sent_max = d->number;
	s->now = now;
	return KPNP_OK;
}
