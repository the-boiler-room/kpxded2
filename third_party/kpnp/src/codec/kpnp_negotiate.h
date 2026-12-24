/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the two files of the negotiation text share (kpnp_negotiate.c: the line, the split and the connect word;
   kpnp_answer.c: the answer and the refusal). Private to the library. */

#ifndef KPNP_NEGOTIATE_H
#define KPNP_NEGOTIATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_bytes.h"
#include "kpnp/codec/negotiate.h"

/* 4.1: the connect word begins "kpnp="; a version has at most three digits; a list has at most eight versions
   with a comma between each two. */
#define KPNP_WORD_PREFIX "kpnp="
#define KPNP_WORD_PREFIX_LEN (sizeof KPNP_WORD_PREFIX - 1u)
#define KPNP_VERSION_DIGITS_MAX 3u
#define KPNP_WORD_MAX_LEN \
	(KPNP_WORD_PREFIX_LEN + KPNP_CONNECT_VERSIONS_MAX * KPNP_VERSION_DIGITS_MAX + (KPNP_CONNECT_VERSIONS_MAX - 1u))

/* 4.2: the connection identifier is eight hexadecimal digits. */
#define KPNP_CID_HEX_DIGITS 8u

/* 4.1.1: the bytes 0x01 to 0x20 separate the arguments of the argument split. */
static inline bool kpnp_is_separator(uint8_t b)
{
	return b >= 0x01u && b <= 0x20u;
}

/* The bytes of s from offset at on (at is at most s.n); an empty span keeps its pointer, which may be NULL. */
static inline kpnp_span kpnp_span_after(kpnp_span s, size_t at)
{
	return at == 0u ? s : kpnp_span_of(s.p + at, s.n - at);
}

/* The bytes of s begin with the n bytes of lit. */
static inline bool kpnp_span_begins(kpnp_span s, const char *lit, size_t n)
{
	return s.n >= n && (n == 0u || memcmp(s.p, lit, n) == 0);
}

/* 4.1, 4.3 reading 1 (B.39): a line ends at the first line feed, zero byte or byte 0xFF, or at the end of the
   bytes, as a protocol 32 reader ends it. */
static inline kpnp_span kpnp_text_line(kpnp_span s)
{
	size_t n = 0u;

	while (n < s.n && s.p[n] != 0x0Au && s.p[n] != 0x00u && s.p[n] != 0xFFu) {
		n++;
	}
	return kpnp_span_of(s.p, n);
}

/* 4.1: a version list the caller gives to read: its size, and a count of 1 to KPNP_CONNECT_VERSIONS_MAX. */
static inline kpnp_result kpnp_versions_check(const kpnp_versions *v)
{
	kpnp_result r = kpnp_check_size(v->size, sizeof *v, sizeof *v);

	if (r != KPNP_OK) {
		return r;
	}
	return v->count < 1u || v->count > KPNP_CONNECT_VERSIONS_MAX ? KPNP_E_INVALID : KPNP_OK;
}

/* 4.2, 4.3: the list holds the version. */
static inline bool kpnp_version_listed(const kpnp_versions *list, kpnp_proto_ver v)
{
	uint32_t i;

	for (i = 0u; i < list->count; i++) {
		if (kpnp_proto_ver_eq(list->v[i], v)) {
			return true;
		}
	}
	return false;
}

#endif /* KPNP_NEGOTIATE_H */
