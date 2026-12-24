/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The client's events: the session's turned into the client's, the ring, next_event and wake.

   The ring never overflows, by construction. One entry is held for the CLOSED event, which is pushed once, when
   the attempt moves from KPNP to ENDED (or from NEW or WORD, by a close). A message event is pushed only by a
   session call or drain, which the client makes only when kpnp_endring_room (capacity - 1 - message events
   waiting) is at least one step, and one step gives at most KPNP_ENDPUMP_STEP - 2 events. The connection's
   messages wait in its delivery while there is no room for a step (back-pressure): next_event hands them up as
   the caller takes events, so no message event is lost. The pump hands the sink an event only while the room is at
   least one and the store has the bytes of the largest event (kpnp_endpump.h, Room), so an event taken from a
   cursor over a message, of which one message can give more than a step, keeps the bound too; the ones that find
   no room wait in the session. A DIAGNOSTIC event is pushed only while the room is at least one, so it keeps the
   same bound. The diagnostic that ends the connection takes no entry: next_event gives
   it from the summary when it reaches the CLOSED event, which it gives at the next call (kpnp_endpump.h). */

#include <string.h>

#include "base/kpnp_arith.h"
#include "conn/kpnp_session_decl.h"
#include "conn/kpnp_session_events.h"
#include "conn/kpnp_session_snap_rx.h"
#include "endpoint/kpnp_client_impl.h"

/* Every text an event carries fits its entry: the reader of CLOSE and the caller's check bound it. A LEVEL's
   texts fit by the offsets of kpnp_client_impl.h, and its reader bounds each. */
_Static_assert(KPNP_CLI_TEXT > KPNP_CLOSE_TEXT_MAX, "an event's inline text holds the longest CLOSE text");

kpnp_cli_event *kpnp_cli_push(kpnp_client *c, uint32_t kind, bool ending)
{
	kpnp_cli_event *e = &c->ev[kpnp_endring_push(&c->ring, ending)];

	memset(e, 0, sizeof *e);
	e->ev.size = (uint32_t)sizeof e->ev;
	e->ev.kind = kind;
	e->ev.demo_time = c->play_time;
	e->ending = ending;
	return e;
}

/* The summary as the connection ends: frozen from it after the accepting answer; before it there is no connection,
   so zeros, version 0 and opened and closed the latest now (kpnp/kpnp.h, kpnp_client_conn_stats). */
static void freeze(kpnp_client *c, const kpnp_endclose *end)
{
	kpnp_endinfo i;

	i.opened = c->answered;
	i.peer = NULL;
	i.version = c->version;
	if (c->state == KPNP_CLI_KPNP) {
		kpnp_endpump_freeze(&c->conn, &i, end, &c->sum);
		return;
	}
	i.opened = c->now;
	i.version = kpnp_proto_ver_of(0u);
	kpnp_endpump_freeze_none(&i, end, c->counts_none, &c->sum); /* a close before the answer ends at the latest now */
}

void kpnp_cli_push_closed(kpnp_client *c, const kpnp_endclose *end)
{
	kpnp_cli_event *e;

	kpnp_cli_demo_closed(c); /* 13: a recording ends with the connection */
	freeze(c, end);
	e = kpnp_cli_push(c, KPNP_CEV_CLOSED, true);
	e->ev.u.closed.reason = end->reason;
	e->ev.u.closed.text = kpnp_endpump_copy(e->text, sizeof e->text, end->text);
	e->ev.u.closed.summary = &c->sum.sum;
	e->ev.u.closed.cause = end->cause;
	e->ev.u.closed.by_peer = end->cause == KPNP_CAUSE_PEER ? 1u : 0u;
	c->state = KPNP_CLI_ENDED;
}

/* 7.1: LEVEL, its texts copied into the entry: the session keeps only the newest level's, and the ring can hold
   the events of two levels. */
static void level_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push(c, KPNP_CEV_LEVEL, false);
	const kpnp_level *lv = v->level;
	uint8_t *t = e->text;

	e->ev.u.level.serial = v->serial;
	e->ev.u.level.tick_len = kpnp_dur_of(lv->tick_usec);
	e->ev.u.level.flags = lv->flags;
	e->ev.u.level.map = kpnp_endpump_copy(t + KPNP_CLI_MAP_AT, KPNP_MAP_MAX, lv->map);
	e->ev.u.level.title = kpnp_endpump_copy(t + KPNP_CLI_TITLE_AT, KPNP_TITLE_MAX, lv->title);
	e->ev.u.level.move_id = kpnp_endpump_copy(t + KPNP_CLI_MOVE_ID_AT, KPNP_MOVE_ID_MAX, lv->move_id);
	e->ev.u.level.player = lv->player;
	e->ev.u.level.game = lv->game;
	e->ev.u.level.movement = lv->movement;
}

