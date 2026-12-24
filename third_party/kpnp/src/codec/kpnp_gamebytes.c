/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The game's bytes (kpnp/codec/gamebytes.h): the items of a GAMEDATA body (9.3) and the server's test of a unit's
   first byte (9.2, 9.3). The stuffed-text splitter is in kpnp_stuffed.c. */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "kpnp/codec/gamebytes.h"

/* 9.3: a direction or an angle, which protocol 32 codes in one byte. */
static bool item_is_byte(const kpnp_gamedata_item *g)
{
	return g->kind == KPNP_GD_DIRECTION || g->kind == KPNP_GD_ANGLE;
}

/* 9.3: the members an item of a kind does not use are zero, the pad among them. */
static bool item_unused_zero(const kpnp_gamedata_item *g)
{
	bool num = (g->kind >= KPNP_GD_BYTE && g->kind <= KPNP_GD_LONG) || item_is_byte(g);
	bool pos = g->kind == KPNP_GD_POSITION;

	return (num || g->num == 0) && (pos || (g->pos[0] == 0 && g->pos[1] == 0 && g->pos[2] == 0)) &&
	       (g->kind == KPNP_GD_STRING || (g->text.p == NULL && g->text.n == 0u)) &&
	       (g->kind == KPNP_GD_FLOAT || g->f32 == 0u) && g->pad == 0u;
}

/* 9.3: a kind of the table, a direction or angle that fits a byte, a string without a zero byte, nothing set that
   the kind does not use. */
static kpnp_result check_item(const kpnp_gamedata_item *g)
{
	kpnp_result r = kpnp_check_size(g->size, sizeof *g, sizeof *g);

	if (r != KPNP_OK) {
		return r;
	}
	if (g->kind < KPNP_GD_BYTE || g->kind > KPNP_GD_ANGLE || !kpnp_span_valid(g->text)) {
		return KPNP_E_INVALID;
	}
	if (item_is_byte(g) && (g->num < 0 || g->num > 0xFF)) {
		return KPNP_E_INVALID;
	}
	if (g->text.n != 0u && memchr(g->text.p, 0, g->text.n) != NULL) {
		return KPNP_E_INVALID;
	}
	return item_unused_zero(g) ? KPNP_OK : KPNP_E_INVALID;
}

/* 9.3: a string item's bytes up to its zero byte, which is read with them. No zero byte before the end of in is
   KPNP_E_SHORT. */
static kpnp_result read_string_item(kpnp_reader *r, kpnp_span in, kpnp_gamedata_item *g)
{
	size_t pos = kpnp_reader_pos(r);
	const uint8_t *z = pos < in.n ? memchr(in.p + pos, 0, in.n - pos) : NULL;

	if (z == NULL) {
		return KPNP_E_SHORT;
	}
	g->text = kpnp_read_bytes(r, (size_t)(z - (in.p + pos)));
	(void)kpnp_read_u8(r);
	return kpnp_reader_result(r);
}

/* 9.3: the item's value after its kind byte, from r (over in) into g. */
static kpnp_result read_value(kpnp_reader *r, kpnp_span in, kpnp_gamedata_item *g)
{
	size_t i;

	switch (g->kind) {
	case KPNP_GD_BYTE:
	case KPNP_GD_SHORT:
	case KPNP_GD_LONG:
		g->num = kpnp_read_zigzag(r);
		break;
	case KPNP_GD_FLOAT:
		g->f32 = kpnp_read_u32le(r);
		break;
	case KPNP_GD_STRING:
		return read_string_item(r, in, g);
	case KPNP_GD_POSITION:
		for (i = 0u; i < 3u; i++) {
			g->pos[i] = kpnp_read_zigzag(r);
		}
		break;
	default: /* direction, angle: one byte */
		g->num = (int64_t)kpnp_read_u8(r);
		break;
	}
	return kpnp_reader_result(r);
}

