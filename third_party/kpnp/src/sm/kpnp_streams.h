/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The two reliable byte streams of Sections 6.1 and 6.4: per stream a side sends, the send buffer from U with its
   segments unsent, in flight or lost; per stream a side receives, the reassembly buffer, a bitmap of the bytes
   held, and the messages below D not yet handed up. It knows nothing of the acknowledgement window: the ranges it
   gives and takes are plain data (base/kpnp_range.h). Level 2.

   D is the count of contiguous bytes from offset 0 that the receiver has received (Section 2, "delivered"). Those
   bytes leave the window buffer for the message buffer at once, whole message or not: a message not yet whole lies
   below D. The window bound D + W therefore never waits for the session or for a message to complete. */

#ifndef KPNP_STREAMS_H
#define KPNP_STREAMS_H

#include <stddef.h>
#include <stdint.h>

#include "base/kpnp_bytes.h"
#include "base/kpnp_range.h" /* kpnp_ack_range: the data both components pass through the caller */
#include "kpnp/codec/frame.h"
#include "kpnp/types.h"

typedef struct kpnp_stream_tx kpnp_stream_tx; /* one stream this side sends; lives in the connection's arena */
typedef struct kpnp_stream_rx kpnp_stream_rx; /* one stream this side receives; lives in the connection's arena */

/* Kept here and gathered by delivery into the connection's statistics (kpnp/diag.h). Bytes; held_max is the
   most bytes held beyond D at once. */
typedef struct kpnp_stream_counts {
	uint64_t sent;
	uint64_t resent;
	uint64_t delivered;
	uint64_t held_max;
} kpnp_stream_counts;

/* ---- the stream this side sends ---- */

/* The fewest segments a sender takes: a full table folds its last two into one to cut a lost segment. */
#define KPNP_STREAM_TX_SEGMENTS_MIN 2u

/* The bytes a sender of these dimensions takes; SIZE_MAX when they pass what a size_t holds.

   segments is the size of the table of ranges given out and not yet resolved. Each range fill gives out takes an
   entry until kpnp_stream_tx_acked or kpnp_stream_tx_lost resolves it, and cutting a lost segment for a smaller
   datagram takes one more, so delivery gives the most ranges of one stream its history holds in flight (several a
   datagram) plus 2. A smaller table loses no byte, but holds new bytes back early and sends more again: when it is
   full, fill sends no new bytes until a range is resolved, and folds the newest segments into one lost segment rather than leave a lost one unsent. Every range
   fill gives out must be resolved in the end (acknowledged or lost); a range forgotten keeps its entry, and a
   table full of forgotten ranges sends nothing new. */
size_t kpnp_stream_tx_size(size_t queue_bytes, size_t segments);

/* KPNP_E_INVALID for NULL, an empty queue or fewer than KPNP_STREAM_TX_SEGMENTS_MIN segments. */
kpnp_result kpnp_stream_tx_init(kpnp_stream_tx *s, kpnp_stream_id id, size_t queue_bytes, size_t segments);

/* 6.1, 6.2: queues one whole message (type, length, body). KPNP_E_LIMIT when the body is longer than
   peer_max_message (REQ-FRAME-003): the peer's max_message once its HELLO is read, and KPNP_PRE_HELLO_MESSAGE_BODY
   before it (4.5), which delivery passes; KPNP_E_BUFFER when the queue has no room for it whole (nothing is queued); for
   stream 1 also KPNP_E_BUFFER when the message would take an offset at or beyond limit (REQ-STREAM-007: offsets
   only as the window allows). */
kpnp_result kpnp_stream_tx_message(kpnp_stream_tx *s, kpnp_msg_type t, kpnp_span body, uint64_t peer_max_message,
	kpnp_stream_off limit);

/* 6.4: the next range to send in a datagram, lost bytes first (REQ-STREAM-002), never a byte at or beyond limit;
   writes the STREAM message with kpnp_stream_put; *r is the range for the acknowledgement window and *backoff the
   period of the lost segment sent again (zero for new bytes). limit is an absolute offset that delivery computes:
   U + W with the peer's window once its HELLO is read, and 4096 before it, whatever U is (4.5, REQ-HELLO-013;
   REQ-STREAM-003). KPNP_EMPTY when nothing may go. */
kpnp_result kpnp_stream_tx_fill(kpnp_stream_tx *s, kpnp_stream_off limit, kpnp_writer *w, kpnp_ack_range *r,
	kpnp_dur_us *backoff);

/* 6.4: the bytes of r were acknowledged; the back-off ends for them (5.4). */
void kpnp_stream_tx_acked(kpnp_stream_tx *s, const kpnp_ack_range *r);

/* 6.4: the bytes of r were lost; they are sent again with the period backoff (5.4). */
void kpnp_stream_tx_lost(kpnp_stream_tx *s, const kpnp_ack_range *r, kpnp_dur_us backoff);

/* U: the first byte not acknowledged, for the baselines of Section 8.5. */
kpnp_stream_off kpnp_stream_tx_unacked(const kpnp_stream_tx *s);

/* The bytes of whole messages (type, length and body, as kpnp_stream_tx_message counts them) the queue can still
   take: its size less the bytes held from U on. A stream 1 message is further bounded by the window's limit. Zero
   for NULL. */
