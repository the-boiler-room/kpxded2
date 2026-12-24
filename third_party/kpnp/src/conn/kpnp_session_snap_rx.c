/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The snap_rx area (kpnp_session_snap_rx.h): a client's snapshots. */

#include "conn/kpnp_session_snap_rx.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_impl.h"
#include "kpnp/diag.h"
#include "sm/kpnp_schema.h"

struct kpnp_session_snap_rx {
	kpnp_snapdec *dec;    /* the current level's, in level_arena; NULL until the level's first SNAP */
	size_t level_budget;  /* kpnp_session_snap_rx_set_budget's; 0: none given */
	uint64_t received;    /* snapshots held complete, every level */
	uint64_t incomplete;  /* snapshots given up before they were complete, every level */
	kpnp_snap_num top;    /* the snapshot of the latest SNAP the decoder took (a part or the last); 0: none this level */
	uint64_t nobase_from; /* 8.3, 13: a snapshot with no base numbered at least this is wanted; 0: none is */
	bool building;        /* the decoder holds parts of a snapshot not yet complete */
	uint8_t did;          /* what the latest SNAP did (kpnp_session_snap_did) */
};

_Static_assert(sizeof(struct kpnp_session_snap_rx) + _Alignof(struct kpnp_session_snap_rx) - 1u <=
	               KPNP_SESSION_SNAP_RX_NEED,
	"the snap_rx area within its need");

static struct kpnp_session_snap_rx *rx_of(const kpnp_session *s)
{
	return s->cli != NULL ? s->cli->snap_rx : NULL;
}

size_t kpnp_session_snap_rx_need(const kpnp_params_config *cfg)
{
	return cfg->side == KPNP_FROM_SERVER ? 0u : KPNP_SESSION_SNAP_RX_NEED;
}

kpnp_result kpnp_session_snap_rx_create(kpnp_session *s)
{
	struct kpnp_session_snap_rx *rx;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof *rx, _Alignof(struct kpnp_session_snap_rx), &p);

	if (r != KPNP_OK) {
		return r;
	}
	rx = p;
	memset(rx, 0, sizeof *rx);
	s->cli->snap_rx = rx;
	return KPNP_OK;
}

/* A level begins: the snapshots of the level before go with it (REQ-LEVEL-006), and its decoder with level_arena. A
   snapshot still being built then is dropped with the decoder and counted in snaps_incomplete, as one given up
   (kpnp/kpnp.h, kpnp_client_snapshot_read). */
void kpnp_session_snap_rx_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level)
{
	struct kpnp_session_snap_rx *rx = s->cli->snap_rx;

	(void)serial;
	(void)level;
	rx->incomplete += rx->building ? 1u : 0u;
	rx->building = false;
	rx->dec = NULL;
	rx->top = kpnp_snap_num_of(0u);
	rx->did = (uint8_t)KPNP_SESSION_SNAP_NONE;
	rx->nobase_from = rx->nobase_from != 0u ? 1u : 0u; /* every snapshot of the new level was begun after the want */
}

void kpnp_session_snap_rx_set_budget(kpnp_session *s, size_t level_budget)
{
	struct kpnp_session_snap_rx *rx = s != NULL ? rx_of(s) : NULL;

	if (rx != NULL) {
		rx->level_budget = level_budget;
	}
}

size_t kpnp_session_snap_rx_budget(size_t level_budget, size_t held)
{
	size_t left;
	size_t reserve;

	if (level_budget == 0u) {
		return 0u;
	}
	left = held < level_budget ? level_budget - held : 0u;
	reserve = left / KPNP_SESSION_SNAP_RX_RESERVE_DIV;
	if (reserve < KPNP_SCHEMA_STAGE) {
		reserve = KPNP_SCHEMA_STAGE;
	}
	return left > reserve ? left - reserve : 1u;
}

/* ---- a SNAP ---- */

