/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The input area (kpnp_session_input.h): a server's INPUT read, ordered by datagram and given a command an event;
   a client's commands numbered, kept and sent. */

#include "conn/kpnp_session_input.h"

#include <string.h>

#include "base/kpnp_arith.h"
#include "codec/kpnp_layout.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_hold.h"
#include "conn/kpnp_session_impl.h"
#include "conn/kpnp_session_snap_rx.h"
#include "sm/kpnp_input.h"

struct kpnp_session_input {
	/* a server's: the order of INPUT by datagram (8.3) */
	bool dgram_given;           /* kpnp_session_note_datagram was called */
	kpnp_seq dgram;             /* the datagram of the messages given now, once it was */
	kpnp_seq counted;           /* else the number of the latest INPUT taken */
	bool has_newest;
	kpnp_seq newest;            /* the datagram of the newest INPUT taken */
	bool has_acked;
	kpnp_snap_num acked;
	bool has_given;
	kpnp_cmd_num given;         /* the newest command given, and so applied (10) */
	kpnp_snap_num sent;         /* the newest snapshot sent (kpnp_session_input_note_sent) */
	/* a server's cursor over the latest INPUT, and what it takes from the level's block */
	bool cursor_on;
	kpnp_input_cursor cur;
	const kpnp_class *cls;      /* the input class row and out were taken for, this level; NULL for none */
	kpnp_wval *row;             /* the command read last, from which the next starts */
	uint8_t *out;               /* the record of the command given last */
	size_t out_cap;
	/* a client's commands */
	kpnp_input_ring ring;
	kpnp_snap_num told;         /* the "snap" of the newest INPUT queued this level; 0: none, or none held */
	kpnp_snap_num seen;         /* the newest snapshot held complete when that INPUT was queued, named or not; 0: none */
};

_Static_assert(sizeof(struct kpnp_session_input) + _Alignof(struct kpnp_session_input) - 1u <=
	               KPNP_SESSION_INPUT_NEED,
	"the input area within its need");

static const kpnp_dur_us input_life = {KPNP_SESSION_INPUT_LIFE_US};

static struct kpnp_session_input *input_of(const kpnp_session *s)
{
	if (s->srv != NULL) {
		return s->srv->input;
	}
	return s->cli != NULL ? s->cli->input : NULL;
}

size_t kpnp_session_input_need(const kpnp_params_config *cfg)
{
	(void)cfg;
	return KPNP_SESSION_INPUT_NEED;
}

kpnp_result kpnp_session_input_create(kpnp_session *s)
{
	struct kpnp_session_input *in;
	void *p = NULL;
	kpnp_result r = kpnp_arena_alloc(s->conn_arena, sizeof *in, _Alignof(struct kpnp_session_input), &p);

	if (r != KPNP_OK) {
		return r;
	}
	in = p;
	memset(in, 0, sizeof *in);
	if (s->srv != NULL) {
		s->srv->input = in;
	} else {
		s->cli->input = in;
	}
	return KPNP_OK;
}

/* A level begins: the snapshots acknowledged and the memory taken are the level before's. The numbers of the
   commands go on (10). */
void kpnp_session_input_on_level(kpnp_session *s, kpnp_level_serial serial, kpnp_arena *level)
{
	struct kpnp_session_input *in = input_of(s);

	(void)serial;
	(void)level;
	in->has_acked = false;
	in->cursor_on = false;
	in->cls = NULL;
	in->row = NULL;
	in->out = NULL;
	in->out_cap = 0u;
	in->told = kpnp_snap_num_of(0u);
	in->seen = kpnp_snap_num_of(0u);
	kpnp_input_ring_level(&in->ring, NULL, NULL);
}

kpnp_result kpnp_session_note_datagram(kpnp_session *s, kpnp_seq seq)
{
	struct kpnp_session_input *in;

	if (s == NULL) {
		return KPNP_E_INVALID;
	}
	in = input_of(s);
	if (!in->dgram_given) {
		in->has_newest = false; /* the numbers counted before are not datagrams: the next INPUT is the newest */
	}
	in->dgram_given = true;
	in->dgram = seq;
	return KPNP_OK;
}

void kpnp_session_input_note_sent(kpnp_session *s, kpnp_snap_num n)
{
	struct kpnp_session_input *in = input_of(s);

	if (kpnp_snap_num_lt(in->sent, n)) {
		in->sent = n;
	}
}

/* ---- a server's INPUT ---- */

