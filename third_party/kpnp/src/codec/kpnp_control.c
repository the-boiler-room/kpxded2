/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The control messages (kpnp/codec/control.h) other than HELLO: the walk over a list of parameters, PARAM, CLOSE,
   STREAM, COMMAND and USERINFO, and the two reserved-value helpers. HELLO is in kpnp_hello.c. Each public codec
   function is a thin wrapper over a reader-based or writer-based private form (kpnp_control.h). A reader fills its
   struct only when the whole body is accepted; a writer sets *len to 0 when it fails. */

#include <string.h>

#include "base/kpnp_argcheck.h"
#include "kpnp_control.h"
#include "kpnp/registry.h"

/* 6.4: the streams of the core: stream 0 of both sides, stream 1 of the server. */
#define STREAM_RELIABLE 0u
#define STREAM_FILES 1u
/* 6.3: the types never defined are the even ones from 48, eight of them; 4.5: reserved identifiers. */
#define RESERVED_TYPE_FIRST 48u
#define RESERVED_TYPE_COUNT 8u
#define RESERVED_PARAM_MUL 31u
#define RESERVED_PARAM_ADD 27u

/* ---- shared helpers (kpnp_control.h) ---- */

/* The side that sent a message: the client or the server. */
bool kpnp_control_side_ok(kpnp_reg_from from)
{
	return from == KPNP_FROM_CLIENT || from == KPNP_FROM_SERVER;
}

/* 4.5, REQ-HELLO-025: whether the parameter is one of the eight limits a client states ("max_entities",
   "max_classes", "max_table_bytes", "max_table_entries", "max_tables", "history", "max_parts", "max_manifest"),
   which a server reads at the greatest value it knows when the client states more. */
static bool param_limit_clamps(const kpnp_reg_param *reg)
{
	switch (reg->id.v) {
	case KPNP_PID_MAX_ENTITIES:
	case KPNP_PID_MAX_CLASSES:
	case KPNP_PID_MAX_TABLE_BYTES:
	case KPNP_PID_MAX_TABLE_ENTRIES:
	case KPNP_PID_MAX_TABLES:
	case KPNP_PID_HISTORY:
	case KPNP_PID_MAX_PARTS:
	case KPNP_PID_MAX_MANIFEST:
		return true;
	default:
		return false;
	}
}

/* 4.5, REQ-HELLO-004, REQ-HELLO-005, REQ-HELLO-025: a client limit above its greatest is read as the greatest. */
kpnp_result kpnp_param_varint_read(const kpnp_reg_param *reg, kpnp_span value, uint64_t *out)
{
	kpnp_reader r;
	uint64_t v;

	kpnp_reader_init(&r, value);
	v = kpnp_read_varint(&r);
	if (kpnp_reader_result(&r) != KPNP_OK || !kpnp_reader_at_end(&r)) {
		return KPNP_E_MALFORMED;
	}
	if (param_limit_clamps(reg) && v > reg->max) {
		v = reg->max;
	}
	if (!kpnp_reg_value_ok(reg, v)) {
		return KPNP_E_RANGE;
	}
	*out = v;
	return KPNP_OK;
}

/* 4.5 */
void kpnp_param_put_varint(kpnp_writer *w, uint64_t id, uint64_t v)
{
	kpnp_write_varint(w, id);
	kpnp_write_varint(w, kpnp_varint_size(v));
	kpnp_write_varint(w, v);
}

/* ---- the walk over a list of parameters (4.5) ---- */

/* 4.5 */
kpnp_result kpnp_params_begin(kpnp_param_iter *it, kpnp_span body)
{
	kpnp_result r;

	if (it == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r == KPNP_OK) {
		it->rest = body;
	}
	return r;
}

/* 4.5, REQ-FRAME-010: an identifier and a length (both varints) and the value they give. A parameter that is cut
   short is KPNP_E_SHORT, a varint not in its shortest form KPNP_E_MALFORMED; the walk stays where it was. */
