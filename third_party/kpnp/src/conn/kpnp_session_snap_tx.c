/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The snap_tx area (kpnp_session_snap_tx.h): a server's snapshots, made at once and given part by part. */

#include "conn/kpnp_session_snap_tx.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_impl.h"
#include "conn/kpnp_session_input.h"
#include "kpnp/diag.h"

struct kpnp_session_snap_tx {
	kpnp_level_serial serial;   /* the current level */
	kpnp_snap_num newest;       /* the newest snapshot made on the connection; 0: none */
	kpnp_snap_num floor;        /* newest when the current level began: the numbers above it are of this level */
	bool has_last;              /* a snapshot of the current level was made */
	kpnp_tick last_tick;        /* and the tick of the last one made */
	/* the snapshot whose parts are being given: none while made is NULL */
	const kpnp_snapenc_out *made;
	const uint8_t *bodies;
	size_t part;                /* the next part to give */
	uint64_t credit;            /* what is left of the figures it was made with */
	uint64_t room;
	size_t header;
	size_t entry;
	kpnp_time_us expires;
	kpnp_snap_num group;
	kpnp_session_snap_counts n;
};

_Static_assert(sizeof(struct kpnp_session_snap_tx) + _Alignof(struct kpnp_session_snap_tx) - 1u <=
	               KPNP_SESSION_SNAP_TX_NEED,
	"the snap_tx area within its need");

/* a + b, or the largest uint64_t when that passes it: the counts and the per-part costs */
static uint64_t add_sat(uint64_t a, uint64_t b)
{
	return a <= UINT64_MAX - b ? a + b : UINT64_MAX;
}

static struct kpnp_session_snap_tx *tx_of(const kpnp_session *s)
{
	return s->srv != NULL ? s->srv->snap_tx : NULL;
}

size_t kpnp_session_snap_tx_need(const kpnp_params_config *cfg)
{
	return cfg->side == KPNP_FROM_SERVER ? KPNP_SESSION_SNAP_TX_NEED : 0u;
}

kpnp_result kpnp_session_snap_tx_create(kpnp_session *s)
{
	struct kpnp_session_snap_tx *tx;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof *tx, _Alignof(struct kpnp_session_snap_tx), &p);

	if (r != KPNP_OK) {
		return r;
	}
	tx = p;
	memset(tx, 0, sizeof *tx);
	s->srv->snap_tx = tx;
	return KPNP_OK;
}

/* Forgets the snapshot whose parts were being given: no pointer into the endpoint's memory is kept. */
static void parts_end(struct kpnp_session_snap_tx *tx)
{
	tx->made = NULL;
	tx->bodies = NULL;
	tx->part = 0u;
}

void kpnp_session_snap_tx_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level)
{
	struct kpnp_session_snap_tx *tx = tx_of(s);

	(void)level; /* the area keeps nothing of a level in its memory */
	if (tx == NULL) {
		return;
	}
	tx->serial = serial;
	tx->floor = tx->newest;
	tx->has_last = false;
	tx->last_tick = kpnp_tick_of(0u);
	parts_end(tx);
}

void kpnp_session_snap_tx_stats(const kpnp_session *s, kpnp_conn_stats *st)
{
	const struct kpnp_session_snap_tx *tx = tx_of(s);

	if (tx != NULL) {
		st->snaps_sent = tx->n.sent;
		st->snaps_dropped = tx->n.dropped;
	}
}

void kpnp_session_snap_tx_counts(const kpnp_session *s, kpnp_session_snap_counts *out)
{
	const struct kpnp_session_snap_tx *tx = s != NULL ? tx_of(s) : NULL;

	if (tx != NULL) {
		*out = tx->n;
	} else {
		memset(out, 0, sizeof *out);
	}
}

void kpnp_session_snap_tx_note_dropped(kpnp_session *s, uint64_t n)
{
	struct kpnp_session_snap_tx *tx = tx_of(s);

	if (tx != NULL) {
		tx->n.dropped = add_sat(tx->n.dropped, n);
	}
}

/* ---- when a snapshot may be made ---- */

bool kpnp_session_snap_tx_ready(const kpnp_session *s)
{
	return s != NULL && s->srv != NULL && kpnp_signon_phase_of(s->signon) == KPNP_PHASE_PLAYING &&
	       kpnp_session_decl_acked(s) > 0u;
}

bool kpnp_session_snap_tx_made(const kpnp_session *s)
{
	const struct kpnp_session_snap_tx *tx = s != NULL ? tx_of(s) : NULL;

	return tx != NULL && tx->has_last;
}

