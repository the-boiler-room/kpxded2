/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Size and rate of Sections 4.5, 5.5 and 5.6: the rate allowance (a token bucket), the size limit, the limits that
   hold before the peer's HELLO, the credit of datagrams with no message, the keep-alive and idle timers, and the
   schedule of the CLOSE copies. It knows nothing of the streams or the acknowledgement window. Level 2. */

#ifndef KPNP_PACING_H
#define KPNP_PACING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/types.h"

typedef struct kpnp_pacing kpnp_pacing; /* lives in the connection's arena */

typedef struct kpnp_pacing_config {
	kpnp_dur_us keepalive; /* 1 s (REQ-CLOSE-001) */
	kpnp_dur_us idle;      /* at least 30 s (REQ-CLOSE-002); default 30 s */
	kpnp_dur_us close_gap; /* between the three CLOSE datagrams (the sender's policy; default 50 ms) */
	uint32_t ignore_rate;  /* 1 on a loopback or in-memory pair (4.8, REQ-LOCAL-001) */
} kpnp_pacing_config;

/* Kept here and gathered by delivery into the connection's statistics (kpnp/diag.h). */
typedef struct kpnp_pacing_counts {
	uint64_t empty_sent;
	kpnp_dur_us paced; /* from each refusal of may_send for the rate to the next datagram with a message sent */
} kpnp_pacing_counts;

/* The bytes a pacing record takes. */
size_t kpnp_pacing_size(void);

/* The limits of 4.5 hold until the peer's HELLO: mtu 576, rate 25000 bytes a second. */
void kpnp_pacing_init(kpnp_pacing *p, const kpnp_pacing_config *cfg, kpnp_time_us now);

/* 4.5: the peer's HELLO lifts the caps of its values. */
void kpnp_pacing_peer_hello(kpnp_pacing *p, uint32_t mtu, kpnp_rate rate, kpnp_time_us now);

/* 4.6: the peer's PARAM changes its rate. */
void kpnp_pacing_peer_rate(kpnp_pacing *p, kpnp_rate rate, kpnp_time_us now);

/* 5.1, 5.5: the largest datagram the peer takes: 576 before its HELLO (REQ-HELLO-013). */
uint32_t kpnp_pacing_mtu(const kpnp_pacing *p);

/* 5.5, REQ-RATE-001, -003: may a datagram of len bytes with messages leave at now? If not, *at is when it may (the
   wake). Asked when such a datagram is ready: a refusal for the rate starts the time the sender is held, which the
   next datagram with a message that is sent ends and adds to the count "paced". */
bool kpnp_pacing_may_send(kpnp_pacing *p, size_t len, kpnp_time_us now, kpnp_time_us *at);

/* 5.5: the bytes of datagrams with messages the rate allows at now (the bucket's level in whole bytes, which may be
   more than one datagram's); SIZE_MAX when the rate is ignored (4.8), zero for NULL. Changes nothing. */
size_t kpnp_pacing_allowance(const kpnp_pacing *p, kpnp_time_us now);

/* 5.5, REQ-RATE-004, REQ-RATE-007: may a datagram with no message leave? Never held by the rate; refused when as
   many have gone as datagrams were received (Section 2's "received"). */
bool kpnp_pacing_may_send_empty(const kpnp_pacing *p);

/* 5.5: a datagram of len bytes left at now; has_message tells whether it held a message. */
void kpnp_pacing_sent(kpnp_pacing *p, size_t len, bool has_message, kpnp_time_us now);

/* 5.5, 5.6: a datagram was received at now (the credit of empty datagrams, the idle timer). */
void kpnp_pacing_received(kpnp_pacing *p, kpnp_time_us now);

/* 5.6, REQ-CLOSE-001: nothing has been sent for the keep-alive interval. */
bool kpnp_pacing_keepalive_due(const kpnp_pacing *p, kpnp_time_us now);

/* 5.6, REQ-CLOSE-002: nothing has been received for the idle limit. */
bool kpnp_pacing_idle_expired(const kpnp_pacing *p, kpnp_time_us now);

/* The earliest keep-alive or idle time; kpnp_time_never() when there is none. */
kpnp_time_us kpnp_pacing_wake(const kpnp_pacing *p);

/* 5.6, REQ-CLOSE-006, -018: the time of the CLOSE datagram number copy (0 to 2; the first is at `first`), spaced
   by close_gap, which is kept at one second at most so that the third is due two seconds after the first.
   kpnp_time_never() for a later copy. A copy that has not left five seconds after the first is not sent. */
kpnp_time_us kpnp_pacing_close_time(const kpnp_pacing *p, kpnp_time_us first, uint32_t copy);

const kpnp_pacing_counts *kpnp_pacing_counts_of(const kpnp_pacing *p);

#endif /* KPNP_PACING_H */
