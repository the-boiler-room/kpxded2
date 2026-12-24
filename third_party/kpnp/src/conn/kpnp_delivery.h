/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One connection's datagrams and streams (Sections 5.1 to 5.6 and 6.1 to 6.5): the object that turns the datagrams
   that arrive into messages and the messages to send into datagrams. It joins the acknowledgement window, the two
   reliable streams and the pacing of size and rate (sm/), and reads and writes the header and the framing with
   the codecs. It opens no socket and reads no clock: the caller gives each datagram that arrived and the time, and
   takes the datagrams to send. It has no public API of its own; the session and the endpoints compose it.
   "Delivered" is used as Section 2 defines it, for stream bytes only. Level 3.

   Time never goes backwards for one object: a call with an earlier now than the latest is KPNP_E_INVALID and
   changes nothing. A fault the peer caused and delivery finds (a stream rule of 6.4, a message from the wrong side
   or in the wrong place, an odd unknown type, a message past max_message, a malformed stream message) closes the
   connection with reason 1 (REQ-TERM-001), returns KPNP_E_PROTOCOL and records the diagnostic code. The object's
   struct is in conn/kpnp_delivery_impl.h. */

#ifndef KPNP_DELIVERY_H
#define KPNP_DELIVERY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/arena.h"
#include "kpnp/diag.h"
#include "kpnp/registry.h"
#include "kpnp/types.h"
#include "sm/kpnp_pacing.h"

/* What a side declares in its HELLO, or learns from the peer's, as delivery uses it (4.5, 4.6). The endpoint
   converts its kpnp_limits (kpnp/kpnp.h, which this level cannot include). */
typedef struct kpnp_delivery_limits {
	uint32_t mtu;
	kpnp_rate rate;
	uint64_t window;
	uint64_t max_message;
	kpnp_dur_us ack_delay;
} kpnp_delivery_limits;

typedef struct kpnp_delivery_config {
	kpnp_reg_from side;                 /* KPNP_FROM_CLIENT or KPNP_FROM_SERVER: this side */
	kpnp_conn_id conn;
	kpnp_delivery_limits own;           /* what this side declares in its HELLO */
	size_t send_queue[2];               /* bytes queued per stream this side sends (the sender's policy) */
	size_t direct_queue;                /* bytes of direct messages waiting for a datagram (the sender's policy) */
	size_t history;                     /* the acknowledgement window's history */
	kpnp_pacing_config pacing;
	uint32_t grease;                    /* 1: send one reserved type 48 to 62 after the HELLO (6.3, REQ-UNKNOWN-006) */
} kpnp_delivery_config;

/* How a connection ended: the values of kpnp.h's KPNP_CAUSE_PEER, _CALLER, _PROTOCOL and _TIMEOUT. */
typedef enum kpnp_delivery_cause {
	KPNP_DCAUSE_PEER = 1,     /* a CLOSE was received */
	KPNP_DCAUSE_CALLER = 2,   /* this side closed (kpnp_delivery_close) */
	KPNP_DCAUSE_PROTOCOL = 3, /* this side found a protocol error: reason 1 */
	KPNP_DCAUSE_TIMEOUT = 4   /* given up with no CLOSE: 16384 datagrams (5.3) or silence (5.6) */
} kpnp_delivery_cause;

/* kpnp_delivery_end: how the connection ended. text points into the object and is valid until the next non-const
   call on it; diag is the KPNP_DIAG_* code of a protocol error or a giving up, else 0. */
typedef struct kpnp_delivery_end_info {
	kpnp_delivery_cause cause;
	kpnp_close_reason reason; /* zero for a giving up, which sent no CLOSE */
	kpnp_span text;
	uint32_t diag;
	kpnp_time_us when;
} kpnp_delivery_end_info;

/* One message for the session (6.5): its type, its place, the stream for S0 and S1 (zero for D), its body, and
   the sequence of the datagram it came in (5.3): for a stream message, the datagram whose STREAM message made it
   whole. seq is the header's 16 bits extended past the wrap as the receive window counts them: the first datagram
   received is numbered in the second wrap (65536 plus its 16 bits), and of two datagrams received the newer has the
   greater number. Messages of one datagram share it; their order is the order kpnp_delivery_next gives them. */
