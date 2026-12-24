/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The connect request as a KPNP server reads it (kpnp/codec/negotiate.h): the line of 4.1 and the argument split of
   4.1.1, the library's one implementation of it; the connect word, the version choice and the accept tokens. The
   answer reader and the refusal are in kpnp_answer.c. */

#include "base/kpnp_argcheck.h"
#include "kpnp_negotiate.h"

/* 4.1: the four bytes of all ones that begin a connectionless packet, and the argument the word is looked for from
   (the fifth, "connect" being argument zero). */
#define CONNECTIONLESS_LEN 4u
#define WORD_FIRST_ARG 5u
#define VERSION_MAX 999u

/* 4.1.1: the walk starts at the first byte of the line. */
kpnp_result kpnp_split_begin(kpnp_split_iter *it, kpnp_span line)
{
	kpnp_result r;

	if (it == NULL || !kpnp_span_valid(line)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r == KPNP_OK) {
		it->rest = line;
	}
	return r;
}

/* 4.1.1: an argument that begins with a double quote runs to the next one, or to the end of the line. */
static kpnp_span quoted(kpnp_split_iter *it)
{
	kpnp_span s = kpnp_span_after(it->rest, 1u);
	size_t n = 0u;

	while (n < s.n && s.p[n] != '"') {
		n++;
	}
	it->rest = n < s.n ? kpnp_span_after(s, n + 1u) : kpnp_span_after(s, s.n);
	return kpnp_span_of(s.p, n);
}

/* 4.1.1: any other argument runs to the next separator. */
static kpnp_span plain(kpnp_split_iter *it)
{
	kpnp_span s = it->rest;
	size_t n = 0u;

	while (n < s.n && !kpnp_is_separator(s.p[n])) {
		n++;
	}
	it->rest = kpnp_span_after(s, n);
	return kpnp_span_of(s.p, n);
}

