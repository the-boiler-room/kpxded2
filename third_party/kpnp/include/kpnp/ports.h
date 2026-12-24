/* SPDX-License-Identifier: MIT */
/*
 * Copyright (c) 2026 the libkpnp authors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef KPNP_PORTS_H
#define KPNP_PORTS_H

/* The two ports the caller supplies: memory and random bytes. The library reads no clock, opens no file and writes
   to no console; time arrives as an argument and everything else leaves as an event or an outgoing datagram.
   The header is C11 and C++11. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The greatest alignment the library asks of an allocator. */
#define KPNP_ALIGN_MAX 16u

/* The most bytes one block can have. The difference of two pointers into one object must fit a ptrdiff_t, so no
   object is larger than PTRDIFF_MAX bytes: an allocator returns NULL for a request above this. Below it, the few
   bytes an allocator adds to a request for its own bookkeeping cannot overflow a size_t. */
#define KPNP_ALLOC_MAX ((size_t)PTRDIFF_MAX)

/* Both ports. An adapter is called on the thread that called the library. One adapter value may be shared by
   objects that are used on different threads at once, and then it must accept calls from those threads at the
   same time (the library does not serialise them). Every call returns to the library: none ends the program on
   the library's behalf or leaves the call by a long jump. */

/* The allocator (port K2): memory for the endpoints, in a few large blocks. */
typedef struct kpnp_allocator {
	uint32_t size;
	uint32_t pad;
	void *ctx;
	/* bytes is at least 1 (never 0) and align a power of two up to KPNP_ALIGN_MAX. Returns a block of at least
	   bytes bytes whose address is a multiple of align, or NULL when the request failed; a request above
	   KPNP_ALLOC_MAX always fails. Nothing is assumed of the contents of a new block. */
	void *(*allocate)(void *ctx, size_t bytes, size_t align);
	/* p and bytes are as allocate had them; p is never NULL, and each block is released once. */
	void (*release)(void *ctx, void *p, size_t bytes);
} kpnp_allocator;

/* Random numbers (port K3), for the values 4.2 wants unpredictable. */
typedef struct kpnp_random {
	uint32_t size;
	uint32_t pad;
	void *ctx;
	/* Fills out with unpredictable bytes and returns KPNP_OK. out.p is NULL only when out.n is 0, and a fill of
	   an empty span returns KPNP_OK. Any other result is an error, which fails the library call that asked. */
	kpnp_result (*fill)(void *ctx, kpnp_mspan out);
} kpnp_random;

#ifdef __cplusplus
}
#endif

#endif /* KPNP_PORTS_H */