/* 8.3: the datagram of the INPUT just taken, and whether it is the newest: from a newer datagram than the newest
   before, or from the same one (a later INPUT in it). */
static bool input_order(struct kpnp_session_input *in)
{
	kpnp_seq at = in->dgram;

	if (!in->dgram_given) {
		in->counted = kpnp_seq_of(in->counted.v + 1u);
		at = in->counted;
	}
	if (in->has_newest && kpnp_seq_lt(at, in->newest)) {
		return false;
	}
	in->has_newest = true;
	in->newest = at;
	return true;
}

/* What the commands of the level need, from its block: a row of the input class and one record of it. KPNP_E_RANGE
   for a level whose classes have no input class. */
static kpnp_result level_room(kpnp_session *s, struct kpnp_session_input *in, const kpnp_rec_ctx *ctx)
{
	const kpnp_class *cls = ctx != NULL ? ctx->input_class : NULL;
	kpnp_arena *block = kpnp_session_decl_block(s);
	size_t cap = kpnp_class_max_record(cls);
	kpnp_arena_mark mark;
	void *row = NULL;
	void *out = NULL;
	kpnp_result r;

	if (ctx == NULL || block == NULL) {
		return KPNP_E_STATE; /* the caller gave the level no classes or no block */
	}
	if (cls == NULL) {
		return KPNP_E_RANGE; /* 10: a command of a level with no input class */
	}
	if (cls == in->cls) {
		return KPNP_OK;
	}
	if (cap == SIZE_MAX) {
		return KPNP_E_NOMEM;
	}
	mark = kpnp_arena_mark_now(block);
	r = kpnp_arena_alloc(block, kpnp_size_mul(cls->field_count + 1u, sizeof(kpnp_wval)), _Alignof(kpnp_wval), &row);
	if (r == KPNP_OK) {
		r = kpnp_arena_alloc(block, cap, 1u, &out);
	}
	if (r != KPNP_OK) {
		(void)kpnp_arena_rewind(block, mark);
		return KPNP_E_NOMEM;
	}
	in->cls = cls;
	in->row = row;
	in->out = out;
	in->out_cap = cap;
	return KPNP_OK;
}

/* The cursor at the first command above the newest given: those at or below it are read, to start the next from
   them, and not given (REQ-INPUT-003). */
static void cursor_start(struct kpnp_session_input *in, kpnp_span body, const kpnp_rec_ctx *ctx)
{
	kpnp_cmd_num num;

	(void)kpnp_input_cursor_begin(&in->cur, body); /* read whole before: it cannot be refused */
	while (in->cur.it.left > 0u && in->has_given && !kpnp_cmd_num_lt(in->given, in->cur.next)) {
		(void)kpnp_input_cursor_next(&in->cur, ctx, in->row, &num);
	}
	in->cursor_on = in->cur.it.left > 0u;
}

/* 10: the commands of a checked INPUT: given from the cursor once ENTER is read; before it ignored, and the held
   messages that wait for a command below the first it carries released: the client created that one before and
   will not send it again, while those it carries may come again after the ENTER. */
static void input_commands(kpnp_session *s, struct kpnp_session_input *in, kpnp_span body, const kpnp_rec_ctx *ctx)
{
	if (kpnp_signon_phase_of(s->signon) != KPNP_PHASE_PLAYING) {
		kpnp_cmd_num below = kpnp_cmd_num_of(in->cur.newest.v - in->cur.count);

		if (!kpnp_cmd_num_is_none(below)) {
			kpnp_session_hold_applied(s, below);
		}
		return;
	}
	if (in->cur.count > 0u) {
		cursor_start(in, body, ctx);
	}
}

kpnp_result kpnp_session_input_rx(kpnp_session *s, kpnp_msg_type t, kpnp_span body)
{
	struct kpnp_session_input *in = input_of(s);
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(s);
	kpnp_result r = kpnp_input_cursor_begin(&in->cur, body);

	if (r != KPNP_OK || (in->cur.count == 0u && in->cur.it.rest.n != 0u)) {
		return kpnp_session_fail(s, KPNP_DIAG_INPUT_BAD, t); /* REQ-INPUT-009, -010, -012 */
	}
	if (in->cur.count > 0u) {
		r = level_room(s, in, ctx);
		if (r == KPNP_E_RANGE) {
			return kpnp_session_fail(s, KPNP_DIAG_INPUT_BAD, t);
		}
		if (r != KPNP_OK) {
			return r; /* not taken */
		}
		if (kpnp_input_check(&in->cur, body, ctx, in->row) != KPNP_OK) {
			return kpnp_session_fail(s, KPNP_DIAG_INPUT_BAD, t);
		}
	}
	if (kpnp_snap_num_lt(in->sent, in->cur.snap)) {
		return kpnp_session_fail(s, KPNP_DIAG_ACK_AHEAD, t);
	}
	if (input_order(in)) {
		in->acked = in->cur.snap;
		in->has_acked = !kpnp_snap_num_is_none(in->cur.snap);
	} else {
		kpnp_session_note(s, KPNP_DIAG_INPUT_OLD, t);
	}
	input_commands(s, in, body, ctx);
	return KPNP_OK;
}