/* 4.1.1 */
kpnp_result kpnp_split_next(kpnp_split_iter *it, kpnp_span *arg)
{
	kpnp_result r;
	size_t k = 0u;

	if (it == NULL || arg == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arg_in(it->size, sizeof *it, it->pad);
	if (r != KPNP_OK || !kpnp_span_valid(it->rest)) {
		return r != KPNP_OK ? r : KPNP_E_INVALID;
	}
	while (k < it->rest.n && kpnp_is_separator(it->rest.p[k])) {
		k++;
	}
	it->rest = kpnp_span_after(it->rest, k);
	if (it->rest.n == 0u || (it->rest.n >= 2u && it->rest.p[0] == '/' && it->rest.p[1] == '/')) {
		it->rest = kpnp_span_after(it->rest, it->rest.n);
		return KPNP_EMPTY;
	}
	*arg = it->rest.p[0] == '"' ? quoted(it) : plain(it);
	return KPNP_OK;
}

/* 4.1: the request begins with the four bytes of all ones. */
static bool is_connectionless(kpnp_span request)
{
	size_t i;

	if (request.n < CONNECTIONLESS_LEN) {
		return false;
	}
	for (i = 0u; i < CONNECTIONLESS_LEN; i++) {
		if (request.p[i] != 0xFFu) {
			return false;
		}
	}
	return true;
}

/* 4.1, REQ-CONNECT-016: the line of a connect request, after the four bytes of all ones. */
static kpnp_result connect_line(kpnp_span request, kpnp_span *line)
{
	if (!kpnp_span_valid(request)) {
		return KPNP_E_INVALID;
	}
	if (!is_connectionless(request)) {
		return KPNP_E_MALFORMED;
	}
	*line = kpnp_text_line(kpnp_span_after(request, CONNECTIONLESS_LEN));
	return KPNP_OK;
}

/* 4.1: the first argument from the fifth on that begins with "kpnp=". */
kpnp_result kpnp_connect_word_find(kpnp_span request, kpnp_span *word)
{
	kpnp_split_iter it;
	kpnp_span line;
	kpnp_span arg;
	size_t index = 0u;
	kpnp_result r;

	if (word == NULL) {
		return KPNP_E_INVALID;
	}
	r = connect_line(request, &line);
	if (r != KPNP_OK) {
		return r;
	}
	it.size = (uint32_t)sizeof it;
	it.pad = 0u;
	if (kpnp_split_begin(&it, line) != KPNP_OK) {
		return KPNP_E_INVALID;
	}
	while (kpnp_split_next(&it, &arg) == KPNP_OK) {
		if (index >= WORD_FIRST_ARG && kpnp_span_begins(arg, KPNP_WORD_PREFIX, KPNP_WORD_PREFIX_LEN)) {
			*word = arg;
			return KPNP_OK;
		}
		index++;
	}
	return KPNP_EMPTY;
}

/* 4.1: the list a function fills carries its size only. */
static kpnp_result check_versions_out(const kpnp_versions *v)
{
	return kpnp_check_size(v->size, sizeof *v, sizeof *v);
}

/* 4.1: version = %x31-39 *2DIGIT. Reads one at word.p[*pos] and moves *pos past it; false when there is none. */
static bool read_version(kpnp_span word, size_t *pos, uint32_t *v)
{
	size_t at = *pos;
	uint32_t n = 0u;

	if (at >= word.n || word.p[at] < '1' || word.p[at] > '9') {
		return false;
	}
	while (at < word.n && at - *pos < KPNP_VERSION_DIGITS_MAX && word.p[at] >= '0' && word.p[at] <= '9') {
		n = n * 10u + (uint32_t)(word.p[at] - '0');
		at++;
	}
	*pos = at;
	*v = n;
	return true;
}

/* 4.1: whether the list already holds version v. */
static bool versions_hold(const kpnp_versions *list, uint32_t v)
{
	uint32_t i;

	for (i = 0u; i < list->count; i++) {
		if (list->v[i].v == v) {
			return true;
		}
	}
	return false;
}

/* 4.1: connect-word = %s"kpnp=" version *7("," version); the whole span, nothing before or after. A version listed
   again keeps its first place only (REQ-CONNECT-001): the grammar's count is of the versions as written, the list
   holds each once. */
static bool read_word(kpnp_span word, kpnp_versions *out)
{
	size_t pos = KPNP_WORD_PREFIX_LEN;
	uint32_t written = 0u;
	uint32_t v = 0u;

	if (!kpnp_span_begins(word, KPNP_WORD_PREFIX, KPNP_WORD_PREFIX_LEN)) {
		return false;
	}
	for (;;) {
		if (written >= KPNP_CONNECT_VERSIONS_MAX || !read_version(word, &pos, &v)) {
			return false;
		}
		written++;
		if (!versions_hold(out, v)) {
			out->v[out->count++] = kpnp_proto_ver_of(v);
		}
		if (pos == word.n) {
			return true;
		}
		if (word.p[pos] != ',') {
			return false;
		}
		pos++;
	}
}

/* 4.1, REQ-CONNECT-006, REQ-CONNECT-007: a word outside the grammar is KPNP_E_MALFORMED (the server treats it as
   absent), and *out then lists nothing. A version listed twice is read once, at its first place: the grammar allows
   it, though a client must not send it (REQ-CONNECT-001). */
kpnp_result kpnp_connect_word_parse(kpnp_span word, kpnp_versions *out)
{
	kpnp_versions got;
	kpnp_result r;
	bool ok;

	if (out == NULL || !kpnp_span_valid(word)) {
		return KPNP_E_INVALID;
	}
	r = check_versions_out(out);
	if (r != KPNP_OK) {
		return r;
	}
	memset(&got, 0, sizeof got);
	got.size = out->size;
	ok = read_word(word, &got);
	if (!ok) {
		got.count = 0u;
		memset(got.v, 0, sizeof got.v);
	}
	*out = got;
	return ok ? KPNP_OK : KPNP_E_MALFORMED;
}

/* 4.1: a version a writer is given: 1 to 999. */
static bool version_ok(kpnp_proto_ver v)
{
	return v.v >= 1u && v.v <= VERSION_MAX;
}

/* REQ-CONNECT-001: a list to write holds 1 to 8 versions of 1 to 999, none twice. */
static kpnp_result check_versions_write(const kpnp_versions *v)
{
	kpnp_result r = kpnp_versions_check(v);
	uint32_t i;
	uint32_t j;

	for (i = 0u; r == KPNP_OK && i < v->count; i++) {
		r = version_ok(v->v[i]) ? KPNP_OK : KPNP_E_INVALID;
		for (j = 0u; r == KPNP_OK && j < i; j++) {
			r = kpnp_proto_ver_eq(v->v[j], v->v[i]) ? KPNP_E_INVALID : KPNP_OK;
		}
	}
	return r;
}

/* The decimal digits of n (1 to 999) with no leading zero. */
static void write_decimal(kpnp_writer *w, uint32_t n)
{
	if (n >= 100u) {
		kpnp_write_u8(w, (uint8_t)('0' + n / 100u));
	}
	if (n >= 10u) {
		kpnp_write_u8(w, (uint8_t)('0' + (n / 10u) % 10u));
	}
	kpnp_write_u8(w, (uint8_t)('0' + n % 10u));
}

/* 4.1: "kpnp=" and the list, into a writer. v has passed check_versions_write. */
static void put_word(kpnp_writer *w, const kpnp_versions *v)
{
	uint32_t i;

	kpnp_write_bytes(w, kpnp_span_of(KPNP_WORD_PREFIX, KPNP_WORD_PREFIX_LEN));
	for (i = 0u; i < v->count; i++) {
		if (i != 0u) {
			kpnp_write_u8(w, ',');
		}
		write_decimal(w, v->v[i].v);
	}
}

/* 4.1, REQ-CONNECT-001: the version 0 or above 999 is KPNP_E_INVALID, and so is one listed twice. */
kpnp_result kpnp_connect_word_write(const kpnp_versions *v, kpnp_mspan out, size_t *len)
{
	kpnp_writer w;
	kpnp_result r;

	if (v == NULL || len == NULL || !kpnp_mspan_valid(out)) {
		return KPNP_E_INVALID;
	}
	r = check_versions_write(v);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, out);
	put_word(&w, v);
	return kpnp_writer_finish(&w, len);
}

