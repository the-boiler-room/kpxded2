/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The demo player's reading (kpnp/kpnp.h, 13): the signature, the records one header at a time, and each message
   of a record given to the client inside the player with the time of its record. A record is held only when it
   fits the buffer; otherwise its body is skipped by its length as the bytes arrive and judged when it is whole.
   The order of the first two records is tested on whole records only, so a file cut before one is a cut file. */

#include <string.h>

#include "endpoint/kpnp_demo_impl.h"
#include "kpnp/codec/control.h"
#include "kpnp/codec/frame.h"

/* What a step did: nothing more to do without more bytes (or room), something done, or play ended. */
typedef enum demo_step { STEP_WAIT = 0, STEP_MORE, STEP_STOP } demo_step;

/* The recording's time, with the time of a record added; it never passes DEMO_TIME_MAX. */
static void time_add(kpnp_demo_player *p, uint64_t us)
{
	p->now = kpnp_time_of(us > DEMO_TIME_MAX - p->now.v ? DEMO_TIME_MAX : p->now.v + us);
}

/* Play has ended: what the player holds is dropped, and the call in progress gives r if it gives no result yet. */
static demo_step stop(kpnp_demo_player *p, kpnp_result r)
{
	p->ended = true;
	p->mode = DEMO_OVER;
	p->len = 0u;
	p->off = 0u;
	if (p->result == KPNP_OK) {
		p->result = r;
	}
	return STEP_STOP;
}

/* The client ends play (kpnp_cli_play_end), diag says how, and the call gives r. */
static demo_step end_with(kpnp_demo_player *p, uint32_t diag, kpnp_result r)
{
	kpnp_cli_play_end(p->client, diag, p->now);
	return stop(p, r);
}

/* 13, REQ-DEMO-003: the bytes ran out inside what is being read: with more to come, wait; the file's end is a cut
   file, played to its last whole record. */
static demo_step cut_or_wait(kpnp_demo_player *p)
{
	return p->finished ? end_with(p, KPNP_DIAG_DEMO_CUT, KPNP_OK) : STEP_WAIT;
}

/* ---- the signature and the header ---- */

/* 13: the eight bytes of the signature; a file that ends before them, or begins otherwise, is refused. */
static demo_step step_signature(kpnp_demo_player *p)
{
	kpnp_demo_iter it;

	if (p->len - p->off < KPNP_DEMO_SIGNATURE_LEN) {
		return p->finished ? end_with(p, KPNP_DIAG_DEMO_REFUSED, KPNP_E_PROTOCOL) : STEP_WAIT;
	}
	memset(&it, 0, sizeof it);
	it.size = (uint32_t)sizeof it;
	if (kpnp_demo_begin(&it, kpnp_span_of(p->buf + p->off, KPNP_DEMO_SIGNATURE_LEN)) != KPNP_OK) {
		return end_with(p, KPNP_DIAG_DEMO_REFUSED, KPNP_E_PROTOCOL);
	}
	p->off += KPNP_DEMO_SIGNATURE_LEN;
	p->mode = DEMO_HEAD;
	return STEP_MORE;
}

/* 13: how the body of the record whose header was just read is passed. The first two records are tested whole,
   a HELLO record of at most KPNP_HELLO_BODY_MAX held; a record of kind 3 that fits is held, and one that does not
   is played as its bytes arrive; a record of kind 4 is held when it is at most a datagram; any other is skipped. */
static demo_mode mode_of(const kpnp_demo_player *p)
{
	uint64_t n = p->head.length;

	if (p->count <= 2u) {
		return n <= KPNP_HELLO_BODY_MAX ? DEMO_HOLD : DEMO_SKIP;
	}
	if (p->head.kind == 3u) {
		return n <= p->cap ? DEMO_HOLD : DEMO_RUN;
	}
	return p->head.kind == 4u && n <= DEMO_DGRAM_MAX ? DEMO_HOLD : DEMO_SKIP;
}

