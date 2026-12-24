/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 5.2: finding the connection of a datagram, by the five tests in their order; and a pending connection's first
   datagram, which gives it its arena, its delivery and its session (it is promoted) when the datagram is received,
   and leaves it pending, with nothing taken, when the datagram is discarded. */

#include <string.h>

#include "endpoint/kpnp_server_impl.h"
#include "kpnp/codec/header.h"

bool kpnp_srv_addr_eq(const kpnp_addr *a, const kpnp_addr *b, bool with_port)
{
	return a->family == b->family && a->scope_id == b->scope_id && memcmp(a->ip, b->ip, sizeof a->ip) == 0 &&
	       (!with_port || a->port == b->port);
}

/* ---- promotion ---- */

/* The connection's parts, its delivery and its started session. */
static kpnp_result conn_objects(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_delivery_config dc = kpnp_endpump_delivery_config(KPNP_FROM_SERVER, x->cid, &s->own_d, s->s0_queue,
		x->addr.family == KPNP_AF_LOCAL);
	kpnp_params_config pc;

	kpnp_srv_session_config(s, x, &pc);
	return kpnp_endpump_open(&x->conn, &x->conn_arena, &x->level_arena, &dc, &pc, s->now);
}

/* 4.2: the pending connection x takes its memory: one block of the connection budget, a fixed arena over it, so
   that what a connection needs is known to the byte (no chunk records, no stranded chunk tails). KPNP_DISCARDED
   while the connection table is full. */
static kpnp_result promote(kpnp_server *s, kpnp_srv_slot *x)
{
	kpnp_endmem_layout l = {s->conn_budget};
	kpnp_result r;

	if (s->n_mem >= s->max_conn) {
		return KPNP_DISCARDED;
	}
	x->block = kpnp_endmem_block(&s->mem.alloc, &l);
	if (x->block == NULL) {
		return KPNP_E_NOMEM;
	}
	r = kpnp_endmem_arena_fixed(&x->conn_arena, kpnp_mspan_of(x->block, s->conn_budget));
	if (r == KPNP_OK) {
		r = kpnp_endmem_arena_fixed(&x->level_arena, kpnp_mspan_of(NULL, 0u));
	}
	if (r != KPNP_OK) {
		kpnp_endmem_free(&s->mem.alloc, x->block, &l);
		x->block = NULL;
		return r;
	}
	x->has_mem = true;
	s->n_mem++;
	r = conn_objects(s, x);
	if (r != KPNP_OK) {
		kpnp_srv_slot_unmem(s, x);
	}
	return r;
}

/* ---- delivering a datagram to its connection ---- */

/* 5.2 test 3: the sender's port, when the datagram was received and is the newest. */
static void move_port(const kpnp_server *s, kpnp_srv_slot *x, const kpnp_addr *from)
{
	if (!kpnp_delivery_rx_was_newest(x->conn.d) || x->addr.port == from->port) {
		return;
	}
	x->addr.port = from->port;
	/* refused never: the code survives, and s->now is the time the datagram was just given at */
	(void)kpnp_delivery_note_survived(x->conn.d, KPNP_DIAG_PORT_MOVED, KPNP_OK, NULL, s->now);
}

/* 5.1: a pending connection takes only a datagram with its header and identifier; anything else is discarded
   before any memory is taken (4.2). */
static bool pending_header_ok(const kpnp_srv_slot *x, kpnp_span d)
{
	kpnp_header h;
	size_t len = 0u;

	memset(&h, 0, sizeof h);
	h.size = (uint32_t)sizeof h;
	return kpnp_header_decode(d, false, &h, &len) == KPNP_OK && kpnp_conn_id_eq(h.conn, x->cid);
}

/* A pending connection's datagram: promoted when it is received, left pending (and its memory given back) when it
   is discarded. */
