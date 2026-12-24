/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The datagram sequence rules of Section 5.3 (private header kpnp_seq.h). */

#include "kpnp_seq.h"

/* 5.3: the extended number of the first datagram recorded is its wire value in the second wrap. */
#define FIRST_WRAP UINT64_C(0x10000)

/* Where a sequence lies against a window that has recorded a datagram: its class, its extended number and its
   distance from the highest (above it for NEWER, below it for OLDER, DUPLICATE and TOO_OLD). A NEWER sequence
   whose extended number would pass 2^64-1 has distance 0 and the highest as its number: the window stops. */
typedef struct rx_place {
	kpnp_rx_class c;
	kpnp_seq ext;
	uint64_t dist;
} rx_place;

/* 5.3, REQ-ACK-002 */
static rx_place rx_place_of(const kpnp_rx_window *w, kpnp_seq16 s)
{
	rx_place p;

	p.c = KPNP_RX_NEWER;
	p.ext = w->highest;
	p.dist = 0u;
	if (!kpnp_seq_extend(s, w->highest, &p.ext)) {
		return p;
	}
	if (kpnp_seq16_newer(s, kpnp_seq_low16(w->highest))) {
		p.dist = kpnp_seq_dist(w->highest, p.ext);
		return p;
	}
	p.dist = kpnp_seq_dist(p.ext, w->highest);
	if (p.dist > KPNP_ACK_BITS) {
		p.c = KPNP_RX_TOO_OLD;
	} else if (p.dist == 0u || (w->bits & (UINT32_C(1) << (p.dist - 1u))) != 0u) {
		p.c = KPNP_RX_DUPLICATE;
	} else {
		p.c = KPNP_RX_OLDER;
	}
	return p;
}

/* 5.3 */
void kpnp_rx_init(kpnp_rx_window *w)
{
	w->highest = kpnp_seq_of(0);
	w->bits = 0u;
	w->any = 0u;
}

/* 5.3, REQ-ACK-002 */
kpnp_rx_class kpnp_rx_classify(const kpnp_rx_window *w, kpnp_seq16 s)
{
	if (w->any == 0u) {
		return KPNP_RX_NEWER;
	}
	return rx_place_of(w, s).c;
}

/* 5.3 */
kpnp_seq kpnp_rx_extend(const kpnp_rx_window *w, kpnp_seq16 s)
{
	return w->any == 0u ? kpnp_seq_of(FIRST_WRAP + s.v) : rx_place_of(w, s).ext;
}

/* The window after a newer sequence d (at least 1) above the highest: the old highest becomes bit d - 1. */
static uint32_t rx_shift_bits(uint32_t bits, uint64_t d)
{
	uint32_t shifted = d >= KPNP_ACK_BITS ? 0u : bits << d;

	if (d <= KPNP_ACK_BITS) {
		shifted |= UINT32_C(1) << (d - 1u);
	}
	return shifted;
}

/* 5.3, REQ-ACK-007 */
void kpnp_rx_record(kpnp_rx_window *w, kpnp_seq16 s)
{
	rx_place p;

	if (w->any == 0u) {
		w->highest = kpnp_seq_of(FIRST_WRAP + s.v);
		w->bits = 0u;
		w->any = 1u;
		return;
	}
	p = rx_place_of(w, s);
	if (p.c == KPNP_RX_NEWER && p.dist != 0u) {
		w->bits = rx_shift_bits(w->bits, p.dist);
		w->highest = p.ext;
	} else if (p.c == KPNP_RX_OLDER) {
		w->bits |= UINT32_C(1) << (p.dist - 1u);
	}
}

/* 5.3 */
void kpnp_rx_ack_fields(const kpnp_rx_window *w, kpnp_seq16 *ack, uint32_t *bits)
{
	*ack = kpnp_seq_low16(w->highest);
	*bits = w->bits;
}

/* 5.1 */
void kpnp_tx_init(kpnp_tx_state *t)
{
	t->next = kpnp_seq_of(0);
}

/* 5.1 */
bool kpnp_tx_take(kpnp_tx_state *t, kpnp_seq *out)
{
	kpnp_seq after;

	if (!kpnp_seq_next(t->next, &after)) {
		return false;
	}
	*out = t->next;
	t->next = after;
	return true;
}

/* 5.3, REQ-ACK-003 */
bool kpnp_tx_ack_usable(const kpnp_tx_state *t, kpnp_seq16 ack, kpnp_seq *acked)
{
	kpnp_seq last;
	kpnp_seq ext;

	if (t->next.v == 0u) {
		return false;
	}
	last = kpnp_seq_of(t->next.v - 1u);
	if (!kpnp_seq_extend(ack, last, &ext)) {
		return false;
	}
	if (kpnp_seq_lt(last, ext) || kpnp_seq_dist(ext, last) > KPNP_ACK_RANGE_MAX) {
		return false;
	}
	if (acked != NULL) {
		*acked = ext;
	}
	return true;
}
