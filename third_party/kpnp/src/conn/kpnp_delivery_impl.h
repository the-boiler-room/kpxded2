/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The delivery object's struct, shared by the files that implement conn/kpnp_delivery.h: kpnp_delivery.c (create,
   end, the gathering of counts), kpnp_delivery_rx.c (the receive path), kpnp_delivery_tx.c (the send path) and
   kpnp_delivery_policy.c (what the sender chooses). Nothing outside those files includes it. The object lives in
   one block of the connection's arena: the component records below are placed after it by kpnp_delivery_create. */

#ifndef KPNP_DELIVERY_IMPL_H
#define KPNP_DELIVERY_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conn/kpnp_delivery.h"
#include "sm/kpnp_ackwin.h"
#include "sm/kpnp_pacing.h"
#include "sm/kpnp_streams.h"

/* Datagrams delivery sends: the three CLOSE copies of 5.6 (REQ-CLOSE-006). */
#define KPNP_DELIVERY_CLOSE_COPIES 3u
/* The text a CLOSE or a diagnostic keeps (4 KiB is a message's most, 6.1; the text is cut to what is kept). */
#define KPNP_DELIVERY_TEXT_MAX 256u
/* Diagnostic events queued at once; when full, non-ending codes are counted and not queued while ending codes evict the oldest. */
#define KPNP_DELIVERY_DIAG_QUEUE 8u

/* Compiling with -DKPNP_STATS_OFF drops delivery's own hot-path counter writes (used for cost checks). */
#ifdef KPNP_STATS_OFF
#define KPNP_COUNT(stmt) ((void)0)
#else
#define KPNP_COUNT(stmt) do { stmt; } while (0)
#endif

/* The most STREAM messages that can each make a stream message whole in a datagram within the mtu rule of 5.5: the
   least such STREAM message is five bytes (type, length, stream, offset and one byte). */
#define KPNP_DELIVERY_STEPS ((KPNP_MTU_MAX - KPNP_HEADER_MIN) / 5u)

/* A STREAM message of the datagram being handed up that made count messages of stream whole: they are read where it
   stands, at byte at (6.4), and came in the datagram seq. */
typedef struct kpnp_delivery_step {
	size_t at;
	uint32_t stream;
	uint64_t count;
	kpnp_seq seq;
} kpnp_delivery_step;

typedef enum kpnp_delivery_state {
	KPNP_DSTATE_OPEN,    /* datagrams flow */
	KPNP_DSTATE_CLOSING, /* the CLOSE copies are being sent; nothing else is */
	KPNP_DSTATE_ENDED    /* nothing more is sent or received */
} kpnp_delivery_state;

/* What delivery itself counts (the components keep their own); gathered into kpnp_conn_stats. */
typedef struct kpnp_delivery_counts {
	uint64_t datagrams_sent;
	uint64_t datagrams_received;
	uint64_t datagrams_discarded;
	uint64_t bytes_sent;
	uint64_t bytes_received;
	uint64_t direct_dropped;
	uint64_t direct_to_stream;
	uint64_t parts_replaced;       /* direct messages of a group that gave way to a newer group's (also dropped);
	                                  read by the session, so counted under KPNP_STATS_OFF too */
	uint64_t diagnostics;
	kpnp_dur_us window_stalled;
} kpnp_delivery_counts;

