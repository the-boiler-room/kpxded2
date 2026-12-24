/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The number of elements of an array (not of a pointer). Internal: the library and its tests include it. */

#ifndef KPNP_COUNT_H
#define KPNP_COUNT_H

#include <stddef.h>

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

#endif /* KPNP_COUNT_H */
