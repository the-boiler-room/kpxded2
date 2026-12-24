/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's recording of its connection (kpnp/kpnp.h, 13).

   One block holds the file as it is written, from its signature, and beside it the record being made and the SNAP
   parts held. The whole records waiting for kpnp_client_demo_take lie at the front, len bytes. After them comes the
   run: the messages of one datagram that share a place, framed one after the other behind room for a header, so that
   the header is written in front of them when the run ends (a record of kind 3 for stream 0, of kind 4 for direct
   messages); records written ahead of the run's own (the parts of a snapshot it completes) lie between the whole
   records and the run. The parts held lie at the other end of the block, the one received first highest, each as its
   framed message followed by its length. A record or a part that finds no room ends the recording without its record
   of kind 5, which has room of its own kept back.

   The pump's tap (kpnp_endpump.h) calls kpnp_cli_demo_tap for each message the session took, after the session read
   it and before the pump drains it, while m->body is valid, and with a NULL message when the datagram's messages are
   all handed up. */

#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_bytes.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_files.h"
#include "conn/kpnp_session_snap_rx.h"
#include "endpoint/kpnp_client_impl.h"
#include "kpnp/codec/control.h"
#include "kpnp/codec/decl.h"
#include "kpnp/codec/demofmt.h"
#include "kpnp/codec/frame.h"
#include "kpnp/codec/payload.h"
#include "kpnp/codec/prim.h"
#include "sm/kpnp_params.h"
#include "sm/kpnp_schema.h"
#include "sm/kpnp_signon.h"

/* A record's header: three varints. */
#define HEAD_MAX (3u * KPNP_VARINT_MAX_BYTES)
/* A message's header, its type and length. */
#define FRAME_MAX (2u * KPNP_VARINT_MAX_BYTES)
/* The longest body of a record of kind 4 (5.5), and the length at which the start set's run is cut. */
#define RUN_MAX 65535u
/* The kinds of records (13). */
#define KIND_CLIENT_HELLO 1u
#define KIND_SERVER_HELLO 2u
#define KIND_S0 3u
#define KIND_DIRECT 4u
/* The datagram number of the messages the recorder writes itself: below the first a connection numbers. */
#define START_SEQ 0u
/* What a default budget keeps beyond the start set, the window and the parts: one datagram of the largest size. */
#define DGRAM_SLACK 65535u

struct kpnp_cli_demo {
	kpnp_endmem_layout l;    /* the block this struct heads */
	uint8_t *buf;
	size_t cap;              /* buf's bytes */
	size_t len;              /* the whole records waiting, the signature first until the first take */
	size_t pre;              /* the records written ahead of the run, after len */
	size_t run_n;            /* the run's body bytes; they begin HEAD_MAX bytes after len + pre */
	size_t held_lo;          /* the parts held lie from here to cap; cap: none */
	size_t held_n;
	uint64_t held_num;       /* their snapshot's number */
	kpnp_time_us last;       /* the time of the record before the run */
	kpnp_time_us run_at;     /* the time of the run's datagram: the first run's for every run of one datagram */
	kpnp_seq run_seq;        /* its datagram; the datagram of the run before while none is made */
	uint32_t run_kind;       /* 0: no run */
	bool run_snap;           /* the run holds a SNAP */
	bool sig;                /* the signature is still at the front of the file */
	bool ended;              /* no more records: kind 5 written, or the room gone */
	bool nomem_due;          /* the room is gone, and kpnp_client_demo_take has not said so yet */
};

/* ---- room ---- */

/* The bytes the run takes, with its header's place. */
static size_t run_extent(const kpnp_cli_demo *d)
{
	return d->pre + (d->run_kind != 0u ? HEAD_MAX + d->run_n : 0u);
}

/* The bytes still free for records and parts, with room for the record of kind 5 kept back. */
static size_t room_of(const kpnp_cli_demo *d)
{
	size_t need = kpnp_size_add(kpnp_size_add(d->len, run_extent(d)), HEAD_MAX);

	return need <= d->held_lo ? d->held_lo - need : 0u;
}

