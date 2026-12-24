/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The answer to a connect request as a KPNP client reads it, and the refusal as a server writes and a client reads
   it (kpnp/codec/negotiate.h, 4.3). The connect word and the accept tokens are in kpnp_negotiate.c. */

#include "base/kpnp_argcheck.h"
#include "kpnp_negotiate.h"

#define CID_PREFIX "cid="
#define CID_PREFIX_LEN (sizeof CID_PREFIX - 1u)
/* A UTF-8 sequence has at most three bytes after its first. */
#define UTF8_CONT_MAX 3u

/* 4.3: the four bytes of all ones, "print" and a line feed begin a refusal. */
static const uint8_t g_print_head[] = {0xFF, 0xFF, 0xFF, 0xFF, 'p', 'r', 'i', 'n', 't', '\n'};
_Static_assert(sizeof g_print_head == KPNP_REFUSAL_HEAD_LEN, "kpnp/codec/negotiate.h gives the head's length");

/* 4.3: how the first words of an answer read: the first is "client_connect", and some later one begins with
   "kpnp=" or "cid=". */
typedef struct answer_words {
	bool answer;
	bool tagged;
} answer_words;

/* 4.3 readings 1 and 3: the words of the line (B.35, B.39: the argument split, as a protocol 32 client reads it). */
static answer_words read_words(kpnp_span line)
{
	static const char answer_word[] = "client_connect";
	answer_words w = {false, false};
	kpnp_split_iter it;
	kpnp_span a;

	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	if (kpnp_split_begin(&it, line) != KPNP_OK || kpnp_split_next(&it, &a) != KPNP_OK ||
	    a.n != sizeof answer_word - 1u || memcmp(a.p, answer_word, a.n) != 0) {
		return w;
	}
	w.answer = true;
	while (kpnp_split_next(&it, &a) == KPNP_OK) {
		w.tagged = w.tagged || kpnp_span_begins(a, KPNP_WORD_PREFIX, KPNP_WORD_PREFIX_LEN) ||
		           kpnp_span_begins(a, CID_PREFIX, CID_PREFIX_LEN);
	}
	return w;
}

/* 4.2: cid=<8 lower-case hexadecimal digits>; the digits are read back from the characters
   kpnp_accept_write writes. */
static bool read_cid(kpnp_span a, uint32_t *cid)
{
	size_t i;
	uint32_t v = 0u;

	if (a.n != CID_PREFIX_LEN + KPNP_CID_HEX_DIGITS || !kpnp_span_begins(a, CID_PREFIX, CID_PREFIX_LEN)) {
		return false;
	}
	for (i = CID_PREFIX_LEN; i < a.n; i++) {
		uint8_t c = a.p[i];

		if (c >= '0' && c <= '9') {
			v = (v << 4) | (uint32_t)(c - '0');
		} else if (c >= 'a' && c <= 'f') {
			v = (v << 4) | (uint32_t)(c - 'a' + 10);
		} else {
			return false;
		}
	}
	*cid = v;
	return true;
}

/* 4.3 reading 2, REQ-ANSWER-001: the line is the accept-line of 4.2, byte for byte: "client_connect kpnp=" and a
   version, a space, "cid=" and eight lower-case hexadecimal digits, then at most one line feed; nothing else, the
   space being 0x20 alone; the line is already cut at its end (4.3). The version is one the client listed and the identifier is not zero. Fills out->conn and
   out->version when it is. */
static bool read_accept(kpnp_span line, const kpnp_versions *sent, kpnp_answer_read *out)
{
	static const char lead[] = "client_connect ";
	kpnp_versions one;
	kpnp_span rest;
	size_t end = 0u;
	uint32_t cid = 0u;

	if (line.n != 0u && line.p[line.n - 1u] == '\n') {
		line.n--;
	}
	if (!kpnp_span_begins(line, lead, sizeof lead - 1u)) {
		return false;
	}
	rest = kpnp_span_after(line, sizeof lead - 1u);
	while (end < rest.n && rest.p[end] != ' ') {
		end++;
	}
	if (end == rest.n) {
		return false;
	}
	memset(&one, 0, sizeof one);
	one.size = (uint32_t)sizeof one;
	/* 4.2: one version, not a list: a comma is refused even where the list reads as one version ("kpnp=2,2"). */
	if (memchr(rest.p, ',', end) != NULL || kpnp_connect_word_parse(kpnp_span_of(rest.p, end), &one) != KPNP_OK ||
	    one.count != 1u ||
	    !kpnp_version_listed(sent, one.v[0]) || !read_cid(kpnp_span_after(rest, end + 1u), &cid) || cid == 0u) {
		return false;
	}
	out->conn = kpnp_conn_id_of(cid);
	out->version = one.v[0];
	return true;
}

