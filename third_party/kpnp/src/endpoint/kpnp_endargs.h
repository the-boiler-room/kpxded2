/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks of the kpnp/kpnp.h structs that more than one endpoint takes: limits, ports, extension offers, bindings,
   outgoing datagrams, snapshot reads, field lists, parameter changes, file references and answers, and closes.
   Each refuses NULL and misuse with KPNP_E_INVALID and a size member it does not accept with KPNP_E_STRUCT_SIZE,
   as kpnp/kpnp.h states, and writes nothing. The generic checks they build on are in base/kpnp_argcheck.h. */

#ifndef KPNP_ENDARGS_H
#define KPNP_ENDARGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_ctype.h"
#include "codec/kpnp_control.h"
#include "kpnp/kpnp.h"

/* Who states a kpnp_limits (kpnp/kpnp.h, kpnp_limits). */
typedef enum kpnp_args_side { KPNP_ARGS_SERVER, KPNP_ARGS_CLIENT, KPNP_ARGS_PLAYER } kpnp_args_side;

/* 4.5: the members both sides send, each in its range; ack_delay is a whole number of milliseconds. The rate has no
   range of its own: a receiver reads a value below 2500 as 2500. */
static inline bool kpnp_args_both_ok(const kpnp_limits *l)
{
	uint64_t ms = l->ack_delay.v / 1000u;

	return l->mtu >= KPNP_MTU_MIN && l->mtu <= KPNP_MTU_MAX && l->window >= KPNP_WINDOW_MIN &&
	       l->max_message >= KPNP_MAX_MESSAGE_MIN && l->ack_delay.v % 1000u == 0u && ms <= KPNP_ACK_DELAY_PARAM_MAX;
}

static inline bool kpnp_args_both_zero(const kpnp_limits *l)
{
	return l->mtu == 0u && l->rate.v == 0u && l->window == 0u && l->max_message == 0u && l->ack_delay.v == 0u;
}

/* 4.5: 1 to KPNP_CLIENT_LIMIT_MAX. */
static inline bool kpnp_args_cap_ok(uint64_t v)
{
	return v >= 1u && v <= KPNP_CLIENT_LIMIT_MAX;
}

/* 4.5: the members only a client sends, each in its range. */
static inline bool kpnp_args_client_ok(const kpnp_limits *l)
{
	bool caps = kpnp_args_cap_ok(l->max_entities) && kpnp_args_cap_ok(l->max_classes) &&
	            kpnp_args_cap_ok(l->max_tables) && kpnp_args_cap_ok(l->max_table_entries) &&
	            kpnp_args_cap_ok(l->max_table_bytes) && kpnp_args_cap_ok(l->max_manifest);

	return caps && l->snap_interval.v <= KPNP_SNAP_USEC_MAX && l->history >= KPNP_HISTORY_MIN &&
	       l->history <= KPNP_HISTORY_MAX && l->max_parts >= 1u && l->max_parts <= KPNP_MAX_PARTS_MAX;
}

/* A server: the members only a client sends are zero, but max_table_bytes and max_manifest, which bound what the
   server declares in a level and are at least 1. */
static inline bool kpnp_args_server_caps_ok(const kpnp_limits *l)
{
	bool zero = l->max_entities == 0u && l->max_classes == 0u && l->max_tables == 0u &&
	            l->max_table_entries == 0u && l->snap_interval.v == 0u && l->history == 0u && l->max_parts == 0u;

	return zero && l->max_table_bytes >= 1u && l->max_manifest >= 1u;
}

