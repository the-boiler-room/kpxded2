/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The bounded reader and writer and the wire primitives of Section 6.1 (private header kpnp_bytes.h). */

#include <string.h>

#include "base/kpnp_bytes.h"

/* ---- shared ---- */

#define GROUP_BITS 7u
#define GROUP_MASK 0x7Fu
#define GROUP_MORE 0x80u

/* The value bits the tenth byte of a varint may hold: 64 bits are nine groups of seven and one bit. */
#define VARINT_LAST_MAX 1u

/* The bits of the last word of a kpnp_bits that the wire can carry. */
#define BITS_LAST_MASK (UINT64_MAX >> (KPNP_BITS_WORD_BITS * KPNP_BITS_WORDS - KPNP_BITSTR_MAX_BITS))

/* 6.1 */
size_t kpnp_varint_size(uint64_t v)
{
	size_t n = 1;

	while (v >= GROUP_MORE) {
		v >>= GROUP_BITS;
		n++;
	}
	return n;
}

/* 6.2 */
size_t kpnp_framed_size(kpnp_msg_type t, size_t len)
{
	size_t head = kpnp_varint_size(t.v) + kpnp_varint_size(len);

	return len > SIZE_MAX - head ? SIZE_MAX : head + len;
}

/* 6.1 */
size_t kpnp_zigzag_size(int64_t v)
{
	uint64_t u = (uint64_t)v << 1;

	return kpnp_varint_size(v < 0 ? ~u : u);
}

/* 6.1 */
bool kpnp_span_has_zero(kpnp_span s)
{
	size_t i;

	for (i = 0; i < s.n; i++) {
		if (s.p[i] == 0) {
			return true;
		}
	}
	return false;
}

/* ---- reader ---- */

/* Library interface; no section of the RFC applies. Keeps the first error. */
static void reader_fail(kpnp_reader *r, kpnp_result e)
{
	if (r->err == KPNP_OK) {
		r->err = e;
	}
}

/* Library interface; no section of the RFC applies. True when the reader has no error and holds at least `need`
   more bytes; else sets KPNP_E_SHORT (once). */
static bool reader_has(kpnp_reader *r, size_t need)
{
	if (r->err != KPNP_OK) {
		return false;
	}
	if (r->n - r->pos < need) {
		reader_fail(r, KPNP_E_SHORT);
		return false;
	}
	return true;
}

/* Library interface; no section of the RFC applies. The next n bytes as a span, moved past; an empty span for
   n == 0. The caller has checked the room. */
static kpnp_span reader_take(kpnp_reader *r, size_t n)
{
	kpnp_span s = kpnp_span_of(NULL, 0);

	if (n > 0) {
		s = kpnp_span_of(r->p + r->pos, n);
		r->pos += n;
	}
	return s;
}

/* Library interface; no section of the RFC applies. */
void kpnp_reader_init(kpnp_reader *r, kpnp_span s)
{
	r->p = s.p;
	r->n = s.n;
	r->pos = 0;
	r->err = KPNP_OK;
	if (s.p == NULL && s.n > 0) {
		r->n = 0;
		r->err = KPNP_E_INVALID;
	}
}

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_reader_result(const kpnp_reader *r)
{
	return r->err;
}

/* Library interface; no section of the RFC applies. */
size_t kpnp_reader_pos(const kpnp_reader *r)
{
	return r->pos;
}

/* Library interface; no section of the RFC applies. */
size_t kpnp_reader_left(const kpnp_reader *r)
{
	return r->n - r->pos;
}

/* Library interface; no section of the RFC applies. */
bool kpnp_reader_at_end(const kpnp_reader *r)
{
	return r->pos == r->n;
}

/* 5.1 */
uint8_t kpnp_read_u8(kpnp_reader *r)
{
	if (!reader_has(r, 1)) {
		return 0;
	}
	return r->p[r->pos++];
}

/* 5.1 */
uint16_t kpnp_read_u16le(kpnp_reader *r)
{
	uint16_t v;

	if (!reader_has(r, 2)) {
		return 0;
	}
	v = (uint16_t)(r->p[r->pos] | (r->p[r->pos + 1] << 8));
	r->pos += 2;
	return v;
}

