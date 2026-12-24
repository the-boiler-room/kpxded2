/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Names, extension names, game directory names and manifest paths (private header kpnp_names.h). The zero-byte
   test is written here, not taken from the byte reader: this component calls no other function (the array count
   macro is all it takes). */

#include "base/kpnp_count.h"
#include "kpnp_names.h"

/* 4.7: prefix = UPALPHA 1*7(UPALPHA / DIGIT), so 2 to 8 characters */
#define EXT_PREFIX_MIN 2u
#define EXT_PREFIX_MAX 8u

/* 4.7: draft-name = prefix "_DRAFT_" body "_" extver; this is what follows the prefix's "_" */
static const char draft_tag[] = "DRAFT_";
#define DRAFT_TAG_LEN (sizeof draft_tag - 1u)

static bool is_upper(uint8_t c)
{
	return c >= 'A' && c <= 'Z';
}

static bool is_lower(uint8_t c)
{
	return c >= 'a' && c <= 'z';
}

static bool is_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool is_alnum(uint8_t c)
{
	return is_upper(c) || is_lower(c) || is_digit(c);
}

/* 12.1: letters are folded for ASCII only; the bytes 0x80 and up are never folded. A lower-case letter is its
   capital plus 0x20. */
static unsigned fold(uint8_t c)
{
	unsigned v = c;

	return is_upper(c) ? v + 0x20u : v;
}

/* The first n bytes of s; n is at most s.n. */
static kpnp_span head(kpnp_span s, size_t n)
{
	return kpnp_span_of(s.p, n);
}

/* s without its first from bytes; from is at most s.n, and s is not the empty span with a NULL pointer. */
static kpnp_span tail(kpnp_span s, size_t from)
{
	return kpnp_span_of(s.p + from, s.n - from);
}

/* Where the byte c first occurs in s, or s.n when it does not. */
static size_t index_of(kpnp_span s, int c)
{
	const uint8_t *hit = s.n != 0u ? memchr(s.p, c, s.n) : NULL;

	return hit != NULL ? (size_t)(hit - s.p) : s.n;
}

/* Whether every byte of s satisfies the class. */
static bool all_bytes(kpnp_span s, bool (*in_class)(uint8_t))
{
	size_t i;

	for (i = 0; i < s.n; i++) {
		if (!in_class(s.p[i])) {
			return false;
		}
	}
	return true;
}

/* 12.1: the order of paths: the bytes with A-Z folded to a-z, then the length. Negative, 0 or positive as a is
   before, equal to or after b; 0 exactly when the two are equal with letter case ignored, as fold does it. */
int kpnp_path_span_cmp_nocase(kpnp_span a, kpnp_span b)
{
	size_t n = a.n < b.n ? a.n : b.n;
	size_t i;

	for (i = 0u; i < n; i++) {
		unsigned x = fold(a.p[i]);
		unsigned y = fold(b.p[i]);

		if (x != y) {
			return x < y ? -1 : 1;
		}
	}
	if (a.n == b.n) {
		return 0;
	}
	return a.n < b.n ? -1 : 1;
}

/* Equal when letter case is ignored, as fold does it. */
static bool span_eq_nocase(kpnp_span a, kpnp_span b)
{
	return kpnp_path_span_cmp_nocase(a, b) == 0;
}

/* The checks every parser makes first: the arguments, a zero byte (MALFORMED whatever else is wrong), then the
   length against the range min_len to max_len (RANGE). */
static kpnp_result check_frame(kpnp_span s, const void *out, size_t min_len, size_t max_len)
{
	if (out == NULL || (s.p == NULL && s.n != 0u)) {
		return KPNP_E_INVALID;
	}
	if (s.n != 0u && memchr(s.p, 0, s.n) != NULL) {
		return KPNP_E_MALFORMED;
	}
	if (s.n < min_len || s.n > max_len) {
		return KPNP_E_RANGE;
	}
	return KPNP_OK;
}

/* The text and its NUL; s.n is at most the destination's capacity less one, which every caller has checked. */
static void fill_text(char *dst, kpnp_span s)
{
	if (s.n != 0u) {
		memcpy(dst, s.p, s.n);
	}
	dst[s.n] = '\0';
}

static bool name_tail_byte(uint8_t c)
{
	return is_alnum(c) || c == '_' || c == '.';
}