static inline kpnp_result kpnp_args_limits(const kpnp_limits *l, kpnp_args_side side)
{
	kpnp_result r;
	bool ok;

	if (l == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(l->size, sizeof *l, sizeof *l);
	if (r != KPNP_OK) {
		return r;
	}
	if (side == KPNP_ARGS_SERVER) {
		ok = kpnp_args_both_ok(l) && kpnp_args_server_caps_ok(l);
	} else if (side == KPNP_ARGS_CLIENT) {
		ok = kpnp_args_both_ok(l) && kpnp_args_client_ok(l);
	} else {
		ok = kpnp_args_both_zero(l) && kpnp_args_client_ok(l);
	}
	return ok ? KPNP_OK : KPNP_E_INVALID;
}

/* The level arena holds at least the table bytes and the manifest the limits allow: one capacity, two views; and
   beside them room bytes: the table values a side keeps and, on a client, the snapshot pool's room
   (kpnp_endpump_arena_room). 0 selects the library default (kpnp_endpump_level_budget). The limits have passed
   kpnp_args_limits. */
static inline kpnp_result kpnp_args_arena(const kpnp_limits *l, size_t level_arena_budget, size_t room)
{
	uint64_t need = l->max_table_bytes;

	if (level_arena_budget == 0u) {
		return KPNP_OK;
	}
	if (l->max_manifest > UINT64_MAX - need || (uint64_t)room > UINT64_MAX - need - l->max_manifest) {
		return KPNP_E_INVALID;
	}
	need += l->max_manifest + (uint64_t)room;
	return (uint64_t)level_arena_budget >= need ? KPNP_OK : KPNP_E_INVALID;
}

/* The ports of a configuration, which it points to: present, sizes first, then pads and the functions the library
   will call. need_random false: the configuration has no random port (the demo player), and r is not read. */
static inline kpnp_result kpnp_args_ports(const kpnp_allocator *a, const kpnp_random *r, bool need_random)
{
	if (a == NULL || (need_random && r == NULL)) {
		return KPNP_E_INVALID;
	}
	if (!need_random) {
		r = NULL;
	}
	if (kpnp_check_size(a->size, sizeof *a, sizeof *a) != KPNP_OK) {
		return KPNP_E_STRUCT_SIZE;
	}
	if (r != NULL && kpnp_check_size(r->size, sizeof *r, sizeof *r) != KPNP_OK) {
		return KPNP_E_STRUCT_SIZE;
	}
	if (!kpnp_arg_pad_zero(&a->pad, sizeof a->pad) || a->allocate == NULL || a->release == NULL) {
		return KPNP_E_INVALID;
	}
	if (r != NULL && (!kpnp_arg_pad_zero(&r->pad, sizeof r->pad) || r->fill == NULL)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* ---- field bindings (kpnp/kpnp.h, kpnp_field_bind) ---- */

/* The decimal digits of v. */
static inline size_t kpnp_args_digits(size_t v)
{
	size_t n = 1u;

	while (v >= 10u) {
		v /= 10u;
		n++;
	}
	return n;
}

/* An array (count above 1): at most KPNP_CLASS_MAX_FIELDS elements, each a field of the class (7.6), strided by
   at least an element's size, with a name that ends in "." and leaves room for the decimal of the last index. */
static inline bool kpnp_args_array_ok(const kpnp_field_bind *f)
{
	size_t len = strlen(f->name);

	if (f->count == 1u) {
		return true;
	}
	if (f->count > KPNP_CLASS_MAX_FIELDS || f->stride < kpnp_ct_size(f->ctype, f->capacity) || f->name[len - 1u] != '.') {
		return false;
	}
	return len + kpnp_args_digits(f->count - 1u) <= KPNP_NAME_MAX;
}

/* One field binding, alone: a known C type, a name of 1 to KPNP_NAME_MAX bytes, a BYTES member with room, a scale
   only on an integer member, a zero pad, and an array as kpnp_args_array_ok has it. Where it lies in its row is the
   class's check (kpnp_args_class_fields). */
static inline kpnp_result kpnp_args_field_bind(const kpnp_field_bind *f)
{
	kpnp_result r = kpnp_check_size(f->size, sizeof *f, sizeof *f);

	if (r != KPNP_OK) {
		return r;
	}
	if (kpnp_ct_size(f->ctype, f->capacity) == 0u || f->count == 0u || !kpnp_arg_text(f->name, 1u, KPNP_NAME_MAX)) {
		return KPNP_E_INVALID;
	}
	if ((f->ctype == KPNP_CT_BYTES && f->capacity == 0u) || (f->scale != 0u && !kpnp_ct_is_int(f->ctype)) ||
	    !kpnp_arg_pad_zero(&f->pad, sizeof f->pad)) {
		return KPNP_E_INVALID;
	}
	return kpnp_args_array_ok(f) ? KPNP_OK : KPNP_E_INVALID;
}

static inline kpnp_result kpnp_args_field_binds(const kpnp_field_bind *f, size_t n)
{
	kpnp_result r = kpnp_arg_array(f, n, sizeof *f, sizeof *f);
	size_t i;

	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_field_bind one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(f, i));
		r = kpnp_args_field_bind(&one);
	}
	return r;
}

/* ---- the bindings of one class together ---- */

/* The bindings of one class in the caller's array: n elements from base, strided by the first one's size. Each is a
   kpnp_field_bind, or with descs set a kpnp_field_desc whose bind points to one. Every element, and every binding
   a description points to, has passed its own check. */
typedef struct kpnp_args_binds {
	const void *base;
	size_t n;
	bool descs;
} kpnp_args_binds;

static inline void kpnp_args_bind_at(const kpnp_args_binds *s, size_t i, kpnp_field_bind *out)
{
	if (s->descs) {
		kpnp_field_desc d;

		kpnp_arg_load(&d, sizeof d, kpnp_strided_at(s->base, i));
		kpnp_arg_load(out, sizeof *out, d.bind);
	} else {
		kpnp_arg_load(out, sizeof *out, kpnp_strided_at(s->base, i));
	}
}

/* Every byte of every element of the binding lies inside a row of row_size bytes; computed without overflow. */
static inline bool kpnp_args_in_row(const kpnp_field_bind *f, size_t row_size)
{
	size_t elem = kpnp_ct_size(f->ctype, f->capacity);
	size_t room;

	if (elem > row_size || f->offset > row_size - elem) {
		return false;
	}
	room = row_size - elem - f->offset;
	return f->count == 1u || f->stride <= room / (f->count - 1u);
}

/* The name of element ix of a binding into out (KPNP_NAME_MAX + 1 bytes): the name, and for an array the decimal
   ix. The binding has passed kpnp_args_field_bind, so the name fits. */
static inline void kpnp_args_elem_name(const kpnp_field_bind *f, size_t ix, char *out)
{
	size_t n = strlen(f->name);
	size_t d = kpnp_args_digits(ix);

	memcpy(out, f->name, n);
	if (f->count > 1u) {
		size_t k;

		for (k = d; k > 0u; k--) {
			out[n + k - 1u] = (char)('0' + (int)(ix % 10u));
			ix /= 10u;
		}
		n += d;
	}
	out[n] = '\0';
}

/* One element of a class's bindings: where its bytes are, and which binding and index it is. */
typedef struct kpnp_args_elem {
	size_t off;
	size_t len;
	size_t bind;
	size_t ix;
} kpnp_args_elem;

/* Two elements clash when a byte belongs to both or their names are equal (7.2: two fields of one class with the
   same name). */
static inline bool kpnp_args_clash(const kpnp_args_binds *s, const kpnp_args_elem *a, const kpnp_args_elem *b)
{
	kpnp_field_bind fa;
	kpnp_field_bind fb;
	char na[KPNP_NAME_MAX + 1u];
	char nb[KPNP_NAME_MAX + 1u];

	if (a->off < b->off + b->len && b->off < a->off + a->len) {
		return true;
	}
	kpnp_args_bind_at(s, a->bind, &fa);
	kpnp_args_bind_at(s, b->bind, &fb);
	kpnp_args_elem_name(&fa, a->ix, na);
	kpnp_args_elem_name(&fb, b->ix, nb);
	return strcmp(na, nb) == 0;
}

/* Lists the elements of the bindings into el (KPNP_CLASS_MAX_FIELDS of them at most, as 7.6 bounds a class) and
   sets *total; false when a binding leaves its row or there are more. */
static inline bool kpnp_args_elems(const kpnp_args_binds *s, size_t row_size, kpnp_args_elem *el, size_t *total)
{
	size_t i;
	size_t e;

	*total = 0u;
	for (i = 0u; i < s->n; i++) {
		kpnp_field_bind f;

		kpnp_args_bind_at(s, i, &f);
		if (!kpnp_args_in_row(&f, row_size) || f.count > KPNP_CLASS_MAX_FIELDS - *total) {
			return false;
		}
		for (e = 0u; e < f.count; e++) {
			el[*total].off = f.offset + e * f.stride;
			el[*total].len = kpnp_ct_size(f.ctype, f.capacity);
			el[*total].bind = i;
			el[*total].ix = e;
			(*total)++;
		}
	}
	return true;
}

/* 7.2, kpnp/kpnp.h: the bindings of one class: every element inside the row, at most KPNP_CLASS_MAX_FIELDS
   elements, no byte in two elements and no name twice. */
static inline kpnp_result kpnp_args_class_fields(const kpnp_args_binds *s, size_t row_size)
{
	kpnp_args_elem el[KPNP_CLASS_MAX_FIELDS];
	size_t total;
	size_t k;
	size_t l;

	if (!kpnp_args_elems(s, row_size, el, &total)) {
		return KPNP_E_INVALID;
	}
	for (k = 0u; k < total; k++) {
		for (l = k + 1u; l < total; l++) {
			if (kpnp_args_clash(s, &el[k], &el[l])) {
				return KPNP_E_INVALID;
			}
		}
	}
	return KPNP_OK;
}

/* 7.2: a class kind. */
static inline bool kpnp_args_kind(uint64_t kind)
{
	return kind >= KPNP_KIND_ENTITY && kind <= KPNP_KIND_CLIENT_EVENT;
}

static inline kpnp_result kpnp_args_class_bind(const kpnp_class_bind *b)
{
	kpnp_result r;

	if (!kpnp_arg_pad_zero(&b->pad, sizeof b->pad) || !kpnp_args_kind(b->kind)) {
		return KPNP_E_INVALID;
	}
	if (b->class_name != NULL && !kpnp_arg_text(b->class_name, 1u, KPNP_NAME_MAX)) {
		return KPNP_E_INVALID;
	}
	if (b->field_count > KPNP_CLASS_MAX_FIELDS) {
		return KPNP_E_INVALID;
	}
	r = kpnp_args_field_binds(b->fields, b->field_count);
	if (r == KPNP_OK) {
		kpnp_args_binds s;

		s.base = b->fields;
		s.n = b->field_count;
		s.descs = false;
		r = kpnp_args_class_fields(&s, b->row_size);
	}
	return r;
}

/* 7.2, 8.2: the bindings of a client or a demo player. */
static inline kpnp_result kpnp_args_class_binds(const kpnp_class_bind *b, size_t n)
{
	kpnp_result r = kpnp_arg_array(b, n, sizeof *b, sizeof *b);
	size_t i;

	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_class_bind one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(b, i));
		r = kpnp_args_class_bind(&one);
	}
	return r;
}