/* 5.1 */
uint32_t kpnp_read_u32le(kpnp_reader *r)
{
	uint32_t v;

	if (!reader_has(r, 4)) {
		return 0;
	}
	v = (uint32_t)r->p[r->pos] | ((uint32_t)r->p[r->pos + 1] << 8) | ((uint32_t)r->p[r->pos + 2] << 16) |
	    ((uint32_t)r->p[r->pos + 3] << 24);
	r->pos += 4;
	return v;
}

/* 6.1: measures the seven-bit groups at the reader's position without moving it. Returns the number of bytes (1
   to max_bytes), or 0 with the error set. The value bits of byte max_bytes may not pass `last_max` (a varint's
   tenth byte: 1; a bit string's 37th: any). A continuation bit on byte max_bytes asks for one byte more than the
   form allows, and a zero byte after another byte is not the shortest form: both MALFORMED. Input that ends while
   the continuation bit is set is KPNP_E_SHORT; no refusal can already hold then, because each is found at the
   byte it names. */
static size_t group_length(kpnp_reader *r, size_t max_bytes, unsigned last_max)
{
	size_t k;
	unsigned b;

	for (k = 0; k < max_bytes; k++) {
		if (!reader_has(r, k + 1)) {
			return 0;
		}
		b = r->p[r->pos + k];
		if ((k + 1 == max_bytes && (b & GROUP_MASK) > last_max) || (k > 0 && b == 0)) {
			reader_fail(r, KPNP_E_MALFORMED);
			return 0;
		}
		if ((b & GROUP_MORE) == 0) {
			return k + 1;
		}
	}
	reader_fail(r, KPNP_E_MALFORMED);
	return 0;
}

/* 6.1 */
uint64_t kpnp_read_varint(kpnp_reader *r)
{
	uint64_t v = 0;
	size_t len = group_length(r, KPNP_VARINT_MAX_BYTES, VARINT_LAST_MAX);
	size_t k;

	for (k = 0; k < len; k++) {
		v |= (uint64_t)(r->p[r->pos + k] & GROUP_MASK) << (GROUP_BITS * k);
	}
	r->pos += len;
	return v;
}

/* 6.1: the value of the zigzag form u, without a conversion the language leaves to the implementation. */
static int64_t zigzag_decode(uint64_t u)
{
	uint64_t m = u >> 1;

	if ((u & 1u) == 0) {
		return (int64_t)m;
	}
	return -(int64_t)m - 1;
}

/* 6.1 */
int64_t kpnp_read_zigzag(kpnp_reader *r)
{
	return zigzag_decode(kpnp_read_varint(r));
}

/* 6.1 */
void kpnp_read_bits(kpnp_reader *r, kpnp_bits *out)
{
	size_t len = group_length(r, KPNP_BITSTR_MAX_BYTES, GROUP_MASK);
	size_t k;
	size_t j;

	memset(out, 0, sizeof *out);
	for (k = 0; k < len; k++) {
		for (j = 0; j < GROUP_BITS; j++) {
			if (((r->p[r->pos + k] >> j) & 1u) != 0) {
				kpnp_bits_set(out, k * GROUP_BITS + j);
			}
		}
	}
	r->pos += len;
}

/* 6.1, 6.2, 7.6: the length is held to `max` before the bytes are looked for. */
kpnp_span kpnp_read_run_max(kpnp_reader *r, uint64_t max)
{
	size_t start = r->pos;
	uint64_t len = kpnp_read_varint(r);

	if (r->err != KPNP_OK) {
		return kpnp_span_of(NULL, 0);
	}
	if (len > max) {
		reader_fail(r, KPNP_E_LIMIT);
		r->pos = start;
		return kpnp_span_of(NULL, 0);
	}
	if (len > kpnp_reader_left(r)) {
		reader_fail(r, KPNP_E_SHORT);
		r->pos = start;
		return kpnp_span_of(NULL, 0);
	}
	return reader_take(r, (size_t)len);
}