static void held_drop(kpnp_cli_demo *d)
{
	d->held_lo = d->cap;
	d->held_n = 0u;
}

/* The room is gone: the recording ends where it is, without its record of kind 5, and says so once. false. */
static bool fail(kpnp_cli_demo *d)
{
	held_drop(d);
	d->run_kind = 0u;
	d->pre = 0u;
	d->run_n = 0u;
	d->ended = true;
	d->nomem_due = true;
	return false;
}

/* The time of a record of the datagram at `at`: what has passed since the record before, which `at` becomes. */
static uint64_t time_to(kpnp_cli_demo *d, kpnp_time_us at)
{
	uint64_t t = kpnp_time_since(at, d->last).v;

	if (kpnp_time_lt(d->last, at)) {
		d->last = at;
	}
	return t;
}

/* ---- records ---- */

/* One whole record at the end of the file, when no run is being made. The record of kind 5 may use the room kept for
   it. */
static bool rec_put(kpnp_cli_demo *d, uint64_t kind, uint64_t time_us, kpnp_span body)
{
	kpnp_demo_record r;
	size_t n = 0u;
	size_t room = kind == KPNP_DEMO_KIND_END ? d->held_lo - d->len : room_of(d);

	memset(&r, 0, sizeof r);
	r.size = (uint32_t)sizeof r;
	r.kind = kind;
	r.time_us = time_us;
	r.body = body;
	if (kpnp_demo_record_write(&r, kpnp_mspan_of(d->buf + d->len, room), &n) != KPNP_OK) {
		return fail(d);
	}
	d->len += n;
	return true;
}

/* The run ends as a record: its header written in front of its body. */
static void run_flush(kpnp_cli_demo *d)
{
	uint8_t head[HEAD_MAX];
	uint8_t *at = d->buf + d->len + d->pre;
	size_t used = 0u;
	size_t one = 0u;

	if (d->run_kind == 0u) {
		return;
	}
	if (d->run_n != 0u) {
		(void)kpnp_varint_encode(d->run_kind, kpnp_mspan_of(head, sizeof head), &one);
		used = one;
		(void)kpnp_varint_encode(time_to(d, d->run_at), kpnp_mspan_of(head + used, sizeof head - used), &one);
		used += one;
		(void)kpnp_varint_encode(d->run_n, kpnp_mspan_of(head + used, sizeof head - used), &one);
		used += one;
		memmove(at + used, at + HEAD_MAX, d->run_n);
		memcpy(at, head, used);
	}
	d->len += d->pre + used + d->run_n;
	d->pre = 0u;
	d->run_n = 0u;
	d->run_kind = 0u;
	d->run_snap = false;
}

/* The run of the datagram seq at `at`, of kind (3 or 4): the run going on when it is of that kind and datagram,
   else a new one after the run before is written. */
static bool run_begin(kpnp_cli_demo *d, uint32_t kind, kpnp_seq seq, kpnp_time_us at)
{
	if (d->run_kind != 0u && (d->run_kind != kind || !kpnp_seq_eq(d->run_seq, seq))) {
		run_flush(d);
	}
	if (d->run_kind != 0u) {
		return true;
	}
	if (room_of(d) < HEAD_MAX) {
		return fail(d);
	}
	if (!kpnp_seq_eq(d->run_seq, seq)) {
		d->run_at = at; /* a later run of the same datagram keeps its time, so that its record's is 0 (13) */
	}
	d->run_kind = kind;
	d->run_seq = seq;
	d->run_n = 0u;
	d->pre = 0u;
	d->run_snap = false;
	return true;
}