/* 4.3 readings 1 to 3, REQ-FALLBACK-001, REQ-FALLBACK-002. sent holds 1 to 8 versions. */
kpnp_result kpnp_answer_classify(kpnp_span line, const kpnp_versions *sent, kpnp_answer_read *out)
{
	answer_words w;
	kpnp_span cut;
	kpnp_result r;

	if (sent == NULL || out == NULL || !kpnp_span_valid(line)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_versions_check(sent);
	if (r == KPNP_OK) {
		r = kpnp_check_size(out->size, sizeof *out, sizeof *out);
	}
	if (r != KPNP_OK) {
		return r;
	}
	out->conn = kpnp_conn_id_of(0u);
	out->version = kpnp_proto_ver_of(0u);
	cut = kpnp_text_line(line); /* 4.3: the line ends at a line feed, a zero byte or the byte 0xFF */
	w = read_words(cut);
	if (!w.answer) {
		out->kind = KPNP_ANSWER_OTHER;
	} else if (!w.tagged) {
		out->kind = KPNP_ANSWER_P32;
	} else {
		out->kind = read_accept(cut, sent, out) ? KPNP_ANSWER_KPNP : KPNP_ANSWER_ABANDON;
	}
	return KPNP_OK;
}

static bool is_continuation(uint8_t b)
{
	return (b & 0xC0u) == 0x80u;
}

/* 4.3, REQ-FALLBACK-010: the text is cut to n bytes; a cut inside a UTF-8 sequence (the first byte removed is a
   continuation byte, and a start byte lies within three bytes before it) goes back to that start byte. Text that is
   not UTF-8 is cut at n. */
static size_t cut_utf8(kpnp_span text, size_t n)
{
	size_t at = n;
	size_t back = 0u;

	while (at != 0u && at < text.n && is_continuation(text.p[at]) && back < UTF8_CONT_MAX) {
		at--;
		back++;
	}
	return at < text.n && text.p[at] >= 0xC0u ? at : n;
}

/* 4.3, REQ-FALLBACK-014: a byte 0xFF or 0x00 in the text is refused. */
static bool text_ok(kpnp_span text)
{
	size_t i;

	for (i = 0u; i < text.n; i++) {
		if (text.p[i] == 0x00u || text.p[i] == 0xFFu) {
			return false;
		}
	}
	return true;
}

/* 4.3: the bytes of text that fit in request_len bytes with the head and a refusal-end of tail_len bytes. */
static size_t text_room(kpnp_span text, size_t request_len, size_t tail_len)
{
	size_t room = request_len - sizeof g_print_head - tail_len;

	return cut_utf8(text, text.n < room ? text.n : room);
}

/* 4.3, REQ-FALLBACK-004, -005, -006, -010, -012 to -016: four bytes of all ones, "print", a line feed, the text
   cut from its end, then the refusal-end " (" word ")" and a line feed. KPNP_EMPTY (nothing written, *len 0) when
   the head and the refusal-end alone are longer than the request (REQ-FALLBACK-017). The text is not written in a
   particular encoding: its bytes are copied as given (REQ-FALLBACK-008 is the caller's). */
kpnp_result kpnp_refusal_write(kpnp_span text, const kpnp_versions *server, size_t request_len, kpnp_mspan out,
                               size_t *len)
{
	uint8_t word[KPNP_WORD_MAX_LEN];
	size_t word_len = 0u;
	size_t tail_len;
	kpnp_writer w;
	kpnp_result r;

	if (server == NULL || len == NULL || !kpnp_span_valid(text) || !kpnp_mspan_valid(out) || !text_ok(text)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_connect_word_write(server, kpnp_mspan_of(word, sizeof word), &word_len);
	if (r != KPNP_OK) {
		return r;
	}
	tail_len = 2u + word_len + 2u;
	*len = 0u;
	if (request_len < sizeof g_print_head + tail_len) {
		return KPNP_EMPTY;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_bytes(&w, kpnp_span_of(g_print_head, sizeof g_print_head));
	kpnp_write_bytes(&w, kpnp_span_of(text.p, text_room(text, request_len, tail_len)));
	kpnp_write_bytes(&w, kpnp_span_of(" (", 2u));
	kpnp_write_bytes(&w, kpnp_span_of(word, word_len));
	kpnp_write_bytes(&w, kpnp_span_of(")\n", 2u));
	return kpnp_writer_finish(&w, len);
}

/* 4.3: where the "(" of the refusal-end is: the last one in the text, which must follow a space. 0 when none. */
static size_t refusal_open(kpnp_span t)
{
	size_t i = t.n;

	while (i > 1u) {
		i--;
		if (t.p[i] == '(') {
			return t.p[i - 1u] == ' ' ? i : 0u;
		}
	}
	return 0u;
}

/* 4.3, REQ-FALLBACK-005, REQ-FALLBACK-013: the refusal-end " (" word ")" and a line feed ends the text. The line
   feed is optional on reading: a text may reach the reader without it. */
kpnp_result kpnp_refusal_read(kpnp_span print_text, kpnp_versions *listed)
{
	kpnp_span t = print_text;
	size_t open;
	kpnp_result r;

	if (listed == NULL || !kpnp_span_valid(print_text)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(listed->size, sizeof *listed, sizeof *listed);
	if (r != KPNP_OK) {
		return r;
	}
	memset(listed->v, 0, sizeof listed->v);
	listed->count = 0u;
	if (t.n != 0u && t.p[t.n - 1u] == '\n') {
		t.n--;
	}
	open = refusal_open(t);
	if (open == 0u || t.p[t.n - 1u] != ')') {
		return KPNP_EMPTY;
	}
	return kpnp_connect_word_parse(kpnp_span_of(t.p + open + 1u, t.n - open - 2u), listed) == KPNP_OK ? KPNP_OK
	                                                                                                  : KPNP_EMPTY;
}