/* 6.1 */
kpnp_span kpnp_read_run(kpnp_reader *r)
{
	return kpnp_read_run_max(r, UINT64_MAX);
}

/* 6.1, 7.3: a string whose length may not pass `max`: the limit is held first (KPNP_E_LIMIT), then the bytes are
   looked at for a zero byte, and the position is where it was after either refusal. */
kpnp_span kpnp_read_string_max(kpnp_reader *r, uint64_t max)
{
	size_t start = r->pos;
	kpnp_span s = kpnp_read_run_max(r, max);

	if (r->err == KPNP_OK && kpnp_span_has_zero(s)) {
		reader_fail(r, KPNP_E_MALFORMED);
		r->pos = start;
		return kpnp_span_of(NULL, 0);
	}
	return s;
}

/* 6.1 */
kpnp_span kpnp_read_string(kpnp_reader *r)
{
	return kpnp_read_string_max(r, UINT64_MAX);
}

/* Library interface; no section of the RFC applies. */
kpnp_span kpnp_read_bytes(kpnp_reader *r, size_t n)
{
	if (!reader_has(r, n)) {
		return kpnp_span_of(NULL, 0);
	}
	return reader_take(r, n);
}

/* Library interface; no section of the RFC applies. */
kpnp_span kpnp_read_rest(kpnp_reader *r)
{
	if (r->err != KPNP_OK) {
		return kpnp_span_of(NULL, 0);
	}
	return reader_take(r, kpnp_reader_left(r));
}

/* ---- bit strings ---- */

/* 6.1: word i of b, without the spare bits above KPNP_BITSTR_MAX_BITS. */
static uint64_t bits_word(const kpnp_bits *b, size_t i)
{
	if (i + 1u == KPNP_BITS_WORDS) {
		return b->w[i] & BITS_LAST_MASK;
	}
	return b->w[i];
}

/* 6.1 */
bool kpnp_bits_test(const kpnp_bits *b, size_t i)
{
	if (i >= KPNP_BITSTR_MAX_BITS) {
		return false;
	}
	return ((b->w[i / KPNP_BITS_WORD_BITS] >> (i % KPNP_BITS_WORD_BITS)) & 1u) != 0;
}

/* 6.1 */
void kpnp_bits_set(kpnp_bits *b, size_t i)
{
	if (i < KPNP_BITSTR_MAX_BITS) {
		b->w[i / KPNP_BITS_WORD_BITS] |= UINT64_C(1) << (i % KPNP_BITS_WORD_BITS);
	}
}

/* 6.1 */
size_t kpnp_bits_highest(const kpnp_bits *b)
{
	size_t word = KPNP_BITS_WORDS;
	size_t n = 0;
	uint64_t v;

	while (word > 0) {
		word--;
		v = bits_word(b, word);
		if (v != 0) {
			for (; v != 0; v >>= 1) {
				n++;
			}
			return word * KPNP_BITS_WORD_BITS + n;
		}
	}
	return 0;
}

/* 6.1: true when a bit the wire cannot carry was set directly in b->w. */
static bool bits_spare_set(const kpnp_bits *b)
{
	return (b->w[KPNP_BITS_WORDS - 1u] & ~BITS_LAST_MASK) != 0;
}

/* ---- writer ---- */

/* Library interface; no section of the RFC applies. Keeps the first error. */
void kpnp_writer_fail(kpnp_writer *w, kpnp_result e)
{
	if (w->err == KPNP_OK) {
		w->err = e;
	}
}

/* Library interface; no section of the RFC applies. True when the writer has no error and room for n more bytes;
   else sets KPNP_E_BUFFER (once). */
static bool writer_room(kpnp_writer *w, size_t n)
{
	if (w->err != KPNP_OK) {
		return false;
	}
	if (n > w->cap - w->pos) {
		kpnp_writer_fail(w, KPNP_E_BUFFER);
		return false;
	}
	return true;
}

/* Library interface; no section of the RFC applies. As writer_room for `head` bytes and then the span; the two
   counts are checked apart so that their sum cannot overflow. A span that claims bytes but points nowhere is
   KPNP_E_INVALID. */
