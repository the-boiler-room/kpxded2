/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The bodies of LEGACY, GAMEDATA, FILEREQ and FILEDATA (kpnp/codec/payload.h). The items of a GAMEDATA body and the
   protocol 32 messages of a LEGACY body are not read here: this file reads and writes the level serial and the rest,
   and the two file transfer bodies. A write puts the whole body in out or leaves out as it was; *len is 0 unless the
   write succeeded. A read that fails leaves its results as they were. */

#include "base/kpnp_argcheck.h"
#include "base/kpnp_bytes.h"
#include "kpnp/codec/payload.h"

/* 9.2, 9.3, 6.5: the serial, then the rest of the body, uninterpreted. Serial 0 is read like any other: whether the
   serial is the current level's is the caller's test (REQ-MSG-002). */
kpnp_result kpnp_serial_body_read(kpnp_span body, kpnp_level_serial *level, kpnp_span *rest)
{
	kpnp_reader r;
	uint64_t serial;
	kpnp_result res;

	if (level == NULL || rest == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	kpnp_reader_init(&r, body);
	serial = kpnp_read_varint(&r);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		*level = kpnp_level_serial_of(serial);
		*rest = kpnp_read_rest(&r);
	}
	return res;
}

/* 9.2, 9.3: the serial and the rest; the serial alone when rest is empty (READY and ENTER, 11.1). */
kpnp_result kpnp_serial_body_write(kpnp_level_serial level, kpnp_span rest, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;

	if (len == NULL || !kpnp_span_valid(rest) || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	if (!kpnp_fits_room(kpnp_varint_size(level.v), rest.n, out.n)) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, level.v);
	kpnp_write_bytes(&w, rest);
	return kpnp_writer_finish(&w, len);
}

/* 12.3: the serial, the entry and the offset; bytes after them are ignored (a "fixed" body). */
kpnp_result kpnp_filereq_read(kpnp_span body, kpnp_filereq *m)
{
	kpnp_reader r;
	kpnp_result res;
	uint64_t serial;
	uint64_t entry;
	uint64_t offset;

	if (m == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	serial = kpnp_read_varint(&r);
	entry = kpnp_read_varint(&r);
	offset = kpnp_read_varint(&r);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK) {
		m->pad = 0u;
		m->serial = kpnp_level_serial_of(serial);
		m->entry = entry;
		m->offset = kpnp_file_off_of(offset);
	}
	return res;
}

/* 12.3 */
kpnp_result kpnp_filereq_write(const kpnp_filereq *m, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	size_t head;
	kpnp_result r;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_arg_in(m->size, sizeof *m, m->pad);
	if (r != KPNP_OK) {
		return r;
	}
	head = kpnp_varint_size(m->serial.v) + kpnp_varint_size(m->entry) + kpnp_varint_size(m->offset.v);
	if (head > out.n) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, m->serial.v);
	kpnp_write_varint(&w, m->entry);
	kpnp_write_varint(&w, m->offset.v);
	return kpnp_writer_finish(&w, len);
}

/* 12.3: four varints, then the rest of the body as data, at most KPNP_FILEDATA_MAX bytes (KPNP_E_RANGE beyond). Any
   status is kept. */
kpnp_result kpnp_filedata_read(kpnp_span body, kpnp_filedata *m)
{
	kpnp_reader r;
	kpnp_result res;
	uint64_t serial;
	uint64_t entry;
	uint64_t offset;
	uint64_t status;
	kpnp_span data;

	if (m == NULL || !kpnp_span_valid(body)) {
		return KPNP_E_INVALID;
	}
	res = kpnp_check_size(m->size, sizeof *m, sizeof *m);
	if (res != KPNP_OK) {
		return res;
	}
	kpnp_reader_init(&r, body);
	serial = kpnp_read_varint(&r);
	entry = kpnp_read_varint(&r);
	offset = kpnp_read_varint(&r);
	status = kpnp_read_varint(&r);
	data = kpnp_read_rest(&r);
	res = kpnp_reader_result(&r);
	if (res == KPNP_OK && data.n > KPNP_FILEDATA_MAX) {
		res = KPNP_E_RANGE;
	}
	if (res == KPNP_OK) {
		m->pad = 0u;
		m->serial = kpnp_level_serial_of(serial);
		m->entry = entry;
		m->offset = kpnp_file_off_of(offset);
		m->status = status;
		m->data = data;
	}
	return res;
}

/* 12.3 */
kpnp_result kpnp_filedata_write(const kpnp_filedata *m, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	size_t head;
	kpnp_result r;

	if (m == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	r = kpnp_arg_in(m->size, sizeof *m, m->pad);
	if (r == KPNP_OK && !kpnp_span_valid(m->data)) {
		r = KPNP_E_INVALID;
	}
	if (r == KPNP_OK && m->data.n > KPNP_FILEDATA_MAX) {
		r = KPNP_E_RANGE;
	}
	if (r != KPNP_OK) {
		return r;
	}
	head = kpnp_varint_size(m->serial.v) + kpnp_varint_size(m->entry) + kpnp_varint_size(m->offset.v) +
	       kpnp_varint_size(m->status);
	if (!kpnp_fits_room(head, m->data.n, out.n)) {
		return KPNP_E_BUFFER;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_varint(&w, m->serial.v);
	kpnp_write_varint(&w, m->entry);
	kpnp_write_varint(&w, m->offset.v);
	kpnp_write_varint(&w, m->status);
	kpnp_write_bytes(&w, m->data);
	return kpnp_writer_finish(&w, len);
}