struct kpnp_delivery {
	kpnp_delivery_config cfg;
	kpnp_delivery_limits peer;     /* the pre-HELLO values of 4.5 until kpnp_delivery_peer_hello */
	uint32_t peer_known;           /* 1 once the peer's HELLO has been given */
	kpnp_delivery_state state;
	kpnp_time_us opened;           /* the time of the first call */
	kpnp_time_us now;              /* the latest time given */
	kpnp_ackwin *ack;
	kpnp_pacing *pacing;
	kpnp_stream_tx *tx[2];         /* the streams this side sends: 0, and 1 on a server */
	kpnp_stream_rx *rx[2];         /* the streams this side receives */
	kpnp_delivery_end_info end;    /* meaningful once state is not OPEN */
	uint8_t end_text[KPNP_DELIVERY_TEXT_MAX];
	kpnp_delivery_counts counts;
	uint64_t *diag_counts;         /* kpnp_diag_count() + 1 entries: how often each code was found */
	kpnp_time_us *diag_last;       /* the time each code last became an event; same length */
	kpnp_delivery_diag diag_queue[KPNP_DELIVERY_DIAG_QUEUE];
	uint8_t diag_text[KPNP_DELIVERY_DIAG_QUEUE][KPNP_DELIVERY_TEXT_MAX];
	size_t diag_head;
	size_t diag_count;

	/* ---- storage placed at create (kpnp_delivery.c) for the send path ---- */
	uint8_t *direct_buf;           /* direct_queue bytes of direct messages waiting for a datagram */
	size_t direct_cap;

	/* ---- the receive path (kpnp_delivery_rx.c) ---- */
	kpnp_span rx_datagram;         /* the datagram received last; its direct messages are handed up from here, and
	                                  the stream messages of those before it that wait come first */
	size_t rx_pos;                 /* how far kpnp_delivery_next has read in it */
	size_t rx_limit;               /* where the reading of it stopped: a fault, a CLOSE or its end */
	size_t rx_direct;              /* its direct messages for the session not yet taken */
	kpnp_delivery_step rx_steps[KPNP_DELIVERY_STEPS]; /* where its STREAM messages made stream messages whole */
	size_t rx_steps_n;
	size_t rx_step;                /* the next step to hand up */
	uint32_t rx_run_stream;        /* the stream of the run being handed up */
	uint64_t rx_run_left;          /* its messages not yet taken */
	kpnp_seq rx_run_seq;           /* the datagram they came in */
	uint64_t rx_extra[2];          /* messages of each stream made whole after rx_steps was full */
	uint64_t rx_received;          /* received datagrams: drives ack header and wake even under KPNP_STATS_OFF */
	uint32_t rx_was_newest;        /* 1 when the last received datagram had a strictly newer sequence (5.2, 5.3) */
	kpnp_seq rx_seq;               /* the extended sequence of the datagram received last (kpnp_delivery_msg.seq) */
	uint32_t rx_peer_close;        /* 1 when the peer's CLOSE ended the connection: a protocol error the session
	                                  finds in a message before it, which the endpoint hands up after, still wins
	                                  (REQ-CLOSE-016) */

	/* ---- the send path (kpnp_delivery_tx.c, kpnp_delivery_policy.c) ---- */
	uint32_t tx_close_left;        /* CLOSE copies still to send */
	uint32_t tx_grease_sent;       /* the reserved type has been sent */
	uint32_t tx_hello_done;        /* the datagram with the HELLO's last byte was sent: own ack_delay is in force */
	uint64_t tx_hello_end;         /* where the first message of stream 0 (the HELLO) ends; zero until one is queued */
	uint64_t tx_queued[2];         /* bytes queued on each stream this side sends, from offset 0 */
	kpnp_time_us tx_close_first;   /* when the first CLOSE copy left */
	size_t direct_used;            /* bytes of direct_buf taken by waiting direct messages */
	uint32_t tx_quiet;             /* the latest poll found nothing to send; wake is then worked out from the timers */
	uint64_t tx_quiet_received;    /* datagrams received when it did: a later one may have made something ready */
	kpnp_time_us tx_quiet_at;      /* the time of that poll: the timers it already dealt with are not wakes */
	uint32_t tx_blocked;           /* the latest poll was held by the rate; tx_rate_at is when it may go on */
	kpnp_time_us tx_rate_at;
	uint32_t tx_direct_first;      /* the oldest direct message did not fit beside stream 0: it goes first next */
	uint32_t tx_stalled;           /* stream bytes wait for room in the history or the send window */
	kpnp_time_us tx_stalled_since;
};

