/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Message framing (kpnp/codec/frame.h), 6.2. */

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "kpnp/codec/frame.h"

/* 6.2: a type (varint), a length (varint) and that many bytes. The reader keeps its error: KPNP_E_MALFORMED for a
   type or length not in its one form, KPNP_E_SHORT when the bytes end inside the type, the length or the body,
   KPNP_E_LIMIT for a length past `max` (REQ-FRAME-004) once the length is known. *type and *body are set only when
   the message is whole. */
static void read_message(kpnp_reader *r, uint64_t max, kpnp_msg_type *type, kpnp_span *body)
{
	uint64_t t = kpnp_read_varint(r);
	kpnp_span b = kpnp_read_run_max(r, max);

	if (kpnp_reader_result(r) == KPNP_OK) {
		*type = kpnp_msg_type_of(t);
		*body = b;
	}
}

/* 5.1, 6.2, REQ-FRAME-002, REQ-HDR-009, REQ-INT-004: every type and length of the run is read, and every body
   fits, before anything is applied. *count is 0 on a failure. */
kpnp_result kpnp_frame_check(kpnp_span messages, size_t *count)
{
	kpnp_frame_iter it;
	kpnp_msg_view m;
	kpnp_result r;
	size_t n = 0u;

	if (count == NULL || !kpnp_span_valid(messages)) {
		return KPNP_E_INVALID;
	}
	*count = 0u;
	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	m.size = (uint32_t)sizeof m;
	r = kpnp_frame_begin(&it, messages);
	while (r == KPNP_OK) {
		r = kpnp_frame_next(&it, &m);
		n += r == KPNP_OK ? 1u : 0u;
	}
	if (r != KPNP_EMPTY) {
		return r;
	}
	*count = n;
	return KPNP_OK;
}

/* 6.2: the walk starts at the first message. */
kpnp_result kpnp_frame_begin(kpnp_frame_iter *it, kpnp_span messages)
{
	kpnp_result r;

	if (it == NULL || !kpnp_span_valid(messages)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r == KPNP_OK) {
		it->rest = messages;
	}
	return r;
}

/* 6.2, REQ-FRAME-002: the next message; KPNP_EMPTY at the end. A malformed or cut message is the reader's error and
   leaves the walk where it was. */
kpnp_result kpnp_frame_next(kpnp_frame_iter *it, kpnp_msg_view *m)
{
	kpnp_reader r;
	kpnp_result res;

	if (it == NULL || m == NULL) {
		return KPNP_E_INVALID;
	}
	res = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (res == KPNP_OK) {
		res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	}
	if (res != KPNP_OK) {
		return res;
	}
	if (!kpnp_span_valid(it->rest)) {
		return KPNP_E_INVALID;
	}
	if (it->rest.n == 0u) {
		return KPNP_EMPTY;
	}
	kpnp_reader_init(&r, it->rest);
	read_message(&r, UINT64_MAX, &m->type, &m->body);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		m->pad = 0u;
		it->rest = kpnp_span_of(it->rest.p + kpnp_reader_pos(&r), it->rest.n - kpnp_reader_pos(&r));
	}
	return res;
}

/* 6.2, REQ-FRAME-001: every 64-bit type is a varint the framing can write, so the type has no range to check here;
   which types a connection may send is the sender's business (6.3), not the codec's. The whole message is written
   or nothing: KPNP_E_BUFFER leaves out as it was, and *len is 0. */
kpnp_result kpnp_frame_write(kpnp_msg_type t, kpnp_span body, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	size_t need;

	if (len == NULL || !kpnp_span_valid(body) || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	need = kpnp_framed_size(t, body.n);
	if (need == SIZE_MAX || need > out.n) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, t.v);
	kpnp_write_run(&w, body);
	*len = kpnp_writer_written(&w).n;
	return kpnp_writer_result(&w);
}

/* 6.1, 6.2, REQ-FRAME-004, REQ-INT-004: the next whole message at the start of a delivered stream run. A length past
   max_message is KPNP_E_LIMIT as soon as it is known; a run that ends inside the type, the length or the body is
   KPNP_E_SHORT, from which the caller reads again when more bytes have come. *used is 0 on a failure. */
kpnp_result kpnp_frame_stream_next(kpnp_span run, uint64_t max_message, kpnp_msg_view *m, size_t *used)
{
	kpnp_reader r;
	kpnp_result res;

	if (m == NULL || used == NULL || !kpnp_span_valid(run)) {
		return KPNP_E_INVALID;
	}
	*used = 0u;
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, run);
	read_message(&r, max_message, &m->type, &m->body);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		m->pad = 0u;
		*used = kpnp_reader_pos(&r);
	}
	return res;
}
