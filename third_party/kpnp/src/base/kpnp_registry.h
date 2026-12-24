/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The registry's private side (kpnp/registry.h is the public one): facts about its sides that the library's own
   parts share. */

#ifndef KPNP_REGISTRY_PRIV_H
#define KPNP_REGISTRY_PRIV_H

#include <stdbool.h>

#include "kpnp/registry.h"
#include "kpnp/types.h"

/* 5.1, 6.5: the other side, which sent what the side receiver receives: the server for a client, the client for a
   server. */
static inline kpnp_reg_from kpnp_reg_peer_of(kpnp_reg_from receiver)
{
	return receiver == KPNP_FROM_CLIENT ? KPNP_FROM_SERVER : KPNP_FROM_CLIENT;
}

#endif /* KPNP_REGISTRY_PRIV_H */
