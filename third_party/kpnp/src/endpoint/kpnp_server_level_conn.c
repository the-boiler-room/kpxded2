/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A server's level sent to one connection (7.1, 11.1, 11.2): LEVEL, the declarations and READY, with the
   replication context the connection's session reads the level through. The level itself and its classes are
   kpnp_server_level.c's.

   The set given to the session points at a LEVEL and accessors on kpnp_server_level's stack: the session writes
   the batch to its end before the call returns (kpnp_server_level.c says why that is safe).

   The level before (11.2). What the session held for the connection goes out first (level_flush): reliable
   records and units on stream 0, before the LEVEL; unreliable ones to the direct queue. Once the LEVEL is queued,
   nothing of the level before is sent: every direct message still waiting, those included, is dropped and counted
   in direct_dropped (kpnp_delivery_direct_flush). A call that is refused queues no LEVEL and drops nothing. */

#include <string.h>

#include "conn/kpnp_delivery.h"
#include "endpoint/kpnp_server_impl.h"

/* ---- the replication context of a level sent ---- */

/* The classes of the context's level: those of the server's current level while it is the one sent. */
static const kpnp_class *lvl_class_of(void *user, kpnp_class_id id)
{
	const kpnp_srv_lvl *l = user;
	const kpnp_srv_class *k;

	if (l->gen != l->s->level_gen) {
		return NULL; /* a level begun since: the classes of this one are gone */
	}
	k = kpnp_srv_class_of(l->s, id);
	return k != NULL ? k->cls : NULL;
}

/* The tables of the context's level, as its classes. */
static kpnp_result lvl_table_of(void *user, kpnp_table_id id, kpnp_tabledef *out)
{
	const kpnp_srv_lvl *l = user;

	if (l->gen != l->s->level_gen || l->s->schema == NULL) {
		return KPNP_EMPTY;
	}
	return kpnp_schema_table(l->s->schema, id, out);
}

/* 8.2, 8.5: a server holds no base of its own to start a record it reads from; the baselines are its level's. */
static kpnp_result lvl_start_of(void *user, uint32_t start, kpnp_entity e, kpnp_class_id want, kpnp_class_id *cls,
	const kpnp_wval **row)
{
	const kpnp_srv_lvl *l = user;

	(void)want;
	if (start != KPNP_START_BASELINE || l->gen != l->s->level_gen) {
		return KPNP_EMPTY;
	}
	return kpnp_schema_baseline(l->s->schema, e, cls, row);
}

/* The client's max_entities: 0 while its limits are not known. */
static uint64_t lvl_max_entities(const kpnp_srv_slot *x)
{
	const kpnp_param_limits *peer = kpnp_params_peer_limits(kpnp_session_params(x->conn.sess));

	return peer != NULL ? peer->max_entities : 0u;
}

/* The context of the level about to be sent, for a client of max_entities. */
static void lvl_init(const kpnp_server *s, kpnp_srv_lvl *l, uint64_t max_entities)
{
	l->s = s;
	l->gen = s->level_gen;
	memset(&l->ctx, 0, sizeof l->ctx);
	l->ctx.size = (uint32_t)sizeof l->ctx;
	l->ctx.max_entities = max_entities;
	l->ctx.user = l;
	l->ctx.class_of = lvl_class_of;
	l->ctx.start_of = lvl_start_of;
	l->ctx.input_class = kpnp_schema_input_class(s->schema); /* there is one: level_gate checked kind4 */
	memset(&l->tables, 0, sizeof l->tables);
	l->tables.size = (uint32_t)sizeof l->tables;
	l->tables.user = l;
	l->tables.table_of = lvl_table_of;
}

/* The context of the level about to be sent to x, in its slot that the session is not on: its classes, tables
   and baselines, its block, empty, and the numbers of its declarations so far. The session takes them with the
   level (kpnp_session_set_level_ctx, _level_block, kpnp_session_decl_set_batch). */
static kpnp_result lvl_give(kpnp_server *s, kpnp_srv_slot *x, uint64_t max_entities)
{
	kpnp_srv_lvl *l = &x->lvl[x->lvl_cur ^ 1u];
	kpnp_result r = KPNP_OK;

	if (l->has_block) {
		kpnp_arena_reset(&l->block);
	} else {
		r = kpnp_endmem_arena(&s->mem, &l->block, s->block_budget);
		l->has_block = r == KPNP_OK;
	}
	if (r != KPNP_OK) {
		return r;
	}
	lvl_init(s, l, max_entities);
	r = kpnp_session_set_level_ctx(x->conn.sess, &l->ctx, &l->tables);
	if (r == KPNP_OK) {
		kpnp_srv_files_to_conn(s, x);
		r = kpnp_session_decl_set_batch(x->conn.sess, s->decl_n);
	}
	return r == KPNP_OK ? kpnp_session_level_block(x->conn.sess, &l->block) : r;
}

/* ---- the level sent to a connection ---- */

/* 7.1, 11.1, REQ-CLASS-017: a connection that has exchanged HELLOs and was not sent this level, and a level with
   its class of kind 4 and a class of kind 2. */