/* The message m into the run of its datagram at `at`, of kind. The start set's run is cut at RUN_MAX. */
static bool run_add(kpnp_cli_demo *d, kpnp_time_us at, uint32_t kind, const kpnp_delivery_msg *m)
{
	size_t used = 0u;

	if (d->run_kind != 0u && kpnp_seq_eq(m->seq, kpnp_seq_of(START_SEQ)) &&
	    kpnp_size_add(d->run_n, kpnp_size_add(m->body.n, FRAME_MAX)) > RUN_MAX) {
		run_flush(d);
	}
	if (!run_begin(d, kind, m->seq, at)) {
		return false;
	}
	if (kpnp_frame_write(m->type, m->body,
	                     kpnp_mspan_of(d->buf + d->len + d->pre + HEAD_MAX + d->run_n, room_of(d)), &used) !=
	    KPNP_OK) {
		return fail(d);
	}
	d->run_n += used;
	return true;
}

/* ---- SNAP parts held (8.4) ---- */

/* The held part whose entry ends at pos: its framed message, and its length in *fs. */
static const uint8_t *held_at(const kpnp_cli_demo *d, size_t pos, size_t *fs)
{
	uint32_t v;

	memcpy(&v, d->buf + pos - sizeof v, sizeof v);
	*fs = v;
	return d->buf + pos - sizeof v - v;
}

/* The part of snapshot num that the SNAP m is, held until the snapshot is complete, after the parts of it held. */
static bool held_part(kpnp_cli_demo *d, const kpnp_delivery_msg *m, uint64_t num)
{
	size_t fs = kpnp_size_add(kpnp_size_add(kpnp_varint_size(m->type.v), kpnp_varint_size(m->body.n)), m->body.n);
	size_t need = kpnp_size_add(fs, sizeof(uint32_t));
	size_t used = 0u;
	uint32_t fs32;
	size_t lo;

	if (room_of(d) < need || fs > UINT32_MAX) {
		return fail(d);
	}
	lo = d->held_lo - need;
	if (kpnp_frame_write(m->type, m->body, kpnp_mspan_of(d->buf + lo, fs), &used) != KPNP_OK || used != fs) {
		return fail(d);
	}
	fs32 = (uint32_t)fs;
	memcpy(d->buf + lo + fs, &fs32, sizeof fs32);
	d->held_lo = lo;
	d->held_n++;
	d->held_num = num;
	return true;
}

/* The bytes the parts held take as records of kind 4, the first with time t, the rest 0. */
static size_t held_size(const kpnp_cli_demo *d, uint64_t t)
{
	size_t pos = d->cap;
	size_t total = 0u;
	size_t i;

	for (i = 0u; i < d->held_n; i++) {
		size_t fs;
		size_t head;

		(void)held_at(d, pos, &fs);
		head = kpnp_varint_size(KIND_DIRECT) + kpnp_varint_size(i == 0u ? t : 0u) + kpnp_varint_size(fs);
		total = kpnp_size_add(total, kpnp_size_add(head, fs));
		pos -= fs + sizeof(uint32_t);
	}
	return total;
}

/* The parts held as records of kind 4, each of its own in the order received, written from buf + at. */
static bool held_write(kpnp_cli_demo *d, size_t at, uint64_t t)
{
	size_t pos = d->cap;
	size_t i;

	for (i = 0u; i < d->held_n; i++) {
		kpnp_demo_record r;
		size_t fs;
		size_t n = 0u;
		const uint8_t *frame = held_at(d, pos, &fs);

		memset(&r, 0, sizeof r);
		r.size = (uint32_t)sizeof r;
		r.kind = KIND_DIRECT;
		r.time_us = i == 0u ? t : 0u;
		r.body = kpnp_span_of(frame, fs);
		if (kpnp_demo_record_write(&r, kpnp_mspan_of(d->buf + at, d->held_lo - at), &n) != KPNP_OK) {
			return false;
		}
		at += n;
		pos -= fs + sizeof(uint32_t);
	}
	return true;
}

/* The parts held written ahead of the run, which holds no SNAP: the first with the run's time, so that the run's own
   record has 0. */
