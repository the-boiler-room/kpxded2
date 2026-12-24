/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The writer of a level's declarations (kpnp/codec/decl.h): one message body per call, in the order the cursor
   keeps. A call that does not give a body leaves the cursor as it was and *len 0. */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "codec/kpnp_decl_private.h"
#include "codec/kpnp_decl_set.h"
#include "kpnp/codec/decl.h"

/* 11.1: an accessor is required when there is anything to hand out. */
static bool accessor_ok(size_t count, bool given)
{
	return count == 0u || given;
}

kpnp_result kpnp_decl_set_check(const kpnp_decl_set *s)
{
	kpnp_result r = kpnp_arg_in(s->size, sizeof *s, s->pad);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->level == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(s->level->size, sizeof *s->level, sizeof *s->level);
	if (r != KPNP_OK) {
		return r;
	}
	if (!accessor_ok(s->manifest_count, s->manifest_at != NULL) ||
	    !accessor_ok(s->table_count, s->table_at != NULL) ||
	    !accessor_ok(s->value_count, s->value_at != NULL) ||
	    !accessor_ok(s->class_count, s->class_at != NULL) ||
	    !accessor_ok(s->baseline_count, s->baseline_at != NULL)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* The cursor's own size: kpnp_check_size, as for every struct the caller keeps. */
static kpnp_result check_cursor_size(const kpnp_decl_cursor *c)
{
	return kpnp_check_size(c->size, sizeof *c, sizeof *c);
}

/* 11.1: the first message of the set is next. */
kpnp_result kpnp_decl_cursor_init(kpnp_decl_cursor *c)
{
	kpnp_result r;

	if (c == NULL) {
		return KPNP_E_INVALID;
	}
	r = check_cursor_size(c);
	if (r == KPNP_OK) {
		c->phase = 0u;
		c->next = 0u;
	}
	return r;
}

/* The phases of a set, in the order 11.1 and 7.2 give: tables before the classes that name them, baselines after
   their classes. */
enum phase { PH_LEVEL, PH_MANIFEST, PH_TABLEDEF, PH_CLASSDEF, PH_TABLESET, PH_BASELINE, PH_DONE };

/* 12.1: the most bytes of the one-entry body that kpnp_manifest_write makes of an entry: its count, a path of
   KPNP_PATH_MAX bytes with its length, a size, the hash and the flags. */
#define ENTRY_BODY_MAX (1u + 1u + KPNP_PATH_MAX + KPNP_VARINT_MAX_BYTES + sizeof(kpnp_sha256) + KPNP_VARINT_MAX_BYTES)
_Static_assert(ENTRY_BODY_MAX <= 256u, "an entry's body is kept on the stack");

/* An accessor answering that there is nothing is not the end of the set: the count says where that is. */
static kpnp_result accessor_result(kpnp_result r)
{
	return r == KPNP_EMPTY ? KPNP_E_INVALID : r;
}

/* The size of a body against what the peer takes (6.2: "max_message") and the room given: a body that does not fit
   a window as large as the peer's limit is over it. */
static kpnp_result fit(kpnp_result r, const kpnp_decl_set *s, kpnp_mspan out, size_t *len)
{
	if (r == KPNP_OK && *len > s->max_message) {
		r = KPNP_E_LIMIT;
	} else if (r == KPNP_E_BUFFER && out.n >= s->max_message) {
		r = KPNP_E_LIMIT;
	}
	if (r != KPNP_OK) {
		*len = 0u;
	}
	return r;
}

/* 12.1: entry i of the manifest as the bytes of its place in a body (no count); the length in *n. */
static kpnp_result entry_bytes(const kpnp_decl_set *s, size_t i, uint8_t *buf, size_t *n)
{
	kpnp_manifest_item item;
	size_t len = 0u;
	kpnp_result r;

	memset(&item, 0, sizeof item);
	item.size = (uint32_t)sizeof item;
	r = accessor_result(s->manifest_at(s->user, i, &item));
	if (r == KPNP_OK) {
		r = kpnp_manifest_write(&item, 1u, kpnp_mspan_of(buf, ENTRY_BODY_MAX), &len);
	}
	if (r == KPNP_OK) {
		*n = len - kpnp_varint_size(1u);
	}
	return r;
}

/* 12.1: how many entries from index first make the next MANIFEST body: as many as keep it within max_message, at
   least one. *size is the body's length. */
static kpnp_result manifest_group(const kpnp_decl_set *s, size_t first, size_t *count, uint64_t *size)
{
	uint8_t buf[ENTRY_BODY_MAX];
	uint64_t sum = 0u;
	size_t n = 0u;
	kpnp_result r = KPNP_OK;

	while (r == KPNP_OK && first + n < s->manifest_count) {
		size_t e = 0u;

		r = entry_bytes(s, first + n, buf, &e);
		if (r != KPNP_OK) {
			break;
		}
		if (kpnp_varint_size(n + 1u) + sum + e > s->max_message) {
			break;
		}
		sum += e;
		n++;
	}
	if (r == KPNP_OK && n == 0u) {
		r = KPNP_E_LIMIT;
	}
	*count = n;
	*size = kpnp_varint_size(n) + sum;
	return r;
}

/* REQ-MANIFEST-006: the MANIFEST bodies of the level together stay within max_manifest. A pass over the whole
   manifest, made at its first body and made again by a call that is tried again after KPNP_E_BUFFER or an accessor's
   error: the cursor holds no more than a phase and an index, so the total is not kept between calls. */
static kpnp_result manifest_total(const kpnp_decl_set *s)
{
	uint64_t total = 0u;
	size_t at = 0u;

	while (at < s->manifest_count) {
		size_t n;
		uint64_t size;
		kpnp_result r = manifest_group(s, at, &n, &size);

		if (r != KPNP_OK) {
			return r;
		}
		r = kpnp_manifest_total_add(&total, size, s->max_manifest);
		if (r != KPNP_OK) {
			return r;
		}
		at += n;
	}
	return KPNP_OK;
}

/* 12.1: the next MANIFEST body; *step is the entries it holds. */
static kpnp_result write_manifest(const kpnp_decl_set *s, size_t first, kpnp_mspan out, size_t *len, size_t *step)
{
	uint8_t buf[ENTRY_BODY_MAX];
	uint64_t size = 0u;
	kpnp_writer w;
	size_t n = 0u;
	size_t i;
	kpnp_result r = first == 0u ? manifest_total(s) : KPNP_OK;

	if (r == KPNP_OK) {
		r = manifest_group(s, first, &n, &size);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, n);
	for (i = 0u; i < n && r == KPNP_OK; i++) {
		size_t e = 0u;

		r = entry_bytes(s, first + i, buf, &e);
		if (r != KPNP_OK) {
			break;
		}
		kpnp_write_bytes(&w, kpnp_span_of(buf + kpnp_varint_size(1u), e));
	}
	*step = n;
	return r == KPNP_OK ? kpnp_writer_finish(&w, len) : r;
}

/* 7.5: TABLEDEF i. */
static kpnp_result write_tabledef(const kpnp_decl_set *s, size_t i, kpnp_mspan out, size_t *len)
{
	kpnp_tabledef t;
	kpnp_result r;

	memset(&t, 0, sizeof t);
	t.size = (uint32_t)sizeof t;
	r = accessor_result(s->table_at(s->user, i, &t));
	return r == KPNP_OK ? kpnp_tabledef_write(&t, out, len) : r;
}

/* 7.2: CLASSDEF i, written from the compiled class. */
static kpnp_result write_classdef(const kpnp_decl_set *s, size_t i, kpnp_mspan out, size_t *len)
{
	const kpnp_class *c = NULL;
	kpnp_result r = accessor_result(s->class_at(s->user, i, &c));

	return r == KPNP_OK ? kpnp_class_write(c, out, len) : r;
}

/* 7.5: TABLESET i. */
static kpnp_result write_tableset(const kpnp_decl_set *s, size_t i, kpnp_mspan out, size_t *len)
{
	kpnp_tableset t;
	kpnp_result r;

	memset(&t, 0, sizeof t);
	t.size = (uint32_t)sizeof t;
	r = accessor_result(s->value_at(s->user, i, &t));
	return r == KPNP_OK ? kpnp_tableset_write(&t, out, len) : r;
}

/* 8.5: BASELINE i: the head names the fields whose values differ from the class's zero start (values are read from
   zero, 8.5). */
static kpnp_result write_baseline(const kpnp_decl_set *s, size_t i, kpnp_mspan out, size_t *len)
{
	kpnp_baseline_item b;
	kpnp_record rec;
	kpnp_result r;

	memset(&b, 0, sizeof b);
	b.size = (uint32_t)sizeof b;
	r = accessor_result(s->baseline_at(s->user, i, &b));
	if (r == KPNP_OK && (b.cls == NULL || b.row == NULL)) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_BASELINE;
	rec.start = KPNP_START_ZERO;
	rec.entity = b.entity;
	r = kpnp_record_diff(&rec, b.cls, NULL, b.row, &rec.head);
	return r == KPNP_OK ? kpnp_baseline_write(&rec, b.cls, b.row, out, len) : r;
}

/* How many messages a phase holds. */
static uint64_t phase_count(const kpnp_decl_set *s, enum phase phase)
{
	switch (phase) {
	case PH_LEVEL:
		return 1u;
	case PH_MANIFEST:
		return s->manifest_count;
	case PH_TABLEDEF:
		return s->table_count;
	case PH_CLASSDEF:
		return s->class_count;
	case PH_TABLESET:
		return s->value_count;
	case PH_BASELINE:
		return s->baseline_count;
	default:
		return 0u;
	}
}

/* The cursor's own size (kpnp_check_size, as every struct the caller keeps), a phase of the set, and an index that is
   not past the phase's count. */
static kpnp_result check_cursor(const kpnp_decl_cursor *c, const kpnp_decl_set *s)
{
	kpnp_result r = check_cursor_size(c);

	if (r != KPNP_OK) {
		return r;
	}
	return c->phase > PH_DONE || c->next > phase_count(s, (enum phase)c->phase) ? KPNP_E_INVALID : KPNP_OK;
}

static const uint32_t g_type[PH_DONE] = { KPNP_MSG_LEVEL,    KPNP_MSG_MANIFEST, KPNP_MSG_TABLEDEF,
                                          KPNP_MSG_CLASSDEF, KPNP_MSG_TABLESET, KPNP_MSG_BASELINE };

/* The body at the cursor; *step is how many entries of the phase it covers. */
static kpnp_result write_at(const kpnp_decl_set *s, const kpnp_decl_cursor *c, kpnp_mspan out, size_t *len,
                            size_t *step)
{
	size_t i = (size_t)c->next;

	*step = 1u;
	switch (c->phase) {
	case PH_LEVEL:
		return kpnp_level_write(s->level, out, len);
	case PH_MANIFEST:
		return write_manifest(s, i, out, len, step);
	case PH_TABLEDEF:
		return write_tabledef(s, i, out, len);
	case PH_CLASSDEF:
		return write_classdef(s, i, out, len);
	case PH_TABLESET:
		return write_tableset(s, i, out, len);
	default:
		return write_baseline(s, i, out, len);
	}
}

/* 11.1, 13, REQ-MANIFEST-006: the phase and index of the next message, passing over the phases that are done. */
static kpnp_decl_cursor settle(const kpnp_decl_set *s, kpnp_decl_cursor c)
{
	while (c.phase < PH_DONE && c.next >= phase_count(s, (enum phase)c.phase)) {
		c.phase++;
		c.next = 0u;
	}
	return c;
}

kpnp_result kpnp_decl_write_next(const kpnp_decl_set *s, kpnp_decl_cursor *c, kpnp_msg_type *type, kpnp_mspan out,
                                 size_t *len)
{
	kpnp_decl_cursor at;
	size_t step = 0u;
	kpnp_result r;

	if (len == NULL) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (s == NULL || c == NULL || type == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_decl_set_check(s);
	if (r == KPNP_OK) {
		r = check_cursor(c, s);
	}
	if (r != KPNP_OK) {
		return r;
	}
	at = settle(s, *c);
	if (at.phase == PH_DONE) {
		return KPNP_EMPTY;
	}
	r = fit(write_at(s, &at, out, len, &step), s, out, len);
	if (r == KPNP_OK) {
		at.next += step;
		*c = settle(s, at);
		*type = kpnp_msg_type_of(g_type[at.phase]);
	}
	return r;
}