static bool writer_room_for(kpnp_writer *w, size_t head, kpnp_span s)
{
	if (w->err != KPNP_OK) {
		return false;
	}
	if (s.p == NULL && s.n > 0) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return false;
	}
	if (!writer_room(w, head)) {
		return false;
	}
	if (s.n > w->cap - w->pos - head) {
		kpnp_writer_fail(w, KPNP_E_BUFFER);
		return false;
	}
	return true;
}

/* Library interface; no section of the RFC applies. Appends the bytes of s; the room is checked. */
static void writer_put(kpnp_writer *w, kpnp_span s)
{
	if (s.n > 0) {
		memcpy(w->p + w->pos, s.p, s.n);
		w->pos += s.n;
	}
}

/* 6.1: appends v as a varint; the room is checked. */
static void writer_put_varint(kpnp_writer *w, uint64_t v)
{
	while (v >= GROUP_MORE) {
		w->p[w->pos++] = (uint8_t)((v & GROUP_MASK) | GROUP_MORE);
		v >>= GROUP_BITS;
	}
	w->p[w->pos++] = (uint8_t)v;
}

/* Library interface; no section of the RFC applies. */
void kpnp_writer_init(kpnp_writer *w, kpnp_mspan buf)
{
	w->p = buf.p;
	w->cap = buf.n;
	w->pos = 0;
	w->err = KPNP_OK;
	if (buf.p == NULL && buf.n > 0) {
		w->cap = 0;
		w->err = KPNP_E_INVALID;
	}
}

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_writer_result(const kpnp_writer *w)
{
	return w->err;
}

/* Library interface; no section of the RFC applies. */
kpnp_span kpnp_writer_written(const kpnp_writer *w)
{
	if (w->pos == 0) {
		return kpnp_span_of(NULL, 0);
	}
	return kpnp_span_of(w->p, w->pos);
}

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_writer_finish(const kpnp_writer *w, size_t *len)
{
	kpnp_result res = kpnp_writer_result(w);

	*len = res == KPNP_OK ? kpnp_writer_written(w).n : 0u;
	return res;
}

/* Library interface; no section of the RFC applies. */
bool kpnp_fits_room(size_t head, size_t tail, size_t room)
{
	return head <= room && tail <= room - head;
}

/* Library interface; no section of the RFC applies. */
size_t kpnp_writer_left(const kpnp_writer *w)
{
	return w->cap - w->pos;
}

/* Library interface; no section of the RFC applies. */
kpnp_writer_mark kpnp_writer_save(const kpnp_writer *w)
{
	kpnp_writer_mark m;

	m.pos = w->pos;
	return m;
}

/* Library interface; no section of the RFC applies. */
void kpnp_writer_rewind(kpnp_writer *w, kpnp_writer_mark m)
{
	if (w->err != KPNP_OK && w->err != KPNP_E_BUFFER) {
		return;
	}
	if (m.pos > w->pos) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	w->pos = m.pos;
	w->err = KPNP_OK;
}

/* 5.1 */
void kpnp_write_u8(kpnp_writer *w, uint8_t v)
{
	if (writer_room(w, 1)) {
		w->p[w->pos++] = v;
	}
}