/* 6.3, 6.5, REQ-UNKNOWN-006 (the sender's choice, 5.5): the reserved type this connection sends when grease is
   on: an even type of 48 to 62, 48 + 2 * (conn mod 8). */
kpnp_msg_type kpnp_delivery_grease_type(kpnp_conn_id conn);

/* The datagram being composed by kpnp_delivery_compose: the bytes from base, of which pos are taken and at most
   limit may be (the mtu, or less when the rate allows less). */
typedef struct kpnp_delivery_build {
	uint8_t *base;
	size_t pos;
	size_t limit;
	kpnp_ack_range ranges[KPNP_ACKWIN_RANGES]; /* the stream bytes it carries, for the acknowledgement window */
	size_t ranges_n;
	kpnp_dur_us period;            /* the longest back-off among those ranges (5.4) */
	uint32_t streams_ok;           /* stream bytes may go: the history has room for one more datagram */
	size_t messages;               /* the messages written */
} kpnp_delivery_build;

/* 6.4, 4.5, REQ-HELLO-013: the absolute offset at or beyond which no byte of stream s may go: 4096 before the
   peer's HELLO, whatever U is, and U + W after it. */
kpnp_stream_off kpnp_delivery_send_limit(const kpnp_delivery *d, kpnp_stream_id s);

/* 5.5, the sender's policy: fills b with what goes first (the fill order of kpnp_delivery_poll). */
void kpnp_delivery_compose(kpnp_delivery *d, kpnp_delivery_build *b);

/* 5.6, the sender's policy: the keep-alive's content, one PAD; false when it does not fit. */
bool kpnp_delivery_put_pad(kpnp_delivery_build *b);

/* 5.5: the largest body of type t a datagram of the peer's mtu holds beside the 14-byte header. */
size_t kpnp_delivery_body_max(const kpnp_delivery *d, kpnp_msg_type t);

/* 5.5, 8.4: queues a direct message of group (0 for none; KPNP_E_BUFFER when the queue has no room, after the
   waiting messages of lower non-zero groups have given way to a non-zero group), drops those whose time passed at
   now (counted), and gives the time after which the earliest waiting one is dropped (kpnp_time_never() for none). */
kpnp_result kpnp_delivery_direct_put(kpnp_delivery *d, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires,
	kpnp_snap_num group);
void kpnp_delivery_direct_expire(kpnp_delivery *d, kpnp_time_us now);
kpnp_time_us kpnp_delivery_direct_wake(const kpnp_delivery *d);
/* The bytes the waiting direct messages take in a datagram. */
size_t kpnp_delivery_direct_bytes(const kpnp_delivery *d);

/* 5.3, 5.4: hands what an acknowledgement report found to the streams that sent the bytes (the receive path). */
void kpnp_delivery_route_report(kpnp_delivery *d, const kpnp_ack_report *rep);

/* 5.6, REQ-CLOSE-006: the connection starts closing at d->now: the CLOSE copies go next, and the end reads cause,
   reason r, diag (0 for none) and text, which the caller has kept to KPNP_CLOSE_TEXT_MAX bytes. For this side's
   close and for a protocol error, whether delivery found it or the session did. */
void kpnp_delivery_begin_close(kpnp_delivery *d, kpnp_delivery_cause cause, kpnp_close_reason r, uint32_t diag,
	kpnp_span text);

/* Records a diagnostic found (kpnp/diag.h): counts its code and total, and queues an event when eligible
   (respecting the per-code rate limit and queue eviction for ending codes). type is the message it concerns, or NULL. */
void kpnp_delivery_note_diag(kpnp_delivery *d, uint32_t diag, kpnp_result code, const kpnp_msg_type *type);

#endif /* KPNP_DELIVERY_IMPL_H */
