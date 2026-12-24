/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HELLO (kpnp/codec/control.h, 4.5): a body of parameters, read against the registry's table. The reader fills a
   struct of its own and hands it over only when the whole body is accepted. Duplicates are found by comparing each
   parameter with those before it: a HELLO body is at most 4096 bytes, so the cost is bounded. */

#include <stddef.h>
#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_count.h"
#include "base/kpnp_names.h"
#include "kpnp_control.h"
#include "kpnp/registry.h"

/* 4.5: the least base a server gives an extension that needs a block, and the multiple a base is. */
#define EXT_BASE_MIN 64u
#define EXT_BASE_STEP 32u

/* 4.5: the parameters of the table that are one varint, and where the struct keeps each. "rate" is the struct
   kpnp_rate, whose one member is the value. */
typedef struct varint_slot {
	uint32_t id;
	size_t offset;
} varint_slot;

static const varint_slot varint_slots[] = {
	{KPNP_PID_MTU, offsetof(kpnp_hello, mtu)},
	{KPNP_PID_RATE, offsetof(kpnp_hello, rate)},
	{KPNP_PID_WINDOW, offsetof(kpnp_hello, window)},
	{KPNP_PID_MAX_MESSAGE, offsetof(kpnp_hello, max_message)},
	{KPNP_PID_MAX_ENTITIES, offsetof(kpnp_hello, max_entities)},
	{KPNP_PID_MAX_CLASSES, offsetof(kpnp_hello, max_classes)},
	{KPNP_PID_MAX_TABLE_BYTES, offsetof(kpnp_hello, max_table_bytes)},
	{KPNP_PID_MAX_TABLE_ENTRIES, offsetof(kpnp_hello, max_table_entries)},
	{KPNP_PID_SNAP_USEC, offsetof(kpnp_hello, snap_usec)},
	{KPNP_PID_MAX_TABLES, offsetof(kpnp_hello, max_tables)},
	{KPNP_PID_HISTORY, offsetof(kpnp_hello, history)},
	{KPNP_PID_MAX_PARTS, offsetof(kpnp_hello, max_parts)},
	{KPNP_PID_MAX_MANIFEST, offsetof(kpnp_hello, max_manifest)},
	{KPNP_PID_ACK_DELAY, offsetof(kpnp_hello, ack_delay)},
};

_Static_assert(sizeof(kpnp_rate) == sizeof(uint64_t), "the slots read a rate as one 64-bit value");

/* The slot of a varint parameter; NULL when the id is not one. */
static const varint_slot *slot_find(uint64_t id)
{
	size_t i;

	for (i = 0u; i < COUNT_OF(varint_slots); i++) {
		if (varint_slots[i].id == id) {
			return &varint_slots[i];
		}
	}
	return NULL;
}

static uint64_t slot_get(const kpnp_hello *h, const varint_slot *s)
{
	uint64_t v;

	memcpy(&v, (const char *)h + s->offset, sizeof v);
	return v;
}

static void slot_set(kpnp_hello *h, const varint_slot *s, uint64_t v)
{
	memcpy((char *)h + s->offset, &v, sizeof v);
}

/* ---- reading ---- */

/* 4.5: a HELLO with the default of every parameter and nothing present. */
static void hello_defaults(kpnp_hello *h, uint32_t size)
{
	size_t i;

	memset(h, 0, sizeof *h);
	h->size = size;
	for (i = 0u; i < COUNT_OF(varint_slots); i++) {
		const kpnp_reg_param *reg = kpnp_reg_param_find(kpnp_param_id_of(varint_slots[i].id));

		if (reg != NULL && reg->has_def != 0u) {
			slot_set(h, &varint_slots[i], reg->def);
		}
	}
}

/* 4.5, REQ-HELLO-006, REQ-HELLO-007, REQ-HELLO-023: how many versions a side's "offered" lists: a client's one to
   eight, a server's one alone (the version in use, which can equal the accept line only as one version). */
static bool offered_count_ok(uint32_t count, kpnp_reg_from from)
{
	return count >= 1u && count <= KPNP_CONNECT_VERSIONS_MAX && (from != KPNP_FROM_SERVER || count == 1u);
}