kpnp_result kpnp_session_input_next_event(kpnp_session *s, kpnp_session_event *out)
{
	struct kpnp_session_input *in = input_of(s);
	kpnp_cmd_num num = kpnp_cmd_num_of(0u);
	size_t len = 0u;
	kpnp_result r;

	if (!in->cursor_on) {
		return KPNP_E_STATE;
	}
	r = kpnp_input_cursor_next(&in->cur, kpnp_session_decl_rec_ctx(s), in->row, &num);
	if (r == KPNP_OK) {
		r = kpnp_input_alone(in->cls, in->row, kpnp_mspan_of(in->out, in->out_cap), &len);
	}
	in->cursor_on = r == KPNP_OK && in->cur.it.left > 0u;
	if (r != KPNP_OK) {
		return KPNP_E_STATE; /* the body was checked whole and out holds any record of the class */
	}
	memset(out, 0, sizeof *out);
	out->kind = KPNP_SESEV_INPUT;
	out->cmd = num;
	out->record = kpnp_span_of(in->out, len);
	in->has_given = true;
	in->given = num;
	kpnp_session_hold_applied(s, num);
	return KPNP_OK;
}

bool kpnp_session_input_waiting(const kpnp_session *s)
{
	return input_of(s)->cursor_on;
}

/* ---- a client's commands ---- */

/* The ring keeps the commands of the current level once its ENTER is sent, in level_arena. */
static kpnp_result client_ring(kpnp_session *s, struct kpnp_session_input *in, const kpnp_class *cls)
{
	size_t need = kpnp_input_ring_need(cls);
	void *p = NULL;
	kpnp_result r;

	if (in->ring.cls == cls) {
		return KPNP_OK;
	}
	if (need == SIZE_MAX) {
		return KPNP_E_NOMEM;
	}
	r = kpnp_arena_alloc(s->level_arena, need != 0u ? need : 1u, _Alignof(kpnp_wval), &p);
	if (r == KPNP_OK) {
		kpnp_input_ring_level(&in->ring, cls, p);
	}
	return r;
}

/* The checks of a client's INPUT before anything is written: the gate, the side and a level. */
static kpnp_result client_gate(const kpnp_session *s, kpnp_time_us now)
{
	kpnp_result r = kpnp_session_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (s->side != KPNP_FROM_CLIENT) {
		return KPNP_E_INVALID;
	}
	return kpnp_level_serial_is_none(kpnp_signon_serial(s->signon)) ? KPNP_E_STATE : KPNP_OK;
}

/* Where a client's INPUT body is written: the scratch, at most the largest direct body at the peer's mtu. */
static kpnp_mspan body_room(const kpnp_session *s, const kpnp_session_send_room *room)
{
	kpnp_mspan out = kpnp_session_scratch(s);

	out.n = room->direct_max < out.n ? room->direct_max : out.n;
	return out;
}

/* A body of len bytes written in out: KPNP_E_LIMIT when the writer found out too short (r KPNP_E_BUFFER), and
   KPNP_E_BUFFER when the direct queue has no room for it; else r. */
static kpnp_result body_fits(kpnp_result r, size_t len, const kpnp_session_send_room *room)
{
	if (r == KPNP_E_BUFFER) {
		return KPNP_E_LIMIT; /* the body does not fit a datagram of the peer's */
	}
	if (r == KPNP_OK && kpnp_size_add(len, room->entry) > room->room) {
		return KPNP_E_BUFFER;
	}
	return r;
}

