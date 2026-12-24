/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Argument checks that every public function shares: the size member of a versioned struct, arrays of versioned
   structs, flags and text the caller gives. It knows a versioned struct only by its first member, a uint32_t size,
   so it sits below the codecs and the endpoints and serves both. Each check returns a kpnp_result or a bool and
   writes nothing the caller owns. */

#ifndef KPNP_ARGCHECK_H
#define KPNP_ARGCHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kpnp/types.h"

/* The size member of a struct that begins with one. */
static inline uint32_t kpnp_arg_size_of(const void *s)
{
	uint32_t size;

	memcpy(&size, s, sizeof size);
	return size;
}

/* An array of n versioned structs: NULL only when n is 0; the first element's size accepted by kpnp_check_size;
   every later element of the same size. Its elements are then read with kpnp_strided_at (kpnp/types.h). */
static inline kpnp_result kpnp_arg_array(const void *base, size_t n, size_t v1_size, size_t now_size)
{
	uint32_t stride;
	size_t i;
	kpnp_result r;

	if (n == 0u) {
		return KPNP_OK;
	}
	if (base == NULL) {
		return KPNP_E_INVALID;
	}
	stride = kpnp_arg_size_of(base);
	r = kpnp_check_size(stride, v1_size, now_size);
	for (i = 1u; i < n && r == KPNP_OK; i++) {
		if (kpnp_arg_size_of(kpnp_strided_at(base, i)) != stride) {
			r = KPNP_E_STRUCT_SIZE;
		}
	}
	return r;
}

/* Copies a versioned struct the caller gave into one of the library's own size: the members a smaller (older)
   caller's struct lacks read as zero. src has passed its size check. */
static inline void kpnp_arg_load(void *dst, size_t dst_size, const void *src)
{
	size_t n = kpnp_arg_size_of(src);

	if (n > dst_size) {
		n = dst_size;
	}
	memset(dst, 0, dst_size);
	memcpy(dst, src, n);
}

/* A pad of a public struct that the caller gives: n bytes, all zero. */
static inline bool kpnp_arg_pad_zero(const void *p, size_t n)
{
	const unsigned char *b = (const unsigned char *)p;
	size_t i;

	for (i = 0u; i < n; i++) {
		if (b[i] != 0u) {
			return false;
		}
	}
	return true;
}

/* A versioned struct the caller gives to read (a walk, a configuration, a message to write): its size member, then
   its pad member (zero). A struct with no pad member passes pad 0. */
static inline kpnp_result kpnp_arg_in(uint32_t size, size_t now, uint32_t pad)
{
	kpnp_result r = kpnp_check_size(size, now, now);

	if (r != KPNP_OK) {
		return r;
	}
	return pad != 0u ? KPNP_E_INVALID : KPNP_OK;
}

/* A flag in a public struct: zero or one. */
static inline bool kpnp_arg_flag(uint32_t f)
{
	return f <= 1u;
}

/* Text the caller gives: not NULL, and from min to max bytes before its terminating zero. At most max + 1 bytes
   are read. */
static inline bool kpnp_arg_text(const char *s, size_t min, size_t max)
{
	size_t n = 0u;

	if (s == NULL) {
		return false;
	}
	while (n <= max && s[n] != '\0') {
		n++;
	}
	return n >= min && n <= max;
}

/* 7.2, 7.6: a class number is 1 to 65535. */
static inline bool kpnp_arg_class(kpnp_class_id c)
{
	return c.v >= 1u && c.v <= KPNP_CLASS_NUM_MAX;
}

/* 7.5, 7.6: a table number is 1 to 65535. */
static inline bool kpnp_arg_table(kpnp_table_id t)
{
	return t.v >= 1u && t.v <= KPNP_TABLE_NUM_MAX;
}

#endif /* KPNP_ARGCHECK_H */
