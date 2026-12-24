/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A run of stream bytes, as the acknowledgement window (sm/kpnp_ackwin.h) and the streams (sm/kpnp_streams.h) pass
   it through their caller without knowing each other. Level 0: it uses only kpnp/types.h. */

#ifndef KPNP_RANGE_H
#define KPNP_RANGE_H

#include <stdint.h>

#include "kpnp/types.h"

/* 6.4: the bytes [off, off + len) of one stream: what a datagram carried, as the acknowledgement window records
   it and reports it acknowledged or lost. */
typedef struct kpnp_ack_range {
	kpnp_stream_id stream;
	kpnp_stream_off off;
	uint64_t len;
} kpnp_ack_range;

#endif /* KPNP_RANGE_H */