/* 13: the header of the next record, REQ-DEMO-003: a header cut short is a cut file, a malformed one ends the file
   as a cut one does and is reported apart. The time of a record counts from the record before; the first record's
   time is ignored (REQ-DEMO-007). */
static demo_step step_head(kpnp_demo_player *p)
{
	size_t used = 0u;
	kpnp_result r;

	memset(&p->head, 0, sizeof p->head);
	p->head.size = (uint32_t)sizeof p->head;
	r = kpnp_demo_head_read(kpnp_span_of(p->buf + p->off, p->len - p->off), &p->head, &used);
	if (r == KPNP_E_MALFORMED) {
		return end_with(p, KPNP_DIAG_DEMO_BROKEN, KPNP_OK);
	}
	if (r != KPNP_OK) {
		return cut_or_wait(p);
	}
	p->off += used;
	if (p->count != 0u) {
		time_add(p, p->head.time_us);
	}
	p->count++;
	p->remain = p->head.length;
	p->mode = mode_of(p);
	return STEP_MORE;
}

/* ---- the first two records ---- */

/* 13, 4.5: the records of kind 1 and 2 are whole: the first is kept until the second comes, and then the client
   opens its connection from the two at the time of the second; the "max_message" the first states bounds the
   messages of the records of kind 3. */
static demo_step start_play(kpnp_demo_player *p, kpnp_span server)
{
	kpnp_result r = kpnp_cli_play_hello(p->client, kpnp_span_of(p->hello, p->hello_n), server, p->now,
	                                    &p->max_message);

	return r == KPNP_OK ? STEP_MORE : stop(p, r == KPNP_E_CLOSED ? KPNP_OK : r);
}

/* 13, REQ-DEMO-008, REQ-DEMO-011: the first record is of kind 1 and the second of kind 2, tested whole. */
static demo_step took_hello(kpnp_demo_player *p)
{
	size_t n = (size_t)p->remain;
	kpnp_span body = kpnp_span_of(p->buf + p->off, n);

	if (p->head.kind != p->count) {
		return end_with(p, KPNP_DIAG_DEMO_REFUSED, KPNP_E_PROTOCOL);
	}
	p->off += n;
	p->remain = 0u;
	p->mode = DEMO_HEAD;
	if (p->count == 1u) {
		memcpy(p->hello, body.p, n);
		p->hello_n = n;
		return STEP_MORE;
	}
	return start_play(p, body);
}

/* ---- the body of a record ---- */

/* 13: a body that fits, until it is whole (a cut file ends here, REQ-DEMO-003). A record of kind 4 is a datagram's
   messages, which a client checks as a whole before it acts on any (6.2). */
static demo_step step_hold(kpnp_demo_player *p)
{
	size_t n = (size_t)p->remain;
	size_t count = 0u;

	if (p->len - p->off < n) {
		return cut_or_wait(p);
	}
	if (p->count <= 2u) {
		return took_hello(p);
	}
	if (p->head.kind == 4u && kpnp_frame_check(kpnp_span_of(p->buf + p->off, n), &count) != KPNP_OK) {
		return end_with(p, KPNP_DIAG_STREAM_MALFORMED, KPNP_E_PROTOCOL);
	}
	p->mode = DEMO_RUN;
	return STEP_MORE;
}

/* 13, REQ-DEMO-001, REQ-DEMO-005, 5.5: a body that is not held is passed as its bytes arrive, and judged when it is
   whole: a HELLO record past its maximum is refused, a record of kind 4 past a datagram is refused, a record of
   kind 5 ends play whatever its body, and any other kind is skipped. */
static demo_step step_skip(kpnp_demo_player *p)
{
	size_t avail = p->len - p->off;
	size_t n = (uint64_t)avail < p->remain ? avail : (size_t)p->remain;

	p->off += n;
	p->remain -= n;
	if (p->remain != 0u) {
		return n != 0u ? STEP_MORE : cut_or_wait(p);
	}
	if (p->count <= 2u) {
		return end_with(p, KPNP_DIAG_DEMO_REFUSED, KPNP_E_PROTOCOL);
	}
	if (p->head.kind == 4u) {
		return end_with(p, KPNP_DIAG_DEMO_DGRAM, KPNP_E_PROTOCOL);
	}
	if (p->head.kind == KPNP_DEMO_KIND_END) {
		return end_with(p, 0u, KPNP_OK);
	}
	p->mode = DEMO_HEAD;
	return STEP_MORE;
}