kpnp_result kpnp_session_snap_tx_due(const kpnp_session *s, kpnp_tick newest, uint64_t interval, bool *due)
{
	const struct kpnp_session_snap_tx *tx;

	if (due != NULL) {
		*due = false;
	}
	if (s == NULL || due == NULL || s->srv == NULL) {
		return KPNP_E_INVALID;
	}
	tx = s->srv->snap_tx;
	*due = kpnp_session_snap_tx_ready(s) && (!tx->has_last || kpnp_tick_dist(tx->last_tick, newest) >= interval);
	return KPNP_OK;
}

/* ---- making one ---- */

/* Every list of in has its pointer, or no entry. */
static bool in_lists_ok(const kpnp_session_snap_in *in)
{
	return kpnp_span_valid(in->vis) && kpnp_mspan_valid(in->out) &&
	       (in->visible != NULL || in->visible_count == 0u) && (in->class_decl != NULL || in->class_count == 0u) &&
	       (in->baseline_decl != NULL || in->baseline_count == 0u) &&
	       (in->baseline_most != NULL || in->baseline_most_count == 0u);
}

static bool in_ok(const kpnp_session_snap_in *in)
{
	return in != NULL && in->room != NULL && in->enc != NULL && in->ts != NULL && in->made != NULL &&
	       in->player.cls != NULL && in->player.row != NULL && in_lists_ok(in);
}

/* 8.3: the newest snapshot acknowledged, when it is of the current level; 0 otherwise. */
static kpnp_snap_num acked_of(const kpnp_session *s, const struct kpnp_session_snap_tx *tx)
{
	kpnp_snap_num a = kpnp_snap_num_of(0u);

	if (!kpnp_session_input_acked(s, &a) || a.v <= tx->floor.v) {
		return kpnp_snap_num_of(0u);
	}
	return a;
}

/* The encoder's input for in, on the session's level and the client's limits. KPNP_E_STATE: the level has no
   classes, or the peer's limits are not known; KPNP_E_RANGE: the snapshot numbers have run out. */
static kpnp_result enc_in_of(const kpnp_session *s, const struct kpnp_session_snap_tx *tx,
	const kpnp_session_snap_in *in, kpnp_snapenc_in *e)
{
	const kpnp_param_limits *peer = kpnp_params_peer_limits(s->params);
	uint64_t acked = kpnp_session_decl_acked(s);

	memset(e, 0, sizeof *e);
	e->ctx = kpnp_session_decl_rec_ctx(s);
	if (e->ctx == NULL || peer == NULL) {
		return KPNP_E_STATE;
	}
	if (!kpnp_snap_num_next(tx->newest, &e->number)) {
		return KPNP_E_RANGE;
	}
	e->client = in->client;
	e->level = tx->serial;
	e->acked = acked_of(s, tx);
	e->history = peer->history;
	e->max_parts = peer->max_parts;
	e->has_last = tx->has_last;
	e->last_tick = tx->last_tick;
	e->input = in->input;
	e->player = in->player;
	e->vis = in->vis;
	e->visible = in->visible;
	e->visible_count = in->visible_count;
	e->decl_acked = acked < UINT32_MAX ? (uint32_t)acked : UINT32_MAX; /* numbers are 32 bits (7.2) */
	e->decl_of = in->class_decl;
	e->decl_count = in->class_count;
	e->baseline_decl = in->baseline_decl;
	e->baseline_count = in->baseline_count;
	e->baseline_most = in->baseline_most;
	e->baseline_most_count = in->baseline_most_count;
	e->send.credit = in->room->credit;
	e->send.room = in->room->room;
	e->send.direct_max = in->room->direct_max;
	e->send.header = in->room->header;
	e->send.entry = in->room->entry;
	e->out = in->out;
	return KPNP_OK;
}

/* What a snapshot made leaves: the area's numbers, the counts and their DIAG actions, and its parts waiting to be
   given (the client may acknowledge it once its part 0 is given). */
static void tx_after(kpnp_session *s, struct kpnp_session_snap_tx *tx, const kpnp_session_snap_in *in,
	const kpnp_snapenc_in *e)
{
	const kpnp_snapenc_out *o = in->made;
	bool evicted = kpnp_tickstore_take_mark(in->ts, in->client); /* read and cleared at every snapshot */

	tx->newest = e->number;
	tx->has_last = true;
	tx->last_tick = o->tick;
	tx->n.made++;
	tx->n.held = add_sat(tx->n.held, o->held);
	if (o->base.v == 0u && e->acked.v != 0u) {
		tx->n.no_base++;
		(void)kpnp_session_note(s, (uint32_t)KPNP_DIAG_SNAP_NO_BASE, kpnp_msg_type_of(KPNP_MSG_SNAP));
	}
	if (o->base.v == 0u && evicted) {
		tx->n.evicted++;
		(void)kpnp_session_note(s, (uint32_t)KPNP_DIAG_BASE_EVICTED, kpnp_msg_type_of(KPNP_MSG_SNAP));
	}
	if (o->parts == 0u) {
		return; /* never: the encoder writes part 0 whatever the figures say */
	}
	tx->made = o;
	tx->bodies = in->out.p;
	tx->part = 0u;
	tx->credit = in->room->credit;
	tx->room = in->room->room;
	tx->header = in->room->header;
	tx->entry = in->room->entry;
	if (!kpnp_time_add(s->now, in->interval, &tx->expires)) {
		tx->expires = kpnp_time_never();
	}
	tx->group = e->number;
}

