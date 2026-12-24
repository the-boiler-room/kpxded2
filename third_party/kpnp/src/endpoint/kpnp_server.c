/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server endpoint (kpnp/kpnp.h): create and destroy, the sizes a configuration of zeros selects, the
   statistics of a connection. The rest is in the files kpnp_server_impl.h names. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_diag.h"
#include "endpoint/kpnp_endargs.h"
#include "endpoint/kpnp_server_impl.h"

/* A budget of 0: stream 0's send queue gets this much beyond what the connection needs. */
#define S0_DEFAULT ((size_t)262144u)
/* The least stream 0 queue: the largest CLASSDEF (255 fields, 26622 bytes), a LEVEL and READY. */
#define S0_MIN ((size_t)34816u)

/* ---- the configuration as the levels below take it ---- */

/* 4.5: the parameter state a connection starts from: this server's values and offers, and the client's connect
   word (versions as read, and the one chosen). */
static void params_config(const kpnp_param_limits *own, const kpnp_param_ext *ext, size_t ext_n, kpnp_span software,
	kpnp_params_config *out)
{
	memset(out, 0, sizeof *out);
	out->side = KPNP_FROM_SERVER;
	out->own = *own;
	out->offered[0] = kpnp_proto_ver_of(1u);
	out->offered_count = 1u;
	out->chosen = kpnp_proto_ver_of(1u);
	out->software = software;
	out->ext = ext;
	out->ext_count = ext_n;
}

void kpnp_srv_session_config(const kpnp_server *s, const kpnp_srv_slot *x, kpnp_params_config *out)
{
	params_config(&s->own, s->ext, s->ext_n, s->software, out);
	memcpy(out->offered, x->offered.v, sizeof out->offered);
	out->offered_count = x->offered.count;
	out->chosen = x->version;
}

/* ---- create ---- */

/* The sizes a configuration gives, its zeros replaced by the defaults (kpnp/kpnp.h, kpnp_server_config). */
typedef struct sizes {
	size_t max_pending;
	size_t quarantine;
	size_t conn_budget;
	size_t s0;
	size_t n_slots;
	size_t ring;
	size_t largest;    /* the largest event's bytes (kpnp_endevents.h) */
	size_t block;      /* a connection's level block */
} sizes;

static kpnp_result sizes_of(const kpnp_server_config *cfg, const kpnp_delivery_limits *own,
	const kpnp_params_config *probe, sizes *z)
{
	size_t fixed = kpnp_endpump_conn_fixed(KPNP_FROM_SERVER, own, probe);

	z->max_pending = cfg->max_pending != 0u ? cfg->max_pending : cfg->max_connections;
	z->n_slots = kpnp_size_add(cfg->max_connections, z->max_pending);
	z->quarantine = cfg->quarantine != 0u ? cfg->quarantine : kpnp_size_mul(2u, z->n_slots);
	z->conn_budget = cfg->conn_arena_budget != 0u ? cfg->conn_arena_budget : kpnp_size_add(fixed, S0_DEFAULT);
	z->ring = kpnp_size_add(z->n_slots, 2u * KPNP_ENDPUMP_STEP + KPNP_SRV_RING_SPARE);
	z->largest = kpnp_endevents_largest(own);
	z->block = kpnp_srv_level_block(cfg->tick_store_budget, cfg->max_connections);
	/* 5.6: every connection can end at once, and each ending takes a quarantine entry */
	if (z->quarantine < z->n_slots || z->conn_budget < kpnp_size_add(fixed, S0_MIN)) {
		return KPNP_E_INVALID;
	}
	z->s0 = z->conn_budget - fixed;
	return KPNP_OK;
}

/* Where each part of the block lies. */
typedef struct block_plan {
	kpnp_endmem_layout l;
	size_t slot;
	size_t quar;
	size_t ring;
	size_t el;
	size_t fd;
	size_t wire;
	size_t store;
	kpnp_endoffers_in in; /* the configuration's offers */
	kpnp_endoffers offers;
} block_plan;

static void block_plan_of(const kpnp_server_config *cfg, const kpnp_param_ext *ext, const sizes *z, block_plan *p)
{
	memset(p, 0, sizeof *p);
	(void)kpnp_endmem_place(&p->l, 1u, sizeof(kpnp_server), _Alignof(kpnp_server));
	p->slot = kpnp_endmem_place(&p->l, z->n_slots, sizeof(kpnp_srv_slot), _Alignof(kpnp_srv_slot));
	p->quar = kpnp_endmem_place(&p->l, z->quarantine, sizeof(kpnp_srv_quar), _Alignof(kpnp_srv_quar));
	p->ring = kpnp_endmem_place(&p->l, z->ring, sizeof(kpnp_srv_event), _Alignof(kpnp_srv_event));
	p->el = kpnp_endmem_place(&p->l, KPNP_CLASS_MAX_FIELDS, sizeof(kpnp_bind_elem), _Alignof(kpnp_bind_elem));
	p->fd = kpnp_endmem_place(&p->l, KPNP_CLASS_MAX_FIELDS, sizeof(kpnp_fielddef), _Alignof(kpnp_fielddef));
	p->wire = kpnp_endmem_place(&p->l, KPNP_CLASS_MAX_FIELDS, sizeof(kpnp_wval), _Alignof(kpnp_wval));
	p->store = kpnp_endmem_place(&p->l, kpnp_endevents_bytes(z->largest), 1u, 1u);
	p->in.ext = ext;
	p->in.n = cfg->ext_count;
	p->in.software = cfg->software;
	kpnp_endpump_offers_place(&p->l, &p->in, &p->offers);
}