/* 13: one message of the record to the client: stream 0 for a record of kind 3, direct for one of kind 4, the
   datagram number the record's. KPNP_OK goes on; any other result ended play in the client: KPNP_E_PROTOCOL for
   the file's fault, KPNP_E_CLOSED for a CLOSE, any other for one of this side's own (KPNP_E_NOMEM to the caller). */
static demo_step play_one(kpnp_demo_player *p, const kpnp_msg_view *m, size_t used)
{
	kpnp_delivery_msg dm;
	kpnp_result r;

	memset(&dm, 0, sizeof dm);
	dm.type = m->type;
	dm.place = p->head.kind == 3u ? KPNP_PLACE_S0 : KPNP_PLACE_D;
	dm.stream = kpnp_stream_id_of(0u);
	dm.body = m->body;
	dm.seq = kpnp_seq_of(KPNP_CLI_PLAY_SEQ_HELLO + p->count);
	r = kpnp_cli_play_msg(p->client, &dm, p->now);
	p->off += used;
	p->remain -= used;
	if (r == KPNP_OK) {
		return STEP_MORE;
	}
	/* kpnp/kpnp.h, kpnp_demo_player_feed: the file's fault, or one of this side's own, whatever step failed */
	return stop(p, r == KPNP_E_CLOSED ? KPNP_OK : (r == KPNP_E_PROTOCOL ? r : KPNP_E_NOMEM));
}

/* 13, 6.2, 6.4: the next whole message of a record of kind 3 or 4: a record of kind 3 is bounded by the
   "max_message" its record of kind 1 states, one of kind 4 by the datagram. A body that ends inside a message is
   malformed; one whose bytes have not all come waits for them, and a file that ends there is a cut file. */
static demo_step step_run(kpnp_demo_player *p)
{
	size_t avail = p->len - p->off;
	uint64_t most = p->head.kind == 3u ? p->max_message : DEMO_DGRAM_MAX;
	kpnp_msg_view m;
	size_t used = 0u;
	kpnp_result r;

	if (p->remain == 0u) {
		p->mode = DEMO_HEAD;
		return STEP_MORE;
	}
	if ((uint64_t)avail > p->remain) {
		avail = (size_t)p->remain;
	}
	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	r = kpnp_frame_stream_next(kpnp_span_of(p->buf + p->off, avail), most, &m, &used);
	if (r == KPNP_OK) {
		return play_one(p, &m, used);
	}
	if (r != KPNP_E_SHORT) {
		return end_with(p, r == KPNP_E_LIMIT ? KPNP_DIAG_STREAM_MAX_MESSAGE : KPNP_DIAG_STREAM_MALFORMED,
		                KPNP_E_PROTOCOL);
	}
	if ((uint64_t)avail == p->remain) {
		return end_with(p, KPNP_DIAG_STREAM_MALFORMED, KPNP_E_PROTOCOL);
	}
	return cut_or_wait(p);
}

static demo_step step_of(kpnp_demo_player *p)
{
	switch (p->mode) {
	case DEMO_SIGNATURE:
		return step_signature(p);
	case DEMO_HEAD:
		return step_head(p);
	case DEMO_HOLD:
		return step_hold(p);
	case DEMO_SKIP:
		return step_skip(p);
	case DEMO_RUN:
		return step_run(p);
	default:
		return STEP_STOP;
	}
}

bool kpnp_demo_play(kpnp_demo_player *p)
{
	bool moved = false;

	while (!p->ended && kpnp_cli_play_room(p->client)) {
		demo_step s = step_of(p);

		if (s == STEP_WAIT) {
			break;
		}
		moved = true;
	}
	return moved;
}