typedef struct kpnp_delivery_msg {
	kpnp_msg_type type;
	kpnp_reg_place place;
	kpnp_stream_id stream;
	kpnp_span body;
	kpnp_seq seq;
} kpnp_delivery_msg;

/* A diagnostic found (kpnp/diag.h), for the endpoint's event: diag is a KPNP_DIAG_* code, code the result behind
   it, msg_type the message's type when has_msg_type is 1. text is a line for a person, valid until the next
   non-const call on the object. */
typedef struct kpnp_delivery_diag {
	uint32_t diag;
	kpnp_result code;
	kpnp_msg_type msg_type;
	uint32_t has_msg_type;
	kpnp_span text;
	kpnp_time_us when;
} kpnp_delivery_diag;

typedef struct kpnp_delivery kpnp_delivery;

/* The bytes one object takes: itself, the acknowledgement window, both streams each way, the pacing record, the
   direct queue and the per-code diagnostic arrays; SIZE_MAX when they pass what a size_t holds. */
size_t kpnp_delivery_size(const kpnp_delivery_config *cfg);

/* Creates the object in one block of the arena, sized by kpnp_delivery_size (the connection's arena); nothing
   allocates afterwards. KPNP_E_NOMEM when the block passes the arena's budget; KPNP_E_INVALID for NULL. */
kpnp_result kpnp_delivery_create(kpnp_arena *a, const kpnp_delivery_config *cfg, kpnp_time_us now,
	kpnp_delivery **out);

/* ---- the receive path ---- */

/* 5.1, 5.3, 6.2: a datagram that arrived, at now. KPNP_OK: received and read whole; its messages wait for
   kpnp_delivery_next, and a CLOSE in it has taken effect (kpnp_delivery_end). KPNP_DISCARDED: no effect (the checks
   of 5.1, 5.3 and 6.2, in that order). KPNP_E_PROTOCOL: received, and a fault of the peer found in a message of it,
   direct or of a stream it delivered: closed with reason 1; the messages read before the fault are still handed up
   and none after it (5.6). KPNP_E_CLOSED: the connection has ended or is closing; the datagram is discarded
   (REQ-CLOSE-008). KPNP_E_STATE: messages of the datagrams received before are still to be taken and dg cannot be
   carried beside them (kpnp_delivery_can_carry); nothing changes. The caller takes every message with
   kpnp_delivery_next, to KPNP_EMPTY, before it gives the next datagram, unless that datagram can be carried, and
   keeps the bytes of dg valid until every direct message of dg is taken: they are handed up from them, and once
   none is left untaken the bytes are not read again. A datagram carried keeps the waiting messages first: they are
   handed up before any of its own. */
kpnp_result kpnp_delivery_datagram(kpnp_delivery *d, kpnp_span dg, kpnp_time_us now);

/* 6.4, 5.1: whether dg can be given to kpnp_delivery_datagram while messages of the datagrams received before wait
   to be taken, so that a receiver whose session is slow to take them still accepts the stream bytes that follow
   instead of discarding their datagrams: the connection is open; none of the waiting messages is a direct one (they
   are handed up from the bytes of the datagram before); dg passes the checks of 5.1, 5.3 and 6.2 (its header and
   identifier, a sequence neither received before nor too old, its framing), so that it will be received; it holds
   no message for the session, only STREAM messages that read, PAD, CLOSE and types the rules of 6.3 and 6.5 skip;
   its STREAM messages and the waiting ones fit the record of where each is read; and each stream takes their bytes
   without refusing any for room (kpnp_stream_rx_spare). A caller that copies dg over the bytes of the datagram
   before tests this first. Changes nothing. */
bool kpnp_delivery_can_carry(const kpnp_delivery *d, kpnp_span dg);

