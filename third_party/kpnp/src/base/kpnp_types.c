/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The result codes' names (interface header kpnp/types.h); the rest of the header is inline. */

#include "kpnp/types.h"

/* Library interface; no section of the RFC applies. Every code of kpnp/types.h has a case; tests/unit/test_types.c
   names each code, so that one added to the header and not here fails there. */
const char *kpnp_result_name(kpnp_result r)
{
	switch (r) {
	case KPNP_OK:
		return "KPNP_OK";
	case KPNP_NOT_MINE:
		return "KPNP_NOT_MINE";
	case KPNP_EMPTY:
		return "KPNP_EMPTY";
	case KPNP_DISCARDED:
		return "KPNP_DISCARDED";
	case KPNP_WAIT:
		return "KPNP_WAIT";
	case KPNP_E_INVALID:
		return "KPNP_E_INVALID";
	case KPNP_E_STRUCT_SIZE:
		return "KPNP_E_STRUCT_SIZE";
	case KPNP_E_STATE:
		return "KPNP_E_STATE";
	case KPNP_E_NOMEM:
		return "KPNP_E_NOMEM";
	case KPNP_E_BUFFER:
		return "KPNP_E_BUFFER";
	case KPNP_E_SHORT:
		return "KPNP_E_SHORT";
	case KPNP_E_MALFORMED:
		return "KPNP_E_MALFORMED";
	case KPNP_E_RANGE:
		return "KPNP_E_RANGE";
	case KPNP_E_TRAILING:
		return "KPNP_E_TRAILING";
	case KPNP_E_LIMIT:
		return "KPNP_E_LIMIT";
	case KPNP_E_PROTOCOL:
		return "KPNP_E_PROTOCOL";
	case KPNP_E_CLOSED:
		return "KPNP_E_CLOSED";
	case KPNP_E_RANDOM:
		return "KPNP_E_RANDOM";
	case KPNP_E_NOT_IMPLEMENTED:
		return "KPNP_E_NOT_IMPLEMENTED";
	case KPNP_E_CANNOT_HOLD:
		return "KPNP_E_CANNOT_HOLD";
	}
	return "KPNP_UNKNOWN";
}