static bool held_insert(kpnp_cli_demo *d)
{
	uint64_t t = time_to(d, d->run_at);
	size_t h = held_size(d, t);
	size_t base = d->len + d->pre;

	if (h > room_of(d)) {
		return fail(d);
	}
	memmove(d->buf + base + h + HEAD_MAX, d->buf + base + HEAD_MAX, d->run_n);
	if (!held_write(d, base, t)) {
		return fail(d);
	}
	d->pre += h;
	held_drop(d);
	return true;
}

/* The SNAP m completes its snapshot: the parts held, every earlier part of it, come first, then the SNAP in the
   record of its datagram. */
static bool snap_done(kpnp_cli_demo *d, const kpnp_delivery_msg *m, kpnp_time_us now)
{
	if (d->held_n != 0u) {
		if (d->run_kind != 0u && d->run_snap) {
			run_flush(d); /* the parts go before this SNAP, and after the SNAP that came before */
		}
		if (!run_begin(d, KIND_DIRECT, m->seq, now) || !held_insert(d)) {
			return false;
		}
	}
	if (!run_add(d, now, KIND_DIRECT, m)) {
		return false;
	}
	d->run_snap = true;
	return true;
}

/* A SNAP of the current level, as the session read it (13, 8.4): one discarded changes nothing; one taken that did
   not complete its snapshot is held; one that completed it is written in the record of its datagram after the parts
   held. The parts held are those of the snapshot the decoder builds: one of another snapshot taken means the
   decoder gave them up. While the client waits for a snapshot with no base, the SNAPs that cannot be the first of
   the recording are left out (kpnp_session_snap_rx_recordable). */
static bool snap_msg(kpnp_client *c, kpnp_cli_demo *d, const kpnp_delivery_msg *m, kpnp_time_us now)
{
	const kpnp_level *lv = kpnp_session_level_current(c->conn.sess);
	kpnp_session_snap_did did = kpnp_session_snap_rx_did(c->conn.sess);
	kpnp_level_serial serial;
	kpnp_snap_num num;
	kpnp_snap_num base;
	kpnp_span rest;

	if (lv == NULL || kpnp_serial_body_read(m->body, &serial, &rest) != KPNP_OK || serial.v != lv->serial.v ||
	    kpnp_snap_base(m->body, &num, &base) != KPNP_OK) {
		return true; /* of no level the client holds */
	}
	if (did != KPNP_SESSION_SNAP_TAKEN && did != KPNP_SESSION_SNAP_COMPLETE) {
		return true; /* discarded: what the client holds is as it was */
	}
	if (d->held_n != 0u && num.v != d->held_num) {
		held_drop(d); /* the decoder builds one snapshot at a time */
	}
	if (!kpnp_session_snap_rx_recordable(c->conn.sess, num, base)) {
		return true;
	}
	return did == KPNP_SESSION_SNAP_TAKEN ? held_part(d, m, num.v) : snap_done(d, m, now);
}

/* ---- the tap ---- */

/* A message the session took, but the server's HELLO, into the record of its datagram. S1 (FILEDATA) is not
   recorded. */
static bool tap_msg(kpnp_client *c, kpnp_cli_demo *d, const kpnp_delivery_msg *m, kpnp_time_us now)
{
	if (m->place == KPNP_PLACE_S1) {
		return true;
	}
	if (m->type.v == KPNP_MSG_SNAP && m->place == KPNP_PLACE_D) {
		return snap_msg(c, d, m, now);
	}
	if (m->type.v == KPNP_MSG_LEVEL) {
		held_drop(d); /* parts of a level before */
	}
	return run_add(d, now, m->place == KPNP_PLACE_S0 ? KIND_S0 : KIND_DIRECT, m);
}