size_t kpnp_stream_tx_room(const kpnp_stream_tx *s);

/* The bytes of whole messages the queue takes now, limit being the end of the window: the rule kpnp_stream_tx_message
   applies, so that a message of that many bytes (and not one more) is taken. The window counts on stream 1 only: for
   stream 0 limit is not read, and the figure is kpnp_stream_tx_room's but for the offset bound of 2^64 - 1. Zero for
   NULL. */
size_t kpnp_stream_tx_room_under(const kpnp_stream_tx *s, kpnp_stream_off limit);

/* ---- the stream this side receives ---- */

/* The bytes a receiver of this window and message limit takes; SIZE_MAX when they pass what a size_t holds. They
   are a ring of W + KPNP_MTU_MAX bytes with a bitmap of a bit a byte, and a message buffer of max_message plus the
   type and length: about 1.125 W + max_message + 1600 bytes and the record.

   window and max_message are this side's own, the values it states in its HELLO (4.5), never the peer's: what a
   receiver holds is bounded by them (6.4), and the peer cannot make it hold more. Allocating by them is therefore
   the caller's own choice. A server receives one stream from each client (the client's stream 0), so it takes this
   size once per client; a client receives two (stream 0 and the server's stream 1). With the defaults of 4.5
   (window and max_message 65536) that is about 140 KiB a stream; the least 4.5 allows (4096 each) about 10 KiB;
   the most (4294967295 each) about 8.5 GiB, which is what such a window asks for. A server operator sets the
   window for the throughput wanted per client (the rate times the round trip is enough) and max_message for the
   longest message the game sends, and the connection arena's budget refuses at create what it cannot hold. */
size_t kpnp_stream_rx_size(uint64_t window, uint64_t max_message);

/* KPNP_E_INVALID for NULL. */
kpnp_result kpnp_stream_rx_init(kpnp_stream_rx *s, kpnp_stream_id id, uint64_t window, uint64_t max_message);

/* 6.4: a STREAM message's bytes. KPNP_E_PROTOCOL for a byte at D + W or beyond (REQ-STREAM-008, -009) or an end
   past 2^64 - 1 (REQ-STREAM-013), with the KPNP_DIAG_* code in *diag; bytes already held, or below D, have no
   effect (REQ-STREAM-004); a message with no byte is accepted at any offset (REQ-STREAM-015). Contiguous bytes from D
   move to the message buffer at once and advance D, so a second STREAM message of the same datagram sees D as the
   first left it (REQ-STREAM-014).

   The caller's part: after the STREAM messages of each datagram, it calls kpnp_stream_rx_next until KPNP_EMPTY, or
   gives the next datagram only when its stream bytes are within kpnp_stream_rx_spare (delivery: it carries such a
   datagram beside the messages waiting, kpnp_delivery_can_carry). Then the bytes of one datagram, in as many STREAM
   messages as it holds, are never refused below D + W (REQ-STREAM-004, -006). KPNP_E_BUFFER, nothing taken and D
   unchanged, only when the caller broke that: a fault of the caller, never of the peer. */
kpnp_result kpnp_stream_rx_bytes(kpnp_stream_rx *s, kpnp_stream_off off, kpnp_span data, uint32_t *diag);

/* 6.1, 6.2, 6.4: looks at the next message that this function has not passed, without taking it, so that a caller
   can judge every message one datagram makes whole before it hands any up (5.6: a fault ends the reading of its
   datagram). KPNP_OK: the message is whole; *t is its type, and the next call looks at the one after it. KPNP_EMPTY:
   it is not whole yet. KPNP_E_PROTOCOL: what kpnp_stream_rx_next will return for it, with the code in *diag, found
   as soon as its type and length are delivered; it stays, and later calls return it again. The messages are passed
   in the order kpnp_stream_rx_next hands them up; the caller takes only messages this has passed. */
kpnp_result kpnp_stream_rx_scan(kpnp_stream_rx *s, kpnp_msg_type *t, uint32_t *diag);

/* 6.1, 6.2: the next whole message in the message buffer. KPNP_EMPTY while none is whole; KPNP_E_PROTOCOL for a
   length over max_message as soon as it is read (REQ-FRAME-004) or a malformed type or length (REQ-INT-005), with
   the KPNP_DIAG_* code in *diag. The view's body is valid until the next call on s. */
kpnp_result kpnp_stream_rx_next(kpnp_stream_rx *s, kpnp_msg_view *m, uint32_t *diag);

/* 6.4: the stream bytes one more datagram may bring, in as many STREAM messages as it holds, while whole messages
   wait untaken, so that none is refused for room (KPNP_E_BUFFER): the message buffer and one datagram's bytes
   (KPNP_MTU_MAX), less the bytes delivered and not taken and those held beyond D. A caller that takes every message
   before the next datagram needs no such test; 0 for NULL. */
uint64_t kpnp_stream_rx_spare(const kpnp_stream_rx *s);

/* D, as the top of this header defines it. */
kpnp_stream_off kpnp_stream_rx_delivered(const kpnp_stream_rx *s);

const kpnp_stream_counts *kpnp_stream_tx_counts(const kpnp_stream_tx *s);
const kpnp_stream_counts *kpnp_stream_rx_counts(const kpnp_stream_rx *s);

#endif /* KPNP_STREAMS_H */