/* 5.5, REQ-RATE-012: the socket cut a datagram short. The caller does not pass it to kpnp_delivery_datagram: this
   counts it discarded and does no more (no sequence recorded, nothing acknowledged, no protocol error), whatever its
   bytes would have framed as. KPNP_DISCARDED, or KPNP_E_CLOSED when the connection has ended. */
kpnp_result kpnp_delivery_cut(kpnp_delivery *d, kpnp_time_us now);

/* 6.2 to 6.5: the next message for the session from the datagrams received, in the order they were read (6.4): a
   direct message (not STREAM, PAD or CLOSE) where it stands, and each stream message where the STREAM message that
   delivered its last byte stands, the messages one STREAM message made whole in their stream's order. So a LEVEL
   made whole before a SNAP comes first. None that the reading of the datagram did not reach, and none that the rules
   of 6.3 and 6.5 skip. KPNP_EMPTY when none is left. m->body is valid until the next non-const call on d. Faults are
   found by kpnp_delivery_datagram, not here. */
kpnp_result kpnp_delivery_next(kpnp_delivery *d, kpnp_delivery_msg *m);

/* Whether kpnp_delivery_next may still give a message of the datagrams received: false once every message it
   reached has been taken (true can still end in KPNP_EMPTY, for messages the rules skip). Changes nothing. */
bool kpnp_delivery_has_untaken(const kpnp_delivery *d);

/* ---- the send path ---- */

/* 6.1, 6.4: one whole message on stream 0 or 1 (KPNP_E_LIMIT or KPNP_E_BUFFER as sm/kpnp_streams.h). For this and
   kpnp_delivery_direct, KPNP_E_INVALID for a type this side may not send there (6.3, 6.5): a core type of the other
   side or of another place, a type with the lowest bit set that this document does not define (REQ-UNKNOWN-003),
   and STREAM or CLOSE, which delivery writes itself. */
kpnp_result kpnp_delivery_stream(kpnp_delivery *d, kpnp_stream_id s, kpnp_msg_type t, kpnp_span body);

/* 5.5: one message for the next datagrams, dropped (and counted) if still unsent at expires. A body above the
   largest a datagram of the peer's mtu holds (kpnp_delivery_direct_max for a type of one byte) is too large: an
   EVENT, LEGACY, GAMEDATA or CEVENT too large goes on stream 0 instead (REQ-RATE-006 names the server's three; 6.5
   lets CEVENT travel in S0 as well); any other message too large is KPNP_E_INVALID. KPNP_E_BUFFER when the direct
   queue has no room for it. The same as kpnp_delivery_direct_part with group 0. */
kpnp_result kpnp_delivery_direct(kpnp_delivery *d, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires);

/* 8.4, REQ-PART-001: kpnp_delivery_direct for one part of the snapshot numbered group (its group, above zero).
   Two messages of one non-zero group never go in one datagram; a message of another group or of none may go beside
   each. When the queue has no room, the snapshots of non-zero groups below group give way, oldest first, as many as
   it needs, each with every waiting part of it (a snapshot with a part missing is never used, 8.4); each part is
   counted as a direct message dropped and in kpnp_delivery_parts_replaced. When even all of them would not make
   room, KPNP_E_BUFFER and nothing changes. Group 0 is a message of no group, which neither waits
   for nor replaces another. */
kpnp_result kpnp_delivery_direct_part(kpnp_delivery *d, kpnp_msg_type t, kpnp_span body, kpnp_time_us expires,
	kpnp_snap_num group);

/* The bytes of the direct queue each waiting message takes besides its body. */
#define KPNP_DELIVERY_DIRECT_ENTRY 32u

/* 5.5, 8.4: the largest body of a type of one byte (every core type) that kpnp_delivery_direct queues at the
   peer's mtu as it holds now (576 before its HELLO): a larger one is too large for it. A type of a longer varint
   takes that many bytes less. Zero for NULL. */
size_t kpnp_delivery_direct_max(const kpnp_delivery *d);