/* 13: the server's HELLO body, kept from the connection's start. */
static void hello_keep(kpnp_client *c, const kpnp_delivery_msg *m, kpnp_result r)
{
	if (r == KPNP_OK && c->hellos.peer_n == 0u && m->body.p != NULL && m->body.n <= sizeof c->hellos.peer) {
		memcpy(c->hellos.peer, m->body.p, m->body.n);
		c->hellos.peer_n = m->body.n;
	}
}

void kpnp_cli_demo_tap(void *owner, const kpnp_delivery_msg *m, kpnp_result r, kpnp_time_us now)
{
	kpnp_client *c = owner;
	kpnp_cli_demo *d = c->demo;

	if (m == NULL) {
		if (d != NULL && !d->ended) {
			run_flush(d); /* only a run waiting: more than one call, or none, is harmless */
		}
		return;
	}
	if (m->type.v == KPNP_MSG_HELLO && m->place == KPNP_PLACE_S0) {
		hello_keep(c, m, r);
		return;
	}
	if (d != NULL && !d->ended && r == KPNP_OK) {
		(void)tap_msg(c, d, m, now); /* a refusal ends the recording: take says so */
	}
}

/* ---- the ends ---- */

/* The record of kind 5 ends the file at `now`. */
static void finish(kpnp_cli_demo *d, kpnp_time_us now)
{
	run_flush(d);
	held_drop(d);
	(void)rec_put(d, KPNP_DEMO_KIND_END, time_to(d, now), kpnp_span_of(NULL, 0u));
	d->ended = true;
}

void kpnp_cli_demo_open(kpnp_client *c)
{
	size_t n = 0u;
	kpnp_result r = kpnp_params_write_hello(kpnp_session_params(c->conn.sess),
	                                        kpnp_mspan_of(c->hellos.own, sizeof c->hellos.own), &n);

	c->hellos.own_n = r == KPNP_OK ? n : 0u;
}

void kpnp_cli_demo_closed(kpnp_client *c)
{
	if (c->demo != NULL && !c->demo->ended) {
		finish(c->demo, c->now);
	}
}

void kpnp_cli_demo_free(kpnp_client *c)
{
	if (c->demo != NULL) {
		kpnp_endmem_layout l = c->demo->l;

		kpnp_endmem_free(&c->mem.alloc, c->demo, &l);
		c->demo = NULL;
	}
}

