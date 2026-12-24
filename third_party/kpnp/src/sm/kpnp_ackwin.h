/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The acknowledgement window of Sections 5.3 and 5.4: what a side keeps to acknowledge the datagrams it received,
   to learn from the acknowledgements it receives which datagrams arrived, to estimate the round trip, and to
   decide that a datagram with stream bytes is lost. It builds on the receive window and the send numbering of
   base/kpnp_seq.h. It knows nothing of the streams: it records, for each datagram sent, the stream ranges the
   datagram carried as plain data, and reports ranges newly acknowledged or lost; the caller routes them. Level 2.

   It owns the numbering of the datagrams this side sends: kpnp_ackwin_next_seq gives the number to write in the
   header, and kpnp_ackwin_sent takes it. Time never goes backwards: kpnp_ackwin_sent, kpnp_ackwin_on_ack and
   kpnp_ackwin_on_time refuse an earlier now than the latest with KPNP_E_INVALID and change nothing, as delivery
   does; kpnp_ackwin_record and kpnp_ackwin_ack_fields, which cannot fail, take the latest time instead. */

#ifndef KPNP_ACKWIN_H
#define KPNP_ACKWIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/kpnp_range.h" /* kpnp_ack_range: the stream bytes a datagram carried */
#include "base/kpnp_seq.h"
#include "kpnp/codec/header.h"
#include "kpnp/types.h"

#define KPNP_ACKWIN_RANGES 4 /* stream ranges recorded per sent datagram */
#define KPNP_ACKWIN_TIMES 64 /* send times kept for RTT samples, any datagram (5.3) */
/* The ranges one call of kpnp_ackwin_on_ack or kpnp_ackwin_on_time reports at most, each way. */
#define KPNP_ACKWIN_REPORT (KPNP_ACKWIN_RANGES * 8)

/* A range lost, with the period its resend gets (5.4, REQ-LOSS-001): after a loss by time, the doubled period;
   after a loss by the count rule, which does not double, the back-off the datagram was sent with, since a doubling
   ends for the bytes only when they are acknowledged (zero when it was sent with P of the moment: the resend then
   takes P of its own moment). The caller keeps it with the bytes and hands it to kpnp_ackwin_sent when it sends
   them again. */
typedef struct kpnp_ack_lost {
	kpnp_ack_range range;
	kpnp_dur_us backoff;
} kpnp_ack_lost;

/* What kpnp_ackwin_on_ack and kpnp_ackwin_on_time found: acked and lost hold the first acked_n and lost_n ranges
   found, in the order their datagrams were sent; more is set when there are more of either, and the caller calls
   again with the same arguments before it hands the window anything else (a datagram acknowledged but not yet
   reported could otherwise be found lost by the count rule). The two flags are for the caller's diagnostics and
   are set by kpnp_ackwin_on_ack only: ack_ignored when the "ack" field was refused (REQ-ACK-003; set again by
   each repeated call), rtt_no_sample when a usable "ack" named a datagram for the first time and gave no sample
   of the round trip (5.3: an "ack delay" of 255, one longer than the time since sending, or a datagram older than
   the send times kept, newer than any usable "ack" before; first call only). */
typedef struct kpnp_ack_report {
	kpnp_ack_range acked[KPNP_ACKWIN_REPORT];
	kpnp_ack_lost lost[KPNP_ACKWIN_REPORT];
	size_t acked_n;
	size_t lost_n;
	bool more;
	bool ack_ignored;
	bool rtt_no_sample;
} kpnp_ack_report;

typedef struct kpnp_ackwin_config {
	size_t history; /* sent datagrams with stream bytes tracked at once (the sender's policy; default 256) */
} kpnp_ackwin_config;

/* Kept here and gathered by delivery into the connection's statistics (kpnp/diag.h). The rtt members mean
   something only when rtt_samples is above zero. */
typedef struct kpnp_ackwin_counts {
	uint64_t discarded_duplicate; /* datagrams passed to record whose sequence was received before */
	uint64_t discarded_too_old;   /* ... more than 32 older than the highest */
	uint64_t acks_ignored;        /* "ack" fields refused by REQ-ACK-003 (a datagram without them is not) */
	uint64_t lost_by_count;       /* datagrams with stream bytes lost by 5.4's first rule */
	uint64_t lost_by_time;        /* ... by its second rule */
	uint64_t rtt_samples;
	kpnp_dur_us rtt_latest;
	kpnp_dur_us rtt_min;
	kpnp_dur_us rtt_max;
	kpnp_dur_us rtt_smoothed;       /* 5.4's smoothed value */
	kpnp_dur_us rtt_sum;            /* of every sample, saturating */
	kpnp_dur_us peer_ack_delay_max; /* the greatest "ack delay" of a usable acknowledgement; 255 ms for 255 */
	uint64_t reorder_max;           /* the greatest distance below the highest of a sequence received */
} kpnp_ackwin_counts;

typedef struct kpnp_ackwin kpnp_ackwin; /* lives in the connection's arena */

/* The alignment of the block given to kpnp_ackwin_init (the struct is opaque, so the caller cannot take its
   _Alignof; max_align_t is not in MSVC's C headers). */
#define KPNP_ACKWIN_ALIGN 16u

/* The bytes an ackwin of this configuration takes; SIZE_MAX when they pass what a size_t holds. */
size_t kpnp_ackwin_size(const kpnp_ackwin_config *cfg);

/* The own ack_delay starts at the default, 25 ms (5.3: until a side has sent its HELLO). KPNP_E_INVALID for NULL. */
kpnp_result kpnp_ackwin_init(kpnp_ackwin *w, const kpnp_ackwin_config *cfg, kpnp_time_us now);

