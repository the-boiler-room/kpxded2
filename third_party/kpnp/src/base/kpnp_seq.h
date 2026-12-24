/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The datagram sequence rules of Section 5.3: what a side keeps to classify the sequence of an arriving datagram
   and to fill the acknowledgement fields (the window, not the history), and what it keeps to number the datagrams
   it sends and to judge an acknowledgement. Level 0: it uses only kpnp/types.h. */

#ifndef KPNP_SEQ_H
#define KPNP_SEQ_H

#include "kpnp/types.h"

/* The receive record. highest is the highest sequence received, extended past the wrap: its low 16 bits are what
   the header carried, and the first datagram recorded counts as one in the second wrap, so that a sequence up to
   32768 older than it still extends to a number at or above zero. bits has bit n set when the sequence
   highest - 1 - n was received; any is 0 until a first datagram is recorded.
   highest never goes down. When a newer sequence would take it past 2^64-1 (after 2^48 wraps, which no connection
   reaches) the window stops there: classify still calls such a sequence NEWER, and record leaves the window, and
   so the acknowledgement fields, as they are. */
typedef struct kpnp_rx_window {
	kpnp_seq highest;
	uint32_t bits;
	uint32_t any;
} kpnp_rx_window;

typedef enum kpnp_rx_class {
	KPNP_RX_NEWER,     /* newer than the highest (or the first datagram): accept and record */
	KPNP_RX_OLDER,     /* up to 32 older than the highest and not received before: accept and record */
	KPNP_RX_DUPLICATE, /* received before (the highest itself included): discard */
	KPNP_RX_TOO_OLD    /* more than 32 older than the highest: discard */
} kpnp_rx_class;

void kpnp_rx_init(kpnp_rx_window *w);

/* 5.3, REQ-ACK-002: the first datagram is NEWER. */
kpnp_rx_class kpnp_rx_classify(const kpnp_rx_window *w, kpnp_seq16 s);

/* 5.3: the extended number of sequence s, as record counts it: the first datagram's 16 bits in the second wrap
   (65536 plus them) before any is recorded; else the number nearest the highest, the highest itself for a newer
   one that would pass 2^64-1. It does not change state. */
kpnp_seq kpnp_rx_extend(const kpnp_rx_window *w, kpnp_seq16 s);

/* 5.3, 5.1: only for a datagram accepted whole (a discarded datagram is not counted, REQ-ACK-007). Recording a
   sequence that classify calls DUPLICATE or TOO_OLD changes nothing. */
void kpnp_rx_record(kpnp_rx_window *w, kpnp_seq16 s);

/* 5.3: the "ack" and "ack bits" fields to send. Before any datagram is recorded: ack 0, bits 0 (the caller sets
   the acknowledgement flag only after it has received a datagram). */
void kpnp_rx_ack_fields(const kpnp_rx_window *w, kpnp_seq16 *ack, uint32_t *bits);

/* The send record. next is the number of the next datagram; datagrams are numbered from zero (5.1), so next.v == 0
   means nothing has been sent yet. */
typedef struct kpnp_tx_state {
	kpnp_seq next;
} kpnp_tx_state;

void kpnp_tx_init(kpnp_tx_state *t);

/* 5.1: *out is the number of the datagram being sent, and the next call gives the one after. False, with *out and
   the record untouched, when the number after it would pass 2^64-1: the last number handed out is 2^64-2 (no
   connection sends that many datagrams). */
bool kpnp_tx_take(kpnp_tx_state *t, kpnp_seq *out);

/* 5.3, REQ-ACK-003: whether an "ack" or "ack bits" sequence from the peer may be used. False when nothing has been
   sent, for a sequence not yet sent, or one more than 16384 older than the last sent. When true and acked is not
   NULL, *acked is the extended sequence number. */
bool kpnp_tx_ack_usable(const kpnp_tx_state *t, kpnp_seq16 ack, kpnp_seq *acked);

#endif /* KPNP_SEQ_H */