/* 5.1 */
void kpnp_write_u16le(kpnp_writer *w, uint16_t v)
{
	if (writer_room(w, 2)) {
		w->p[w->pos++] = (uint8_t)(v & 0xFFu);
		w->p[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
	}
}

/* 5.1 */
void kpnp_write_u32le(kpnp_writer *w, uint32_t v)
{
	if (writer_room(w, 4)) {
		w->p[w->pos++] = (uint8_t)(v & 0xFFu);
		w->p[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
		w->p[w->pos++] = (uint8_t)((v >> 16) & 0xFFu);
		w->p[w->pos++] = (uint8_t)((v >> 24) & 0xFFu);
	}
}

/* 6.1, REQ-INT-001 */
void kpnp_write_varint(kpnp_writer *w, uint64_t v)
{
	if (writer_room(w, kpnp_varint_size(v))) {
		writer_put_varint(w, v);
	}
}

/* 6.1: the zigzag form of n, (n << 1) ^ (n >> 63), by unsigned arithmetic only. */
static uint64_t zigzag_encode(int64_t n)
{
	uint64_t m;

	if (n >= 0) {
		return (uint64_t)n << 1;
	}
	m = (uint64_t)(-(n + 1));
	return (m << 1) | 1u;
}

/* 6.1, REQ-INT-001 */
void kpnp_write_zigzag(kpnp_writer *w, int64_t v)
{
	kpnp_write_varint(w, zigzag_encode(v));
}

/* 6.1: the byte k of a bit string of `count` bytes: seven bits, and the continuation bit unless it is the last. */
static uint8_t bits_byte(const kpnp_bits *b, size_t k, size_t count)
{
	unsigned v = 0;
	size_t j;

	for (j = 0; j < GROUP_BITS; j++) {
		if (kpnp_bits_test(b, k * GROUP_BITS + j)) {
			v |= 1u << j;
		}
	}
	if (k + 1 < count) {
		v |= GROUP_MORE;
	}
	return (uint8_t)v;
}

/* 6.1, REQ-INT-002 */
void kpnp_write_bits(kpnp_writer *w, const kpnp_bits *b)
{
	size_t count = (kpnp_bits_highest(b) + GROUP_BITS - 1u) / GROUP_BITS;
	size_t k;

	if (count == 0) {
		count = 1;
	}
	if (bits_spare_set(b)) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	if (!writer_room(w, count)) {
		return;
	}
	for (k = 0; k < count; k++) {
		w->p[w->pos++] = bits_byte(b, k, count);
	}
}

/* 6.1 */
void kpnp_write_run(kpnp_writer *w, kpnp_span s)
{
	if (writer_room_for(w, kpnp_varint_size(s.n), s)) {
		writer_put_varint(w, s.n);
		writer_put(w, s);
	}
}

/* 6.1 */
void kpnp_write_string(kpnp_writer *w, kpnp_span s)
{
	if (!writer_room_for(w, kpnp_varint_size(s.n), s)) {
		return;
	}
	if (kpnp_span_has_zero(s)) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	writer_put_varint(w, s.n);
	writer_put(w, s);
}

/* Library interface; no section of the RFC applies. */
void kpnp_write_bytes(kpnp_writer *w, kpnp_span s)
{
	if (writer_room_for(w, 0, s)) {
		writer_put(w, s);
	}
}

/* Library interface; no section of the RFC applies. Where w's free room begins; NULL for a writer with no buffer,
   so that no arithmetic is done on a null pointer. */
static uint8_t *writer_tail(const kpnp_writer *w)
{
	if (w->p == NULL) {
		return NULL;
	}
	return w->p + w->pos;
}

/* 6.2 */
void kpnp_writer_init_tail(kpnp_writer *sub, const kpnp_writer *w)
{
	sub->p = writer_tail(w);
	sub->cap = kpnp_writer_left(w);
	sub->pos = 0;
	sub->err = w->err;
	if (w->err != KPNP_OK) {
		sub->cap = 0;
	}
}

/* 6.2: the body sub holds, moved after its varint length. */
void kpnp_write_run_from(kpnp_writer *w, const kpnp_writer *sub)
{
	size_t head = kpnp_varint_size(sub->pos);

	if (w->err != KPNP_OK) {
		return;
	}
	if (sub->p != writer_tail(w) || sub->cap > kpnp_writer_left(w) || sub->pos > sub->cap) {
		kpnp_writer_fail(w, KPNP_E_INVALID);
		return;
	}
	if (sub->err != KPNP_OK) {
		kpnp_writer_fail(w, sub->err);
		return;
	}
	if (!writer_room_for(w, head, kpnp_span_of(sub->p, sub->pos))) {
		return;
	}
	if (sub->pos > 0) {
		memmove(w->p + w->pos + head, sub->p, sub->pos);
	}
	writer_put_varint(w, sub->pos);
	w->pos += sub->pos;
}