/* 9.3 */
kpnp_result kpnp_gamedata_read(kpnp_span in, kpnp_gamedata_item *item, size_t *used)
{
	kpnp_reader rd;
	kpnp_gamedata_item g;
	kpnp_result r;

	if (item == NULL || used == NULL || !kpnp_span_valid(in)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(item->size, sizeof *item, sizeof *item);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_reader_init(&rd, in);
	memset(&g, 0, sizeof g);
	g.size = item->size;
	g.kind = kpnp_read_u8(&rd);
	if (kpnp_reader_result(&rd) == KPNP_OK && (g.kind < KPNP_GD_BYTE || g.kind > KPNP_GD_ANGLE)) {
		return KPNP_E_MALFORMED;
	}
	r = kpnp_reader_result(&rd) == KPNP_OK ? read_value(&rd, in, &g) : kpnp_reader_result(&rd);
	if (r == KPNP_OK) {
		*item = g;
		*used = kpnp_reader_pos(&rd);
	}
	return r;
}

/* 9.3: the bytes an item takes on the wire; the item has passed check_item. */
static size_t item_size(const kpnp_gamedata_item *g)
{
	switch (g->kind) {
	case KPNP_GD_BYTE:
	case KPNP_GD_SHORT:
	case KPNP_GD_LONG:
		return 1u + kpnp_zigzag_size(g->num);
	case KPNP_GD_FLOAT:
		return 1u + 4u;
	case KPNP_GD_STRING:
		return 1u + g->text.n + 1u;
	case KPNP_GD_POSITION:
		return 1u + kpnp_zigzag_size(g->pos[0]) + kpnp_zigzag_size(g->pos[1]) + kpnp_zigzag_size(g->pos[2]);
	default:
		return 1u + 1u;
	}
}

/* 9.3: the item's kind byte and value into w; the item has passed check_item and its room is there. */
static void write_item(kpnp_writer *w, const kpnp_gamedata_item *g)
{
	size_t i;

	kpnp_write_u8(w, (uint8_t)g->kind);
	switch (g->kind) {
	case KPNP_GD_BYTE:
	case KPNP_GD_SHORT:
	case KPNP_GD_LONG:
		kpnp_write_zigzag(w, g->num);
		break;
	case KPNP_GD_FLOAT:
		kpnp_write_u32le(w, g->f32);
		break;
	case KPNP_GD_STRING:
		kpnp_write_bytes(w, g->text);
		kpnp_write_u8(w, 0u);
		break;
	case KPNP_GD_POSITION:
		for (i = 0u; i < 3u; i++) {
			kpnp_write_zigzag(w, g->pos[i]);
		}
		break;
	default:
		kpnp_write_u8(w, (uint8_t)g->num);
		break;
	}
}

/* 9.3: nothing is written when the item does not fit. */
kpnp_result kpnp_gamedata_write(const kpnp_gamedata_item *item, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result r;

	if (item == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	r = check_item(item);
	if (r != KPNP_OK) {
		return r;
	}
	if (item_size(item) > out.n) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	write_item(&w, item);
	r = kpnp_writer_result(&w);
	if (r == KPNP_OK) {
		*len = kpnp_writer_written(&w).n;
	}
	return r;
}

/* 9.2, REQ-LEGACY-001: what the server does with a unit whose first byte is n. The numbers LEGACY lists are sent
   (1, 2, 3 muzzle flashes, 4 temporary entity, 5 layout, 6 inventory, 7 status bar switch, 12 print, 13 stuffed
   text, 17 centre print); 9 and 10 close the connection with reason 0 and 6; every other number is never sent. */
static uint32_t number_verdict(uint32_t n)
{
	switch (n) {
	case 1u:
	case 2u:
	case 3u:
	case 4u:
	case 5u:
	case 6u:
	case 7u:
	case 12u:
	case 13u:
	case 17u:
		return KPNP_UNIT_SEND;
	case 9u:
		return KPNP_UNIT_CLOSE_FINISHED;
	case 10u:
		return KPNP_UNIT_CLOSE_RESTART;
	default:
		return KPNP_UNIT_NEVER;
	}
}

/* 9.2, REQ-LEGACY-001. An empty unit (a send call with no byte) makes no unit: the server sends nothing, so the
   verdict is KPNP_UNIT_NEVER. */
kpnp_result kpnp_legacy_unit_test(kpnp_span unit, uint32_t *verdict)
{
	if (verdict == NULL || !kpnp_span_valid(unit)) {
		return KPNP_E_INVALID;
	}
	*verdict = unit.n == 0u ? KPNP_UNIT_NEVER : number_verdict(unit.p[0]);
	return KPNP_OK;
}

/* 9.3, REQ-LEGACY-001. No items is a unit that is never sent, as for 9.2, and so is a unit whose first byte is no kind
   of 1, 2 or 3 ("another kind": zero and the kinds of the table above 3 included), whatever follows. The number of a
   first item of kind 1, 2 or 3 is the low eight bits of the integer it holds; that item must be one the reader
   accepts. */
kpnp_result kpnp_gamedata_unit_test(kpnp_span items, uint32_t *verdict)
{
	kpnp_gamedata_item first;
	size_t used = 0u;
	kpnp_result r;

	if (verdict == NULL || !kpnp_span_valid(items)) {
		return KPNP_E_INVALID;
	}
	if (items.n == 0u || items.p[0] < KPNP_GD_BYTE || items.p[0] > KPNP_GD_LONG) {
		*verdict = KPNP_UNIT_NEVER;
		return KPNP_OK;
	}
	memset(&first, 0, sizeof first);
	first.size = (uint32_t)sizeof first;
	r = kpnp_gamedata_read(items, &first, &used);
	if (r != KPNP_OK) {
		return r;
	}
	*verdict = number_verdict((uint8_t)(uint64_t)first.num);
	return KPNP_OK;
}
