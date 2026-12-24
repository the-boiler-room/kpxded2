/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Arithmetic the sans-I/O layers share: sizes that saturate instead of wrapping, and the time that means "never".
   Level 0: it uses only kpnp/types.h. */

#ifndef KPNP_ARITH_H
#define KPNP_ARITH_H

#include <stddef.h>
#include <stdint.h>

#include "kpnp/types.h"

/* a + b, or SIZE_MAX when the sum passes it (a size no arena holds). */
static inline size_t kpnp_size_add(size_t a, size_t b)
{
	return b > SIZE_MAX - a ? SIZE_MAX : a + b;
}

/* a * b, or SIZE_MAX when the product passes it. */
static inline size_t kpnp_size_mul(size_t a, size_t b)
{
	return b != 0u && a > SIZE_MAX / b ? SIZE_MAX : a * b;
}

/* The time a wake gives when nothing is scheduled (kpnp_time_of(KPNP_TIME_NEVER) of kpnp/kpnp.h, which the
   layers below the endpoints cannot include). */
static inline kpnp_time_us kpnp_time_never(void)
{
	return kpnp_time_of(UINT64_MAX);
}

#endif /* KPNP_ARITH_H */