/* The bytes the direct queue takes now for messages of a group above every waiting one: its free bytes and those
   of the waiting messages of non-zero groups, which give way. Each message takes its body and
   KPNP_DELIVERY_DIRECT_ENTRY. Zero for NULL and once the connection is closing or has ended. */
size_t kpnp_delivery_direct_room(const kpnp_delivery *d);

/* The bytes the direct queue takes now for a message of group (kpnp_delivery_direct_part): its free bytes and, for a
   non-zero group, those of the waiting messages of non-zero groups below it, which give way. Group 0, a message of
   no group, has the free bytes only. Zero for NULL and once the connection is closing or has ended. */
size_t kpnp_delivery_direct_room_for(const kpnp_delivery *d, kpnp_snap_num group);

/* 11.2: every direct message still waiting is dropped and counted as a direct message dropped; the messages
   already sent, and those that went on stream 0, are not touched. Returns how many were dropped; zero for NULL. */
size_t kpnp_delivery_direct_flush(kpnp_delivery *d);

/* 5.5: the bytes of datagrams with messages the rate allows at now: the whole allowance, which may be more than one
   datagram's. A now before the latest given counts as the latest. Zero for NULL and once the connection is closing
   or has ended; SIZE_MAX with the rate ignored (4.8). */
size_t kpnp_delivery_credit(const kpnp_delivery *d, kpnp_time_us now);

/* How many waiting messages of a group have given way to a newer group's (kpnp_delivery_direct_part) since the
   object was created. Zero for NULL. */
uint64_t kpnp_delivery_parts_replaced(const kpnp_delivery *d);

/* 4.5, 4.6: what the session learnt from the peer's HELLO and PARAM: mtu, rate, window, max_message, ack_delay.
   Until it is called the limits of 4.5 hold (REQ-HELLO-013: mtu 576, no stream byte at offset 4096 or more, 25000
   bytes a second) and the peer's ack_delay is the default, 25 ms. */
kpnp_result kpnp_delivery_peer_hello(kpnp_delivery *d, const kpnp_delivery_limits *peer, kpnp_time_us now);
kpnp_result kpnp_delivery_peer_rate(kpnp_delivery *d, kpnp_rate r, kpnp_time_us now);

/* 5.5: the next datagram to send at now into out, or KPNP_EMPTY. What fills it, in this order (the sender's policy,
   kpnp_delivery_policy.c): CLOSE while closing; the acknowledgement fields always once a datagram was received
   (REQ-ACK-001); stream 0, lost bytes first, in at most half the room while direct messages wait, and in none when
   the oldest of them did not fit beside it in the datagram before; direct messages, oldest first; the rest of
   stream 0; lost and new bytes of stream 1; the reserved type once; PAD as a keep-alive when nothing else is due and no empty datagram
   may go. A datagram with no message only when an acknowledgement is due or a keep-alive is due and the credit
   allows. When the datagram holding the last byte of the first stream-0 message (the HELLO, 4.5) is sent for the
   first time, the own ack_delay takes effect (5.3). KPNP_E_BUFFER: out is smaller than the peer's mtu; nothing
   changes. */
kpnp_result kpnp_delivery_poll(kpnp_delivery *d, kpnp_time_us now, kpnp_mspan out, size_t *len);

/* The earliest time poll or a timer has work; kpnp_time_never() of base/kpnp_arith.h when there is none. */
kpnp_time_us kpnp_delivery_wake(const kpnp_delivery *d);

/* 5.6: closes with reason r and text: three CLOSE datagrams (REQ-CLOSE-006), then nothing (REQ-CLOSE-017, REQ-CLOSE-018). */
kpnp_result kpnp_delivery_close(kpnp_delivery *d, kpnp_close_reason r, kpnp_span text, kpnp_time_us now);

/* How the connection ended, once it has. KPNP_E_STATE while it is open. */
kpnp_result kpnp_delivery_end(const kpnp_delivery *d, kpnp_delivery_end_info *e);