static kpnp_result level_gate(kpnp_server *s, kpnp_conn_id c, kpnp_srv_slot **out)
{
	kpnp_result r = kpnp_srv_open_conn(s, c, out);

	if (r != KPNP_OK) {
		return r;
	}
	if (!(*out)->connected || !s->have_level || s->kind4 == 0u || s->kind2 == 0u ||
	    (*out)->level_gen == s->level_gen) {
		return KPNP_E_STATE;
	}
	return KPNP_OK;
}

/* 9.1, 9.2: what was given to the connection before its LEVEL goes before it on stream 0: the records and units
   the session holds go out now (kpnp_session_flush), and their actions are taken. The flush's result is passed on:
   it is KPNP_OK, or KPNP_E_INVALID, which the server's own now cannot cause (kpnp_session.h). */
static kpnp_result level_flush(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_result r = kpnp_session_flush(x->conn.sess, s->now);

	if (r == KPNP_OK) {
		kpnp_srv_drain(s, x);
	}
	return r;
}

/* 7.1, 7.6: the level x is sent, with its serial and player, judged first for what leaves the connection as it
   was (the game directory of its levels before, which the session judges again), then against the client's
   limits (need: the first one passed). */
static kpnp_result level_judge(const kpnp_server *s, const kpnp_srv_slot *x, kpnp_entity player, kpnp_level *lv,
	kpnp_srv_need *need)
{
	const kpnp_signon *so = kpnp_session_signon(x->conn.sess);
	uint32_t diag = 0u;

	*lv = s->level;
	/* REQ-LEVEL-007: one more than the serial this connection was sent last */
	lv->serial = kpnp_level_serial_of(kpnp_signon_serial(so).v + 1u);
	lv->player = player;
	memset(need, 0, sizeof *need);
	if (kpnp_signon_level_check(so, lv->serial, &lv->game, &diag) != KPNP_OK) {
		return KPNP_E_INVALID; /* REQ-LEVEL-004 */
	}
	return kpnp_srv_limits_need(s, kpnp_params_peer_limits(kpnp_session_params(x->conn.sess)), need);
}

/* What the session's answer to the level makes of the connection and of the call. */
static kpnp_result level_result(kpnp_server *s, kpnp_srv_slot *x, kpnp_result r, uint64_t bytes,
	const kpnp_srv_need *need)
{
	switch (r) {
	case KPNP_OK:
		kpnp_srv_drain(s, x);
		(void)kpnp_delivery_direct_flush(x->conn.d); /* 11.2: the LEVEL is queued; nothing of the level before goes */
		if (kpnp_srv_ending(x)) {
			kpnp_srv_check_end(s, x); /* the session died writing the batch: closed with reason 1 */
			return KPNP_E_CLOSED;
		}
		kpnp_srv_check_end(s, x); /* the diagnostics the batch left, as kpnp_server_param does */
		x->level_gen = s->level_gen;
		x->lvl_cur ^= 1u; /* the session is on the level just sent */
		s->level_sent = true;
		return KPNP_OK;
	case KPNP_E_BUFFER:
		/* nothing queued; a level larger than the empty stream 0 queue never fits */
		return bytes > s->s0_queue ? KPNP_E_NOMEM : KPNP_E_BUFFER;
	case KPNP_E_LIMIT:
		kpnp_srv_close_need(s, x, need); /* 5.6, 7.6: the level needs more than the client's limits */
		return KPNP_E_CLOSED;
	case KPNP_E_CLOSED:
		/* the session died inside the call: no protocol error of the peer's to report */
		kpnp_srv_fault(s, x);
		kpnp_srv_check_end(s, x);
		return KPNP_E_CLOSED;
	default:
		return r; /* KPNP_E_STATE, KPNP_E_INVALID (REQ-LEVEL-004), KPNP_E_NOMEM: nothing changed */
	}
}

/* 7.1, 11.1 */
kpnp_result kpnp_server_level(kpnp_server *s, kpnp_conn_id c, kpnp_entity player)
{
	kpnp_decl_set set;
	kpnp_srv_need need;
	kpnp_schema_walks u;
	kpnp_level lv;
	kpnp_srv_slot *x = NULL;
	uint64_t bytes = 0u;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c)) {
		return KPNP_E_INVALID;
	}
	kpnp_srv_settle(s);
	r = level_gate(s, c, &x);
	if (r == KPNP_OK) {
		r = level_flush(s, x);
	}
	if (r != KPNP_OK) {
		return r;
	}
	r = level_judge(s, x, player, &lv, &need);
	if (r == KPNP_OK) {
		kpnp_srv_decl_set(s, &u, lvl_max_entities(x), &set);
		set.level = &lv;
		r = lvl_give(s, x, lvl_max_entities(x));
	}
	if (r == KPNP_OK) {
		r = kpnp_session_send_level(x->conn.sess, &set, kpnp_endpump_s0_room(&x->conn), s->now, &bytes);
	}
	return level_result(s, x, r, bytes, &need);
}
