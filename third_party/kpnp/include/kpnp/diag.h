/* SPDX-License-Identifier: MIT */
/*
 * Copyright (c) 2026 the libkpnp authors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef KPNP_DIAG_H
#define KPNP_DIAG_H

/* What a connection did and what went wrong on it: the statistics of one connection (kpnp_conn_stats, which the
   pull functions and the summary of kpnp/kpnp.h give) and the diagnostic codes with their lookup
   (kpnp_diag_info_of). The header is C11 and C++11: no compound literals, no designated initialisers. */

#include <stddef.h>
#include <stdint.h>

#include "kpnp/export.h"
#include "kpnp/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- statistics ---- */

/* Statistics of one connection, as a side sees them; the summary points to the same struct (kpnp_conn_summary).
   Counters count from the connection's start and never wrap. A member the library does not keep yet reads as
   zero. Rates and means are the caller's to derive. rtt_min, rtt_max and rtt_latest mean something only when
   rtt_samples is above zero. After its 8-byte head the struct holds 8-byte members only, so that a member added at
   the end is never preceded by padding on any target. */
typedef struct kpnp_conn_stats {
	uint32_t size;                  /* the caller's sizeof, a multiple of 8; in a summary, the library's own */
	uint32_t pad;
	kpnp_time_us opened;            /* the time of the connection's first call (its answer, or its creation) */
	kpnp_dur_us age;                /* the latest now the connection was given, less opened */
	uint64_t datagrams_sent;
	uint64_t datagrams_received;    /* received as Section 2 defines it */
	uint64_t datagrams_discarded;   /* every arrival the checks of 5.1, 5.3 and 6.2 discarded */
	uint64_t bytes_sent;            /* UDP payload */
	uint64_t bytes_received;        /* UDP payload of the datagrams received */
	uint64_t empty_sent;            /* datagrams with no message (5.5) */
	uint64_t lost_by_count;         /* datagrams with stream bytes lost by the first rule of 5.4 */
	uint64_t lost_by_time;          /* ... by its second rule */
	uint64_t stream0_sent;          /* stream bytes sent, each time sent */
	uint64_t stream0_resent;        /* of which sent again (6.4) */
	uint64_t stream0_delivered;     /* D of the stream this side receives as stream 0 */
	uint64_t stream1_sent;
	uint64_t stream1_resent;
	uint64_t stream1_delivered;
	uint64_t stream_held_max;       /* the most bytes held beyond D at once, either stream (a reorder gap) */
	uint64_t reorder_max;           /* the greatest distance below the highest of a sequence received */
	kpnp_dur_us rtt_latest;
	kpnp_dur_us rtt_min;
	kpnp_dur_us rtt_max;
	kpnp_dur_us rtt_smoothed;       /* 5.4's smoothed value, or zero before a sample */
	kpnp_dur_us rtt_sum;            /* of every sample; the mean is rtt_sum / rtt_samples */
	uint64_t rtt_samples;
	kpnp_dur_us peer_ack_delay_max; /* the greatest "ack delay" the peer sent (255 ms for 255) */
	kpnp_dur_us paced;              /* time a datagram with messages waited for the rate allowance */
	kpnp_dur_us window_stalled;     /* time with stream bytes to send and no window or history left */
	uint64_t direct_dropped;        /* direct messages dropped unsent: at their expiry, or at a level change (11.2) */
	uint64_t direct_to_stream;      /* EVENT, LEGACY, GAMEDATA or CEVENT sent on stream 0 for size (5.5) */
	uint64_t diagnostics;           /* every diagnostic found, count-only codes included */
	/* kept by the session; zero until a version of the library keeps them */
	uint64_t snaps_sent;
	uint64_t snaps_dropped;         /* parts dropped unsent, or snapshots skipped */
	uint64_t snaps_received;
	uint64_t snaps_incomplete;      /* snapshots a client never completed (8.4) */
	uint64_t levels;                /* LEVEL messages sent or received */
	kpnp_level_serial level;        /* the serial in force */
	uint64_t events_dropped;        /* events of a record (KPNP_SEV_INPUT, KPNP_SEV_CEVENT, KPNP_CEV_EVENT) still
	                                   queued when their level ended, dropped untaken */
} kpnp_conn_stats;

