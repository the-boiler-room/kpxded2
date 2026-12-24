/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The LEVEL and MANIFEST bodies (kpnp/codec/decl.h). A reader fills a struct only when the whole message it reads
   is good: after any error the struct the caller gave is as it was. A writer gives *len 0 after any error. */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "base/kpnp_names.h"
#include "codec/kpnp_decl_private.h"
#include "kpnp/codec/decl.h"

/* 7.1, REQ-LEVEL-008: the tick length in microseconds. */
static bool tick_ok(uint64_t tick_usec)
{
	return tick_usec >= KPNP_TICK_USEC_MIN && tick_usec <= KPNP_TICK_USEC_MAX;
}

/* 7.1, REQ-LEVEL-011 to REQ-LEVEL-013: a run of at most max bytes. */
static bool within(kpnp_span s, size_t max)
{
	return s.n <= max;
}

/* 7.1: the reader's last read gave s; it is kept in *out when the read held and s is at most max bytes long
   (KPNP_E_RANGE otherwise). */
static kpnp_result keep_within(const kpnp_reader *r, kpnp_span s, size_t max, kpnp_span *out)
{
	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	if (!within(s, max)) {
		return KPNP_E_RANGE;
	}
	*out = s;
	return KPNP_OK;
}

/* 7.1: a LEVEL the caller gives to write: its size, pads and spans. */
static kpnp_result check_level_in(const kpnp_level *m)
{
	kpnp_result r = kpnp_check_size(m->size, sizeof *m, sizeof *m);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(m->pad, sizeof m->pad) || !kpnp_span_valid(m->map) || !kpnp_span_valid(m->title) ||
	    !kpnp_span_valid(m->move_id)) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 12.1, REQ-MANIFEST-002: one entry the caller gives to write: its size and pads, and a path the reader accepts. */