/* 6.1 */
kpnp_result kpnp_name_parse(kpnp_span s, kpnp_name *out)
{
	kpnp_result r = check_frame(s, out, 1u, KPNP_NAME_MAX);

	if (r != KPNP_OK) {
		return r;
	}
	if (!(is_upper(s.p[0]) || is_lower(s.p[0])) || !all_bytes(s, name_tail_byte)) {
		return KPNP_E_MALFORMED;
	}
	fill_text(out->text, s);
	out->len = (uint8_t)s.n;
	return KPNP_OK;
}

/* 6.1 */
kpnp_result kpnp_name_from_cstr(const char *s, kpnp_name *out)
{
	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	return kpnp_name_parse(kpnp_span_of(s, strlen(s)), out);
}

/* 7.4 */
bool kpnp_name_is_registry_form(const kpnp_name *n)
{
	kpnp_span t = kpnp_name_span(n);

	return t.n != 0u && is_lower(t.p[0]);
}

static bool upper_or_digit(uint8_t c)
{
	return is_upper(c) || is_digit(c);
}

/* 4.7: prefix = UPALPHA 1*7(UPALPHA / DIGIT) */
static bool ext_prefix_ok(kpnp_span t)
{
	return t.n >= EXT_PREFIX_MIN && t.n <= EXT_PREFIX_MAX && is_upper(t.p[0])
		&& all_bytes(tail(t, 1u), upper_or_digit);
}

/* 4.7: body = UPALPHA *(["_"] (UPALPHA / DIGIT)): no leading, trailing or doubled underscore. */
static bool ext_body_ok(kpnp_span t)
{
	size_t i;

	if (t.n == 0u || !is_upper(t.p[0])) {
		return false;
	}
	for (i = 1; i < t.n; i++) {
		if (t.p[i] == '_') {
			i++;
			if (i >= t.n) {
				return false;
			}
		}
		if (!upper_or_digit(t.p[i])) {
			return false;
		}
	}
	return true;
}

/* 4.7: extver = %x31-39 *DIGIT */
static bool ext_ver_ok(kpnp_span t)
{
	return t.n != 0u && t.p[0] >= '1' && t.p[0] <= '9' && all_bytes(tail(t, 1u), is_digit);
}

/* The last "_" in t, or t.n when there is none. */
static size_t last_underscore(kpnp_span t)
{
	size_t i = t.n;

	while (i > 0u) {
		i--;
		if (t.p[i] == '_') {
			return i;
		}
	}
	return t.n;
}

/* draft-name = prefix "_DRAFT_" body "_" extver; t is what follows the prefix and its underscore. */
static bool ext_draft_ok(kpnp_span t)
{
	size_t q;

	if (t.n < DRAFT_TAG_LEN || memcmp(t.p, draft_tag, DRAFT_TAG_LEN) != 0) {
		return false;
	}
	t = tail(t, DRAFT_TAG_LEN);
	q = last_underscore(t);
	return q < t.n && ext_body_ok(head(t, q)) && ext_ver_ok(tail(t, q + 1u));
}

/* final-name = prefix "_" body "_V" extver; t is what follows the prefix and its underscore. */
static bool ext_final_ok(kpnp_span t)
{
	size_t q = last_underscore(t);

	return q < t.n && t.n - q >= 3u && t.p[q + 1u] == 'V' && ext_body_ok(head(t, q))
		&& ext_ver_ok(tail(t, q + 2u));
}

/* 4.7: the two forms cannot both match, because the last part is a number in one and "V" and a number in the
   other. */
kpnp_result kpnp_ext_name_parse(kpnp_span s, kpnp_ext_name *out)
{
	kpnp_result r = check_frame(s, out, 1u, KPNP_EXT_NAME_MAX);
	kpnp_span rest;
	size_t p;
	bool draft;

	if (r != KPNP_OK) {
		return r;
	}
	p = index_of(s, '_');
	if (p == s.n || !ext_prefix_ok(head(s, p))) {
		return KPNP_E_MALFORMED;
	}
	rest = tail(s, p + 1u);
	draft = ext_draft_ok(rest);
	if (!draft && !ext_final_ok(rest)) {
		return KPNP_E_MALFORMED;
	}
	fill_text(out->text, s);
	out->len = (uint8_t)s.n;
	out->draft = draft ? 1u : 0u;
	out->prefix_len = (uint8_t)p;
	return KPNP_OK;
}

static bool gamedir_byte(uint8_t c)
{
	return is_alnum(c) || c == '_' || c == '-';
}