/* The INPUT body of len bytes in out, which names the newest snapshot held, goes as a direct message at now. */
static void send_input(kpnp_session *s, kpnp_mspan out, size_t len, kpnp_time_us now)
{
	kpnp_session_action *a;

	s->now = now;
	(void)kpnp_session_snap_rx_ack(s, &input_of(s)->told); /* what snap_held gave the body */
	input_of(s)->seen = kpnp_snap_num_of(0u);
	(void)kpnp_session_snap_rx_newest(s, &input_of(s)->seen);
	a = kpnp_session_act(s, KPNP_SACT_SEND_DIRECT, kpnp_msg_type_of(KPNP_MSG_INPUT));
	a->body = kpnp_span_of(out.p, len);
	if (!kpnp_time_add(now, input_life, &a->expires)) {
		a->expires = kpnp_time_never();
	}
}

/* 8.3: the newest snapshot held complete, 0 when none is. */
static kpnp_snap_num snap_held(const kpnp_session *s)
{
	kpnp_snap_num snap = kpnp_snap_num_of(0u);

	(void)kpnp_session_snap_rx_ack(s, &snap);
	return snap;
}

kpnp_result kpnp_session_input_command(kpnp_session *s, const kpnp_wval *row, const kpnp_session_send_room *room,
	kpnp_time_us now, kpnp_cmd_num *num)
{
	struct kpnp_session_input *in;
	const kpnp_rec_ctx *ctx;
	const kpnp_class *cls;
	kpnp_mspan out;
	size_t len = 0u;
	bool entered;
	kpnp_cmd_num next = kpnp_cmd_num_of(0u);
	kpnp_result r = client_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (row == NULL || room == NULL || num == NULL) {
		return KPNP_E_INVALID;
	}
	ctx = kpnp_session_decl_rec_ctx(s);
	cls = ctx != NULL ? ctx->input_class : NULL;
	if (cls == NULL) {
		return KPNP_E_STATE;
	}
	in = input_of(s);
	entered = kpnp_signon_phase_of(s->signon) == KPNP_PHASE_PLAYING; /* REQ-INPUT-014: a count of 0 before */
	if (entered) {
		r = client_ring(s, in, cls);
		if (r != KPNP_OK) {
			return r;
		}
	}
	out = body_room(s, room);
	r = kpnp_input_write(&in->ring, kpnp_signon_serial(s->signon), snap_held(s), entered ? row : NULL, out, &len);
	r = body_fits(r, len, room);
	if (r == KPNP_OK) {
		next = kpnp_input_ring_next(&in->ring);
		r = kpnp_input_ring_put(&in->ring, entered ? row : NULL);
	}
	if (r == KPNP_OK) {
		send_input(s, out, len, now);
		*num = next;
	}
	return r;
}

kpnp_result kpnp_session_input_ack(kpnp_session *s, const kpnp_session_send_room *room, kpnp_time_us now)
{
	kpnp_mspan out;
	size_t len = 0u;
	kpnp_result r = client_gate(s, now);

	if (r != KPNP_OK) {
		return r;
	}
	if (room == NULL) {
		return KPNP_E_INVALID;
	}
	out = body_room(s, room);
	r = kpnp_input_write_ack(&input_of(s)->ring, kpnp_signon_serial(s->signon), snap_held(s), out, &len);
	r = body_fits(r, len, room);
	if (r == KPNP_OK) {
		send_input(s, out, len, now);
	}
	return r;
}

/* ---- the seams ---- */

bool kpnp_session_input_newest(const kpnp_session *s, kpnp_seq *dgram)
{
	const struct kpnp_session_input *in = input_of(s);

	if (!in->has_newest) {
		return false;
	}
	*dgram = in->newest;
	return true;
}

bool kpnp_session_input_acked(const kpnp_session *s, kpnp_snap_num *out)
{
	const struct kpnp_session_input *in = input_of(s);

	if (!in->has_acked) {
		return false;
	}
	*out = in->acked;
	return true;
}

bool kpnp_session_input_given(const kpnp_session *s, kpnp_cmd_num *out)
{
	const struct kpnp_session_input *in = input_of(s);

	if (!in->has_given) {
		return false;
	}
	*out = in->given;
	return true;
}

bool kpnp_session_input_snap_seen(const kpnp_session *s, kpnp_snap_num *out)
{
	const struct kpnp_session_input *in = s->cli != NULL ? input_of(s) : NULL;

	if (in == NULL || kpnp_snap_num_is_none(in->seen)) {
		return false;
	}
	*out = in->seen;
	return true;
}

bool kpnp_session_input_snap_told(const kpnp_session *s, kpnp_snap_num *out)
{
	const struct kpnp_session_input *in = s->cli != NULL ? input_of(s) : NULL;

	if (in == NULL || kpnp_snap_num_is_none(in->told)) {
		return false;
	}
	*out = in->told;
	return true;
}