/* 5.5: the caller's buffer for a datagram. */
static inline kpnp_result kpnp_args_outgoing(const kpnp_outgoing *o)
{
	kpnp_result r = kpnp_check_size(o->size, sizeof *o, sizeof *o);

	if (r != KPNP_OK) {
		return r;
	}
	return (!kpnp_arg_pad_zero(&o->pad, sizeof o->pad) || !kpnp_mspan_valid(o->buf)) ? KPNP_E_INVALID : KPNP_OK;
}

/* 8.1: a snapshot read: a number that is not zero and storage for capacity entities. */
static inline kpnp_result kpnp_args_snapshot_read(kpnp_snap_num n, const kpnp_rows_out *o)
{
	kpnp_result r = kpnp_check_size(o->size, sizeof *o, sizeof *o);

	if (r != KPNP_OK) {
		return r;
	}
	if (kpnp_snap_num_is_none(n)) {
		return KPNP_E_INVALID;
	}
	if (o->capacity != 0u && (o->entities == NULL || o->class_of == NULL)) {
		return KPNP_E_INVALID;
	}
	if (o->capacity != 0u && o->rows == NULL && o->row_stride != 0u) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 4.6 (B.44): a PARAM changes the rate, the interval or both. A client's interval is at most KPNP_SNAP_USEC_MAX; a
   server's is from 1 to KPNP_SNAP_USEC_SERVER_MAX. */
static inline kpnp_result kpnp_args_param(const kpnp_param_change *p, bool from_server)
{
	kpnp_result r = kpnp_check_size(p->size, sizeof *p, sizeof *p);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_flag(p->has_rate) || !kpnp_arg_flag(p->has_snap_interval) ||
	    (p->has_rate | p->has_snap_interval) == 0u || !kpnp_arg_pad_zero(&p->pad, sizeof p->pad)) {
		return KPNP_E_INVALID;
	}
	if (p->has_snap_interval != 0u &&
	    (from_server ? (p->snap_interval.v == 0u || p->snap_interval.v > KPNP_SNAP_USEC_SERVER_MAX)
	                 : p->snap_interval.v > KPNP_SNAP_USEC_MAX)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 12.1: an entry of a level, which is never level zero. */
static inline kpnp_result kpnp_args_file_ref(const kpnp_file_ref *f)
{
	kpnp_result r = kpnp_check_size(f->size, sizeof *f, sizeof *f);

	if (r != KPNP_OK) {
		return r;
	}
	if (kpnp_level_serial_is_none(f->serial) || !kpnp_arg_pad_zero(&f->pad, sizeof f->pad)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 12.3: as kpnp_args_file_ref, for a server's call: a server serves no GET, so its url is 0. */
static inline kpnp_result kpnp_args_server_file_ref(const kpnp_file_ref *f)
{
	kpnp_result r = kpnp_args_file_ref(f);

	return r == KPNP_OK && f->url != 0u ? KPNP_E_INVALID : r;
}

/* 12.3, 12.4: bytes of an entry's file. */
static inline kpnp_result kpnp_args_file_chunk(const kpnp_file_chunk *b)
{
	kpnp_result r = kpnp_check_size(b->size, sizeof *b, sizeof *b);

	if (r != KPNP_OK) {
		return r;
	}
	if (kpnp_level_serial_is_none(b->serial) || !kpnp_span_valid(b->data) ||
	    !kpnp_arg_pad_zero(&b->pad, sizeof b->pad)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 12.3: as kpnp_args_file_chunk, for a server's call: its url is 0. */
static inline kpnp_result kpnp_args_server_file_chunk(const kpnp_file_chunk *b)
{
	kpnp_result r = kpnp_args_file_chunk(b);

	return r == KPNP_OK && b->url != 0u ? KPNP_E_INVALID : r;
}

/* 12.2-12.4: an answer to a file the client wants: an answer of the list, and an offset only with a fetch. Whether
   the offset is within the entry's size, and how the entry can be fetched, is the level's to judge. */
static inline kpnp_result kpnp_args_file_answer(const kpnp_file_answer *a)
{
	kpnp_result r = kpnp_check_size(a->size, sizeof *a, sizeof *a);

	if (r != KPNP_OK) {
		return r;
	}
	if (kpnp_level_serial_is_none(a->serial) || a->answer < KPNP_FILE_HAVE || a->answer > KPNP_FILE_SKIP ||
	    !kpnp_arg_pad_zero(&a->pad, sizeof a->pad) || (a->answer != KPNP_FILE_FETCH && a->from.v != 0u)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 5.6, 4.7: a reason this document defines (0 to KPNP_CLOSE_CANNOT_HOLD) or a number of an extension's block (from
   KPNP_EXT_BASE_MIN; whether it lies in the block of an extension active on the connection is the connection's to
   judge, and one that does not is KPNP_E_INVALID there), and a text of at most KPNP_CLOSE_TEXT_MAX bytes. */
static inline bool kpnp_args_close(kpnp_close_reason reason, const char *text)
{
	bool known = reason.v <= KPNP_CLOSE_CANNOT_HOLD || reason.v >= KPNP_EXT_BASE_MIN;

	return known && kpnp_arg_text(text, 0u, KPNP_CLOSE_TEXT_MAX);
}

/* 4.7: the extensions a side offers: a name of 1 to KPNP_EXT_NAME_MAX bytes and the bytes after it. Whether the name
   has the syntax of 4.7 is judged when the HELLO is built. */
static inline kpnp_result kpnp_args_ext_offers(const kpnp_ext_offer *ext, size_t n)
{
	kpnp_result r = kpnp_arg_array(ext, n, sizeof *ext, sizeof *ext);
	size_t i;

	for (i = 0u; i < n && r == KPNP_OK; i++) {
		kpnp_ext_offer one;

		kpnp_arg_load(&one, sizeof one, kpnp_strided_at(ext, i));
		if (!kpnp_arg_flag(one.needs_block) || !kpnp_arg_text(one.name, 1u, KPNP_EXT_NAME_MAX) ||
		    !kpnp_span_valid(one.bytes)) {
			r = KPNP_E_INVALID;
		}
	}
	return r;
}

/* 7.2: a field of a class a client has read: the caller's struct for it, and an index (any value: past the last
   field is KPNP_EMPTY). */
static inline kpnp_result kpnp_args_field_info(kpnp_class_id cls, const kpnp_field_info *out)
{
	if (!kpnp_arg_class(cls)) {
		return KPNP_E_INVALID;
	}
	return kpnp_check_size(out->size, sizeof *out, sizeof *out);
}

#endif /* KPNP_ENDARGS_H */