/* ---- diagnostics ----
   A diagnostic is a fault the library noticed: a datagram it discarded, a fault the connection survived, the
   protocol error it closed for, or the reason it gave the connection up. Each has a code (KPNP_DIAG_*) with the
   section and requirement behind it (kpnp_diag_info_of gives them, for a code newer than this header too). A code
   keeps its number and its meaning; new codes are added at the end. Every diagnostic is counted in the
   connection's statistics and summary. A count-only code never becomes an event. For the others the library queues
   an event for the first of each code on a connection and then at most one per code per second (by the now
   arguments). An event that finds no room in the event queue is dropped; its count stays. The diagnostic that ends
   a connection is always an event: it is the event just before the connection's closed event. */
enum {
	KPNP_DIAG_SHORT_HEADER = 1,        /* 5.1: shorter than a header */
	KPNP_DIAG_BAD_FLAGS = 2,           /* 5.1: bits 6 and 7 not as given */
	KPNP_DIAG_SEALED = 3,              /* 5.1: bit 5 set, no sealing extension active */
	KPNP_DIAG_WRONG_CONN = 4,          /* 5.1: not this connection's identifier */
	KPNP_DIAG_BAD_FRAMING = 5,         /* 6.2: a type or length malformed, or a message past the datagram */
	KPNP_DIAG_DUPLICATE = 6,           /* 5.3: a sequence received before */
	KPNP_DIAG_TOO_OLD = 7,             /* 5.3: a sequence too far below the highest */
	KPNP_DIAG_AFTER_CLOSE = 8,         /* 5.6: a datagram of a connection that has closed */
	KPNP_DIAG_DIRECT_EXPIRED = 9,      /* 5.5: a direct message dropped unsent at its expiry */
	KPNP_DIAG_ACK_IGNORED = 10,        /* 5.3: an acknowledgement of a sequence not sent, or too old */
	KPNP_DIAG_RTT_NO_SAMPLE = 11,      /* 5.3: an acknowledgement that gave no round-trip sample */
	KPNP_DIAG_STREAM_UNKNOWN = 12,     /* 6.4: a STREAM message for a stream that does not exist */
	KPNP_DIAG_STREAM_WINDOW = 13,      /* 6.4: a byte at or beyond D + W */
	KPNP_DIAG_STREAM_END = 14,         /* 6.4: an end beyond 2^64 - 1 */
	KPNP_DIAG_STREAM_MAX_MESSAGE = 15, /* 6.2: a message longer than max_message */
	KPNP_DIAG_STREAM_MALFORMED = 16,   /* 6.1: a malformed type, length or field of a message */
	KPNP_DIAG_WRONG_SIDE = 17,         /* 6.5: a core message from the wrong side */
	KPNP_DIAG_WRONG_PLACE = 18,        /* 6.5: a core message in the wrong place */
	KPNP_DIAG_UNKNOWN_TYPE = 19,       /* 6.3: an unknown type the receiver cannot do without */
	KPNP_DIAG_GIVEN_UP_ACKS = 20,      /* 5.3: 16384 datagrams sent past the newest acknowledged */
	KPNP_DIAG_GIVEN_UP_SILENCE = 21,   /* 5.6: nothing received for the idle limit */
	KPNP_DIAG_CANNOT_HOLD_CLASS = 22,  /* 5.6: a CLASSDEF the client's binding cannot hold (kpnp_field_bind) */
	KPNP_DIAG_CANNOT_HOLD_VALUE = 23,  /* 5.6: a value its member cannot hold; what held it is not delivered */
	KPNP_DIAG_HELLO_FIRST = 24,        /* 4.5: first message on stream 0 was not HELLO */
	KPNP_DIAG_HELLO_SECOND = 25,       /* 4.5: a second HELLO arrived */
	KPNP_DIAG_HELLO_SIZE = 26,         /* 4.5: HELLO body exceeded 4096 bytes */
	KPNP_DIAG_HELLO_OFFERED = 27,      /* 4.5: offered version list unacceptable */
	KPNP_DIAG_HELLO_BAD = 28,          /* 4.5: malformed or out-of-range HELLO body */
	KPNP_DIAG_EXT_BAD = 29,            /* 4.7: invalid ext parameter in HELLO */
	KPNP_DIAG_PARAM_BAD = 30,          /* 4.6: malformed, oversized, or out-of-range PARAM body */
	KPNP_DIAG_HTTP_URLS = 31,          /* 12.4: invalid HTTP base URL list in KP_DRAFT_HASHFETCH_1 */
	KPNP_DIAG_LEVEL_SERIAL = 32,       /* 7.1: LEVEL serial did not advance by one */
	KPNP_DIAG_LEVEL_GAMEDIR = 33,      /* 7.1: a LEVEL changed the game directory */
	KPNP_DIAG_LEVEL_BAD = 34,          /* 7.1: malformed or invalid LEVEL body */
	KPNP_DIAG_CLASS_BAD = 35,          /* 7.2: malformed or invalid CLASSDEF body */
	KPNP_DIAG_READY_CLASSES = 36,      /* 7.2: READY arrived without required player and input classes */
	KPNP_DIAG_ENTER_EARLY = 37,        /* 11.1: ENTER arrived before READY */
	KPNP_DIAG_CONTROL_BAD = 38,        /* 10: malformed or out-of-range COMMAND or USERINFO body */
	KPNP_DIAG_MANIFEST_BAD = 39,       /* 12.1: malformed or invalid MANIFEST body */
	KPNP_DIAG_STALE_LEVEL = 40,        /* 6.5: message for an older level serial dropped */
	KPNP_DIAG_STALE_SIGNON = 41,       /* 11.1: pre-ENTER message for an older level dropped */
	KPNP_DIAG_FORBIDDEN_CMD = 42,      /* retired: no longer counted */
	KPNP_DIAG_PORT_MOVED = 43,         /* 5.2: connection peer address changed port */
	KPNP_DIAG_CONNECT_TIMEOUT = 44,    /* 4.4: a client received no datagram in the five seconds after the answer */
	KPNP_DIAG_COMMAND_RATE = 45,       /* 10: a COMMAND over the server's per-second limit ignored */
	/* 4.4: a pending connection received no datagram in the five seconds after its last answer */
	KPNP_DIAG_PENDING_TIMEOUT = 46,
	KPNP_DIAG_OWN_FAULT = 47,          /* 5.6: this side could not go on for a failure of its own */
	KPNP_DIAG_SNAP_BAD = 48,           /* 8.2: a malformed or invalid record of a SNAP */
	KPNP_DIAG_SNAP_PARTS = 49,         /* 8.4: parts of one snapshot that do not agree */
	KPNP_DIAG_SNAP_NO_BASE = 50,       /* 8.3: a SNAP whose base the client does not hold */
	KPNP_DIAG_SNAP_DROPPED = 51,       /* 8.4: a part of an older snapshot, or an incomplete one given up */
	KPNP_DIAG_SNAP_NO_ROOM = 52,       /* 8.3: a snapshot the client had no room for, dropped as if lost */
	KPNP_DIAG_INPUT_BAD = 53,          /* 10: a malformed or invalid INPUT body */
	KPNP_DIAG_INPUT_OLD = 54,          /* 8.3: the "snap" of an INPUT from an older datagram ignored */
	KPNP_DIAG_ACK_AHEAD = 55,          /* 8.3: an INPUT acknowledged a snapshot not yet sent */
	KPNP_DIAG_EVENT_BAD = 56,          /* 9.1: a malformed or invalid EVENT body */
	KPNP_DIAG_CEVENT_BAD = 57,         /* 9.5: a malformed or invalid CEVENT body */
	KPNP_DIAG_CEVENT_RATE = 58,        /* 9.5: one or more records of a CEVENT beyond their class's rate discarded */
	KPNP_DIAG_TABLE_BAD = 59,          /* 7.5: a malformed or invalid TABLEDEF or TABLESET body */
	KPNP_DIAG_BASELINE_BAD = 60,       /* 8.5: a malformed or invalid BASELINE body */
	KPNP_DIAG_DECL_LIMIT = 61,         /* 7.6: the server passed a limit the client stated */
	KPNP_DIAG_UNIT_REFUSED = 62,       /* 9.2: a unit whose first byte 9.2 does not list, not sent */
	KPNP_DIAG_NOT_ENTERED = 63,        /* 11.1: an unreliable event or unit for a client not yet entered, not sent */
	KPNP_DIAG_BASE_EVICTED = 64,       /* 8.3: a delta base given up at the budget; a snapshot with no base follows */
	KPNP_DIAG_FILEREQ_BAD = 65,        /* 12.3: a malformed FILEREQ, an entry not listed, an offset past its size */
	KPNP_DIAG_FILEDATA_BAD = 66,       /* 12.3: a malformed FILEDATA, or one with more than 16384 bytes of data */
	KPNP_DIAG_FILEDATA_STALE = 67,     /* 12.3: a FILEDATA the newest request does not lead the client to expect */
	KPNP_DIAG_DEMO_CUT = 68,           /* 13: a demo file cut short */
	KPNP_DIAG_DEMO_BROKEN = 69,        /* 13: a malformed record header */
	KPNP_DIAG_DEMO_REFUSED = 70,       /* 13: no signature, the first two whole records not of kind 1 and 2, or a
	                                      HELLO record past its maximum */
	KPNP_DIAG_DEMO_EXT = 71,           /* 13: the recording used an extension the library lacks */
	KPNP_DIAG_DEMO_LIMIT = 72,         /* 13, 4.5: a limit of the record of kind 1 above the player's */
	KPNP_DIAG_DEMO_DGRAM = 73          /* 13, 5.5: a record of kind 4 longer than a datagram can be */
};