/* 7.2: CLASS, as its CLASSDEF declared it, and whether a binding of the caller holds it. */
static void class_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push(c, KPNP_CEV_CLASS, false);
	kpnp_classdef d;

	memset(&d, 0, sizeof d);
	d.size = (uint32_t)sizeof d;
	(void)kpnp_class_info(v->cls, &d); /* a class the session compiled */
	e->ev.u.cls.kind = d.kind;
	e->ev.u.cls.field_count = d.field_count;
	e->ev.u.cls.id = d.id;
	e->ev.u.cls.bound = v->bound ? 1u : 0u;
	e->ev.u.cls.name = d.name;
}

/* An event of kind whose bytes go into the store, given when it is taken; NULL, with the event dropped and counted,
   when they do not fit (more than any message the client takes). */
kpnp_cli_event *kpnp_cli_push_bytes(kpnp_client *c, uint32_t kind, kpnp_span bytes)
{
	kpnp_endev_ref r;
	kpnp_cli_event *e;

	if (!kpnp_endevents_put(&c->store, bytes, &r)) {
		c->conn.events_dropped++;
		return NULL;
	}
	e = kpnp_cli_push(c, kind, false);
	e->has_bytes = true;
	e->bytes = r;
	return e;
}

/* 8.1: a snapshot held complete: its visible entities ("vis", the event's record) into the store, its tick, input
   and player class from the snapshot area. */
static void snapshot_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push_bytes(c, KPNP_CEV_SNAPSHOT, v->record);
	kpnp_session_snap_info info;

	if (e == NULL) {
		return;
	}
	e->ev.u.snapshot.number = v->snap;
	e->ev.u.snapshot.entities = (size_t)v->entities;
	if (kpnp_session_snap_rx_info(c->conn.sess, &info)) {
		e->ev.u.snapshot.tick = info.tick;
		e->ev.u.snapshot.input_applied = info.input;
		e->ev.u.snapshot.base = info.base;
		e->ev.u.snapshot.player_class = info.player_class;
	}
}

/* 9.2, 9.3: one unit of the game's bytes. */
static void game_bytes_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push_bytes(c, KPNP_CEV_GAME_BYTES, v->record);

	if (e != NULL) {
		e->ev.u.game_bytes.kind = v->type.v == KPNP_MSG_LEGACY ? KPNP_GB_LEGACY : KPNP_GB_GAMEDATA;
	}
}

/* 7.5: a table, read from its declaration as the session took it; one that does not read is dropped and counted. */
static void table_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e;
	kpnp_tabledef t;

	memset(&t, 0, sizeof t);
	t.size = (uint32_t)sizeof t;
	if (kpnp_tabledef_read(v->record, c->offer.own.max_table_entries, &t) != KPNP_OK) {
		c->conn.events_dropped++;
		return;
	}
	e = kpnp_cli_push(c, KPNP_CEV_TABLE, false);
	e->ev.u.table.entries = t.entries;
	e->ev.u.table.length = t.length;
	e->ev.u.table.id = t.id;
	e->ev.u.table.name = t.name;
}

/* 7.5: a table entry set, read through the tables of the level; its value into the store. */
static void table_set_event(kpnp_client *c, const kpnp_session_event *v)
{
	const kpnp_table_env *env = kpnp_session_decl_tables(c->conn.sess);
	kpnp_cli_event *e;
	kpnp_tableset m;

	memset(&m, 0, sizeof m);
	m.size = (uint32_t)sizeof m;
	if (env == NULL || kpnp_tableset_read(v->record, env, &m) != KPNP_OK || m.index > UINT32_MAX) {
		c->conn.events_dropped++;
		return;
	}
	e = kpnp_cli_push_bytes(c, KPNP_CEV_TABLE_SET, m.value);
	if (e != NULL) {
		e->ev.u.table_set.table = m.table;
		e->ev.u.table_set.index = kpnp_table_ix_of((uint32_t)m.index);
	}
}

/* 8.5: a baseline, its entity and class read through the classes of the level. */
static void baseline_event(kpnp_client *c, const kpnp_session_event *v)
{
	const kpnp_rec_ctx *ctx = kpnp_session_decl_rec_ctx(c->conn.sess);
	kpnp_cli_event *e;
	kpnp_record rec;

	memset(&rec, 0, sizeof rec);
	rec.size = (uint32_t)sizeof rec;
	rec.shape = KPNP_SHAPE_BASELINE;
	if (ctx == NULL || kpnp_baseline_read(v->record, ctx, &rec, c->wire) != KPNP_OK) {
		c->conn.events_dropped++;
		return;
	}
	e = kpnp_cli_push(c, KPNP_CEV_BASELINE, false);
	e->ev.u.baseline.entity = rec.entity;
	e->ev.u.baseline.cls = rec.class_id;
}

