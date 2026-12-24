/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The level (7.1, 7.2, 11.1, 12.1): on a client, LEVEL as it arrives (the classes, tables and baselines are the decl
   area's, kpnp_session_decl.c, whose schema goes with level_arena's reset, REQ-LEVEL-006; the manifest is the files
   area's); on a server, the level batch, checked whole before its first body is sent. A level begun on either side
   begins it in every replication area. */

#include "conn/kpnp_session_impl.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "codec/kpnp_decl_set.h"
#include "conn/kpnp_session_decl.h"
#include "kpnp/codec/payload.h"

/* ---- a client's LEVEL ---- */

static kpnp_span copy_into(uint8_t *dst, kpnp_span src)
{
	if (src.n > 0u) {
		memcpy(dst, src.p, src.n);
	}
	return kpnp_span_of(dst, src.n);
}

/* 7.1, REQ-LEVEL-006: a new level: the classes and manifest of the one before are gone, and the level is kept with
   its texts in the session. The reader bounds each text below its array. */
static void level_begin(kpnp_session *s, const kpnp_level *lv)
{
	kpnp_arena_reset(s->level_arena);
	s->level = *lv;
	s->level.map = copy_into(s->map, lv->map);
	s->level.title = copy_into(s->title, lv->title);
	s->level.move_id = copy_into(s->move_id, lv->move_id);
	kpnp_params_on_level(s->params, kpnp_dur_of(lv->tick_usec));
	kpnp_session_repl_on_level(s, lv->serial);
}

/* 7.1: LEVEL (REQ-LEVEL-007, -008, -014). */
kpnp_result kpnp_session_rx_level(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	kpnp_level lv;
	kpnp_session_event *e;
	uint32_t diag = 0u;
	kpnp_result r;

	memset(&lv, 0, sizeof lv);
	lv.size = (uint32_t)sizeof lv;
	if (kpnp_level_read(body, s->own.max_entities, &lv) != KPNP_OK) {
		return kpnp_session_fail(s, KPNP_DIAG_LEVEL_BAD, t);
	}
	r = kpnp_signon_on_level(s->signon, lv.serial, &lv.game, &diag);
	if (r == KPNP_E_PROTOCOL) {
		return kpnp_session_fail(s, diag, t);
	}
	if (r != KPNP_OK) {
		return r;
	}
	level_begin(s, &lv);
	e = kpnp_session_event_push(s, KPNP_SESEV_LEVEL);
	e->serial = lv.serial;
	e->level = &s->level;
	return KPNP_OK;
}

/* ---- a server's level ---- */

/* Whether the body the dry run stopped at is one the peer could take but the scratch cannot: written again from the
   same cursor at the peer's own max_message, it does not fit the scratch. */
static bool over_scratch(kpnp_session *s, const kpnp_decl_set *set, const kpnp_decl_cursor *cur)
{
	kpnp_decl_set at_peer = *set;
	kpnp_decl_cursor c = *cur;
	kpnp_msg_type type;
	size_t len = 0u;

	at_peer.max_message = kpnp_params_peer_limits(s->params)->max_message;
	return at_peer.max_message > s->scratch_cap &&
	       kpnp_decl_write_next(&at_peer, &c, &type, kpnp_session_scratch(s), &len) == KPNP_E_BUFFER;
}

/* What a level batch sends: its bytes on stream 0 (every body framed, READY included) and its declarations (the
   bodies before READY). */
typedef struct level_size {
	uint64_t bytes;
	uint64_t decls;
} level_size;

/* The set written to its end into the scratch, at the peer's limits (and the scratch's), which *out takes; nothing
   is sent. *size is set once the end is reached, and left as it was before. */
static kpnp_result level_dry_run(kpnp_session *s, const kpnp_decl_set *set, kpnp_decl_set *out, level_size *size)
{
	const kpnp_param_limits *peer = kpnp_params_peer_limits(s->params);
	kpnp_msg_type type = kpnp_msg_type_of(0u);
	kpnp_decl_cursor cur;
	uint64_t sum = 0u;
	uint64_t decls = 0u;
	size_t len = 0u;
	kpnp_result r;

	*out = *set;
	out->max_message = peer->max_message < s->scratch_cap ? peer->max_message : s->scratch_cap;
	out->max_manifest = peer->max_manifest;
	cur.size = (uint32_t)sizeof cur;
	r = kpnp_decl_cursor_init(&cur);
	while (r == KPNP_OK) {
		r = kpnp_decl_write_next(out, &cur, &type, kpnp_session_scratch(s), &len);
		sum += r == KPNP_OK ? kpnp_framed_size(type, len) : 0u;
		decls += r == KPNP_OK ? 1u : 0u;
	}
	if (r == KPNP_E_LIMIT && over_scratch(s, out, &cur)) {
		return KPNP_E_NOMEM;
	}
	if (r != KPNP_EMPTY) {
		return r;
	}
	size->bytes = sum + kpnp_framed_size(kpnp_msg_type_of(KPNP_MSG_READY), kpnp_varint_size(set->level->serial.v));
	size->decls = decls;
	return set->level->player.v >= peer->max_entities ? KPNP_E_LIMIT : KPNP_OK;
}

static kpnp_result class_at(const kpnp_decl_set *set, size_t i, kpnp_classdef *d)
{
	const kpnp_class *c = NULL;
	kpnp_result r = set->class_at(set->user, i, &c);

	d->size = (uint32_t)sizeof *d;
	return r == KPNP_OK ? kpnp_class_info(c, d) : r;
}

/* 7.2, REQ-CLASS-006, -007, -009: whether classes a and b of one level clash: one number, one name, or both of
   kind 4. The schema keeps the rule for the classes it takes. */
static bool class_clash(const kpnp_classdef *a, const kpnp_classdef *b)
{
	return a->id.v == b->id.v || kpnp_name_eq(&a->name, &b->name) ||
	       (kpnp_session_class_kind_of(a) == KPNP_KIND_INPUT && kpnp_session_class_kind_of(b) == KPNP_KIND_INPUT);
}

/* Whether class d, number i of the set, clashes with one before it: KPNP_E_INVALID. */
static kpnp_result class_repeats(const kpnp_decl_set *set, size_t i, const kpnp_classdef *d)
{
	kpnp_classdef e;
	size_t j;

	for (j = 0u; j < i; j++) {
		kpnp_result r = class_at(set, j, &e);

		if (r != KPNP_OK) {
			return r;
		}
		if (class_clash(&e, d)) {
			return KPNP_E_INVALID;
		}
	}
	return KPNP_OK;
}

/* 7.2, REQ-CLASS-017: the classes, none clashing with one before it, then what READY needs. */
static kpnp_result level_check_classes(const kpnp_decl_set *set)
{
	uint64_t kind2 = 0u;
	uint64_t kind4 = 0u;
	kpnp_classdef d;
	size_t i;

	for (i = 0u; i < set->class_count; i++) {
		kpnp_result r = class_at(set, i, &d);

		if (r != KPNP_OK) {
			return r;
		}
		r = class_repeats(set, i, &d);
		if (r != KPNP_OK) {
			return r;
		}
		kpnp_class_kind kind = kpnp_session_class_kind_of(&d);

		kind2 += kind == KPNP_KIND_PLAYER ? 1u : 0u;
		kind4 += kind == KPNP_KIND_INPUT ? 1u : 0u;
	}
	return kpnp_signon_classes_ready(kind2, kind4) ? KPNP_OK : KPNP_E_STATE;
}

/* 7.1, 11.1: the level is the server's current one, its classes counted, READY due at the end of the batch. The
   checks before it hold the sign-on state's rules; should the state still refuse READY once the LEVEL is taken (a
   set whose classes changed between the checks and now), the session is dead: KPNP_E_CLOSED, the sign-on state's
   counters already on the new level. The replication areas then begin the level, and the batch's declarations
   end on stream 0 where its bytes, queued after every SEND_S0 action taken, end. */
static kpnp_result level_commit(kpnp_session *s, const kpnp_decl_set *set, const level_size *size)
{
	const kpnp_level *lv = set->level;
	uint32_t diag = 0u;
	kpnp_classdef d;
	size_t i;
	kpnp_result r = kpnp_signon_on_level(s->signon, lv->serial, &lv->game, &diag);

	if (r != KPNP_OK) {
		return r;
	}
	for (i = 0u; i < set->class_count; i++) {
		if (class_at(set, i, &d) == KPNP_OK) {
			kpnp_signon_note_class(s->signon, kpnp_session_class_kind_of(&d));
		}
	}
	r = kpnp_signon_on_ready(s->signon, lv->serial, &diag);
	if (r != KPNP_OK) {
		s->dead = true;
		return KPNP_E_CLOSED;
	}
	kpnp_params_on_level(s->params, kpnp_dur_of(lv->tick_usec));
	kpnp_session_repl_on_level(s, lv->serial);
	kpnp_session_decl_on_batch(s, kpnp_stream_off_of(s->s0_end.v + size->bytes));
	s->batch.set = *set;
	s->batch.cur.size = (uint32_t)sizeof s->batch.cur;
	(void)kpnp_decl_cursor_init(&s->batch.cur);
	s->batch.ready_left = true;
	s->batch.on = true;
	return KPNP_OK;
}

/* 7.1, 7.6: what leaves the connection as it was is judged before the client's limits: the set, its classes, and
   the serial and game directory the sign-on state takes (REQ-LEVEL-004, REQ-LEVEL-007); then max_classes (7.6),
   before the dry run judges the other limits. */
static kpnp_result level_judge(const kpnp_session *s, const kpnp_decl_set *set)
{
	uint32_t diag = 0u;
	kpnp_result r = set->size == (uint32_t)sizeof *set ? kpnp_decl_set_check(set) : KPNP_E_INVALID;

	if (r == KPNP_OK) {
		r = level_check_classes(set);
	}
	if (r == KPNP_OK) {
		r = kpnp_signon_level_check(s->signon, set->level->serial, &set->level->game, &diag);
	}
	if (r == KPNP_OK && set->class_count > kpnp_params_peer_limits(s->params)->max_classes) {
		r = KPNP_E_LIMIT;
	}
	return r;
}

kpnp_result kpnp_session_send_level(kpnp_session *s, const kpnp_decl_set *set, uint64_t room, kpnp_time_us now,
	uint64_t *need)
{
	kpnp_decl_set peer_set;
	level_size size = {0u, 0u};
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (set == NULL || s->side != KPNP_FROM_SERVER) {
		return KPNP_E_INVALID;
	}
	if (kpnp_signon_phase_of(s->signon) == KPNP_PHASE_INIT) {
		return KPNP_E_STATE;
	}
	memset(&peer_set, 0, sizeof peer_set);
	r = level_judge(s, set);
	if (r == KPNP_OK) {
		r = level_dry_run(s, set, &peer_set, &size);
	}
	if (need != NULL && size.bytes != 0u) {
		*need = size.bytes; /* the dry run reached the end, whatever it then said of the player */
	}
	if (r == KPNP_OK && size.bytes > room) {
		r = KPNP_E_BUFFER;
	}
	if (r == KPNP_OK) {
		r = level_commit(s, &peer_set, &size);
		s->now = now;
	}
	return r;
}

/* The batch's next body, READY after the last of the set. */
static kpnp_result batch_body(kpnp_session *s, kpnp_msg_type *type, size_t *len)
{
	kpnp_result r = kpnp_decl_write_next(&s->batch.set, &s->batch.cur, type, kpnp_session_scratch(s), len);

	if (r != KPNP_EMPTY) {
		return r;
	}
	*type = kpnp_msg_type_of(KPNP_MSG_READY);
	s->batch.ready_left = false;
	return kpnp_serial_body_write(s->batch.set.level->serial, kpnp_span_of(NULL, 0u), kpnp_session_scratch(s), len);
}

kpnp_result kpnp_session_batch_next(kpnp_session *s, kpnp_session_action *out)
{
	kpnp_msg_type type = kpnp_msg_type_of(0u);
	size_t len = 0u;
	kpnp_result r;

	if (!s->batch.on) {
		return KPNP_E_STATE;
	}
	r = batch_body(s, &type, &len);
	if (r != KPNP_OK || !s->batch.ready_left) {
		s->batch.on = false;
	}
	if (r != KPNP_OK) {
		s->dead = true; /* the sign-on state has the level READY already: the peer cannot have it now */
		return KPNP_E_CLOSED;
	}
	memset(out, 0, sizeof *out);
	out->kind = KPNP_SACT_SEND_S0;
	out->msg_type = type;
	out->has_msg_type = true;
	out->body = kpnp_span_of(s->scratch, len);
	out->expires = kpnp_time_never();
	return KPNP_OK;
}