static void server_init(kpnp_server *s, const kpnp_server_config *cfg, const sizes *z, const block_plan *p)
{
	kpnp_endmem_init(&s->mem, cfg->alloc);
	s->random = *cfg->random;
	s->block = p->l;
	kpnp_endpump_own_limits(cfg->limits, &s->own, &s->own_d);
	s->versions.size = (uint32_t)sizeof s->versions;
	s->versions.count = 1u;
	s->versions.v[0] = kpnp_proto_ver_of(1u);
	s->max_conn = cfg->max_connections;
	s->max_pending = z->max_pending;
	s->conn_budget = z->conn_budget;
	s->s0_queue = z->s0;
	s->slot = kpnp_endmem_at(s, p->slot);
	s->n_slots = z->n_slots;
	s->quar = kpnp_endmem_at(s, p->quar);
	s->quar_cap = z->quarantine;
	s->ev = kpnp_endmem_at(s, p->ring);
	s->ring.cap = z->ring;
	s->ring.reserve = z->n_slots;
	s->el = kpnp_endmem_at(s, p->el);
	s->fd = kpnp_endmem_at(s, p->fd);
	s->wire = kpnp_endmem_at(s, p->wire);
	kpnp_endevents_init(&s->store, kpnp_endmem_at(s, p->store), z->largest);
	s->block_budget = z->block;
	s->tick_budget = cfg->tick_store_budget;
	s->handed = SIZE_MAX;
	s->ext_n = cfg->ext_count;
}

/* Every check of a configuration, before anything is allocated: the arguments, the extension names (4.7), what
   the parameter state would refuse, and the sizes. */
static kpnp_result config_judge(const kpnp_server_config *cfg, kpnp_param_ext *ext, sizes *z)
{
	kpnp_param_limits own;
	kpnp_delivery_limits own_d;
	kpnp_params_config probe;
	kpnp_span software;
	kpnp_result r = kpnp_srv_check_config(cfg);

	if (r == KPNP_OK) {
		r = kpnp_endpump_exts_read(cfg->ext, cfg->ext_count, ext);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_endpump_own_limits(cfg->limits, &own, &own_d);
	software = cfg->software != NULL ? kpnp_span_of(cfg->software, strlen(cfg->software)) : kpnp_span_of(NULL, 0u);
	params_config(&own, ext, cfg->ext_count, software, &probe);
	r = kpnp_params_config_check(&probe);
	return r == KPNP_OK ? sizes_of(cfg, &own_d, &probe, z) : r;
}

/* 4.2 */
kpnp_result kpnp_server_create(const kpnp_server_config *cfg, kpnp_server **out)
{
	kpnp_param_ext ext[KPNP_PARAMS_MAX_EXT];
	block_plan plan;
	kpnp_server *s;
	kpnp_result r;
	sizes z;

	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (cfg == NULL) {
		return KPNP_E_INVALID;
	}
	r = config_judge(cfg, ext, &z);
	if (r != KPNP_OK) {
		return r;
	}
	block_plan_of(cfg, ext, &z, &plan);
	s = kpnp_endmem_block(cfg->alloc, &plan.l);
	if (s == NULL) {
		return KPNP_E_NOMEM;
	}
	server_init(s, cfg, &z, &plan);
	s->software = kpnp_endpump_offers_copy(s, &plan.offers, &plan.in, &s->ext);
	r = kpnp_endmem_arena(&s->mem, &s->level_arena,
		kpnp_endpump_level_budget(cfg->limits, KPNP_ENDPUMP_SERVER_CLASSES,
			kpnp_endpump_arena_room(cfg->limits, KPNP_ROOM_SERVER), cfg->level_arena_budget));
	if (r != KPNP_OK) {
		kpnp_endmem_free(cfg->alloc, s, &plan.l);
		return r;
	}
	*out = s;
	return KPNP_OK;
}

/* Library interface; no section of the RFC applies. */
void kpnp_server_destroy(kpnp_server *s)
{
	kpnp_allocator alloc;
	kpnp_endmem_layout block;
	size_t i;

	if (s == NULL) {
		return;
	}
	for (i = 0u; i < s->n_slots; i++) {
		kpnp_srv_slot_unmem(s, &s->slot[i]);
	}
	kpnp_srv_tick_release(s);
	kpnp_arena_release(&s->level_arena);
	alloc = s->mem.alloc;
	block = s->block;
	kpnp_endmem_free(&alloc, s, &block);
}

/* ---- the statistics ---- */

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_server_conn_stats(const kpnp_server *s, kpnp_conn_id c, kpnp_conn_stats *out)
{
	const kpnp_srv_slot *x;
	kpnp_result r;

	if (s == NULL || !kpnp_conn_id_valid(c) || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_stats_check(out->size);
	if (r != KPNP_OK) {
		return r;
	}
	/* an ended connection gives what its summary froze, a pending one zeros with its opened and age, an active one
	   (closing or not) its live counters */
	x = kpnp_srv_find(s, c);
	if (x == NULL) {
		return KPNP_E_CLOSED;
	}
	if (x->state == KPNP_SLOT_ENDED) {
		return kpnp_endpump_stats_frozen(&x->sum, out);
	}
	if (x->state == KPNP_SLOT_PENDING) {
		return kpnp_endpump_stats_none(x->opened, s->now, out);
	}
	return kpnp_endpump_stats(&x->conn, x->opened, out);
}
