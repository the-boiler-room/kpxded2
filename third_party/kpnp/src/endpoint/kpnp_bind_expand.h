/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Expands public kpnp_field_bind and kpnp_class_desc binding arrays into flat kpnp_bind_elem lists for
   codec/kpnp_bind.h, validating sizes, pads, C types, array names/strides, row bounds, capacity rules, duplicate
   names and byte-range overlaps. Level 4 (shared by server, client and demo player endpoints). */

#ifndef KPNP_BIND_EXPAND_H
#define KPNP_BIND_EXPAND_H

#include <stddef.h>

#include "codec/kpnp_bind.h"
#include "kpnp/kpnp.h"

/* Expands bind_count strided kpnp_field_bind entries within row_size into out (room for KPNP_CLASS_MAX_FIELDS
   elements) and writes the expanded element count to *out_count. On failure *out_count is 0. */
kpnp_result kpnp_bind_expand_binds(const kpnp_field_bind *binds, size_t bind_count, size_t row_size,
	kpnp_bind_elem *out, size_t *out_count);

/* Expands desc->field_count strided kpnp_field_desc entries (using each entry's bind pointer) within desc->row_size
   into out (room for KPNP_CLASS_MAX_FIELDS elements) and writes the expanded element count to *out_count. On failure
   *out_count is 0. */
kpnp_result kpnp_bind_expand_class(const kpnp_class_desc *desc, kpnp_bind_elem *out, size_t *out_count);

#endif /* KPNP_BIND_EXPAND_H */
