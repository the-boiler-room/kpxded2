/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the protocol makes of a codec's result (kpnp/codec.h): a table, complete. */

#include "kpnp/codec.h"

/* 3.1: a fault of the peer that every body, record or value shares: a protocol error, except in a datagram, where
   the whole datagram is discarded. */
static kpnp_result fault(uint32_t at)
{
	return at == KPNP_AT_DATAGRAM ? KPNP_DISCARDED : KPNP_E_PROTOCOL;
}

/* 5.1, 6.1, 6.2, REQ-HDR-010, REQ-TERM-001: input cut short is a wait in a stream, a discarded datagram, and a
   protocol error in a body. */
static kpnp_result short_input(uint32_t at)
{
	if (at == KPNP_AT_STREAM) {
		return KPNP_WAIT;
	}
	return fault(at);
}

kpnp_result kpnp_codec_outcome(kpnp_result r, uint32_t at)
{
	if (at < KPNP_AT_DATAGRAM || at > KPNP_AT_BODY) {
		return KPNP_E_INVALID;
	}
	switch (r) {
	case KPNP_E_SHORT:
		return short_input(at);
	case KPNP_E_MALFORMED:
	case KPNP_E_RANGE:
	case KPNP_E_TRAILING:
	case KPNP_E_LIMIT:
		return fault(at);
	default:
		return r;
	}
}