kpnp_result kpnp_session_snap_tx_begin(kpnp_session *s, const kpnp_session_snap_in *in, kpnp_time_us now)
{
	struct kpnp_session_snap_tx *tx;
	kpnp_snapenc_in e;
	kpnp_result r = kpnp_session_gate_send(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->srv == NULL || s->srv->snap_tx == NULL || !in_ok(in)) {
		return KPNP_E_INVALID;
	}
	if (!kpnp_session_snap_tx_ready(s)) {
		return KPNP_E_STATE;
	}
	tx = s->srv->snap_tx;
	r = enc_in_of(s, tx, in, &e);
	if (r != KPNP_OK) {
		return r;
	}
	/* 8.3: an acknowledgement of n drops the client's snapshots below n, before the base is chosen */
	if (e.acked.v != 0u) {
		(void)kpnp_tickstore_drop_below(in->ts, in->client, e.acked);
	}
	r = kpnp_snapenc_make(in->enc, in->ts, &e, in->made);
	if (r != KPNP_OK) {
		return r;
	}
	s->now = now;
	tx_after(s, tx, in, &e);
	return KPNP_OK;
}

/* ---- the parts ---- */

static kpnp_span part_body(const struct kpnp_session_snap_tx *tx, size_t i)
{
	size_t start = i == 0u ? 0u : tx->made->part_end[i - 1u];

	return kpnp_span_of(tx->bodies + start, tx->made->part_end[i] - start);
}

/* The DIAG action that stands for the parts from the next one on, which are forgotten. */
static void parts_forget(struct kpnp_session_snap_tx *tx, kpnp_session_action *out)
{
	const kpnp_diag_info *info = kpnp_diag_info_of((uint32_t)KPNP_DIAG_SNAP_DROPPED);

	tx->n.dropped = add_sat(tx->n.dropped, (uint64_t)(tx->made->parts - tx->part));
	parts_end(tx);
	memset(out, 0, sizeof *out);
	out->kind = KPNP_SACT_DIAG;
	out->msg_type = kpnp_msg_type_of(KPNP_MSG_SNAP);
	out->has_msg_type = true;
	out->diag = (uint32_t)KPNP_DIAG_SNAP_DROPPED;
	out->code = info != NULL ? info->code : KPNP_OK;
	out->expires = kpnp_time_never();
}

kpnp_result kpnp_session_snap_tx_next(kpnp_session *s, kpnp_session_action *out)
{
	struct kpnp_session_snap_tx *tx = tx_of(s);
	kpnp_msg_type t = kpnp_msg_type_of(KPNP_MSG_SNAP);
	kpnp_span body;
	uint64_t dgram;
	uint64_t queue;

	if (tx == NULL || tx->made == NULL) {
		return KPNP_E_STATE;
	}
	body = part_body(tx, tx->part);
	dgram = add_sat((uint64_t)tx->header, (uint64_t)kpnp_framed_size(t, body.n));
	queue = add_sat((uint64_t)tx->entry, (uint64_t)body.n);
	if (dgram > tx->credit || queue > tx->room) {
		parts_forget(tx, out); /* 8.4: a snapshot with a part missing is never used */
		return KPNP_OK;
	}
	tx->credit -= dgram;
	tx->room -= queue;
	memset(out, 0, sizeof *out);
	out->kind = KPNP_SACT_SEND_DIRECT;
	out->msg_type = t;
	out->has_msg_type = true;
	out->body = body;
	out->expires = tx->expires;
	out->group = tx->group;
	if (tx->part == 0u) {
		tx->n.sent++;
		kpnp_session_input_note_sent(s, tx->group); /* its part 0 is queued: an INPUT may name it now (8.3) */
	}
	tx->part++;
	if (tx->part == tx->made->parts) {
		parts_end(tx);
	}
	return KPNP_OK;
}

bool kpnp_session_snap_tx_waiting(const kpnp_session *s)
{
	const struct kpnp_session_snap_tx *tx = tx_of(s);

	return tx != NULL && tx->made != NULL;
}