kpnp_result kpnp_params_next(kpnp_param_iter *it, kpnp_param_view *p)
{
	kpnp_reader r;
	uint64_t id;
	kpnp_span value;
	kpnp_result res;

	if (it == NULL || p == NULL) {
		return KPNP_E_INVALID;
	}
	res = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (res == KPNP_OK) {
		res = kpnp_check_size(p->size, sizeof *p, sizeof *p);
	}
	if (res != KPNP_OK) {
		return res;
	}
	if (it->rest.n == 0u) {
		return KPNP_EMPTY;
	}
	kpnp_reader_init(&r, it->rest);
	id = kpnp_read_varint(&r);
	value = kpnp_read_run(&r);
	res = kpnp_reader_result(&r);
	if (res != KPNP_OK) {
		return res;
	}
	p->pad = 0u;
	p->id.v = id;
	p->value = value;
	it->rest = kpnp_span_of(it->rest.p + kpnp_reader_pos(&r), it->rest.n - kpnp_reader_pos(&r));
	return KPNP_OK;
}

/* ---- PARAM (4.6) ---- */

/* 4.5, 4.6, REQ-HELLO-003, REQ-PARAM-003: whether one of the `count` parameters at the start of body has the
   identifier of `later`. The same identifier twice is KPNP_E_RANGE, ignored identifiers included, except "ext" when
   ext_repeats is set (HELLO; the repeats of "ext" are compared by name and base by the caller). The cost is linear in
   count: a body is at most KPNP_HELLO_BODY_MAX bytes, so the scan is bounded. */
kpnp_result kpnp_params_repeat(kpnp_span body, size_t count, const kpnp_param_view *later, bool ext_repeats)
{
	kpnp_param_iter it = {.size = (uint32_t)sizeof it};
	kpnp_param_view earlier = {.size = (uint32_t)sizeof earlier};
	kpnp_result r;
	size_t i;

	if (ext_repeats && later->id.v == KPNP_PID_EXT) {
		return KPNP_OK;
	}
	r = kpnp_params_begin(&it, body);
	for (i = 0u; i < count && r == KPNP_OK; i++) {
		r = kpnp_params_next(&it, &earlier);
		if (r == KPNP_OK && earlier.id.v == later->id.v) {
			r = KPNP_E_RANGE;
		}
	}
	return r;
}

/* 4.6 (B.44): the range of a PARAM's parameter as the side that sends it is held to. A server's "snap_usec" is at
   most KPNP_SNAP_USEC_SERVER_MAX (the client rounds it to its own ticks); a client's is 0 to KPNP_SNAP_USEC_MAX.
   Every other parameter keeps the range of the registry. */
kpnp_reg_param kpnp_param_reg_for(const kpnp_reg_param *reg, kpnp_reg_from from)
{
	kpnp_reg_param r = *reg;

	if (reg->id.v == KPNP_PID_SNAP_USEC && from == KPNP_FROM_SERVER) {
		r.has_max = 1u;
		r.max = KPNP_SNAP_USEC_SERVER_MAX;
	}
	return r;
}

/* 4.6, REQ-PARAM-002: a parameter the registry lets this side send in a PARAM is read; any other is ignored, its
   format and range unchecked. */
static kpnp_result param_apply(kpnp_param *p, kpnp_reg_from from, const kpnp_param_view *v)
{
	const kpnp_reg_param *found = kpnp_reg_param_find(v->id);
	kpnp_reg_param reg;
	uint64_t value;
	kpnp_result r;

	if (found == NULL || (found->param_from & (uint32_t)from) == 0u) {
		return KPNP_OK;
	}
	reg = kpnp_param_reg_for(found, from);
	r = kpnp_param_varint_read(&reg, v->value, &value);
	if (r != KPNP_OK) {
		return r;
	}
	p->present |= kpnp_pid_bit(v->id.v);
	if (v->id.v == KPNP_PID_RATE) {
		p->rate.v = value;
	} else {
		p->snap_usec = value;
	}
	return KPNP_OK;
}

