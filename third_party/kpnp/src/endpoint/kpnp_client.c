/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client endpoint (kpnp/kpnp.h): create and destroy, the sizes a configuration selects, the connection's
   objects and the statistics. The rest is in the files kpnp_client_impl.h names. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_diag.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_snap_rx.h"
#include "endpoint/kpnp_client_impl.h"
#include "endpoint/kpnp_client_play.h"
#include "endpoint/kpnp_endargs.h"

/* A budget of 0: stream 0's send queue gets this much beyond what the connection needs. */
#define S0_DEFAULT ((size_t)65536u)
/* The least stream 0 queue: a console command, the user information and a PARAM, with room to spare. */
#define S0_MIN ((size_t)8192u)
/* A player never sends: stream 0's queue keeps what the session's own HELLO needs, and the rest of what the
   default gives is left in the connection's arena for the offers of a recording's record of kind 1. */
#define PLAYER_S0_SPARE ((size_t)8192u)
_Static_assert(S0_DEFAULT - PLAYER_S0_SPARE >= S0_MIN, "a player's stream 0 queue holds the session's own HELLO");
/* 5.5: the most a datagram, and so a record of kind 4 a player plays, holds. */
#define PLAYER_DGRAM_MAX 65535u

/* ---- the configuration ---- */

/* 4.1: 1 to KPNP_CONNECT_VERSIONS_MAX versions, each one this library implements. A version listed twice is
   refused by the connect word's writer (versions_judge). */
static bool versions_ok(const kpnp_proto_ver *v, size_t n)
{
	size_t i;

	if (v == NULL || n == 0u || n > KPNP_CONNECT_VERSIONS_MAX) {
		return false;
	}
	for (i = 0u; i < n; i++) {
		if (v[i].v != KPNP_CLI_VERSION_IMPLEMENTED) {
			return false;
		}
	}
	return true;
}

static kpnp_room_kind room_kind(const kpnp_client_config *cfg)
{
	return cfg->keep_table_values != 0u ? KPNP_ROOM_CLIENT_KEEPING : KPNP_ROOM_CLIENT;
}

