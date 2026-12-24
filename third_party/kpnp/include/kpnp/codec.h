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

#ifndef KPNP_CODEC_H
#define KPNP_CODEC_H

/* The codecs, for tools that read or write bytes without a connection: test vector generators, packet dumpers,
   fuzzers. Each codec has its own header under kpnp/codec/; this one includes them all. The functions check their
   arguments as the endpoint functions of kpnp/kpnp.h do and return a kpnp_result. */

#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#include "kpnp/codec/prim.h"
#include "kpnp/codec/header.h"
#include "kpnp/codec/frame.h"
#include "kpnp/codec/gamebytes.h"
#include "kpnp/codec/negotiate.h"
#include "kpnp/codec/control.h"
#include "kpnp/codec/class.h"
#include "kpnp/codec/record.h"
#include "kpnp/codec/decl.h"
#include "kpnp/codec/payload.h"
#include "kpnp/codec/demofmt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Declarations that belong to no single codec go here, between the guards; each codec header has its own. */

/* Where a codec's fault lies (the `at` of kpnp_codec_outcome): the header or the framing of a datagram (5.1, 6.1,
   6.2), the framing of a delivered stream run (6.1, 6.2), a field of any body, record or value. */
enum { KPNP_AT_DATAGRAM = 1, KPNP_AT_STREAM = 2, KPNP_AT_BODY = 3 };

/* What the protocol makes of a codec's result r by where the fault lies. A codec returns only KPNP_OK, KPNP_EMPTY
   and these errors: KPNP_E_SHORT, KPNP_E_MALFORMED, KPNP_E_RANGE, KPNP_E_TRAILING, KPNP_E_LIMIT, and the ones that
   are the caller's (KPNP_E_INVALID, KPNP_E_STRUCT_SIZE, KPNP_E_BUFFER, KPNP_E_NOMEM, KPNP_E_NOT_IMPLEMENTED,
   KPNP_E_CANNOT_HOLD). The peer's faults map as follows:
     KPNP_E_SHORT     datagram KPNP_DISCARDED, stream KPNP_WAIT, body KPNP_E_PROTOCOL
     KPNP_E_MALFORMED, KPNP_E_RANGE, KPNP_E_TRAILING, KPNP_E_LIMIT
                      datagram KPNP_DISCARDED, stream and body KPNP_E_PROTOCOL
   Any other r (KPNP_OK, a positive result, an error that is not the peer's) is returned as it is. KPNP_E_PROTOCOL
   closes the connection with reason 1 (REQ-TERM-001); KPNP_DISCARDED has no effect at all (REQ-HDR-010). An `at`
   other than the three above is KPNP_E_INVALID. */
KPNP_API kpnp_result kpnp_codec_outcome(kpnp_result r, uint32_t at);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_CODEC_H */
