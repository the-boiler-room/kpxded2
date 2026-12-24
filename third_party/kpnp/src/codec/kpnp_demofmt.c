/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The demo file format (kpnp/codec/demofmt.h, 13): a signature and records of a kind, a time and a body. The walk
   returns every record, unknown kinds included; the caller skips them, and adds the time of a record it skips to
   the time of the next (REQ-DEMO-001). */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "kpnp/codec/demofmt.h"

/* 13: "KPNP", carriage return, line feed, 0x1A, line feed. */
static const uint8_t signature[KPNP_DEMO_SIGNATURE_LEN] = {0x4Bu, 0x50u, 0x4Eu, 0x50u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

/* 13: begin sets the walk's state, so only its size is checked. */
kpnp_result kpnp_demo_begin(kpnp_demo_iter *it, kpnp_span file)
{
	kpnp_result r;

	if (it == NULL || !kpnp_span_valid(file)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(it->size, sizeof *it, sizeof *it);
	if (r != KPNP_OK) {
		return r;
	}
	if (file.n < sizeof signature) {
		return KPNP_E_SHORT;
	}
	if (memcmp(file.p, signature, sizeof signature) != 0) {
		return KPNP_E_MALFORMED;
	}
	it->end = KPNP_DEMO_RUNNING;
	it->count = 0u;
	it->rest = kpnp_span_of(file.p + sizeof signature, file.n - sizeof signature);
	return KPNP_OK;
}

/* 13, REQ-DEMO-003: a record that ends the file: the walk is over, its state says how, and the record's own bytes
   stay in rest. A header cut short, or a body that runs past the end, is a cut file; a malformed varint ends the
   file like a cut one, with its own state. */
static kpnp_result end_walk(kpnp_demo_iter *it, kpnp_result why)
{
	it->end = why == KPNP_E_SHORT ? KPNP_DEMO_CUT : KPNP_DEMO_BROKEN;
	return KPNP_EMPTY;
}

/* 13, B.46, REQ-DEMO-007, REQ-DEMO-008: the structure of the start of a file, tested on a whole record: the first
   record is of kind 1 (its time is ignored), and the second is of kind 2. A record that is cut is not tested, so a file
   cut inside its first record is a cut file. */
static bool start_is_ordered(uint64_t count, const kpnp_demo_record *g)
{
	if (count == 0u) {
		return g->kind == 1u;
	}
	return count != 1u || g->kind == 2u;
}

/* 13 */
kpnp_result kpnp_demo_head_read(kpnp_span bytes, kpnp_demo_head *h, size_t *used)
{
	kpnp_reader rd;
	kpnp_demo_head g;
	kpnp_result res;

	if (h == NULL || used == NULL || !kpnp_span_valid(bytes)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(h->size, sizeof *h, sizeof *h);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&rd, bytes);
	memset(&g, 0, sizeof g);
	g.size = h->size;
	g.kind = kpnp_read_varint(&rd);
	g.time_us = kpnp_read_varint(&rd);
	g.length = kpnp_read_varint(&rd);
	res = kpnp_reader_result(&rd);
	if (res == KPNP_OK) {
		*h = g;
		*used = kpnp_reader_pos(&rd);
	}
	return res;
}

/* 13: the next record's header and body at the start of rest, *used its bytes; the result is KPNP_OK,
   KPNP_E_SHORT (cut), KPNP_E_MALFORMED (broken) or KPNP_E_RANGE (a whole first record that is not of kind 1, or a
   whole second record that is not of kind 2). */
static kpnp_result read_record(kpnp_span rest, uint64_t count, kpnp_demo_record *g, size_t *used)
{
	kpnp_demo_head h;
	size_t head = 0u;
	kpnp_result res;

	memset(&h, 0, sizeof h);
	h.size = (uint32_t)sizeof h;
	res = kpnp_demo_head_read(rest, &h, &head);
	if (res != KPNP_OK) {
		return res;
	}
	if (h.length > rest.n - head) {
		return KPNP_E_SHORT;
	}
	g->kind = h.kind;
	g->time_us = h.time_us;
	g->body = h.length == 0u ? kpnp_span_of(NULL, 0u) : kpnp_span_of(rest.p + head, (size_t)h.length);
	*used = head + (size_t)h.length;
	return start_is_ordered(count, g) ? KPNP_OK : KPNP_E_RANGE;
}

/* 13, REQ-DEMO-001, REQ-DEMO-003. After kind 5 the walk is over, with end EOF set when that record is returned (its body is
   ignored, and so is every record after it); a file that runs out of bytes without one is a cut file. The first two
   records must be of kinds 1 and 2, and the time of the first is returned as read (REQ-DEMO-007); the walk stays where it is on KPNP_E_RANGE. */
kpnp_result kpnp_demo_next(kpnp_demo_iter *it, kpnp_demo_record *r)
{
	kpnp_demo_record g;
	size_t used = 0u;
	kpnp_result res;

	if (it == NULL || r == NULL) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(it->size, sizeof *it, sizeof *it);
	if (res == KPNP_OK) {
		res = kpnp_check_size(r->size, sizeof *r, sizeof *r);
	}
	if (res == KPNP_OK && !kpnp_span_valid(it->rest)) {
		res = KPNP_E_INVALID;
	}
	if (res != KPNP_OK) {
		return res;
	}
	if (it->end != KPNP_DEMO_RUNNING) {
		return KPNP_EMPTY;
	}
	if (it->rest.n == 0u) {
		it->end = KPNP_DEMO_CUT; /* only a record of kind 5 ends a file in order */
		return KPNP_EMPTY;
	}
	memset(&g, 0, sizeof g);
	res = read_record(it->rest, it->count, &g, &used);
	if (res == KPNP_E_RANGE) {
		return res;
	}
	if (res != KPNP_OK) {
		return end_walk(it, res);
	}
	g.size = r->size;
	*r = g;
	it->count++;
	if (g.kind == KPNP_DEMO_KIND_END) {
		it->rest = kpnp_span_of(NULL, 0u);
		it->end = KPNP_DEMO_EOF;
	} else {
		it->rest = used == it->rest.n ? kpnp_span_of(NULL, 0u) : kpnp_span_of(it->rest.p + used, it->rest.n - used);
	}
	return KPNP_OK;
}

/* 13: nothing is written when the signature does not fit. */
kpnp_result kpnp_demo_signature_write(kpnp_mspan out, size_t *len)
{
	if (len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	if (out.n < sizeof signature) {
		return KPNP_E_BUFFER;
	}
	memcpy(out.p, signature, sizeof signature);
	*len = sizeof signature;
	return KPNP_OK;
}

/* 13: any kind and any time are written as given (the writer does not know which record it writes: a recorder gives
   the first record the time 0, REQ-DEMO-007); nothing is written when the record does not fit. */
kpnp_result kpnp_demo_record_write(const kpnp_demo_record *r, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result res;
	size_t head;

	if (r == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_arg_in(r->size, sizeof *r, r->pad);
	if (res == KPNP_OK && !kpnp_span_valid(r->body)) {
		res = KPNP_E_INVALID;
	}
	if (res != KPNP_OK) {
		return res;
	}
	head = kpnp_varint_size(r->kind) + kpnp_varint_size(r->time_us) + kpnp_varint_size(r->body.n);
	if (!kpnp_fits_room(head, r->body.n, out.n)) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, r->kind);
	kpnp_write_varint(&w, r->time_us);
	kpnp_write_run(&w, r->body);
	res = kpnp_writer_result(&w);
	if (res == KPNP_OK) {
		*len = kpnp_writer_written(&w).n;
	}
	return res;
}
