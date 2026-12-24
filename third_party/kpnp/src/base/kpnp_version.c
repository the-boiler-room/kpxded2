/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The library's version numbers (interface header kpnp/version.h). */

#include "kpnp/version.h"

_Static_assert(KPNP_VERSION_MAJOR <= 255u, "the major version must fit in one byte");
_Static_assert(KPNP_VERSION_MINOR <= 255u, "the minor version must fit in one byte");
_Static_assert(KPNP_VERSION_PATCH <= 255u, "the patch version must fit in one byte");

/* Library interface; no section of the RFC applies. */
uint32_t kpnp_version(void)
{
	return (KPNP_VERSION_MAJOR << 16) | (KPNP_VERSION_MINOR << 8) | KPNP_VERSION_PATCH;
}

/* Library interface; no section of the RFC applies. */
uint32_t kpnp_api_version(void)
{
	return KPNP_API_VERSION;
}

/* Library interface; no section of the RFC applies. */
uint32_t kpnp_api_revision(void)
{
	return KPNP_API_REVISION;
}