/* 4.6, REQ-PARAM-002, REQ-PARAM-003, REQ-PARAM-008; B.43: a body over 4096 bytes is KPNP_E_LIMIT, as for HELLO, and
   every identifier is tested for a repeat, however many a body holds. */
kpnp_result kpnp_param_read(kpnp_span body, kpnp_reg_from from, kpnp_param *p)
{
	kpnp_param got = {.size = 0u};
	kpnp_param_iter it = {.size = (uint32_t)sizeof it};
	kpnp_param_view v = {.size = (uint32_t)sizeof v};
	kpnp_result r;
	size_t count = 0u;

	if (p == NULL || !kpnp_span_valid(body) || !kpnp_control_side_ok(from)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(p->size, sizeof *p, sizeof *p);
	if (r != KPNP_OK) {
		return r;
	}
	if (body.n > KPNP_HELLO_BODY_MAX) {
		return KPNP_E_LIMIT;
	}
	got.size = p->size;
	r = kpnp_params_begin(&it, body);
	while (r == KPNP_OK && (r = kpnp_params_next(&it, &v)) == KPNP_OK) {
		r = kpnp_params_repeat(body, count++, &v, false);
		if (r == KPNP_OK) {
			r = param_apply(&got, from, &v);
		}
	}
	if (r != KPNP_EMPTY) {
		return r;
	}
	*p = got;
	return KPNP_OK;
}

/* 4.6 */
void kpnp_param_put(kpnp_writer *w, const kpnp_param *p)
{
	if ((p->present & kpnp_pid_bit(KPNP_PID_RATE)) != 0u) {
		kpnp_param_put_varint(w, KPNP_PID_RATE, p->rate.v);
	}
	if ((p->present & kpnp_pid_bit(KPNP_PID_SNAP_USEC)) != 0u) {
		kpnp_param_put_varint(w, KPNP_PID_SNAP_USEC, p->snap_usec);
	}
}

/* 4.6 (B.44): whether this side may send parameter id in a PARAM, and v is a value the reader accepts. */
static bool param_out_ok(kpnp_reg_from from, uint32_t id, uint64_t v)
{
	const kpnp_reg_param *found = kpnp_reg_param_find(kpnp_param_id_of(id));
	kpnp_reg_param reg;

	if (found == NULL || (found->param_from & (uint32_t)from) == 0u) {
		return false;
	}
	reg = kpnp_param_reg_for(found, from);
	return kpnp_reg_value_ok(&reg, v);
}

/* 4.6: only the parameters this side may send, with the values the reader accepts. */
static kpnp_result param_check_out(const kpnp_param *p, kpnp_reg_from from)
{
	uint64_t known = kpnp_pid_bit(KPNP_PID_RATE) | kpnp_pid_bit(KPNP_PID_SNAP_USEC);

	if ((p->present & ~known) != 0u ||
	    ((p->present & kpnp_pid_bit(KPNP_PID_RATE)) != 0u && !param_out_ok(from, KPNP_PID_RATE, p->rate.v)) ||
	    ((p->present & kpnp_pid_bit(KPNP_PID_SNAP_USEC)) != 0u &&
	     !param_out_ok(from, KPNP_PID_SNAP_USEC, p->snap_usec))) {
		return KPNP_E_INVALID;
	}
	return KPNP_OK;
}

/* 4.6: rate (3) and snap_usec (12), in that order, each when its bit of present is set. */
kpnp_result kpnp_param_write(const kpnp_param *p, kpnp_reg_from from, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result r;

	if (p == NULL || len == NULL || !kpnp_mspan_valid(out) || !kpnp_control_side_ok(from)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_arg_in(p->size, sizeof *p, p->pad);
	if (r == KPNP_OK) {
		r = param_check_out(p, from);
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	kpnp_param_put(&w, p);
	return kpnp_writer_finish(&w, len);
}

/* ---- CLOSE (5.6) ---- */

/* 5.6, REQ-CLOSE-003, REQ-CLOSE-012: the reason (a varint), then the rest of the body as text, any bytes and any
   length. A body that holds no well-formed reason (empty, cut, or a varint not in its shortest form) is not an
   error: it reads as reason 1 with no text. */
kpnp_result kpnp_close_read(kpnp_span body, kpnp_close *m)
{
	kpnp_reader r;
	uint64_t reason;
	kpnp_span text;
	kpnp_result res;

	if (m == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	reason = kpnp_read_varint(&r);
	text = kpnp_read_rest(&r);
	m->pad = 0u;
	if (kpnp_reader_result(&r) == KPNP_OK) {
		m->reason = kpnp_close_reason_of(reason);
		m->text = text;
	} else {
		m->reason = kpnp_close_reason_of(KPNP_CLOSE_PROTOCOL);
		m->text = kpnp_span_of(NULL, 0u);
	}
	return KPNP_OK;
}

/* 5.6 */
void kpnp_close_put(kpnp_writer *w, const kpnp_close *m)
{
	kpnp_write_varint(w, m->reason.v);
	kpnp_write_bytes(w, m->text);
}

/* 5.6, REQ-CLOSE-003: a text over 255 bytes or with a zero byte is refused. */
kpnp_result kpnp_close_write(const kpnp_close *m, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result r;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_arg_in(m->size, sizeof *m, m->pad);
	if (r == KPNP_OK && (!kpnp_span_valid(m->text) || m->text.n > KPNP_CLOSE_TEXT_MAX || kpnp_span_has_zero(m->text))) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	kpnp_close_put(&w, m);
	return kpnp_writer_finish(&w, len);
}

/* 5.6: at most 255 bytes, cut at a zero byte. */
kpnp_span kpnp_close_text_shown(kpnp_span text)
{
	size_t n = 0u;

	if (!kpnp_span_valid(text)) {
		return kpnp_span_of(NULL, 0u);
	}
	while (n < text.n && n < KPNP_CLOSE_TEXT_MAX && text.p[n] != 0u) {
		n++;
	}
	return kpnp_span_of(text.p, n);
}

/* ---- STREAM (6.4) ---- */

/* 6.4, REQ-STREAM-010, REQ-STREAM-011, B.33: stream 0 from either side; stream 1 from the server only. Any other
   stream, and the client's stream 1, is refused. */
static bool stream_allowed(uint64_t stream, kpnp_reg_from from)
{
	return stream == STREAM_RELIABLE || (stream == STREAM_FILES && from == KPNP_FROM_SERVER);
}

/* 6.4: offset plus length may not pass 2^64 - 1. */
static bool stream_end_fits(uint64_t offset, size_t n)
{
	return (uint64_t)n <= UINT64_MAX - offset;
}

/* 6.4, REQ-STREAM-010, REQ-STREAM-011: the stream and the offset (varints) and the bytes, which fill the rest. */
kpnp_result kpnp_stream_read(kpnp_span body, kpnp_reg_from from, kpnp_stream *m)
{
	kpnp_reader r;
	uint64_t stream;
	uint64_t offset;
	kpnp_span data;
	kpnp_result res;

	if (m == NULL || !kpnp_span_valid(body) || !kpnp_control_side_ok(from)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	stream = kpnp_read_varint(&r);
	offset = kpnp_read_varint(&r);
	data = kpnp_read_rest(&r);
	res = kpnp_reader_result(&r);
	if (res != KPNP_OK) {
		return res;
	}
	if (!stream_allowed(stream, from) || !stream_end_fits(offset, data.n)) {
		return KPNP_E_RANGE;
	}
	m->stream = kpnp_stream_id_of((uint32_t)stream);
	m->offset.v = offset;
	m->data = data;
	return KPNP_OK;
}

/* 6.4 */
void kpnp_stream_put(kpnp_writer *w, const kpnp_stream *m)
{
	kpnp_write_varint(w, m->stream.v);
	kpnp_write_varint(w, m->offset.v);
	kpnp_write_bytes(w, m->data);
}

/* 6.4: refuses (KPNP_E_INVALID) what the reader of the side `from` would: a stream that side may not send, and an end
   past 2^64 - 1. */
kpnp_result kpnp_stream_write(const kpnp_stream *m, kpnp_reg_from from, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result r;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out) || !kpnp_control_side_ok(from)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_arg_in(m->size, sizeof *m, 0u);
	if (r == KPNP_OK && (!kpnp_span_valid(m->data) || !stream_allowed(m->stream.v, from) ||
	                     !stream_end_fits(m->offset.v, m->data.n))) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	kpnp_stream_put(&w, m);
	return kpnp_writer_finish(&w, len);
}

/* ---- COMMAND and USERINFO (10) ---- */

/* 10, REQ-INPUT-005: "after" (a varint) and the text, at most 1023 bytes, which fills the rest. */
kpnp_result kpnp_command_read(kpnp_span body, kpnp_command *m)
{
	kpnp_reader r;
	uint64_t after;
	kpnp_span text;
	kpnp_result res;

	if (m == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	after = kpnp_read_varint(&r);
	text = kpnp_read_rest(&r);
	res = kpnp_reader_result(&r);
	if (res != KPNP_OK) {
		return res;
	}
	if (text.n > KPNP_COMMAND_TEXT_MAX) {
		return KPNP_E_RANGE;
	}
	if (kpnp_span_has_zero(text)) {
		return KPNP_E_MALFORMED;
	}
	m->pad = 0u;
	m->after.v = after;
	m->text = text;
	return KPNP_OK;
}

/* 10 */
void kpnp_command_put(kpnp_writer *w, const kpnp_command *m)
{
	kpnp_write_varint(w, m->after.v);
	kpnp_write_bytes(w, m->text);
}

/* 10, REQ-INPUT-005 */
kpnp_result kpnp_command_write(const kpnp_command *m, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result r;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_arg_in(m->size, sizeof *m, m->pad);
	if (r == KPNP_OK && (!kpnp_span_valid(m->text) || m->text.n > KPNP_COMMAND_TEXT_MAX || kpnp_span_has_zero(m->text))) {
		r = KPNP_E_INVALID;
	}
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	kpnp_command_put(&w, m);
	return kpnp_writer_finish(&w, len);
}

/* 10, REQ-INPUT-005: the body is the text, at most 511 bytes. */
kpnp_result kpnp_userinfo_read(kpnp_span body, kpnp_span *text)
{
	if (text == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	if (body.n > KPNP_USERINFO_MAX) {
		return KPNP_E_RANGE;
	}
	if (kpnp_span_has_zero(body)) {
		return KPNP_E_MALFORMED;
	}
	*text = body;
	return KPNP_OK;
}

/* 10 */
void kpnp_userinfo_put(kpnp_writer *w, kpnp_span text)
{
	kpnp_write_bytes(w, text);
}

/* 10, REQ-INPUT-005 */
kpnp_result kpnp_userinfo_write(kpnp_span text, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (len == NULL || !kpnp_span_valid(text) || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (text.n > KPNP_USERINFO_MAX || kpnp_span_has_zero(text)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_userinfo_put(&w, text);
	return kpnp_writer_finish(&w, len);
}

/* ---- reserved values ---- */

/* 6.3, REQ-UNKNOWN-005: 48 + 2 * (pick mod 8). */
kpnp_msg_type kpnp_reserved_msg_type(uint64_t pick)
{
	kpnp_msg_type t;

	t.v = RESERVED_TYPE_FIRST + 2u * (pick % RESERVED_TYPE_COUNT);
	return t;
}

/* 4.5, REQ-HELLO-014: 31 * (n mod 2^32) + 27. */
kpnp_param_id kpnp_reserved_param_id(uint64_t n)
{
	kpnp_param_id id;

	id.v = RESERVED_PARAM_MUL * (n & UINT32_MAX) + RESERVED_PARAM_ADD;
	return id;
}