/* What a diagnostic is (kpnp_diag_info.kind). */
enum {
	KPNP_DIAGK_DISCARD = 1,    /* the datagram was discarded: no effect at all but its counter */
	KPNP_DIAGK_SURVIVED = 2,   /* the library noticed it and carried on */
	KPNP_DIAGK_PROTOCOL = 3,   /* the peer broke the protocol: the connection closed with reason 1 */
	KPNP_DIAGK_ENDED = 4,      /* the connection was given up, closed for a fault of this side's own (5.6), or a
	                              demo's play ended (13) */
	KPNP_DIAGK_COUNT_ONLY = 5  /* the network's or the sender's normal life: counted, never an event */
};

/* What a diagnostic code means. Given by pointer at the library's own size. */
typedef struct kpnp_diag_info {
	uint32_t size;        /* the library's sizeof */
	uint32_t diag;        /* the KPNP_DIAG_* code */
	kpnp_span name;       /* "KPNP_DIAG_STREAM_WINDOW" */
	kpnp_span section;    /* "6.4" */
	kpnp_span req;        /* "REQ-STREAM-008", or empty */
	kpnp_span text;       /* a line for a person */
	kpnp_result code;     /* the result behind it: KPNP_DISCARDED, KPNP_OK, KPNP_E_PROTOCOL, KPNP_E_CLOSED,
	                         KPNP_E_CANNOT_HOLD, KPNP_E_LIMIT, or KPNP_E_INVALID for a call refused that counts the code */
	uint32_t kind;        /* a KPNP_DIAGK_* value */
} kpnp_diag_info;

/* What a diagnostic code means: NULL for 0 and for a code this library does not know. The info and its text live
   as long as the library. Codes run from 1 to kpnp_diag_count() without a gap. */
KPNP_API const kpnp_diag_info *kpnp_diag_info_of(uint32_t diag);
/* The number of diagnostic codes this library knows: the greatest KPNP_DIAG_* value it gives. */
KPNP_API uint32_t kpnp_diag_count(void);

#ifdef __cplusplus
}
#endif

#endif /* KPNP_DIAG_H */