/* 9.1: one record of an EVENT, kept as bytes and made the caller's row when it is taken; its tick and "predicted"
   from the events area. */
static void record_event(kpnp_client *c, const kpnp_session_event *v)
{
	kpnp_cli_event *e = kpnp_cli_push_bytes(c, KPNP_CEV_EVENT, v->record);
	kpnp_session_event_info info;

	if (e == NULL) {
		return;
	}
	e->record = true;
	e->ev.u.event.cls = v->class_id;
	if (kpnp_session_events_info(c->conn.sess, &info)) {
		e->ev.u.event.tick = info.tick;
		e->ev.u.event.predicted = info.predicted;
	}
}

/* kpnp/kpnp.h, "The end of a level": the client's LEVEL ends the level before, whose classes lay out the rows of
   the events of a record still waiting: they are dropped untaken and counted. */
static void drop_records(kpnp_client *c)
{
	size_t i;

	for (i = 0u; i < c->ring.n; i++) {
		kpnp_cli_event *e = &c->ev[(c->ring.head + i) % c->ring.cap];

		if (e->record && e->ev.kind != 0u) {
			e->ev.kind = 0u;
			c->conn.events_dropped++;
		}
	}
}

void kpnp_cli_sink(void *owner, const kpnp_session_event *v)
{
	kpnp_client *c = owner;
	kpnp_cli_event *e;

	switch (v->kind) {
	case KPNP_SESEV_CONNECTED:
		e = kpnp_cli_push(c, KPNP_CEV_CONNECTED, false);
		kpnp_endpump_hello(&c->conn, &e->ev.u.connected);
		c->connected = true;
		break;
	case KPNP_SESEV_PARAM:
		e = kpnp_cli_push(c, KPNP_CEV_PARAM, false);
		kpnp_endpump_param(&v->param, &e->ev.u.param);
		break;
	case KPNP_SESEV_LEVEL:
		drop_records(c);
		kpnp_cli_files_level(c);
		level_event(c, v);
		break;
	case KPNP_SESEV_CLASS:
		class_event(c, v);
		break;
	case KPNP_SESEV_READY:
		e = kpnp_cli_push(c, KPNP_CEV_READY, false);
		e->ev.u.ready.serial = v->serial;
		break;
	case KPNP_SESEV_SNAPSHOT:
		snapshot_event(c, v);
		break;
	case KPNP_SESEV_GAME_BYTES:
		game_bytes_event(c, v);
		break;
	case KPNP_SESEV_TABLE:
		table_event(c, v);
		break;
	case KPNP_SESEV_TABLE_SET:
		table_set_event(c, v);
		break;
	case KPNP_SESEV_BASELINE:
		baseline_event(c, v);
		break;
	case KPNP_SESEV_EVENT:
		record_event(c, v);
		break;
	default:
		/* ENTER, COMMAND, USERINFO, INPUT, CEVENT and FILE_NEED are a server's */
		if (v->kind >= KPNP_SESEV_FILE_WANT && v->kind <= KPNP_SESEV_FILE_FAILED) {
			kpnp_cli_files_event(c, v);
		}
		break;
	}
}

/* ---- taking an event ---- */

/* The binding of class cls of the current level and the size of its rows (kpnp_session_decl_binding): none (a NULL
   binding) for a class no binding of the caller holds, so that no row of an EVENT can be made and the event is
   dropped and counted. */
typedef struct cli_bound {
	const kpnp_binding *binding;
	size_t row_size;
} cli_bound;

static cli_bound class_bound(const kpnp_client *c, kpnp_class_id cls)
{
	cli_bound b = {NULL, 0u};

	b.binding = kpnp_session_decl_binding(c->conn.sess, cls, &b.row_size);
	return b;
}

/* 9.1: the record of e as the caller's row of its class (e's row and class set): KPNP_OK, or a result that drops
   it. The scratch row: kpnp_session_decl_event_row. */
static kpnp_result event_row(const kpnp_client *c, kpnp_cli_event *e)
{
	kpnp_endev_conv cv;
	kpnp_class_id id = kpnp_class_id_of(0u);
	cli_bound b = {NULL, 0u};
	kpnp_result r;

	cv.ctx = kpnp_session_decl_rec_ctx(c->conn.sess);
	cv.shape = KPNP_SHAPE_EVENT;
	cv.wire = c->wire;
	r = cv.ctx != NULL ? kpnp_endevents_read(&cv, kpnp_endevents_at(&c->store, e->bytes), &id) : KPNP_E_STATE;
	if (r == KPNP_OK) {
		b = class_bound(c, id);
		r = b.binding != NULL ? KPNP_OK : KPNP_E_CANNOT_HOLD;
	}
	cv.row = kpnp_session_decl_event_row(c->conn.sess);
	if (r == KPNP_OK) {
		r = kpnp_endevents_bind(&cv, b.binding, b.row_size, &e->ev.u.event.row);
	}
	e->ev.u.event.cls = id;
	return r;
}