/* The level's decoder, made at its first SNAP. */
static kpnp_result rx_decoder(kpnp_session *s, struct kpnp_session_snap_rx *rx)
{
	kpnp_snapdec_config cfg;
	size_t held;
	size_t values;

	if (rx->dec != NULL) {
		return KPNP_OK;
	}
	memset(&cfg, 0, sizeof cfg);
	cfg.level = kpnp_signon_serial(s->signon);
	cfg.max_entities = s->own.max_entities;
	cfg.history = s->own.history;
	cfg.max_parts = s->own.max_parts;
	/* the reserve is of what the level arena has left once the decoder's fixed part is taken; the table values a
	   schema keeps have a part of their own, outside level_budget (kpnp_session_snap_rx_set_budget) */
	held = kpnp_size_add(kpnp_arena_held(s->level_arena), kpnp_snapdec_fixed_need(cfg.history));
	values = kpnp_schema_values_held(kpnp_session_decl_schema(s)); /* counted in the arena's held bytes */
	held = held > values ? held - values : 0u;
	cfg.budget = kpnp_session_snap_rx_budget(rx->level_budget, held);
	return kpnp_snapdec_create(s->level_arena, &cfg, &rx->dec);
}

/* The SNAP body the decoder reads, its serial first: rest is what follows the serial in the body the dispatch was
   given, and that serial is the current level's, read as a varint of the fewest bytes (6.1 refuses any other), so
   the body begins that many bytes before rest. A rest with no bytes to point at gives an empty body, which the
   decoder refuses (8.2). */
static kpnp_span rx_whole(const kpnp_session *s, kpnp_span rest)
{
	size_t k = kpnp_varint_size(kpnp_signon_serial(s->signon).v);

	if (rest.p == NULL) {
		return kpnp_span_of(NULL, 0u);
	}
	return kpnp_span_of(rest.p - k, rest.n + k);
}

/* 8.1: snapshot n is complete and held: its KPNP_SESEV_SNAPSHOT event, with its "vis" as the record. */
static kpnp_result rx_complete(kpnp_session *s, struct kpnp_session_snap_rx *rx, kpnp_snap_num n)
{
	kpnp_snapdec_snap snap;
	kpnp_session_event *e;

	if (kpnp_snapdec_get(rx->dec, n, &snap) != KPNP_OK) {
		return KPNP_E_STATE; /* a snapshot the decoder says is complete is held */
	}
	rx->received++;
	if (rx->nobase_from != 0u && kpnp_snap_num_is_none(snap.base) && n.v >= rx->nobase_from) {
		rx->nobase_from = 0u; /* a snapshot with no base begun after the want ends it */
	}
	e = kpnp_session_event_push(s, KPNP_SESEV_SNAPSHOT);
	e->snap = n;
	/* the entities held are fewer than max_entities, which the limits hold in 32 bits (4.5) */
	e->entities = snap.count < (size_t)s->own.max_entities ? (uint32_t)snap.count : s->own.max_entities;
	e->record = snap.vis;
	return KPNP_OK;
}

/* What a SNAP the decoder read with result r did (*o): a part taken that did not complete its snapshot begins or adds
   to one; one that completed it, or a snapshot given up for room, leaves none. A part discarded for any other
   reason changes nothing (kpnp_snapdec.h). */
static void rx_note(struct kpnp_session_snap_rx *rx, kpnp_result r, const kpnp_snapdec_out *o)
{
	if (r != KPNP_OK) {
		return; /* a refusal ends the connection */
	}
	if (o->diag == 0u) {
		rx->top = o->number;
		rx->building = !o->complete;
		rx->did = (uint8_t)(o->complete ? KPNP_SESSION_SNAP_COMPLETE : KPNP_SESSION_SNAP_TAKEN);
		return;
	}
	rx->did = (uint8_t)KPNP_SESSION_SNAP_DISCARDED;
	if (o->diag == KPNP_DIAG_SNAP_NO_ROOM) {
		rx->building = false;
	}
}

/* What the decoder's result r and *o make of the SNAP of type t. */
static kpnp_result rx_result(kpnp_session *s, struct kpnp_session_snap_rx *rx, kpnp_msg_type t, kpnp_result r,
	const kpnp_snapdec_out *o)
{
	/* 8.4: a snapshot given up for a newer one, and one dropped for room */
	rx->incomplete += (o->gave_up ? 1u : 0u) + (o->diag == KPNP_DIAG_SNAP_NO_ROOM ? 1u : 0u);
	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, o->diag, t);
	}
	if (r == KPNP_E_CANNOT_HOLD) {
		return KPNP_E_NOMEM; /* a snapshot with no base the pool cannot hold, nothing held: this side's fault */
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (o->diag != 0u) {
		(void)kpnp_session_note(s, o->diag, t); /* discarded without error: counted only */
	}
	return o->complete ? rx_complete(s, rx, o->number) : KPNP_OK;
}