/* 4.1: where the word goes: before a line feed that ends the request, else at the end. */
static size_t word_place(kpnp_span request)
{
	return request.n != 0u && request.p[request.n - 1u] == 0x0Au ? request.n - 1u : request.n;
}

/* 4.1, REQ-CONNECT-013, REQ-CONNECT-018: the word is found only when the line of the request reaches it, so a
   request with a line feed, zero byte or byte 0xFF before the place of the word is refused. */
static bool word_reachable(kpnp_span request, size_t at)
{
	return kpnp_text_line(kpnp_span_after(request, CONNECTIONLESS_LEN)).n == at - CONNECTIONLESS_LEN;
}

/* 4.1: REQ-CONNECT-004, REQ-CONNECT-009, REQ-CONNECT-013 to REQ-CONNECT-015. The 544-byte rule
   (KPNP_CONNECT_REQ_MAX) is the one test of the length here. */
kpnp_result kpnp_connect_word_append(kpnp_span request, const kpnp_versions *v, kpnp_mspan out, size_t *len)
{
	uint8_t text[KPNP_WORD_MAX_LEN];
	kpnp_writer w;
	kpnp_result r;
	size_t at;
	size_t word_len;
	bool fits;

	if (v == NULL || len == NULL || !kpnp_span_valid(request) || !kpnp_mspan_valid(out) ||
	    !is_connectionless(request) || !word_reachable(request, word_place(request))) {
		return KPNP_E_INVALID;
	}
	r = check_versions_write(v);
	if (r != KPNP_OK) {
		return r;
	}
	kpnp_writer_init(&w, kpnp_mspan_of(text, sizeof text));
	put_word(&w, v);
	word_len = kpnp_writer_written(&w).n;
	fits = request.n + 1u + word_len <= KPNP_CONNECT_REQ_MAX;
	at = word_place(request);
	kpnp_writer_init(&w, out);
	kpnp_write_bytes(&w, kpnp_span_of(request.p, at));
	if (fits) {
		kpnp_write_u8(&w, ' ');
		kpnp_write_bytes(&w, kpnp_span_of(text, word_len));
	}
	kpnp_write_bytes(&w, kpnp_span_of(request.p + at, request.n - at));
	r = kpnp_writer_finish(&w, len);
	return r == KPNP_OK && !fits ? KPNP_EMPTY : r;
}

/* 4.2, REQ-ANSWER-001: the first version of the client's list that the server lists. */
kpnp_result kpnp_version_choose(const kpnp_versions *client, const kpnp_versions *server, kpnp_proto_ver *out)
{
	kpnp_result r;
	uint32_t i;

	if (client == NULL || server == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_versions_check(client);
	if (r == KPNP_OK) {
		r = kpnp_versions_check(server);
	}
	if (r != KPNP_OK) {
		return r;
	}
	for (i = 0u; i < client->count; i++) {
		if (kpnp_version_listed(server, client->v[i])) {
			*out = client->v[i];
			return KPNP_OK;
		}
	}
	return KPNP_EMPTY;
}

_Static_assert(KPNP_ACCEPT_TOKENS_MAX == (sizeof(" " KPNP_WORD_PREFIX) - 1u) + KPNP_VERSION_DIGITS_MAX +
	(sizeof(" cid=") - 1u) + KPNP_CID_HEX_DIGITS, "the accepting tokens' length");

/* 4.2, REQ-ANSWER-001: " kpnp=<v> cid=<8 lower-case hex digits>". The version 0 or above 999 and connection 0
   are KPNP_E_INVALID. The digit table maps a value to its character; kpnp_answer.c reads the characters back. */
kpnp_result kpnp_accept_write(kpnp_proto_ver v, kpnp_conn_id conn, kpnp_mspan out, size_t *len)
{
	static const char hex[] = "0123456789abcdef";
	static const char version_token[] = " " KPNP_WORD_PREFIX;
	static const char cid_token[] = " cid=";
	kpnp_writer w;
	uint32_t shift;

	if (len == NULL || !kpnp_mspan_valid(out) || !kpnp_conn_id_valid(conn) || !version_ok(v)) {
		return KPNP_E_INVALID;
	}
	kpnp_writer_init(&w, out);
	kpnp_write_bytes(&w, kpnp_span_of(version_token, sizeof version_token - 1u));
	write_decimal(&w, v.v);
	kpnp_write_bytes(&w, kpnp_span_of(cid_token, sizeof cid_token - 1u));
	for (shift = KPNP_CID_HEX_DIGITS * 4u; shift != 0u; shift -= 4u) {
		kpnp_write_u8(&w, (uint8_t)hex[(conn.v >> (shift - 4u)) & 0xFu]);
	}
	return kpnp_writer_finish(&w, len);
}