static kpnp_result check_config(const kpnp_client_config *cfg)
{
	kpnp_result r = kpnp_check_size(cfg->size, sizeof *cfg, sizeof *cfg);

	if (r == KPNP_OK) {
		r = kpnp_args_limits(cfg->limits, KPNP_ARGS_CLIENT);
	}
	if (r == KPNP_OK) {
		r = kpnp_args_ports(cfg->alloc, cfg->random, true);
	}
	if (r == KPNP_OK && cfg->keep_table_values > 1u) {
		r = KPNP_E_INVALID; /* a yes-or-no member */
	}
	if (r == KPNP_OK) {
		r = kpnp_args_arena(cfg->limits, cfg->level_arena_budget,
		                    kpnp_endpump_arena_room(cfg->limits, room_kind(cfg)));
	}
	if (r == KPNP_OK) {
		r = kpnp_args_ext_offers(cfg->ext, cfg->ext_count);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (!versions_ok(cfg->versions, cfg->version_count) ||
	    (cfg->software != NULL && !kpnp_arg_text(cfg->software, 0u, KPNP_SOFTWARE_MAX))) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* What a configuration gives: the offer (its extensions still the caller's), the connect word and the sizes. */
typedef struct judged {
	kpnp_cli_offer offer;
	kpnp_delivery_limits own_d;
	uint8_t word[KPNP_WORD_MAX];
	size_t word_n;
	size_t conn_budget;
	size_t s0;
	size_t largest; /* the largest event's bytes (kpnp_endevents.h) */
} judged;

/* 4.5: the parameter state of the connection: the client's offer and chosen, the version of the accepting answer
   (for the probe at create, the preferred one). */
static void params_config(const kpnp_cli_offer *o, kpnp_proto_ver chosen, kpnp_params_config *out)
{
	memset(out, 0, sizeof *out);
	out->side = KPNP_FROM_CLIENT;
	out->own = o->own;
	memcpy(out->offered, o->versions.v, sizeof out->offered);
	out->offered_count = o->versions.count;
	out->chosen = chosen;
	out->software = o->software;
	out->ext = o->ext;
	out->ext_count = o->ext_n;
}

/* 4.1: the versions, and the word that lists them; KPNP_E_INVALID for one listed twice. */
static kpnp_result versions_judge(const kpnp_client_config *cfg, judged *j)
{
	kpnp_versions *v = &j->offer.versions;
	size_t i;

	memset(v, 0, sizeof *v);
	v->size = (uint32_t)sizeof *v;
	v->count = (uint32_t)cfg->version_count;
	for (i = 0u; i < cfg->version_count; i++) {
		v->v[i] = cfg->versions[i];
	}
	if (kpnp_connect_word_write(v, kpnp_mspan_of(j->word, sizeof j->word), &j->word_n) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* The sizes a configuration that passed its checks gives: the versions (4.1), the extension names (4.7), what the
   parameter state would refuse, and the sizes. */
static kpnp_result config_sized(const kpnp_client_config *cfg, kpnp_param_ext *ext, judged *j)
{
	kpnp_params_config probe;
	size_t fixed;
	kpnp_result r;

	memset(j, 0, sizeof *j);
	r = versions_judge(cfg, j);
	if (r == KPNP_OK) {
		r = kpnp_endpump_exts_read(cfg->ext, cfg->ext_count, ext);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_endpump_own_limits(cfg->limits, &j->offer.own, &j->own_d);
	j->largest = kpnp_endevents_largest(&j->own_d);
	j->offer.ext = ext;
	j->offer.ext_n = cfg->ext_count;
	j->offer.software = cfg->software != NULL ? kpnp_span_of(cfg->software, strlen(cfg->software))
	                                          : kpnp_span_of(NULL, 0u);
	params_config(&j->offer, j->offer.versions.v[0], &probe);
	r = kpnp_params_config_check(&probe);
	if (r != KPNP_OK) {
		return r;
	}
	fixed = kpnp_endpump_conn_fixed(KPNP_FROM_CLIENT, &j->own_d, &probe);
	j->conn_budget = cfg->conn_arena_budget != 0u ? cfg->conn_arena_budget : kpnp_size_add(fixed, S0_DEFAULT);
	if (j->conn_budget < kpnp_size_add(fixed, S0_MIN)) {
		return KPNP_E_INVALID;
	}
	j->s0 = j->conn_budget - fixed;
	return KPNP_OK;
}

/* Every check of a configuration, before anything is allocated: the arguments, then what config_sized judges. */
static kpnp_result config_judge(const kpnp_client_config *cfg, kpnp_param_ext *ext, judged *j)
{
	kpnp_result r = check_config(cfg);

	return r != KPNP_OK ? r : config_sized(cfg, ext, j);
}

kpnp_result kpnp_cli_open(kpnp_client *c, kpnp_conn_id cid, kpnp_proto_ver chosen)
{
	return kpnp_cli_open_with(c, cid, chosen, &c->offer);
}

kpnp_result kpnp_cli_open_with(kpnp_client *c, kpnp_conn_id cid, kpnp_proto_ver chosen, const kpnp_cli_offer *offer)
{
	/* 4.8: a client's peer is never in its process as far as delivery knows: the rate always applies */
	kpnp_delivery_config dc = kpnp_endpump_delivery_config(KPNP_FROM_CLIENT, cid, &c->own_d, c->s0_queue, false);
	kpnp_params_config pc;
	kpnp_result r;

	params_config(offer, chosen, &pc);
	r = kpnp_endpump_open(&c->conn, &c->conn_arena, &c->level_arena, &dc, &pc, c->now);
	if (r == KPNP_OK) {
		/* the HELLO into stream 0, for the next poll: the session takes its bindings with nothing waiting */
		kpnp_cli_drain(c);
		/* the snapshots' share of the level arena: the table values a recorder keeps have their own */
		kpnp_session_snap_rx_set_budget(c->conn.sess, c->level_budget - c->values_budget);
		if (c->values_budget != 0u) {
			kpnp_session_decl_keep_values(c->conn.sess); /* 13: a recording started in a level writes them */
		}
		r = kpnp_session_set_binds(c->conn.sess, c->binds, c->bind_n);
		memset(&c->input, 0, sizeof c->input); /* 10: no input binding before the connection's first level */
	}
	if (r != KPNP_OK) {
		kpnp_arena_reset(&c->conn_arena);
		kpnp_arena_reset(&c->level_arena);
		memset(&c->conn, 0, sizeof c->conn);
	} else {
		kpnp_cli_demo_open(c); /* 13: its own HELLO body, kept for a recording */
	}
	return r;
}

/* ---- create ---- */

/* Where each part of the block lies. */
typedef struct block_plan {
	kpnp_endmem_layout l;
	size_t ring;
	size_t largest; /* the largest event's bytes (kpnp_endevents.h) */
	size_t store;
	size_t wire;
	kpnp_endoffers_in in; /* the configuration's offers */
	kpnp_endoffers offers;
} block_plan;

static void block_plan_of(const kpnp_client_config *cfg, const kpnp_param_ext *ext, const judged *j, block_plan *p)
{
	memset(p, 0, sizeof *p);
	(void)kpnp_endmem_place(&p->l, 1u, sizeof(kpnp_client), _Alignof(kpnp_client));
	p->ring = kpnp_endmem_place(&p->l, KPNP_CLI_RING, sizeof(kpnp_cli_event), _Alignof(kpnp_cli_event));
	p->largest = j->largest;
	p->store = kpnp_endmem_place(&p->l, kpnp_endevents_bytes(p->largest), 1u, 1u);
	p->wire = kpnp_endmem_place(&p->l, KPNP_CLASS_MAX_FIELDS, sizeof(kpnp_wval), _Alignof(kpnp_wval));
	p->in.ext = ext;
	p->in.n = cfg->ext_count;
	p->in.software = cfg->software;
	kpnp_endpump_offers_place(&p->l, &p->in, &p->offers);
}

static void client_init(kpnp_client *c, const kpnp_client_config *cfg, const judged *j, const block_plan *p)
{
	kpnp_endmem_init(&c->mem, cfg->alloc);
	c->block = p->l;
	c->offer = j->offer;
	c->own_d = j->own_d;
	memcpy(c->word, j->word, j->word_n);
	c->word_n = j->word_n;
	c->state = KPNP_CLI_NEW;
	c->conn_budget = j->conn_budget;
	c->s0_queue = j->s0;
	c->ev = kpnp_endmem_at(c, p->ring);
	c->ring.cap = KPNP_CLI_RING;
	c->ring.reserve = 1u; /* the CLOSED event's */
	kpnp_endevents_init(&c->store, kpnp_endmem_at(c, p->store), p->largest);
	c->wire = kpnp_endmem_at(c, p->wire);
}

/* The connection's block with its fixed arena, and the level arena; on failure none of them is held. */
static kpnp_result client_arenas(kpnp_client *c, size_t level_budget)
{
	kpnp_endmem_layout l = {c->conn_budget};
	kpnp_result r;

	c->conn_block = kpnp_endmem_block(&c->mem.alloc, &l);
	if (c->conn_block == NULL) {
		return KPNP_E_NOMEM;
	}
	r = kpnp_endmem_arena_fixed(&c->conn_arena, kpnp_mspan_of(c->conn_block, c->conn_budget));
	if (r == KPNP_OK) {
		r = kpnp_endmem_arena(&c->mem, &c->level_arena, level_budget);
		if (r != KPNP_OK) {
			kpnp_arena_release(&c->conn_arena);
		}
	}
	if (r != KPNP_OK) {
		kpnp_endmem_free(&c->mem.alloc, c->conn_block, &l);
		c->conn_block = NULL;
	}
	return r;
}

/* The block, the connection's arena and the level arena of a judged configuration, in *out; on failure none of
   them is held. */
static kpnp_result client_build(const kpnp_client_config *cfg, const kpnp_param_ext *ext, const judged *j,
	kpnp_client **out)
{
	block_plan plan;
	kpnp_client *c;
	kpnp_result r;

	block_plan_of(cfg, ext, j, &plan);
	c = kpnp_endmem_block(cfg->alloc, &plan.l);
	if (c == NULL) {
		return KPNP_E_NOMEM;
	}
	client_init(c, cfg, j, &plan);
	c->offer.software = kpnp_endpump_offers_copy(c, &plan.offers, &plan.in, &c->offer.ext);
	c->values_budget = cfg->keep_table_values != 0u ? kpnp_endpump_values_budget(cfg->limits) : 0u;
	c->level_budget = kpnp_endpump_level_budget(cfg->limits, (size_t)cfg->limits->max_classes,
	    kpnp_endpump_arena_room(cfg->limits, room_kind(cfg)), cfg->level_arena_budget);
	r = client_arenas(c, c->level_budget);
	if (r != KPNP_OK) {
		kpnp_endmem_free(cfg->alloc, c, &plan.l);
		return r;
	}
	*out = c;
	return KPNP_OK;
}

/* 4.1 */
kpnp_result kpnp_client_create(const kpnp_client_config *cfg, kpnp_client **out)
{
	kpnp_param_ext ext[KPNP_PARAMS_MAX_EXT];
	kpnp_result r;
	judged j;

	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (cfg == NULL) {
		return KPNP_E_INVALID;
	}
	r = config_judge(cfg, ext, &j);
	return r != KPNP_OK ? r : client_build(cfg, ext, &j, out);
}

/* Library interface; no section of the RFC applies. */
void kpnp_client_destroy(kpnp_client *c)
{
	kpnp_allocator alloc;
	kpnp_endmem_layout block;
	kpnp_endmem_layout conn;

	if (c == NULL) {
		return;
	}
	kpnp_cli_demo_free(c);
	kpnp_arena_release(&c->conn_arena);
	kpnp_arena_release(&c->level_arena);
	kpnp_cli_binds_free(c);
	alloc = c->mem.alloc;
	block = c->block;
	conn.total = c->conn_budget;
	kpnp_endmem_free(&alloc, c->conn_block, &conn);
	kpnp_endmem_free(&alloc, c, &block);
}

/* ---- the statistics ---- */

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_client_conn_stats(const kpnp_client *c, kpnp_conn_stats *out)
{
	kpnp_result r;

	if (c == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_stats_check(out->size);
	if (r != KPNP_OK) {
		return r;
	}
	switch (c->state) {
	case KPNP_CLI_KPNP:
		return kpnp_endpump_stats(&c->conn, c->answered, out);
	case KPNP_CLI_ENDED:
		return kpnp_endpump_stats_frozen(&c->sum, out); /* as the CLOSED event's summary gives them */
	case KPNP_CLI_OVER:
		return KPNP_E_CLOSED;
	default:
		return KPNP_E_STATE; /* before the accepting answer there is no connection */
	}
}

/* 13 */
size_t kpnp_cli_player_message(const kpnp_demo_player_config *cfg)
{
	const kpnp_limits *l = cfg->limits;
	uint64_t cap = l->max_table_bytes > l->max_manifest ? l->max_table_bytes : l->max_manifest;

	if (cfg->max_message != 0u) {
		return cfg->max_message;
	}
	if (cap < KPNP_CLI_PLAY_MESSAGE_FLOOR) {
		cap = KPNP_CLI_PLAY_MESSAGE_FLOOR;
	}
	return (size_t)(cap > KPNP_CLI_PLAY_MESSAGE_CEIL ? KPNP_CLI_PLAY_MESSAGE_CEIL : cap);
}

/* 13: what a player's connection is sized by: the limits it holds, and the members both sides send at the least
   the delivery takes, since a player sends and receives no datagram. */
static void player_limits(const kpnp_demo_player_config *cfg, kpnp_limits *out)
{
	*out = *cfg->limits;
	out->mtu = KPNP_MTU_MIN;
	out->rate = kpnp_rate_of(KPNP_PRE_HELLO_RATE);
	out->window = KPNP_WINDOW_MIN;
	out->max_message = KPNP_MAX_MESSAGE_MIN;
	out->ack_delay = kpnp_dur_of(0u);
}

/* 13 */
kpnp_result kpnp_cli_player_create(const kpnp_demo_player_config *cfg, kpnp_client **out)
{
	kpnp_param_ext ext[KPNP_PARAMS_MAX_EXT];
	const kpnp_proto_ver version = kpnp_proto_ver_of(KPNP_CLI_VERSION_IMPLEMENTED);
	kpnp_client_config cc;
	kpnp_limits lim;
	judged j;
	kpnp_result r;

	*out = NULL;
	player_limits(cfg, &lim);
	memset(&cc, 0, sizeof cc);
	cc.size = (uint32_t)sizeof cc;
	cc.limits = &lim;
	cc.alloc = cfg->alloc;
	cc.level_arena_budget = cfg->level_arena_budget;
	cc.versions = &version;
	cc.version_count = 1u;
	r = config_sized(&cc, ext, &j);
	if (r == KPNP_OK) {
		/* 13: an event as long as a stream 0 message the player plays, or a record of kind 4, is given whole; the
		   delivery keeps the least, since nothing arrives through it */
		size_t message = kpnp_cli_player_message(cfg);

		j.offer.own.max_message = message;
		j.largest = message > PLAYER_DGRAM_MAX ? message : PLAYER_DGRAM_MAX;
		r = client_build(&cc, ext, &j, out);
	}
	if (r == KPNP_OK) {
		(*out)->player = true;
		(*out)->s0_queue -= PLAYER_S0_SPARE;
	}
	return r;
}
