/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The server's argument checks (kpnp/kpnp.h): what a call refuses before it looks at the server. Each refuses misuse
   with KPNP_E_INVALID and a size member it does not accept with KPNP_E_STRUCT_SIZE, and writes nothing. */

#include <string.h>

#include "endpoint/kpnp_endargs.h"
#include "endpoint/kpnp_server_impl.h"
#include "kpnp/registry.h"

/* An IPv4 address in its one form: ip[4] to ip[15] and scope_id zero (kpnp/kpnp.h, kpnp_addr). */
static bool ipv4_canonical(const kpnp_addr *a)
{
	size_t i;

	for (i = 4u; i < sizeof a->ip; i++) {
		if (a->ip[i] != 0u) {
			return false;
		}
	}
	return a->scope_id == 0u;
}

/* 4.8, 5.2: an address of a family this library knows; the size first, a zero pad, and an IPv4 address in its one
   form. */
kpnp_result kpnp_srv_check_addr(const kpnp_addr *a)
{
	kpnp_result r = kpnp_check_size(a->size, sizeof *a, sizeof *a);

	if (r != KPNP_OK) {
		return r;
	}
	if ((a->family != KPNP_AF_LOCAL && a->family != KPNP_AF_IPV4 && a->family != KPNP_AF_IPV6) ||
	    !kpnp_arg_pad_zero(&a->pad, sizeof a->pad)) {
		return KPNP_E_INVALID;
	}
	return (a->family == KPNP_AF_IPV4 && !ipv4_canonical(a)) ? KPNP_E_INVALID : KPNP_OK;
}

kpnp_result kpnp_srv_check_config(const kpnp_server_config *cfg)
{
	kpnp_result r = kpnp_check_size(cfg->size, sizeof *cfg, sizeof *cfg);

	if (r == KPNP_OK) {
		r = kpnp_args_limits(cfg->limits, KPNP_ARGS_SERVER);
	}
	if (r == KPNP_OK) {
		r = kpnp_args_ports(cfg->alloc, cfg->random, true);
	}
	if (r == KPNP_OK) {
		r = kpnp_args_arena(cfg->limits, cfg->level_arena_budget, kpnp_endpump_arena_room(cfg->limits, KPNP_ROOM_SERVER));
	}
	if (r == KPNP_OK) {
		r = kpnp_args_ext_offers(cfg->ext, cfg->ext_count);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(&cfg->pad, sizeof cfg->pad) || cfg->max_connections == 0u ||
	    (cfg->software != NULL && !kpnp_arg_text(cfg->software, 0u, KPNP_SOFTWARE_MAX))) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 4.1: the request is a connectionless packet of protocol 32 (it begins with FF FF FF FF), whose line the library
   can find; the connect word in it is looked for by the one argument split (kpnp/codec/negotiate.h). */
static kpnp_result check_request(kpnp_span request)
{
	kpnp_span word;
	kpnp_result r;

	if (!kpnp_span_valid(request)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_connect_word_find(request, &word);
	return (r == KPNP_OK || r == KPNP_EMPTY) ? KPNP_OK : KPNP_E_INVALID;
}

/* 4.3: a text for the user holds no byte 0xFF, which ends a protocol 32 reader's line. */
static bool refusal_text_ok(const char *t)
{
	return t == NULL || (kpnp_arg_text(t, 0u, KPNP_ANSWER_TEXT_MAX) && strchr(t, '\xff') == NULL);
}

kpnp_result kpnp_srv_check_connect_req(const kpnp_connect_req *q)
{
	kpnp_result r = kpnp_check_size(q->size, sizeof *q, sizeof *q);

	if (r == KPNP_OK && q->from == NULL) {
		r = KPNP_E_INVALID;
	}
	if (r == KPNP_OK) {
		r = kpnp_srv_check_addr(q->from);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(&q->pad, sizeof q->pad) || check_request(q->request) != KPNP_OK ||
	    !refusal_text_ok(q->refusal_text)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 7.2, 7.3: one field: its pads, a form this document defines (any other is a protocol error), a param in the
   range 7.3 gives its encoding, and the binding it points to, alone. */
static kpnp_result check_field_desc(const kpnp_field_desc *f)
{
	const kpnp_reg_encoding *e = kpnp_reg_encoding_find(f->form, f->enc);

	if (!kpnp_arg_pad_zero(&f->pad, sizeof f->pad) || !kpnp_arg_pad_zero(&f->pad_end, sizeof f->pad_end) ||
	    f->form > 2u || f->bind == NULL) {
		return KPNP_E_INVALID;
	}
	if (e != NULL && e->has_param_range != 0u && (f->param < e->param_min || f->param > e->param_max)) {
		return KPNP_E_INVALID;
	}
	return kpnp_args_field_bind(f->bind);
}

static kpnp_result check_field_descs(const kpnp_field_desc *f, size_t n)
{
	kpnp_result r = kpnp_arg_array(f, n, sizeof *f, sizeof *f);
	size_t i;

	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_field_desc one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(f, i));
		r = check_field_desc(&one);
	}
	return r;
}

/* 7.2: a client event class has a rate of at least 1, any other class a rate of 0. */
static kpnp_result check_class_desc(const kpnp_class_desc *d)
{
	bool rate_ok = d->kind == KPNP_KIND_CLIENT_EVENT ? d->rate >= 1u : d->rate == 0u;
	kpnp_result r;

	if (!kpnp_arg_class(d->id) || !kpnp_args_kind(d->kind) || !rate_ok) {
		return KPNP_E_INVALID;
	}
	if (!kpnp_arg_text(d->name, 1u, KPNP_NAME_MAX) || d->field_count > KPNP_CLASS_MAX_FIELDS) {
		return KPNP_E_INVALID;
	}
	r = check_field_descs(d->fields, d->field_count);
	if (r == KPNP_OK) {
		kpnp_args_binds b;

		b.base = d->fields;
		b.n = d->field_count;
		b.descs = true;
		r = kpnp_args_class_fields(&b, d->row_size); /* inside the row, no byte or name twice */
	}
	return r;
}

/* 7.2: every class, each alone, checked for misuse. Whether its bindings hold its fields is judged when the class
   is compiled (kpnp_server_classes), after every class has passed this, so that a misuse is never reported as a
   declaration the server cannot hold. */
kpnp_result kpnp_srv_check_classes(const kpnp_class_desc *c, size_t n)
{
	kpnp_result r = kpnp_arg_array(c, n, sizeof *c, sizeof *c);
	size_t i;

	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_class_desc one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(c, i));
		r = check_class_desc(&one);
	}
	return r;
}