/* 13 */
kpnp_result kpnp_client_demo_stop(kpnp_client *c)
{
	kpnp_result r;

	if (c == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_cli_live(c);
	if (r != KPNP_OK) {
		return r;
	}
	if (c->demo == NULL || c->demo->ended) {
		return KPNP_E_STATE;
	}
	finish(c->demo, c->now);
	return KPNP_OK;
}

/* ---- take ---- */

/* The bytes of the whole records at the front of the file that fit cap (the signature goes with the first record);
   0, with *need the room the first one takes, when not even that fits. */
static size_t take_size(const kpnp_cli_demo *d, size_t cap, size_t *need)
{
	size_t pos = d->sig ? KPNP_DEMO_SIGNATURE_LEN : 0u;
	size_t fit = 0u;

	*need = 0u;
	while (pos < d->len) {
		kpnp_demo_head h;
		size_t used = 0u;
		size_t end;

		memset(&h, 0, sizeof h);
		h.size = (uint32_t)sizeof h;
		if (kpnp_demo_head_read(kpnp_span_of(d->buf + pos, d->len - pos), &h, &used) != KPNP_OK) {
			break; /* a record is written whole: not expected */
		}
		end = pos + used + (size_t)h.length;
		if (end > cap) {
			*need = fit == 0u ? end : 0u;
			break;
		}
		fit = end;
		pos = end;
	}
	return fit;
}

/* 13 */
kpnp_result kpnp_client_demo_take(kpnp_client *c, kpnp_mspan buf, size_t *len)
{
	kpnp_cli_demo *d;
	size_t need = 0u;
	size_t n;

	if (c == NULL || len == NULL || !kpnp_mspan_valid(buf)) {
		return KPNP_E_INVALID;
	}
	*len = 0u;
	d = c->demo;
	if (d == NULL) {
		return KPNP_E_STATE;
	}
	n = take_size(d, buf.n, &need);
	if (n == 0u && need != 0u) {
		*len = need;
		return KPNP_E_BUFFER;
	}
	if (n == 0u) {
		if (!d->nomem_due) {
			return KPNP_EMPTY;
		}
		d->nomem_due = false;
		return KPNP_E_NOMEM;
	}
	memcpy(buf.p, d->buf, n);
	memmove(d->buf, d->buf + n, d->len - n + run_extent(d));
	d->len -= n;
	d->sig = false;
	*len = n;
	return KPNP_OK;
}

/* ---- start ---- */

/* What the start set is written to: the run of the recording, or, with no recording yet, a count of its bytes. */
typedef struct start_out {
	kpnp_cli_demo *d; /* NULL: count */
	kpnp_time_us now;
	size_t bytes;
} start_out;

static bool emit(start_out *x, kpnp_msg_type t, kpnp_span body)
{
	kpnp_delivery_msg m;

	if (x->d == NULL) {
		x->bytes = kpnp_size_add(x->bytes, kpnp_size_add(body.n, FRAME_MAX));
		return true;
	}
	memset(&m, 0, sizeof m);
	m.type = t;
	m.place = KPNP_PLACE_S0;
	m.body = body;
	m.seq = kpnp_seq_of(START_SEQ);
	return run_add(x->d, x->now, KIND_S0, &m);
}

/* 12.1: entry i of the manifest the client holds. */
static kpnp_result manifest_at(void *user, size_t i, kpnp_manifest_item *out)
{
	const kpnp_schema_walks *u = user;
	const kpnp_client *c = u->owner;

	if (i > UINT32_MAX) {
		return KPNP_E_INVALID;
	}
	return kpnp_session_files_item(c->conn.sess, kpnp_entry_ix_of((uint32_t)i), out);
}

/* 7.1, 7.2, 7.5, 8.5, 12.1: LEVEL, MANIFEST, TABLEDEF, CLASSDEF, TABLESET and BASELINE as the client holds them, in
   the order the writer gives, within the client's own limits. */
static bool emit_decl(kpnp_client *c, const kpnp_level *lv, start_out *x, kpnp_mspan scratch)
{
	const kpnp_param_limits *own = &c->offer.own;
	kpnp_schema_walks u;
	kpnp_decl_set set;
	kpnp_decl_cursor cur;

	kpnp_schema_decl_set(kpnp_session_decl_schema(c->conn.sess), c, own->max_entities, &u, &set);
	set.level = lv;
	set.max_message = own->max_message;
	set.max_manifest = own->max_manifest;
	set.manifest_count = kpnp_session_files_count(c->conn.sess);
	set.manifest_at = manifest_at;
	memset(&cur, 0, sizeof cur);
	cur.size = (uint32_t)sizeof cur;
	if (kpnp_decl_cursor_init(&cur) != KPNP_OK) {
		return false;
	}
	for (;;) {
		kpnp_msg_type t;
		size_t n = 0u;
		kpnp_result r = kpnp_decl_write_next(&set, &cur, &t, scratch, &n);

		if (r == KPNP_EMPTY) {
			return true;
		}
		if (r != KPNP_OK || !emit(x, t, kpnp_span_of(scratch.p, n))) {
			return false;
		}
	}
}

/* 11.1: READY, when the client has read it. */
static bool emit_ready(const kpnp_client *c, const kpnp_level *lv, start_out *x, kpnp_mspan scratch)
{
	kpnp_signon_phase ph = kpnp_signon_phase_of(kpnp_session_signon(c->conn.sess));
	size_t n = 0u;

	if (ph != KPNP_PHASE_READY && ph != KPNP_PHASE_PLAYING) {
		return true;
	}
	if (kpnp_serial_body_write(lv->serial, kpnp_span_of(NULL, 0u), scratch, &n) != KPNP_OK) {
		return false;
	}
	return emit(x, kpnp_msg_type_of(KPNP_MSG_READY), kpnp_span_of(scratch.p, n));
}

/* 4.6: the server's PARAM, with the rate and the "snap_usec" it sent, when it sent either. */
static bool emit_param(const kpnp_client *c, start_out *x, kpnp_mspan scratch)
{
	const kpnp_params *p = kpnp_session_params(c->conn.sess);
	kpnp_param m;
	kpnp_rate rate;
	kpnp_dur_us snap;
	size_t n = 0u;

	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	if (kpnp_params_peer_rate_sent(p, &rate)) {
		m.present |= kpnp_pid_bit(KPNP_PID_RATE);
		m.rate = rate;
	}
	if (kpnp_params_peer_snap_sent(p, &snap)) {
		m.present |= kpnp_pid_bit(KPNP_PID_SNAP_USEC);
		m.snap_usec = snap.v;
	}
	if (m.present == 0u) {
		return true;
	}
	if (kpnp_param_write(&m, KPNP_FROM_SERVER, scratch, &n) != KPNP_OK) {
		return false;
	}
	return emit(x, kpnp_msg_type_of(KPNP_MSG_PARAM), kpnp_span_of(scratch.p, n));
}

/* 13: what a recording starts with after the two HELLO records: during a level its declarations, READY and the
   server's PARAM; else the server's PARAM alone. */
static bool start_msgs(kpnp_client *c, start_out *x, kpnp_mspan scratch)
{
	const kpnp_level *lv = kpnp_session_level_current(c->conn.sess);

	if (lv != NULL && !(emit_decl(c, lv, x, scratch) && emit_ready(c, lv, x, scratch))) {
		return false;
	}
	return emit_param(c, x, scratch);
}

static size_t narrow(uint64_t v)
{
	return v > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)v;
}