/* 5.3: the side's own HELLO has been sent (the first sending of the datagram that carries its last byte); from
   now on owed acknowledgements use d, the ack_delay it declared. */
void kpnp_ackwin_own_ack_delay(kpnp_ackwin *w, kpnp_dur_us d);

/* 5.3, 5.4: the peer's ack_delay, from its HELLO; 25 ms before. */
void kpnp_ackwin_peer_ack_delay(kpnp_ackwin *w, kpnp_dur_us d);

/* ---- the receive side ---- */

/* 5.3, REQ-ACK-002: whether a datagram of this sequence is accepted; it does not change state. */
kpnp_rx_class kpnp_ackwin_classify(const kpnp_ackwin *w, kpnp_seq16 s);

/* 5.3: the extended number of sequence s as the receive window counts it (kpnp_rx_extend), asked before the
   datagram is recorded; it does not change state. */
kpnp_seq kpnp_ackwin_extend(const kpnp_ackwin *w, kpnp_seq16 s);

/* 5.3, REQ-ACK-007: a datagram accepted whole (5.1, 6.2) is recorded at now. asks_ack: the datagram holds a STREAM
   message. A sequence that classify calls DUPLICATE or TOO_OLD changes nothing but the count of that discard, so
   delivery calls it twice in its receive order: for a datagram that classify discards (its discard counts), and
   for one received whole after the framing check. Never for a datagram discarded for its header, its identifier
   or its framing: that would record a sequence the RFC says has no effect. */
void kpnp_ackwin_record(kpnp_ackwin *w, kpnp_seq16 s, bool asks_ack, kpnp_time_us now);

/* 5.3, REQ-ACK-005: the time by which an owed acknowledgement must be sent; kpnp_time_never() when none is owed.
   It becomes due at once on the sixteenth datagram received after the one that asked (the 15th after does not
   make it due): the time is then that datagram's arrival. */
kpnp_time_us kpnp_ackwin_ack_due(const kpnp_ackwin *w);

/* 5.3, REQ-ACK-001: the acknowledgement fields for a datagram sent at now (the flag only once a datagram was
   received); ack_delay_ms in whole milliseconds, rounded down, 255 for 255 or more. Clears what is owed, so the
   caller fills a header with it only for a datagram it sends. */
void kpnp_ackwin_ack_fields(kpnp_ackwin *w, kpnp_time_us now, kpnp_header *h);

/* ---- the send side ---- */

/* 5.1: the number of the next datagram to send, the one kpnp_ackwin_sent takes; zero for NULL. Its low 16 bits are
   the header's sequence, and it is also the count of datagrams sent. */
kpnp_seq kpnp_ackwin_next_seq(const kpnp_ackwin *w);

/* Whether the history has no room for one more datagram with stream bytes, so kpnp_ackwin_sent would refuse one
   with KPNP_E_LIMIT: the caller then fills the datagram without stream bytes. True for NULL. */
bool kpnp_ackwin_history_full(const kpnp_ackwin *w);

/* 5.1, 5.3, 5.4: a datagram numbered seq leaves at now carrying n ranges (0 for one without stream bytes, which
   is still counted for the three-higher rule, the 16384 rule and the ring of send times). period: the loss period
   of this datagram, zero for the period of the moment; the caller passes the longest back-off of the ranges it
   resends. The period is fixed when the datagram is sent (5.4 leaves it to the sender). seq must be
   kpnp_ackwin_next_seq; any other is KPNP_E_INVALID. KPNP_E_CLOSED: kpnp_ackwin_lost is already true, so the
   connection is lost and nothing more is sent (REQ-ACK-004). KPNP_E_LIMIT: the history is full and n > 0: the
   caller sends no stream bytes in this datagram. */
kpnp_result kpnp_ackwin_sent(kpnp_ackwin *w, kpnp_seq seq, kpnp_time_us now, const kpnp_ack_range *r, size_t n,
	kpnp_dur_us period);

/* 5.3, REQ-ACK-004: whether this side has sent 16384 datagrams since the newest one that was acknowledged, or
   16384 in all while none is: the connection is then lost. It becomes true when the 16384th is sent, so the caller
   asks after each datagram and gives the connection up once that datagram has gone. False for NULL. */
bool kpnp_ackwin_lost(const kpnp_ackwin *w);

/* 5.3, 5.4: the peer's acknowledgement fields of a received datagram, at now. Fills up to KPNP_ACKWIN_REPORT
   ranges newly acknowledged and as many newly lost by the count rule (5.4, first rule); takes an RTT sample when
   the "ack" first names a datagram still in the ring of send times. Each sequence the fields name is judged on its
   own (REQ-ACK-003): one not sent, or more than 16384 older than the last sent, is ignored, and an "ack" field so
   refused is counted, while a bit of "ack bits" that names a sequence that was sent still acknowledges it. Never
   closes. */
kpnp_result kpnp_ackwin_on_ack(kpnp_ackwin *w, const kpnp_header *h, kpnp_time_us now, kpnp_ack_report *rep);

/* 5.4, second rule: the ranges whose period ran out by now, with the doubled period their resend carries. */
kpnp_result kpnp_ackwin_on_time(kpnp_ackwin *w, kpnp_time_us now, kpnp_ack_report *rep);

/* The earliest loss timer or acknowledgement due; kpnp_time_never() when there is none. */
kpnp_time_us kpnp_ackwin_wake(const kpnp_ackwin *w);

/* 5.4: the larger of the latest and the smoothed round trip, or 250 ms before the first sample. */
kpnp_dur_us kpnp_ackwin_rtt(const kpnp_ackwin *w);

const kpnp_ackwin_counts *kpnp_ackwin_counts_of(const kpnp_ackwin *w);

#endif /* KPNP_ACKWIN_H */