/* 4.5, REQ-HELLO-006, REQ-HELLO-007, REQ-HELLO-023: the versions the value lists, as varints that fill it: one to
   eight, each from 1 to 999 from either side, found from the HELLO alone (none else can equal a connect word,
   4.1). The "offered" of the other side is the caller's to compare. */
static kpnp_result offered_read(kpnp_hello *h, kpnp_span value)
{
	kpnp_reader r;

	if (value.n == 0u) {
		return KPNP_E_RANGE;
	}
	kpnp_reader_init(&r, value);
	while (!kpnp_reader_at_end(&r)) {
		uint64_t v = kpnp_read_varint(&r);

		if (kpnp_reader_result(&r) != KPNP_OK) {
			return KPNP_E_MALFORMED;
		}
		if (h->offered_count == KPNP_CONNECT_VERSIONS_MAX || v < 1u || v > KPNP_PROTO_VER_MAX) {
			return KPNP_E_RANGE;
		}
		h->offered[h->offered_count++] = kpnp_proto_ver_of((uint32_t)v);
	}
	return KPNP_OK;
}

/* 4.5: the pieces of an "ext" value: the base, the name and the bytes of the extension's own. name_ok is set from
   the syntax of 4.7. The caller sets e->size. */
static kpnp_result ext_parse(kpnp_span value, kpnp_ext_view *e)
{
	kpnp_reader r;
	kpnp_ext_name checked;
	uint64_t base;
	kpnp_span name;
	kpnp_span bytes;

	kpnp_reader_init(&r, value);
	base = kpnp_read_varint(&r);
	name = kpnp_read_string(&r);
	bytes = kpnp_read_rest(&r);
	if (kpnp_reader_result(&r) != KPNP_OK) {
		return kpnp_reader_result(&r);
	}
	e->base = base;
	e->name = name;
	e->bytes = bytes;
	e->name_ok = (kpnp_ext_name_parse(name, &checked) == KPNP_OK) ? 1u : 0u;
	return KPNP_OK;
}

/* 4.5, REQ-EXT-009: from a server the base is 0, or a multiple of 32 of at least 64. */
static bool ext_base_ok(uint64_t base)
{
	return base == 0u || (base >= EXT_BASE_MIN && base % EXT_BASE_STEP == 0u);
}

/* 4.7, REQ-EXT-007, REQ-EXT-009: whether two extensions of one HELLO clash: the same name, or (from a server) the
   same base other than 0. */
static bool ext_clash(const kpnp_ext_view *a, const kpnp_ext_view *b, kpnp_reg_from from)
{
	return kpnp_span_eq(a->name, b->name) || (from == KPNP_FROM_SERVER && a->base != 0u && a->base == b->base);
}

/* 4.5, REQ-EXT-007, REQ-EXT-009: whether the "ext" parameter `later` may follow the "ext" parameter `earlier`: their
   names and (from a server) their bases must not clash. A parameter that does not parse is left to its own check. */
static kpnp_result ext_pair_clash(const kpnp_param_view *earlier, const kpnp_param_view *later, kpnp_reg_from from)
{
	kpnp_ext_view a = {.size = (uint32_t)sizeof a};
	kpnp_ext_view b = {.size = (uint32_t)sizeof b};

	if (earlier->id.v != KPNP_PID_EXT || ext_parse(earlier->value, &a) != KPNP_OK ||
	    ext_parse(later->value, &b) != KPNP_OK) {
		return KPNP_OK;
	}
	return ext_clash(&a, &b, from) ? KPNP_E_RANGE : KPNP_OK;
}

/* Compares the "ext" parameter `later` with the `count` parameters at the start of the body. */
static kpnp_result ext_earlier_clash(kpnp_span body, size_t count, kpnp_reg_from from, const kpnp_param_view *later)
{
	kpnp_param_iter it = {.size = (uint32_t)sizeof it};
	kpnp_param_view earlier = {.size = (uint32_t)sizeof earlier};
	kpnp_result r;
	size_t i;

	r = kpnp_params_begin(&it, body);
	for (i = 0u; i < count && r == KPNP_OK; i++) {
		r = kpnp_params_next(&it, &earlier);
		if (r == KPNP_OK) {
			r = ext_pair_clash(&earlier, later, from);
		}
	}
	return r;
}