/* U of stream s this side sends, for the baselines of Section 8.5. */
kpnp_stream_off kpnp_delivery_unacked(const kpnp_delivery *d, kpnp_stream_id s);

/* D of stream s this side receives (Section 2, "delivered"); zero for a stream it does not receive. */
kpnp_stream_off kpnp_delivery_delivered(const kpnp_delivery *d, kpnp_stream_id s);

/* The bytes of whole messages (type, length and body) stream s takes now: its queue's room, and on stream 1 no more
   than the peer's window allows past what is queued (6.4); zero for a stream it does not send, and once the
   connection is closing or has ended. A message that fits is still refused for its length past the peer's
   max_message (KPNP_E_LIMIT). */
size_t kpnp_delivery_stream_room(const kpnp_delivery *d, kpnp_stream_id s);

/* 5.6: the connection has ended and has nothing more to send: the peer's CLOSE was received, it was given up, or
   this side's CLOSE datagrams have all been given by kpnp_delivery_poll (or their five seconds have passed). False
   while it is open or still sending CLOSE. */
bool kpnp_delivery_finished(const kpnp_delivery *d);

/* 5.5: the room kpnp_delivery_poll needs in out (it refuses less with KPNP_E_BUFFER): the peer's mtu as it holds
   now, 576 before the peer's HELLO (4.5). Zero for NULL. */
size_t kpnp_delivery_out_need(const kpnp_delivery *d);

/* ---- diagnostics and statistics ---- */

/* 5.6, REQ-TERM-001: closes an open connection with reason 1 for a protocol error found above delivery (session
   or endpoint). KPNP_E_INVALID for NULL, invalid span, unknown diag or backwards now; KPNP_E_CLOSED if already
   closing or ended (state, end and counts untouched), but for an end by the peer's CLOSE: the messages handed up
   after it stood before it in its datagram, so a fault in one of them ends the reading there and wins
   (REQ-CLOSE-016), once. */
kpnp_result kpnp_delivery_protocol_error(kpnp_delivery *d, uint32_t diag, const kpnp_msg_type *type, kpnp_span text,
	kpnp_time_us now);

/* Records a diagnostic found above delivery that does not end the connection (a survived or count-only code of
   kpnp/diag.h), at now. KPNP_E_INVALID, recording nothing, for NULL d, an unknown code, a code that ends the
   connection (a protocol error or a giving up: kpnp_delivery_protocol_error ends it) and a backwards now. */
kpnp_result kpnp_delivery_note_survived(kpnp_delivery *d, uint32_t diag, kpnp_result code,
	const kpnp_msg_type *type, kpnp_time_us now);

/* Returns the per-code diagnostic count array (entry d counts code d; entry 0 is zero) and sets *count to
   kpnp_diag_count() + 1. Returns NULL and sets *count to 0 for NULL d. */
const uint64_t *kpnp_delivery_diag_counts(const kpnp_delivery *d, size_t *count);

/* 5.2, 5.3: true when the latest kpnp_delivery_datagram call it took passed header, sequence and framing checks
   and its sequence was strictly newer than the highest received before it; false otherwise (and after
   kpnp_delivery_cut). A call refused with KPNP_E_INVALID or KPNP_E_STATE changes nothing, this answer included. */
bool kpnp_delivery_rx_was_newest(const kpnp_delivery *d);

/* kpnp/diag.h: the next diagnostic event queued, or KPNP_EMPTY. Count-only codes never become events; for the
   others the first of each code is queued, then at most one per code per second. */
kpnp_result kpnp_delivery_next_diag(kpnp_delivery *d, kpnp_delivery_diag *g);

/* The latest now the object was given (its create's now at first); zero for NULL. */
kpnp_time_us kpnp_delivery_now(const kpnp_delivery *d);

/* kpnp/diag.h: the connection's statistics, filled by the input rule of that header; age is from the latest now
   the object was given (kpnp_delivery_now). */
kpnp_result kpnp_delivery_stats(const kpnp_delivery *d, kpnp_conn_stats *out);

#endif /* KPNP_DELIVERY_H */
