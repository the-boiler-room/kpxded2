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

#ifndef KPNP_EXPORT_H
#define KPNP_EXPORT_H

/* KPNP_API marks the functions the library exports. It is empty for a static library. For a shared library it
   exports when the library itself is being built (KPNP_BUILDING) and imports otherwise; it is empty with a compiler
   that has neither form. This is the only place such attributes appear. */
#if defined(KPNP_SHARED) && defined(_WIN32)
#if defined(KPNP_BUILDING)
#define KPNP_API __declspec(dllexport)
#else
#define KPNP_API __declspec(dllimport)
#endif
#elif defined(KPNP_SHARED) && defined(__GNUC__)
#define KPNP_API __attribute__((visibility("default")))
#else
#define KPNP_API
#endif

#endif /* KPNP_EXPORT_H */