/* 4.5, REQ-HELLO-003, REQ-EXT-007, REQ-EXT-009: whether parameter `later` may follow the `count` before it. The same
   identifier twice is refused, ignored parameters included, except for "ext", whose repeats must not clash. */
static kpnp_result earlier_clash(kpnp_span body, size_t count, kpnp_reg_from from, const kpnp_param_view *later)
{
	kpnp_result r = kpnp_params_repeat(body, count, later, true);

	if (r == KPNP_OK && later->id.v == KPNP_PID_EXT) {
		r = ext_earlier_clash(body, count, from, later);
	}
	return r;
}

/* 4.5, REQ-HELLO-008, REQ-EXT-009: one "ext" parameter. From a client the base is ignored and a bad name only
   clears name_ok; from a server a base that breaks the rules, or a name that fails the syntax of 4.7 (REQ-EXT-011),
   is refused. */
static kpnp_result ext_apply(kpnp_hello *h, kpnp_reg_from from, kpnp_span value)
{
	kpnp_ext_view e;
	kpnp_result r;

	memset(&e, 0, sizeof e);
	r = ext_parse(value, &e);
	if (r == KPNP_OK && from == KPNP_FROM_SERVER && (!ext_base_ok(e.base) || e.name_ok == 0u)) {
		r = KPNP_E_RANGE;
	}
	if (r == KPNP_OK) {
		h->ext_count++;
	}
	return r;
}

/* 4.5: one parameter of the body into the HELLO. A parameter the registry does not define (an unknown, a reserved
   or a retired id) or defines for the other side only is ignored, its value unread (REQ-HELLO-002). */
static kpnp_result hello_apply(kpnp_hello *h, kpnp_reg_from from, const kpnp_param_view *p)
{
	const kpnp_reg_param *reg = kpnp_reg_param_find(p->id);
	const varint_slot *slot;
	uint64_t value;
	kpnp_result r;

	if (reg == NULL || (reg->from & (uint32_t)from) == 0u) {
		return KPNP_OK;
	}
	h->present |= kpnp_pid_bit(p->id.v);
	switch (reg->value_kind) {
	case KPNP_PV_VARINTS:
		return offered_read(h, p->value);
	case KPNP_PV_TEXT:
		if (p->value.n > reg->max_bytes) {
			return KPNP_E_RANGE;
		}
		if (kpnp_span_has_zero(p->value)) {
			return KPNP_E_MALFORMED;
		}
		h->software = p->value;
		return KPNP_OK;
	case KPNP_PV_EXT:
		return ext_apply(h, from, p->value);
	default:
		break;
	}
	slot = slot_find(p->id.v);
	r = kpnp_param_varint_read(reg, p->value, &value);
	if (r == KPNP_OK) {
		slot_set(h, slot, value);
	}
	return r;
}

/* The walk over the body, applying each parameter after the check against those before it. *fault is the
   identifier of the parameter refused, left as it was when the body does not split into parameters. */
static kpnp_result hello_walk(kpnp_hello *h, kpnp_span body, kpnp_reg_from from, uint64_t *fault)
{
	kpnp_param_iter it = {.size = (uint32_t)sizeof it};
	kpnp_param_view p = {.size = (uint32_t)sizeof p};
	kpnp_result r;
	size_t count = 0u;

	r = kpnp_params_begin(&it, body);
	while (r == KPNP_OK && (r = kpnp_params_next(&it, &p)) == KPNP_OK) {
		r = earlier_clash(body, count, from, &p);
		if (r == KPNP_OK) {
			r = hello_apply(h, from, &p);
		}
		if (r != KPNP_OK) {
			*fault = p.id.v;
		}
		count++;
	}
	return r == KPNP_EMPTY ? KPNP_OK : r;
}

