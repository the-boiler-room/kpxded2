/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The demo player (kpnp/kpnp.h, 13): create and destroy, the bindings, the file's bytes in, and the events out. A
   player is a client inside (kpnp_client_play.h) fed by the records of a demo; kpnp_demo_read.c reads them. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "endpoint/kpnp_client_play.h"
#include "endpoint/kpnp_demo_impl.h"
#include "endpoint/kpnp_endargs.h"
#include "endpoint/kpnp_endpump.h"
#include "kpnp/kpnp.h"

/* 13: a player has an allocator and no random port, and states what it can hold as a client does; a message figure
   it sets is one a HELLO may state and the player can hold (kpnp_client_play.h). */
static kpnp_result check_config(const kpnp_demo_player_config *cfg)
{
	kpnp_result r = kpnp_check_size(cfg->size, sizeof *cfg, sizeof *cfg);

	if (r == KPNP_OK) {
		r = kpnp_args_limits(cfg->limits, KPNP_ARGS_PLAYER);
	}
	if (r == KPNP_OK) {
		r = kpnp_args_ports(cfg->alloc, NULL, false);
	}
	if (r == KPNP_OK) {
		r = kpnp_args_arena(cfg->limits, cfg->level_arena_budget, kpnp_endpump_arena_room(cfg->limits, KPNP_ROOM_CLIENT));
	}
	if (r == KPNP_OK && !kpnp_arg_pad_zero(&cfg->pad, sizeof cfg->pad)) {
		r = KPNP_E_INVALID;
	}
	if (r == KPNP_OK && cfg->max_message != 0u &&
	    (cfg->max_message < KPNP_MAX_MESSAGE_MIN || (uint64_t)cfg->max_message > KPNP_CLI_PLAY_MESSAGE_CEIL)) {
		r = KPNP_E_INVALID;
	}
	return r;
}

/* The player's block: the struct and the buffer that holds a record, zeroed; NULL when the allocator has none. */
static kpnp_demo_player *player_block(const kpnp_demo_player_config *cfg)
{
	size_t message = kpnp_cli_player_message(cfg);
	size_t cap = kpnp_size_add(message, kpnp_size_add((size_t)DEMO_DGRAM_MAX, DEMO_HEAD_MAX));
	kpnp_endmem_layout l = {0u};
	kpnp_demo_player *p;
	size_t buf;

	(void)kpnp_endmem_place(&l, 1u, sizeof(kpnp_demo_player), _Alignof(kpnp_demo_player));
	buf = kpnp_endmem_place(&l, cap, 1u, 1u);
	p = kpnp_endmem_block(cfg->alloc, &l);
	if (p == NULL) {
		return NULL;
	}
	p->alloc = *cfg->alloc;
	p->block = l;
	p->buf = kpnp_endmem_at(p, buf);
	p->cap = cap;
	p->mode = DEMO_SIGNATURE;
	return p;
}

/* 13 */
kpnp_result kpnp_demo_player_create(const kpnp_demo_player_config *cfg, kpnp_demo_player **out)
{
	kpnp_demo_player *p;
	kpnp_result r;

	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (cfg == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_config(cfg);
	if (r != KPNP_OK) {
		return r;
	}
	p = player_block(cfg);
	if (p == NULL) {
		return KPNP_E_NOMEM;
	}
	r = kpnp_cli_player_create(cfg, &p->client);
	if (r != KPNP_OK) {
		kpnp_demo_player_destroy(p);
		return r;
	}
	*out = p;
	return KPNP_OK;
}

/* Library interface; no section of the RFC applies. */
void kpnp_demo_player_destroy(kpnp_demo_player *p)
{
	kpnp_allocator alloc;
	kpnp_endmem_layout block;

	if (p == NULL) {
		return;
	}
	kpnp_client_destroy(p->client);
	alloc = p->alloc;
	block = p->block;
	kpnp_endmem_free(&alloc, p, &block);
}

/* 7.2, 8.2 */
kpnp_result kpnp_demo_player_bind(kpnp_demo_player *p, const kpnp_class_bind *b, size_t n)
{
	kpnp_result r;

	if (p == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_class_binds(b, n);
	if (r != KPNP_OK) {
		return r;
	}
	return p->fed ? KPNP_E_STATE : kpnp_client_bind(p->client, b, n);
}

/* The bytes of the file that fit behind those not yet played, copied into the buffer; how many. The bytes played are
   dropped from the front first, but not while the client holds a backlog: an event still waiting in its session
   points into the message in the buffer it came from (a cursor over an EVENT's records, kpnp_session_events.h),
   which must stay where it is until the event is taken. */
static size_t take(kpnp_demo_player *p, kpnp_span bytes)
{
	size_t n;

	if (p->off != 0u && kpnp_cli_play_room(p->client)) {
		memmove(p->buf, p->buf + p->off, p->len - p->off);
		p->len -= p->off;
		p->off = 0u;
	}
	n = p->cap - p->len;
	if (bytes.n < n) {
		n = bytes.n;
	}
	if (n != 0u) {
		memcpy(p->buf + p->len, bytes.p, n);
		p->len += n;
	}
	return n;
}

/* 13 */
kpnp_result kpnp_demo_player_feed(kpnp_demo_player *p, kpnp_span bytes, size_t *taken)
{
	if (taken == NULL) {
		return KPNP_E_INVALID;
	}
	*taken = 0u;
	if (p == NULL || !kpnp_span_valid(bytes)) {
		return KPNP_E_INVALID;
	}
	if (p->finished) {
		return KPNP_E_STATE;
	}
	if (p->ended) {
		return KPNP_E_CLOSED;
	}
	p->fed = true;
	p->result = KPNP_OK;
	(void)kpnp_demo_play(p); /* what is held first, to make room for the bytes */
	*taken = p->ended ? bytes.n : take(p, bytes); /* what follows the end of play is ignored */
	if (!p->ended && *taken != 0u) {
		(void)kpnp_demo_play(p);
	}
	return p->result;
}

/* 13 */
kpnp_result kpnp_demo_player_finish(kpnp_demo_player *p)
{
	if (p == NULL) {
		return KPNP_E_INVALID;
	}
	if (p->ended) {
		return KPNP_E_CLOSED;
	}
	if (p->finished) {
		return KPNP_E_STATE;
	}
	p->finished = true;
	p->fed = true;
	(void)kpnp_demo_play(p);
	return KPNP_OK;
}

/* 13: the events carry the time of their record. The client's events come first; when it has none, the player plays
   on as long as that gives it some. */
kpnp_result kpnp_demo_player_next_event(kpnp_demo_player *p, kpnp_client_event *ev)
{
	kpnp_result r;

	if (p == NULL || ev == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(ev->size, sizeof *ev, sizeof *ev);
	if (r != KPNP_OK) {
		return r;
	}
	for (;;) {
		r = kpnp_client_next_event(p->client, ev);
		if (r != KPNP_EMPTY || !kpnp_demo_play(p)) {
			return r;
		}
	}
}

/* 13: the client inside the player. */
const kpnp_client *kpnp_demo_player_client(const kpnp_demo_player *p)
{
	return p != NULL ? p->client : NULL;
}