static kpnp_result check_item_in(const kpnp_manifest_item *e)
{
	kpnp_manifest_path path;
	kpnp_result r = kpnp_arg_in(e->size, sizeof *e, e->pad);

	if (r != KPNP_OK) {
		return r;
	}
	if (!kpnp_arg_pad_zero(e->pad_end, sizeof e->pad_end) || e->path.len > KPNP_PATH_MAX ||
	    kpnp_manifest_path_parse(kpnp_manifest_path_span(&e->path), &path) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 7.1, REQ-LEVEL-008, REQ-LEVEL-009: the three varints that are judged; the player is below max_entities, which
   is at most KPNP_CLIENT_LIMIT_MAX and so fits the entity number. */
static kpnp_result take_numbers(kpnp_reader *r, uint64_t max_entities, kpnp_level *got)
{
	uint64_t player;

	got->flags = kpnp_read_varint(r);
	got->tick_usec = kpnp_read_varint(r);
	player = kpnp_read_varint(r);
	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	if (!tick_ok(got->tick_usec) || player >= max_entities) {
		return KPNP_E_RANGE;
	}
	got->player = kpnp_entity_of((uint32_t)player);
	return KPNP_OK;
}

/* 7.1, REQ-LEVEL-010: the game directory. */
static kpnp_result take_game(kpnp_reader *r, kpnp_gamedir *out)
{
	kpnp_span s = kpnp_read_run(r);

	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	return kpnp_gamedir_parse(s, out);
}

/* 7.1, 7.4: the movement name. */
static kpnp_result take_name(kpnp_reader *r, kpnp_name *out)
{
	kpnp_span s = kpnp_read_run(r);

	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	return kpnp_name_parse(s, out);
}

/* 7.1, REQ-LEVEL-011 to REQ-LEVEL-013: the map, the title (strings: no zero byte) and the identity (any bytes). */
static kpnp_result take_texts(kpnp_reader *r, kpnp_level *got)
{
	kpnp_span s = kpnp_read_string(r);
	kpnp_result res = keep_within(r, s, KPNP_MAP_MAX, &got->map);

	if (res == KPNP_OK) {
		s = kpnp_read_string(r);
		res = keep_within(r, s, KPNP_TITLE_MAX, &got->title);
	}
	if (res == KPNP_OK) {
		res = take_name(r, &got->movement);
	}
	if (res == KPNP_OK) {
		s = kpnp_read_run(r);
		res = keep_within(r, s, KPNP_MOVE_ID_MAX, &got->move_id);
	}
	return res;
}

/* 7.1, REQ-LEVEL-001, REQ-LEVEL-008 to REQ-LEVEL-013. The serial is any varint: the order of serials is the
   session's. max_entities is the client's own limit, 1 to KPNP_CLIENT_LIMIT_MAX; another value is
   KPNP_E_INVALID. */
kpnp_result kpnp_level_read(kpnp_span body, uint64_t max_entities, kpnp_level *m)
{
	kpnp_reader r;
	kpnp_level got;
	kpnp_result res;

	if (m == NULL || !kpnp_span_valid(body) || max_entities < 1u || max_entities > KPNP_CLIENT_LIMIT_MAX) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	memset(&got, 0, sizeof got);
	got.size = m->size;
	kpnp_reader_init(&r, body);
	got.serial = kpnp_level_serial_of(kpnp_read_varint(&r));
	res = take_numbers(&r, max_entities, &got);
	if (res == KPNP_OK) {
		res = take_game(&r, &got.game);
	}
	if (res == KPNP_OK) {
		res = take_texts(&r, &got);
	}
	if (res == KPNP_OK) {
		*m = got;
	}
	return res;
}

/* 7.1: the values a LEVEL may carry, as the reader accepts them (the player's bound is the reader's client's). */
static kpnp_result check_level_values(const kpnp_level *m)
{
	kpnp_gamedir game;
	kpnp_name movement;

	if (!tick_ok(m->tick_usec) || !within(m->map, KPNP_MAP_MAX) || !within(m->title, KPNP_TITLE_MAX) ||
	    !within(m->move_id, KPNP_MOVE_ID_MAX) || kpnp_span_has_zero(m->map) || kpnp_span_has_zero(m->title) ||
	    m->game.len > KPNP_GAMEDIR_MAX || m->movement.len > KPNP_NAME_MAX) {
		return KPNP_E_INVALID;
	}
	if (kpnp_gamedir_parse(kpnp_gamedir_span(&m->game), &game) != KPNP_OK ||
	    kpnp_name_parse(kpnp_name_span(&m->movement), &movement) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 7.1: the values that are not valid are KPNP_E_INVALID, as the writer's rule is for every body. */
kpnp_result kpnp_level_write(const kpnp_level *m, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	res = check_level_in(m);
	if (res == KPNP_OK) {
		res = check_level_values(m);
	}
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, m->serial.v);
	kpnp_write_varint(&w, m->flags);
	kpnp_write_varint(&w, m->tick_usec);
	kpnp_write_varint(&w, m->player.v);
	kpnp_write_string(&w, kpnp_gamedir_span(&m->game));
	kpnp_write_string(&w, m->map);
	kpnp_write_string(&w, m->title);
	kpnp_write_string(&w, kpnp_name_span(&m->movement));
	kpnp_write_run(&w, m->move_id);
	return kpnp_writer_finish(&w, len);
}

/* 12.1: reads the count; a count the rest of the body cannot hold is KPNP_E_SHORT before any entry is read. */
kpnp_result kpnp_manifest_begin(kpnp_manifest_iter *it, kpnp_span body)
{
	kpnp_reader r;
	uint64_t count;
	kpnp_result res;

	if (it == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	count = kpnp_read_varint(&r);
	if (kpnp_reader_result(&r) != KPNP_OK) {
		return kpnp_reader_result(&r);
	}
	if (count > kpnp_reader_left(&r) / KPNP_MANIFEST_ENTRY_MIN) {
		return KPNP_E_SHORT;
	}
	it->left = count;
	it->rest = kpnp_read_rest(&r);
	return KPNP_OK;
}

/* 12.1, REQ-MANIFEST-001, REQ-MANIFEST-002: path, size, hash and flags of one entry. */
static kpnp_result take_entry(kpnp_reader *r, kpnp_manifest_item *got)
{
	kpnp_span path = kpnp_read_run(r);
	kpnp_span hash;

	got->file_size = kpnp_read_varint(r);
	hash = kpnp_read_bytes(r, sizeof got->hash.b);
	got->flags = kpnp_read_varint(r);
	if (kpnp_reader_result(r) != KPNP_OK) {
		return kpnp_reader_result(r);
	}
	memcpy(got->hash.b, hash.p, hash.n);
	return kpnp_manifest_path_parse(path, &got->path);
}

/* 12.1: the next entry; the walk and *e are as they were after any error. */
kpnp_result kpnp_manifest_next(kpnp_manifest_iter *it, kpnp_manifest_item *e)
{
	kpnp_reader r;
	kpnp_manifest_item got;
	kpnp_result res;

	if (it == NULL || e == NULL) {
		return KPNP_E_INVALID;
	}
	res = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (res == KPNP_OK) {
		res = kpnp_check_size(e->size, sizeof *e, sizeof *e);
	}
	if (res != KPNP_OK) {
		return res;
	}
	if (it->left == 0u) {
		return KPNP_EMPTY;
	}
	memset(&got, 0, sizeof got);
	got.size = e->size;
	kpnp_reader_init(&r, it->rest);
	res = take_entry(&r, &got);
	if (res == KPNP_OK) {
		*e = got;
		it->left--;
		it->rest = kpnp_read_rest(&r);
	}
	return res;
}

/* 12.1: the n entries as one body, strided by their own size. A path the reader would refuse is KPNP_E_INVALID. */
kpnp_result kpnp_manifest_write(const kpnp_manifest_item *items, size_t n, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;
	size_t i;

	if (len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	res = kpnp_arg_array(items, n, sizeof *items, sizeof *items);
	for (i = 0u; i < n && res == KPNP_OK; i++) {
		res = check_item_in((const kpnp_manifest_item *)kpnp_strided_at(items, i));
	}
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, n);
	for (i = 0u; i < n; i++) {
		const kpnp_manifest_item *e = (const kpnp_manifest_item *)kpnp_strided_at(items, i);

		kpnp_write_string(&w, kpnp_manifest_path_span(&e->path));
		kpnp_write_varint(&w, e->file_size);
		kpnp_write_bytes(&w, kpnp_span_of(e->hash.b, sizeof e->hash.b));
		kpnp_write_varint(&w, e->flags);
	}
	return kpnp_writer_finish(&w, len);
}

/* 12.1, REQ-MANIFEST-006: see kpnp_decl_private.h. */
kpnp_result kpnp_manifest_total_add(uint64_t *total, uint64_t n, uint64_t max_manifest)
{
	if (*total > max_manifest || n > max_manifest - *total) {
		return KPNP_E_LIMIT;
	}
	*total += n;
	return KPNP_OK;
}

/* 12.1, REQ-MANIFEST-008: *total is unchanged when the bodies would pass max_manifest. */
kpnp_result kpnp_manifest_tally(uint64_t *total, kpnp_span body, uint64_t max_manifest)
{
	if (total == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	return kpnp_manifest_total_add(total, body.n, max_manifest);
}
