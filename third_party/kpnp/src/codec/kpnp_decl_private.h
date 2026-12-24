/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Private to the declaration codecs (kpnp_decl.c, kpnp_decl_class.c, kpnp_decl_write.c), and to a receiver that
   stages a CLASSDEF's fields apart from its class (conn/kpnp_session_decl.c; fuzz/fuzz_schema.c and
   tests/unit/test_schema.c read them as the session does): not part of the library's interface. */

#ifndef KPNP_DECL_PRIVATE_H
#define KPNP_DECL_PRIVATE_H

#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/codec/class.h"

/* 7.2: the CLASSDEF body of a compiled class, written from the class itself with no array of fields between; *len
   is 0 after any error. KPNP_E_INVALID: a NULL argument or a span with a length and no pointer; KPNP_E_BUFFER: the
   room is too small. */
kpnp_result kpnp_class_write(const kpnp_class *c, kpnp_mspan out, size_t *len);

/* 7.2: a CLASSDEF body read into *d, its fields in an array taken from a, and not compiled: what kpnp_classdef_read
   reads before kpnp_class_compile judges the class, with the same results for the bytes (a count above 255
   KPNP_E_RANGE, above what the body holds KPNP_E_SHORT; bytes after the last field ignored). On any error a is
   rewound to where it was. KPNP_E_INVALID for a NULL argument or a span with a length and no pointer. */
kpnp_result kpnp_classdef_take(kpnp_span body, kpnp_arena *a, kpnp_classdef *d);

/* 12.1, REQ-MANIFEST-006: adds n to *total when the sum stays within max_manifest, without overflow; else
   KPNP_E_LIMIT with *total unchanged (also when *total is already over). */
kpnp_result kpnp_manifest_total_add(uint64_t *total, uint64_t n, uint64_t max_manifest);

#endif /* KPNP_DECL_PRIVATE_H */
