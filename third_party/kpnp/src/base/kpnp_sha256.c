/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SHA-256 as RFC 6234 section 5.1 and FIPS 180-4 section 6.2 give it. 12.1, 12.4, 12.5. Unsigned arithmetic only. */

#include "base/kpnp_sha256.h"

#include <string.h>

static const uint32_t k_round[64] = {
	0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t rotr(uint32_t x, unsigned n)
{
	return (x >> n) | (x << (32u - n));
}

static uint32_t load_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void store_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* The message schedule of one block: 16 words from the bytes, 48 derived from them. */
static void schedule(const uint8_t *block, uint32_t w[64])
{
	unsigned t;

	for (t = 0; t < 16u; t++) {
		w[t] = load_be32(block + 4u * t);
	}
	for (t = 16; t < 64u; t++) {
		uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
		uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);

		w[t] = w[t - 16] + s0 + w[t - 7] + s1;
	}
}

/* One block into the hash value H (FIPS 180-4 6.2.2), with the working variables a to h as FIPS names them. */
static void compress(uint32_t state[8], const uint8_t *block)
{
	uint32_t w[64];
	uint32_t a = state[0];
	uint32_t b = state[1];
	uint32_t c = state[2];
	uint32_t d = state[3];
	uint32_t e = state[4];
	uint32_t f = state[5];
	uint32_t g = state[6];
	uint32_t h = state[7];
	unsigned t;

	schedule(block, w);
	for (t = 0; t < 64u; t++) {
		uint32_t big1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
		uint32_t ch = (e & f) ^ (~e & g);
		uint32_t t1 = h + big1 + ch + k_round[t] + w[t];
		uint32_t big0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = big0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
}

void kpnp_sha256_init(kpnp_sha256_ctx *c)
{
	static const uint32_t h0[8] = {
		0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
	};

	memcpy(c->h, h0, sizeof c->h);
	c->total = 0;
	c->fill = 0;
}

void kpnp_sha256_update(kpnp_sha256_ctx *c, kpnp_span s)
{
	const uint8_t *p = s.p;
	size_t n = s.n;

	if (n == 0) {
		return;
	}
	c->total += n;
	if (c->fill > 0) {
		size_t take = KPNP_SHA256_BLOCK_BYTES - c->fill;

		if (take > n) {
			take = n;
		}
		memcpy(c->buf + c->fill, p, take);
		c->fill += take;
		p += take;
		n -= take;
		if (c->fill < KPNP_SHA256_BLOCK_BYTES) {
			return;
		}
		compress(c->h, c->buf);
		c->fill = 0;
	}
	for (; n >= KPNP_SHA256_BLOCK_BYTES; n -= KPNP_SHA256_BLOCK_BYTES, p += KPNP_SHA256_BLOCK_BYTES) {
		compress(c->h, p);
	}
	if (n > 0) {
		memcpy(c->buf, p, n);
		c->fill = n;
	}
}

kpnp_sha256 kpnp_sha256_final(kpnp_sha256_ctx *c)
{
	kpnp_sha256 out;
	uint64_t bits = c->total << 3; /* the message length in bits, modulo 2^64 as FIPS 180-4 5.1.1 has it */
	unsigned i;

	/* the 0x80 byte, zeros up to 56 bytes of the block (a new block when fewer than 8 bytes remain), then the length */
	c->buf[c->fill++] = 0x80u;
	if (c->fill > KPNP_SHA256_BLOCK_BYTES - 8u) {
		memset(c->buf + c->fill, 0, KPNP_SHA256_BLOCK_BYTES - c->fill);
		compress(c->h, c->buf);
		c->fill = 0;
	}
	memset(c->buf + c->fill, 0, KPNP_SHA256_BLOCK_BYTES - 8u - c->fill);
	store_be32(c->buf + KPNP_SHA256_BLOCK_BYTES - 8u, (uint32_t)(bits >> 32));
	store_be32(c->buf + KPNP_SHA256_BLOCK_BYTES - 4u, (uint32_t)bits);
	compress(c->h, c->buf);
	for (i = 0; i < 8u; i++) {
		store_be32(out.b + 4u * i, c->h[i]);
	}
	return out;
}

kpnp_sha256 kpnp_sha256_of(kpnp_span s)
{
	kpnp_sha256_ctx c;

	kpnp_sha256_init(&c);
	kpnp_sha256_update(&c, s);
	return kpnp_sha256_final(&c);
}

void kpnp_sha256_hex(const kpnp_sha256 *d, char out[KPNP_SHA256_HEX_SIZE])
{
	static const char digits[] = "0123456789abcdef";
	size_t i;

	for (i = 0; i < sizeof d->b; i++) {
		out[2u * i] = digits[d->b[i] >> 4];
		out[2u * i + 1u] = digits[d->b[i] & 0x0Fu];
	}
	out[2u * sizeof d->b] = '\0';
}