static kpnp_result deliver_pending(kpnp_server *s, kpnp_srv_slot *x, kpnp_span d)
{
	kpnp_result r;

	if (!pending_header_ok(x, d)) {
		return KPNP_DISCARDED;
	}
	r = promote(s, x);
	if (r != KPNP_OK) {
		return r;
	}
	r = kpnp_endpump_receive(&x->conn, d, s->now);
	if (r != KPNP_OK && r != KPNP_E_PROTOCOL) {
		kpnp_srv_slot_unmem(s, x);
		return KPNP_DISCARDED;
	}
	kpnp_srv_set_state(s, x, KPNP_SLOT_ACTIVE);
	return r;
}

/* 5.2 tests 2 and 3: the datagram belongs to x; test3 when it was found by its identifier. */
static kpnp_result deliver(kpnp_server *s, kpnp_srv_slot *x, const kpnp_addr *from, kpnp_span d, bool test3)
{
	kpnp_result r;

	if (d.n > KPNP_ENDPUMP_DGRAM_MAX) {
		return KPNP_DISCARDED;
	}
	if (x->state == KPNP_SLOT_PENDING) {
		r = deliver_pending(s, x, d);
	} else {
		if (x->conn.backlog) {
			kpnp_srv_feed(s, x);
		}
		r = x->conn.backlog && !kpnp_endpump_can_carry(&x->conn, d) ? KPNP_DISCARDED
			: kpnp_endpump_receive(&x->conn, d, s->now);
	}
	if (r != KPNP_OK && r != KPNP_E_PROTOCOL) {
		/* 5.1: no effect; KPNP_E_CLOSED: the connection has ended (5.6), and the backlog fed above may have been
		   the last that kept its ending event back; KPNP_E_NOMEM: nothing was taken */
		kpnp_srv_check_end(s, x);
		return r == KPNP_E_NOMEM ? r : KPNP_DISCARDED;
	}
	if (test3) {
		move_port(s, x, from);
	}
	kpnp_srv_feed(s, x);
	kpnp_srv_check_end(s, x);
	return KPNP_OK; /* a protocol error closes this connection only */
}

/* The pending or active connection test 2 or test 3 finds. */
static kpnp_srv_slot *find(kpnp_server *s, const kpnp_addr *from, kpnp_span d, bool *test3)
{
	kpnp_conn_id cid = kpnp_conn_id_of(0u);
	bool shaped = kpnp_header_peek(d, &cid) == KPNP_OK;
	size_t i;

	for (i = 0u; i < s->n_slots; i++) {
		kpnp_srv_slot *x = &s->slot[i];

		if ((x->state == KPNP_SLOT_PENDING || x->state == KPNP_SLOT_ACTIVE) && kpnp_srv_addr_eq(&x->addr, from, true)) {
			*test3 = false;
			return x;
		}
	}
	for (i = 0u; i < s->n_slots && shaped; i++) {
		kpnp_srv_slot *x = &s->slot[i];

		if ((x->state == KPNP_SLOT_PENDING || x->state == KPNP_SLOT_ACTIVE) && kpnp_conn_id_eq(x->cid, cid) &&
		    kpnp_srv_addr_eq(&x->addr, from, false)) {
			*test3 = true;
			return x;
		}
	}
	return NULL;
}

/* 5.1, 5.2 */
kpnp_result kpnp_server_datagram(kpnp_server *s, const kpnp_addr *from, kpnp_span d, kpnp_time_us now)
{
	kpnp_srv_slot *x;
	bool test3 = false;
	kpnp_result r;

	if (s == NULL || from == NULL || !kpnp_span_valid(d)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_srv_check_addr(from);
	if (r == KPNP_OK) {
		r = kpnp_srv_enter(s, now);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_srv_expire(s);
	/* test 1: a connectionless packet of protocol 32 */
	if (d.n >= 4u && d.p[0] == 0xFFu && d.p[1] == 0xFFu && d.p[2] == 0xFFu && d.p[3] == 0xFFu) {
		return KPNP_NOT_MINE;
	}
	x = find(s, from, d, &test3);
	if (x != NULL) {
		return deliver(s, x, from, d, test3);
	}
	/* test 4: a connection ended less than five seconds ago; test 5: protocol 32's */
	return kpnp_srv_quarantined(s, from, d) ? KPNP_DISCARDED : KPNP_NOT_MINE;
}