/* Takes the oldest entry off the ring, with its bytes; the bytes stay where they are until a later call puts
   others there. */
static void ring_pop(kpnp_client *c, const kpnp_cli_event *e)
{
	kpnp_endring_pop(&c->ring, e->ending);
	if (e->has_bytes) {
		kpnp_endevents_pop(&c->store, e->bytes);
	}
}

/* The oldest entry that is given: entries dropped before are taken off, and so is an EVENT whose row cannot be
   made, which is dropped and counted now. NULL when none is left. */
static kpnp_cli_event *front_given(kpnp_client *c)
{
	while (c->ring.n != 0u) {
		kpnp_cli_event *e = &c->ev[kpnp_endring_front(&c->ring)];

		if (e->record && e->ev.kind != 0u && event_row(c, e) != KPNP_OK) {
			e->ev.kind = 0u;
			c->conn.events_dropped++;
		}
		if (e->ev.kind != 0u) {
			return e;
		}
		ring_pop(c, e);
	}
	return NULL;
}

/* The bytes an event of a unit, a table entry or a snapshot gives, where its kind puts them. */
static void bytes_into(const kpnp_client *c, const kpnp_cli_event *e, kpnp_client_event *ev)
{
	kpnp_span b = kpnp_endevents_at(&c->store, e->bytes);

	if (ev->kind == KPNP_CEV_TABLE_SET) {
		ev->u.table_set.value = b;
	} else if (ev->kind == KPNP_CEV_SNAPSHOT) {
		ev->u.snapshot.vis = b;
	} else if (ev->kind == KPNP_CEV_FILE_DATA) {
		ev->u.file_data.data = b;
	} else {
		ev->u.game_bytes.unit = b;
	}
}

/* Library interface; no section of the RFC applies. */
kpnp_result kpnp_client_next_event(kpnp_client *c, kpnp_client_event *ev)
{
	kpnp_cli_event *e;
	uint32_t size;
	kpnp_result r;

	if (c == NULL || ev == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_check_size(ev->size, sizeof *ev, sizeof *ev);
	if (r != KPNP_OK) {
		return r;
	}
	if (c->state == KPNP_CLI_OVER) {
		return KPNP_E_CLOSED;
	}
	if (c->state == KPNP_CLI_KPNP) {
		if (c->conn.backlog) {
			(void)kpnp_cli_feed(c); /* a fault found here is reported by the CLOSED event */
		}
		kpnp_cli_check_end(c); /* and the diagnostics that waited for room */
	}
	e = front_given(c);
	if (e == NULL) {
		return KPNP_EMPTY;
	}
	size = ev->size;
	memset(ev, 0, size);
	ev->size = size;
	/* kpnp/diag.h: the diagnostic that ends the connection, just before its CLOSED event, which waits */
	if (e->ending && kpnp_endpump_end_diag(&c->sum, &ev->u.diagnostic)) {
		ev->kind = KPNP_CEV_DIAGNOSTIC;
		ev->demo_time = e->ev.demo_time; /* 13: the time of the end it names, which the CLOSED event gives too */
		return KPNP_OK;
	}
	ring_pop(c, e);
	*ev = e->ev;
	ev->size = size;
	if (e->has_bytes && !e->record) {
		bytes_into(c, e, ev);
	}
	kpnp_cli_files_given(c, ev);
	if (e->ending) {
		c->state = KPNP_CLI_OVER; /* the attempt is over (kpnp/kpnp.h, Attempts) */
	}
	return KPNP_OK;
}

/* 5.5 */
kpnp_time_us kpnp_client_wake(const kpnp_client *c)
{
	kpnp_time_us wake;
	kpnp_time_us ack;

	if (c == NULL || c->state != KPNP_CLI_KPNP) {
		return kpnp_time_never();
	}
	wake = kpnp_endpump_wake(&c->conn);
	ack = kpnp_cli_snap_wake(c);
	if (kpnp_time_lt(ack, wake)) {
		wake = ack; /* 8.3: a held acknowledgement is sent alone */
	}
	if (!c->got_dgram && !kpnp_endpump_closing(&c->conn)) {
		kpnp_time_us due = kpnp_endpump_hold_end(c->answered); /* 4.4: the first datagram's five seconds */

		if (kpnp_time_lt(due, wake)) {
			wake = due;
		}
	}
	return wake;
}
