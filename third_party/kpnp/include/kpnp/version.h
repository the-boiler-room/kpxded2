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

#ifndef KPNP_VERSION_H
#define KPNP_VERSION_H

#include <stdint.h>

#include "kpnp/export.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KPNP_VERSION_MAJOR 0u
#define KPNP_VERSION_MINOR 1u
#define KPNP_VERSION_PATCH 0u

/* The interface's two numbers. KPNP_API_VERSION is raised on every incompatible change of the interface (a member
   moved or retyped, a function removed or given another meaning), and KPNP_API_REVISION is then set back to zero.
   KPNP_API_REVISION is raised on every compatible addition (a function, a constant, a member at the end of a
   versioned struct, an event kind). A caller works with a library whose kpnp_api_version() equals the
   KPNP_API_VERSION it was built with and whose kpnp_api_revision() is at least the KPNP_API_REVISION it was built
   with; it makes that check once at start-up (kpnp/kpnp.h). The numbers count from the first release: before it,
   the interface changes without raising them. */
#define KPNP_API_VERSION 1u
#define KPNP_API_REVISION 0u

/* The library's version: major << 16 | minor << 8 | patch. */
KPNP_API uint32_t kpnp_version(void);

/* The interface version the library was built with (KPNP_API_VERSION). */
KPNP_API uint32_t kpnp_api_version(void);

/* The interface revision the library was built with (KPNP_API_REVISION). */
KPNP_API uint32_t kpnp_api_revision(void);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_VERSION_H */