/* 7.1, REQ-LEVEL-010 */
kpnp_result kpnp_gamedir_parse(kpnp_span s, kpnp_gamedir *out)
{
	kpnp_result r = check_frame(s, out, 1u, KPNP_GAMEDIR_MAX);

	if (r != KPNP_OK) {
		return r;
	}
	if (!all_bytes(s, gamedir_byte)) {
		return KPNP_E_MALFORMED;
	}
	fill_text(out->text, s);
	out->len = (uint8_t)s.n;
	return KPNP_OK;
}

/* 12.1, REQ-MANIFEST-002 */
kpnp_result kpnp_manifest_path_parse(kpnp_span s, kpnp_manifest_path *out)
{
	kpnp_result r = check_frame(s, out, 0u, KPNP_PATH_MAX);

	if (r != KPNP_OK) {
		return r;
	}
	fill_text(out->text, s);
	out->len = (uint8_t)s.n;
	return KPNP_OK;
}

/* 12.1 */
int kpnp_manifest_path_cmp_nocase(const kpnp_manifest_path *a, const kpnp_manifest_path *b)
{
	return kpnp_path_span_cmp_nocase(kpnp_manifest_path_span(a), kpnp_manifest_path_span(b));
}

/* 12.1, REQ-MANIFEST-007, REQ-MANIFEST-009 */
kpnp_result kpnp_manifest_path_eq_nocase(const kpnp_manifest_path *a, const kpnp_manifest_path *b, bool *equal)
{
	if (a == NULL || b == NULL || equal == NULL || a->len > KPNP_PATH_MAX || b->len > KPNP_PATH_MAX) {
		return KPNP_E_INVALID;
	}
	*equal = kpnp_manifest_path_cmp_nocase(a, b) == 0;
	return KPNP_OK;
}

static bool path_byte(uint8_t c)
{
	return is_alnum(c) || c == '_' || c == '-' || c == '.' || c == '/';
}

/* Whether t, in any letter case, is the word (given in lower case). */
static bool word_is(kpnp_span t, const char *word)
{
	return span_eq_nocase(t, kpnp_span_of(word, strlen(word)));
}

/* 12.5 bullet 2, REQ-CHECK-010, B.48: the part up to its first "." names a device: CON, PRN, AUX or NUL, or COM or
   LPT followed by any one digit, 0 to 9 (the reading kpnp_names.h states). */
static bool stem_is_device(kpnp_span part)
{
	static const char *const devices[] = { "con", "prn", "aux", "nul" };
	kpnp_span stem = head(part, index_of(part, '.'));
	size_t i;

	for (i = 0; i < COUNT_OF(devices); i++) {
		if (word_is(stem, devices[i])) {
			return true;
		}
	}
	return stem.n == 4u && (word_is(head(stem, 3u), "com") || word_is(head(stem, 3u), "lpt"))
		&& is_digit(stem.p[3]);
}

/* 12.5 bullet 1, REQ-CHECK-001: not empty, and not ending with "." (which also refuses "." and ".."); bullet 2 */
static bool part_ok(kpnp_span part)
{
	return part.n != 0u && part.p[part.n - 1u] != '.' && !stem_is_device(part);
}

/* Every part between the "/" separators; t is not empty. */
static bool parts_ok(kpnp_span t)
{
	for (;;) {
		size_t cut = index_of(t, '/');

		if (!part_ok(head(t, cut))) {
			return false;
		}
		if (cut == t.n) {
			return true;
		}
		t = tail(t, cut + 1u);
	}
}

/* 12.5, REQ-CHECK-001, REQ-CHECK-010 */
kpnp_result kpnp_path_check(const kpnp_manifest_path *m, kpnp_path *out)
{
	kpnp_span t;

	if (m == NULL || out == NULL || m->len > KPNP_PATH_MAX) {
		return KPNP_E_INVALID;
	}
	t = kpnp_manifest_path_span(m);
	if (t.n == 0u) {
		return KPNP_E_RANGE;
	}
	if (!all_bytes(t, path_byte) || !parts_ok(t)) {
		return KPNP_E_MALFORMED;
	}
	fill_text(out->text, t);
	out->len = m->len;
	return KPNP_OK;
}

/* 12.5 */
kpnp_result kpnp_path_file_type(const kpnp_path *p, kpnp_span *out)
{
	kpnp_span t;
	size_t i;

	if (p == NULL || out == NULL || p->len > KPNP_PATH_MAX) {
		return KPNP_E_INVALID;
	}
	t = kpnp_path_span(p);
	*out = kpnp_span_of(NULL, 0u);
	for (i = t.n; i > 0u && t.p[i - 1u] != '/'; i--) {
		if (t.p[i - 1u] == '.') {
			*out = tail(t, i);
			break;
		}
	}
	return KPNP_OK;
}
