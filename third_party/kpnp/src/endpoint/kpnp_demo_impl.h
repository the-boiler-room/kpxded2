/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The demo player's private struct and what its two files share (kpnp/kpnp.h, 13): kpnp_demo.c is the calls the
   caller makes, kpnp_demo_read.c reads the records and gives each message to the client inside the player.

   Memory. Everything is taken at create: one block holds the struct and the buffer a record is held in, and the
   client inside takes its own (kpnp_client_play.h). The buffer holds the longest record the player plays whole:
   a record of kind 4 (at most one datagram) or of kind 3 up to the buffer, with the message the player plays
   (kpnp_cli_player_message). The buffer is moved down to make room only while no event of the client points into
   it. A record too long to hold is never buffered: its body is skipped by its length as the bytes arrive, and
   judged when it is whole; a record of kind 3 that long is played message by message as it arrives. */

#ifndef KPNP_DEMO_IMPL_H
#define KPNP_DEMO_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "endpoint/kpnp_client_play.h"
#include "endpoint/kpnp_endmem.h"
#include "kpnp/codec/demofmt.h"
#include "kpnp/kpnp.h"

/* 5.5: the most a datagram, and so a record of kind 4, holds. */
#define DEMO_DGRAM_MAX ((uint64_t)65535u)
/* A record's header: three varints. */
#define DEMO_HEAD_MAX (3u * KPNP_VARINT_MAX_BYTES)
/* The recording's time never passes this, so that no time computed from it can wrap. */
#define DEMO_TIME_MAX (UINT64_MAX / 2u)

/* What the player is reading. */
typedef enum demo_mode {
	DEMO_SIGNATURE = 0, /* the eight bytes that begin the file */
	DEMO_HEAD,          /* the header of the next record */
	DEMO_HOLD,          /* a body that fits, until it is whole */
	DEMO_SKIP,          /* a body that is not held, until it is whole */
	DEMO_RUN,           /* the messages of a record of kind 3 or 4, in the buffer or as they arrive */
	DEMO_OVER           /* play has ended */
} demo_mode;

struct kpnp_demo_player {
	kpnp_allocator alloc;       /* the caller's, copied */
	kpnp_endmem_layout block;   /* the block this struct heads */
	kpnp_client *client;
	uint8_t *buf;               /* cap bytes: the file's bytes not yet played start at off */
	size_t cap;
	size_t len;
	size_t off;
	uint64_t max_message;       /* the record of kind 1's */
	kpnp_demo_head head;        /* the record being read */
	uint64_t remain;            /* the bytes of its body not yet passed */
	uint64_t count;             /* the records whose headers were read */
	kpnp_time_us now;           /* the sum of their times, the first not counted */
	kpnp_result result;         /* what the call in progress gives, when play ended in it with a result */
	size_t hello_n;
	demo_mode mode;
	bool fed;                   /* kpnp_demo_player_feed was called */
	bool finished;              /* kpnp_demo_player_finish was called */
	bool ended;
	uint8_t hello[KPNP_HELLO_BODY_MAX]; /* the body of the record of kind 1 until the record of kind 2 is whole */
};

/* 13: plays what the player holds, record by record and message by message, while the client has room for the
   events of one more message; the end of the bytes ends play as a cut file once the file is finished. Play that
   ends with a result sets p->result. True when it did anything. */
bool kpnp_demo_play(kpnp_demo_player *p);

#endif /* KPNP_DEMO_IMPL_H */
