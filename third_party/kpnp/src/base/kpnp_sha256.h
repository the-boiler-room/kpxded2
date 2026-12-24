/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SHA-256 (RFC 6234, FIPS 180-4), incremental: a file is hashed as it arrives. Used for the manifest hashes of 12.1,
   the hash-fetch extension of 12.4 and the checks of 12.5. Not exported: only the library and its white-box tests
   call it. The context holds no pointer and the functions keep no state of their own, so a context may be copied,
   and two contexts may be used from two threads. */

#ifndef KPNP_SHA256_H
#define KPNP_SHA256_H

#include "kpnp/types.h"

#define KPNP_SHA256_BLOCK_BYTES 64u /* FIPS 180-4 1: SHA-256 takes the message in blocks of 512 bits */
#define KPNP_SHA256_HEX_SIZE 65u    /* 64 hex digits and the terminating zero */

/* The running state. Members are private to kpnp_sha256.c. */
typedef struct kpnp_sha256_ctx {
	uint32_t h[8];
	uint64_t total;                         /* bytes taken so far */
	uint8_t buf[KPNP_SHA256_BLOCK_BYTES];   /* the bytes of the block not yet compressed */
	size_t fill;                            /* how many bytes of buf are used, 0 to 63 */
} kpnp_sha256_ctx;

/* 12.1, 12.5: starts a hash of the empty message. */
void kpnp_sha256_init(kpnp_sha256_ctx *c);

/* 12.1, 12.5: adds the bytes of s, however they are split across calls; an empty span (even with a NULL pointer)
   adds nothing. */
void kpnp_sha256_update(kpnp_sha256_ctx *c, kpnp_span s);

/* 12.1, 12.5: ends the hash and returns the digest. The context is spent: call kpnp_sha256_init before using it
   again. */
kpnp_sha256 kpnp_sha256_final(kpnp_sha256_ctx *c);

/* 12.1, 12.5: the digest of one whole message (the same as init, update, final). */
kpnp_sha256 kpnp_sha256_of(kpnp_span s);

/* 12.4: the digest as 64 lower-case hex digits and a terminating zero, the form a hash-fetch URL carries. */
void kpnp_sha256_hex(const kpnp_sha256 *d, char out[KPNP_SHA256_HEX_SIZE]);

#endif /* KPNP_SHA256_H */