/* 7.5 */
kpnp_result kpnp_srv_check_table_desc(const kpnp_table_desc *t)
{
	if (!kpnp_arg_table(t->id) || !kpnp_arg_text(t->name, 1u, KPNP_NAME_MAX) ||
	    !kpnp_arg_pad_zero(&t->pad, sizeof t->pad)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 12.1 */
kpnp_result kpnp_srv_check_manifest_entry(const kpnp_manifest_entry *e)
{
	if (!kpnp_arg_pad_zero(&e->pad, sizeof e->pad) || !kpnp_arg_pad_zero(&e->pad_end, sizeof e->pad_end) ||
	    !kpnp_arg_text(e->path, 1u, KPNP_PATH_MAX)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 7.1: the strings and their lengths, and the tick length. */
kpnp_result kpnp_srv_check_level_desc(const kpnp_level_desc *d)
{
	kpnp_result r = kpnp_check_size(d->size, sizeof *d, sizeof *d);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(&d->pad, sizeof d->pad) || d->tick_len.v < KPNP_TICK_USEC_MIN ||
	    d->tick_len.v > KPNP_TICK_USEC_MAX) {
		return KPNP_E_INVALID;
	}
	if (!kpnp_arg_text(d->game, 1u, KPNP_GAMEDIR_MAX) || !kpnp_arg_text(d->map, 0u, KPNP_MAP_MAX) ||
	    !kpnp_arg_text(d->title, 0u, KPNP_TITLE_MAX) || !kpnp_arg_text(d->movement, 1u, KPNP_NAME_MAX)) {
		return KPNP_E_INVALID;
	}
	if (!kpnp_span_valid(d->move_id) || d->move_id.n > KPNP_MOVE_ID_MAX) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 8.1: the rows of a tick. */
kpnp_result kpnp_srv_check_rows(const kpnp_rows *w)
{
	kpnp_result r = kpnp_check_size(w->size, sizeof *w, sizeof *w);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(&w->pad, sizeof w->pad) || (w->count != 0u && (w->base == NULL ||
	    w->class_of == NULL))) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 8.1: the entity numbers of a view in strictly rising order (kpnp/kpnp.h, kpnp_view). */
static bool visible_rising(const kpnp_entity *e, size_t n)
{
	size_t i;

	for (i = 1u; i < n; i++) {
		if (e[i].v <= e[i - 1u].v) {
			return false;
		}
	}
	return true;
}

/* 8.1: a client's view; visible in rising order (what the client can hold is judged with the connection). */
kpnp_result kpnp_srv_check_view(const kpnp_view *v)
{
	kpnp_result r = kpnp_check_size(v->size, sizeof *v, sizeof *v);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_class(v->player_class) || !kpnp_span_valid(v->vis) ||
	    !kpnp_arg_pad_zero(&v->pad, sizeof v->pad) ||
	    (v->visible == NULL && v->visible_count != 0u)) {
		return KPNP_E_INVALID;
	}
	return visible_rising(v->visible, v->visible_count) ? KPNP_OK : KPNP_E_INVALID;
}

/* 9.1: the row may be NULL (a class whose row size is 0); the library checks that against the class. */
kpnp_result kpnp_srv_check_event_out(const kpnp_event_out *e)
{
	kpnp_result r = kpnp_check_size(e->size, sizeof *e, sizeof *e);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_class(e->cls) || !kpnp_arg_flag(e->reliable) || !kpnp_arg_pad_zero(&e->pad, sizeof e->pad) ||
	    !kpnp_arg_pad_zero(&e->pad_end, sizeof e->pad_end)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 9.2, 9.3 */
kpnp_result kpnp_srv_check_game_bytes(const kpnp_game_bytes *g)
{
	kpnp_result r = kpnp_check_size(g->size, sizeof *g, sizeof *g);

	if (r != KPNP_OK) {
		return r;
	}
	if (g->kind < KPNP_GB_LEGACY || g->kind > KPNP_GB_GAMEDATA || !kpnp_span_valid(g->unit) ||
	    !kpnp_arg_flag(g->reliable) || !kpnp_arg_pad_zero(&g->pad, sizeof g->pad)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}