/* The default budget: the start set, the client's window, max_parts datagrams of its mtu twice (when a snapshot
   completes, its parts are written as records while they are still held) and one datagram more. */
static size_t default_budget(const kpnp_client *c, const start_out *x)
{
	const kpnp_param_limits *own = &c->offer.own;
	size_t heads = kpnp_size_add(KPNP_DEMO_SIGNATURE_LEN, kpnp_size_mul(3u, HEAD_MAX));
	size_t hellos = kpnp_size_add(c->hellos.own_n, c->hellos.peer_n);
	size_t runs = kpnp_size_mul(x->bytes / RUN_MAX + 1u, HEAD_MAX);
	size_t parts = kpnp_size_mul(2u, kpnp_size_mul(narrow(own->max_parts), kpnp_size_add(own->mtu, HEAD_MAX)));
	size_t sum = kpnp_size_add(kpnp_size_add(heads, hellos), kpnp_size_add(x->bytes, runs));

	sum = kpnp_size_add(sum, kpnp_size_add(narrow(own->window), parts));
	return kpnp_size_add(sum, DGRAM_SLACK);
}

/* The block of a recording of cap bytes, with its struct at the front: NULL when the allocator has none. */
static kpnp_cli_demo *demo_alloc(kpnp_client *c, size_t cap)
{
	kpnp_endmem_layout l = {0u};
	size_t at = kpnp_endmem_place(&l, 1u, sizeof(kpnp_cli_demo), _Alignof(kpnp_cli_demo));
	size_t buf = kpnp_endmem_place(&l, cap, 1u, 1u);
	void *blk = kpnp_endmem_block(&c->mem.alloc, &l);
	kpnp_cli_demo *d;

	if (blk == NULL) {
		return NULL;
	}
	d = kpnp_endmem_at(blk, at); /* at is 0, so the block is given back through the struct */
	d->l = l;
	d->buf = kpnp_endmem_at(blk, buf);
	d->cap = cap;
	d->held_lo = cap;
	return d;
}