/* 4.5, REQ-HELLO-002 to -007, -009, -018, REQ-EXT-007, REQ-EXT-009 */
kpnp_result kpnp_hello_read_fault(kpnp_span body, kpnp_reg_from from, kpnp_hello *h, uint64_t *fault)
{
	kpnp_hello got;
	kpnp_result r;

	*fault = 0u;
	if (h == NULL || !kpnp_span_valid(body) || !kpnp_control_side_ok(from)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(h->size, sizeof *h, sizeof *h);
	if (r != KPNP_OK) {
		return r;
	}
	if (body.n > KPNP_HELLO_BODY_MAX) {
		return KPNP_E_LIMIT;
	}
	hello_defaults(&got, h->size);
	got.body = body;
	r = hello_walk(&got, body, from, fault);
	if (r == KPNP_OK &&
	    ((got.present & kpnp_pid_bit(KPNP_PID_OFFERED)) == 0u || !offered_count_ok(got.offered_count, from))) {
		*fault = KPNP_PID_OFFERED;
		r = KPNP_E_RANGE;
	}
	if (r == KPNP_OK) {
		*h = got;
	}
	return r;
}

kpnp_result kpnp_hello_read(kpnp_span body, kpnp_reg_from from, kpnp_hello *h)
{
	uint64_t fault = 0u;

	return kpnp_hello_read_fault(body, from, h, &fault);
}

/* 4.5: extension i of a HELLO that was read, found again in its body. */
kpnp_result kpnp_hello_ext(const kpnp_hello *h, size_t i, kpnp_ext_view *out)
{
	kpnp_param_iter it = {.size = (uint32_t)sizeof it};
	kpnp_param_view p = {.size = (uint32_t)sizeof p};
	kpnp_result r;
	size_t seen = 0u;

	if (h == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(h->size, sizeof *h, sizeof *h);
	if (r == KPNP_OK) {
		r = kpnp_check_size(out->size, sizeof *out, sizeof *out);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (i >= h->ext_count) {
		return KPNP_E_INVALID;
	}
	r = kpnp_params_begin(&it, h->body);
	while (r == KPNP_OK && (r = kpnp_params_next(&it, &p)) == KPNP_OK) {
		if (p.id.v == KPNP_PID_EXT && seen++ == i) {
			return ext_parse(p.value, out);
		}
	}
	return KPNP_E_INVALID;
}

/* ---- writing ---- */

/* 4.5: the bits of the parameters a writer may be asked to send: the table's, but not 10 (the "ext" array carries
   them), nor 11 (retired). */
static uint64_t writable_mask(void)
{
	uint64_t mask = kpnp_pid_bit(KPNP_PID_OFFERED) | kpnp_pid_bit(KPNP_PID_SOFTWARE) | kpnp_pid_bit(KPNP_PID_EXT);
	size_t i;

	for (i = 0u; i < COUNT_OF(varint_slots); i++) {
		mask |= kpnp_pid_bit(varint_slots[i].id);
	}
	return mask;
}

/* 4.5: each varint parameter to send is one that `from` sends in a HELLO, with a value its reader accepts. */
static kpnp_result check_varints(const kpnp_hello *h, kpnp_reg_from from)
{
	size_t i;

	for (i = 0u; i < COUNT_OF(varint_slots); i++) {
		const varint_slot *s = &varint_slots[i];
		const kpnp_reg_param *reg = kpnp_reg_param_find(kpnp_param_id_of(s->id));

		if ((h->present & kpnp_pid_bit(s->id)) == 0u) {
			continue;
		}
		if (reg == NULL || (reg->from & (uint32_t)from) == 0u || !kpnp_reg_value_ok(reg, slot_get(h, s))) {
			return KPNP_E_INVALID;
		}
	}
	return KPNP_OK;
}

/* 4.5: the parameters other than the varints: the versions, the software text and the reserved identifier. */
static kpnp_result check_others(const kpnp_hello *h, kpnp_reg_from from)
{
	size_t i;

	if (!offered_count_ok(h->offered_count, from)) {
		return KPNP_E_INVALID;
	}
	for (i = 0u; i < h->offered_count; i++) {
		if (h->offered[i].v < 1u || h->offered[i].v > KPNP_PROTO_VER_MAX) {
			return KPNP_E_INVALID;
		}
	}
	if (!kpnp_span_valid(h->software) || !kpnp_span_valid(h->body)) {
		return KPNP_E_INVALID;
	}
	if ((h->present & kpnp_pid_bit(KPNP_PID_SOFTWARE)) != 0u &&
	    (h->software.n > KPNP_SOFTWARE_MAX || kpnp_span_has_zero(h->software))) {
		return KPNP_E_INVALID;
	}
	if (h->reserved_id != 0u && !kpnp_reg_param_reserved(kpnp_param_id_of(h->reserved_id))) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 4.7, REQ-EXT-011: whether a name matches the syntax of 4.7 and is at most 63 bytes. */
static bool ext_name_syntax_ok(kpnp_span name)
{
	kpnp_ext_name checked;

	return kpnp_ext_name_parse(name, &checked) == KPNP_OK;
}

/* 4.5: the extensions to send, in one pass: each is well formed, and none clashes with one before it. */
static kpnp_result check_exts(const kpnp_hello *h, kpnp_reg_from from)
{
	size_t i;
	size_t j;

	for (i = 0u; i < h->ext_count; i++) {
		const kpnp_ext_view *e = (const kpnp_ext_view *)kpnp_strided_at(h->ext, i);

		if (!kpnp_arg_flag(e->name_ok) || !kpnp_span_valid(e->name) || !kpnp_span_valid(e->bytes) ||
		    kpnp_span_has_zero(e->name) || (from == KPNP_FROM_SERVER && (!ext_base_ok(e->base) || !ext_name_syntax_ok(e->name)))) {
			return KPNP_E_INVALID;
		}
		for (j = 0u; j < i; j++) {
			if (ext_clash((const kpnp_ext_view *)kpnp_strided_at(h->ext, j), e, from)) {
				return KPNP_E_INVALID;
			}
		}
	}
	return KPNP_OK;
}

/* 4.5: the HELLO the caller gives to write, refused with KPNP_E_INVALID for what its reader would refuse. */
static kpnp_result check_hello_out(const kpnp_hello *h, kpnp_reg_from from)
{
	kpnp_result r = kpnp_check_size(h->size, sizeof *h, sizeof *h);

	if (r == KPNP_OK) {
		r = kpnp_arg_array(h->ext, h->ext_count, sizeof(kpnp_ext_view), sizeof(kpnp_ext_view));
	}
	if (r != KPNP_OK) {
		return r;
	}
	if ((h->present & ~writable_mask()) != 0u ||
	    ((h->present & kpnp_pid_bit(KPNP_PID_EXT)) != 0u && h->ext_count == 0u)) {
		return KPNP_E_INVALID;
	}
	r = check_others(h, from);
	if (r == KPNP_OK) {
		r = check_varints(h, from);
	}
	if (r == KPNP_OK) {
		r = check_exts(h, from);
	}
	return r;
}

/* 4.5: "offered", always, from the versions the HELLO lists. */
static void put_offered(kpnp_writer *w, const kpnp_hello *h)
{
	size_t len = 0u;
	uint32_t i;

	for (i = 0u; i < h->offered_count; i++) {
		len += kpnp_varint_size(h->offered[i].v);
	}
	kpnp_write_varint(w, KPNP_PID_OFFERED);
	kpnp_write_varint(w, len);
	for (i = 0u; i < h->offered_count; i++) {
		kpnp_write_varint(w, h->offered[i].v);
	}
}

/* 4.5: the "ext" parameters, each as its base, its name as a run and the bytes after it. */
static void put_exts(kpnp_writer *w, const kpnp_hello *h)
{
	size_t i;

	for (i = 0u; i < h->ext_count; i++) {
		const kpnp_ext_view *e = (const kpnp_ext_view *)kpnp_strided_at(h->ext, i);
		size_t len = kpnp_varint_size(e->base) + kpnp_varint_size(e->name.n) + e->name.n + e->bytes.n;

		kpnp_write_varint(w, KPNP_PID_EXT);
		kpnp_write_varint(w, len);
		kpnp_write_varint(w, e->base);
		kpnp_write_string(w, e->name);
		kpnp_write_bytes(w, e->bytes);
	}
}

/* 4.5: parameter id in the table's order, when the HELLO has it. */
static void put_param(kpnp_writer *w, const kpnp_hello *h, uint32_t id)
{
	const varint_slot *slot = slot_find(id);
	bool present = (h->present & kpnp_pid_bit(id)) != 0u;

	if (id == KPNP_PID_OFFERED) {
		put_offered(w, h);
	} else if (id == KPNP_PID_EXT) {
		put_exts(w, h);
	} else if (id == KPNP_PID_SOFTWARE && present) {
		kpnp_write_varint(w, id);
		kpnp_write_string(w, h->software);
	} else if (slot != NULL && present) {
		kpnp_param_put_varint(w, id, slot_get(h, slot));
	}
}

/* 4.5, REQ-HELLO-014: the table's order, the "ext" parameters at 10's place, the reserved identifier last and empty. */
void kpnp_hello_put(kpnp_writer *w, const kpnp_hello *h)
{
	size_t i;

	for (i = 0u; i < kpnp_reg_param_count(); i++) {
		put_param(w, h, (uint32_t)kpnp_reg_param_at(i)->id.v);
	}
	if (h->reserved_id != 0u) {
		kpnp_write_varint(w, h->reserved_id);
		kpnp_write_varint(w, 0u);
	}
}

/* The bytes kpnp_hello_put writes for h: what each put_ function above writes, counted. Counted rather than
   written into a scratch body, so that judging a HELLO takes no 4 KiB buffer on the stack. */
static size_t exts_size(const kpnp_hello *h)
{
	size_t n = 0u;
	size_t i;

	for (i = 0u; i < h->ext_count; i++) {
		const kpnp_ext_view *e = (const kpnp_ext_view *)kpnp_strided_at(h->ext, i);
		size_t len = kpnp_varint_size(e->base) + kpnp_varint_size(e->name.n) + e->name.n + e->bytes.n;

		n += kpnp_varint_size(KPNP_PID_EXT) + kpnp_varint_size(len) + len;
	}
	return n;
}

static size_t param_size(const kpnp_hello *h, uint32_t id)
{
	const varint_slot *slot = slot_find(id);
	bool present = (h->present & kpnp_pid_bit(id)) != 0u;
	size_t len = 0u;
	uint32_t i;

	if (id == KPNP_PID_OFFERED) {
		for (i = 0u; i < h->offered_count; i++) {
			len += kpnp_varint_size(h->offered[i].v);
		}
		return kpnp_varint_size(id) + kpnp_varint_size(len) + len;
	}
	if (id == KPNP_PID_EXT) {
		return exts_size(h);
	}
	if (id == KPNP_PID_SOFTWARE && present) {
		return kpnp_varint_size(id) + kpnp_varint_size(h->software.n) + h->software.n;
	}
	if (slot != NULL && present) {
		len = kpnp_varint_size(slot_get(h, slot));
		return kpnp_varint_size(id) + kpnp_varint_size(len) + len;
	}
	return 0u;
}

kpnp_result kpnp_hello_check(const kpnp_hello *h, kpnp_reg_from from, size_t *len)
{
	size_t n = 0u;
	size_t i;
	kpnp_result r;

	*len = 0u;
	r = check_hello_out(h, from);
	if (r != KPNP_OK) {
		return r;
	}
	for (i = 0u; i < kpnp_reg_param_count(); i++) {
		n += param_size(h, (uint32_t)kpnp_reg_param_at(i)->id.v);
	}
	if (h->reserved_id != 0u) {
		n += kpnp_varint_size(h->reserved_id) + kpnp_varint_size(0u);
	}
	if (n > kpnp_hello_body_most(from)) {
		return KPNP_E_INVALID;
	}
	*len = n;
	return KPNP_OK;
}

/* 4.5, REQ-HELLO-006, REQ-HELLO-014, REQ-HELLO-018. The body is refused (KPNP_E_INVALID) when it would pass 4096
   bytes, from a client 4093 (REQ-HELLO-027). */
kpnp_result kpnp_hello_write(const kpnp_hello *h, kpnp_reg_from from, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	size_t need = 0u;
	kpnp_result r;

	if (h == NULL || len == NULL || !kpnp_mspan_valid(out) || !kpnp_control_side_ok(from)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_hello_check(h, from, &need);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	kpnp_hello_put(&w, h);
	return kpnp_writer_finish(&w, len);
}