kpnp_result kpnp_session_snap_rx_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_snap_rx *rx = rx_of(s);
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(s);
	kpnp_snapdec_out o;
	kpnp_result r;

	if (rx == NULL || ctx == NULL) {
		return KPNP_E_STATE;
	}
	rx->did = (uint8_t)KPNP_SESSION_SNAP_NONE;
	r = rx_decoder(s, rx);
	if (r != KPNP_OK) {
		return r; /* KPNP_E_NOMEM: the level's first SNAP, so nothing is held */
	}
	memset(&o, 0, sizeof o);
	r = kpnp_snapdec_part(rx->dec, ctx, rx_whole(s, body), &o);
	rx_note(rx, r, &o);
	return rx_result(s, rx, t, r, &o);
}

void kpnp_session_snap_rx_stats(const kpnp_session *s, kpnp_conn_stats *st)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);

	if (rx == NULL) {
		return;
	}
	st->snaps_received = rx->received;
	st->snaps_incomplete = rx->incomplete;
}

/* ---- the seams ---- */

bool kpnp_session_snap_rx_info(const kpnp_session *s, kpnp_session_snap_info *out)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);
	kpnp_snapdec_snap snap;
	kpnp_snapdec_row player;

	if (rx == NULL || rx->dec == NULL || rx->did != (uint8_t)KPNP_SESSION_SNAP_COMPLETE ||
	    kpnp_snapdec_get(rx->dec, rx->top, &snap) != KPNP_OK || kpnp_snapdec_row_at(&snap, 0u, &player) != KPNP_OK) {
		return false;
	}
	out->tick = snap.tick;
	out->input = snap.input;
	out->base = snap.base;
	out->player_class = player.cls;
	return true;
}

bool kpnp_session_snap_rx_newest(const kpnp_session *s, kpnp_snap_num *out)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);

	return rx != NULL && rx->dec != NULL && kpnp_snapdec_newest(rx->dec, out);
}

kpnp_session_snap_did kpnp_session_snap_rx_did(const kpnp_session *s)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);

	return rx != NULL ? (kpnp_session_snap_did)rx->did : KPNP_SESSION_SNAP_NONE;
}

/* 8.3, 13: the snapshot being built now, if any, is numbered top: only a newer one can end the want. */
void kpnp_session_snap_rx_want_nobase(kpnp_session *s)
{
	struct kpnp_session_snap_rx *rx = rx_of(s);

	if (rx != NULL) {
		rx->nobase_from = rx->top.v < UINT64_MAX ? rx->top.v + 1u : UINT64_MAX;
	}
}

bool kpnp_session_snap_rx_nobase_wanted(const kpnp_session *s)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);

	return rx != NULL && rx->nobase_from != 0u;
}

/* 13, 8.3 */
bool kpnp_session_snap_rx_recordable(const kpnp_session *s, kpnp_snap_num num, kpnp_snap_num base)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);

	if (rx == NULL || rx->nobase_from == 0u) {
		return true;
	}
	return kpnp_snap_num_is_none(base) && num.v >= rx->nobase_from;
}

/* 8.3: while a snapshot with no base is wanted, none is acknowledged, and *out is set to 0 (none). */
bool kpnp_session_snap_rx_ack(const kpnp_session *s, kpnp_snap_num *out)
{
	if (kpnp_session_snap_rx_nobase_wanted(s)) {
		*out = kpnp_snap_num_of(0u);
		return false;
	}
	return kpnp_session_snap_rx_newest(s, out);
}

kpnp_result kpnp_session_snap_rx_get(const kpnp_session *s, kpnp_snap_num n, kpnp_snapdec_snap *out)
{
	const struct kpnp_session_snap_rx *rx = rx_of(s);

	if (rx == NULL || rx->dec == NULL) {
		return KPNP_EMPTY;
	}
	return kpnp_snapdec_get(rx->dec, n, out);
}