/* The signature and the two HELLO records, from time `now`. */
static bool demo_head(const kpnp_client *c, kpnp_cli_demo *d, kpnp_time_us now)
{
	size_t n = 0u;

	if (kpnp_demo_signature_write(kpnp_mspan_of(d->buf, d->cap), &n) != KPNP_OK) {
		return fail(d);
	}
	d->len = n;
	d->sig = true;
	d->last = now;
	d->run_at = now; /* the start set's runs: their datagram number is the first a run has (START_SEQ) */
	return rec_put(d, KIND_CLIENT_HELLO, 0u, kpnp_span_of(c->hellos.own, c->hellos.own_n)) &&
	       rec_put(d, KIND_SERVER_HELLO, 0u, kpnp_span_of(c->hellos.peer, c->hellos.peer_n));
}

/* The recording of budget bytes (0: the default, from the start set's size), its start written: NULL when it does not
   fit. */
static kpnp_cli_demo *start_block(kpnp_client *c, kpnp_mspan scratch, size_t budget, kpnp_time_us now)
{
	start_out x;
	kpnp_cli_demo *d;

	memset(&x, 0, sizeof x);
	x.now = now;
	if (budget == 0u) {
		if (!start_msgs(c, &x, scratch)) {
			return NULL;
		}
		budget = default_budget(c, &x);
	}
	d = demo_alloc(c, budget);
	if (d == NULL) {
		return NULL;
	}
	x.d = d;
	if (demo_head(c, d, now) && start_msgs(c, &x, scratch)) {
		run_flush(d);
	} else {
		(void)fail(d);
	}
	if (d->ended) {
		kpnp_endmem_layout l = d->l;

		kpnp_endmem_free(&c->mem.alloc, d, &l);
		return NULL;
	}
	return d;
}

/* 13 */
static kpnp_result start_new(kpnp_client *c, size_t budget, kpnp_time_us now)
{
	kpnp_endmem_layout sl = {0u};
	size_t n = narrow(c->offer.own.max_message);
	size_t at = kpnp_endmem_place(&sl, n != 0u ? n : 1u, 1u, 1u);
	void *scratch = kpnp_endmem_block(&c->mem.alloc, &sl);
	kpnp_cli_demo *d;

	if (scratch == NULL) {
		return KPNP_E_NOMEM;
	}
	d = start_block(c, kpnp_mspan_of(kpnp_endmem_at(scratch, at), n), budget, now);
	kpnp_endmem_free(&c->mem.alloc, scratch, &sl);
	if (d == NULL) {
		return KPNP_E_NOMEM;
	}
	kpnp_cli_demo_free(c);
	c->demo = d;
	if (kpnp_session_level_current(c->conn.sess) != NULL) {
		kpnp_session_snap_rx_want_nobase(c->conn.sess); /* 8.3: the first snapshot of the file has no base */
	}
	return KPNP_OK;
}

/* 13 */
kpnp_result kpnp_client_demo_start(kpnp_client *c, size_t budget, kpnp_time_us now)
{
	kpnp_result r;

	if (c == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_cli_call_ok(c, now);
	if (r == KPNP_OK) {
		r = kpnp_cli_live(c);
	}
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state != KPNP_CLI_KPNP || !c->connected || c->hellos.own_n == 0u || c->hellos.peer_n == 0u) {
		return KPNP_E_STATE; /* before KPNP_CEV_CONNECTED */
	}
	if (c->demo != NULL && (!c->demo->ended || c->demo->len != 0u)) {
		return KPNP_E_STATE; /* one runs, or its bytes wait to be taken */
	}
	if (c->values_budget == 0u && kpnp_session_level_current(c->conn.sess) != NULL) {
		return KPNP_E_STATE; /* 13: the level's table values are not kept (keep_table_values) */
	}
	return start_new(c, budget, now);
}
