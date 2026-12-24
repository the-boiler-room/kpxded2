/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One connection's datagrams and streams: create, size, end, unacked and delivered, diagnostic events and
   statistics (the declarations are in conn/kpnp_delivery.h). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "base/kpnp_arith.h"
#include "base/kpnp_diag.h"
#include "conn/kpnp_delivery.h"
#include "conn/kpnp_delivery_impl.h"

/* Room kept between the records so that each starts aligned. */
#define DELIVERY_ALIGN_BYTES 16u
/* 5.3: the peer's ack_delay until its HELLO is read. */
#define DEFAULT_PEER_ACK_DELAY_US UINT64_C(25000)
/* kpnp/diag.h: at most one event per non-ending code per second. */
#define DIAG_RATE_LIMIT_US UINT64_C(1000000)

/* 5.6: a CLOSE's text, kept whole in end_text (kpnp_delivery_begin_close and the peer's CLOSE). */
_Static_assert(KPNP_DELIVERY_TEXT_MAX >= KPNP_CLOSE_TEXT_MAX, "end_text holds the longest CLOSE text");

/* The streams a side sends: stream 0, and stream 1 on a server; the streams it receives are the others. */
static size_t sent_streams(const kpnp_delivery_config *cfg)
{
	return cfg->side == KPNP_FROM_SERVER ? 2u : 1u;
}

static size_t received_streams(const kpnp_delivery_config *cfg)
{
	return cfg->side == KPNP_FROM_SERVER ? 1u : 2u;
}

/* The table of ranges given out and not resolved: as many ranges as the history's datagrams can carry of one
   stream, plus the two entries that cutting a lost segment for a smaller datagram can take (sm/kpnp_streams.h). A
   datagram carries up to KPNP_ACKWIN_RANGES ranges, two of stream 0 whenever direct messages wait, so a table of
   the history alone would stall new bytes with half the history free. */
static size_t segments_of(const kpnp_delivery_config *cfg)
{
	return kpnp_size_add(kpnp_size_mul(cfg->history, KPNP_ACKWIN_RANGES), 2u);
}

/* The bytes of the streams this side sends, one record each. */
static size_t sent_bytes(const kpnp_delivery_config *cfg)
{
	size_t total = 0u;
	size_t i;

	for (i = 0u; i < sent_streams(cfg); i++) {
		total = kpnp_size_add(total, kpnp_size_add(kpnp_stream_tx_size(cfg->send_queue[i], segments_of(cfg)),
			DELIVERY_ALIGN_BYTES));
	}
	return total;
}

/* The bytes of the streams this side receives: each holds the window this side declared. */
static size_t received_bytes(const kpnp_delivery_config *cfg)
{
	size_t one = kpnp_size_add(kpnp_stream_rx_size(cfg->own.window, cfg->own.max_message), DELIVERY_ALIGN_BYTES);

	return kpnp_size_mul(one, received_streams(cfg));
}

size_t kpnp_delivery_size(const kpnp_delivery_config *cfg)
{
	kpnp_ackwin_config ack;
	size_t codes;
	size_t total;

	if (cfg == NULL) {
		return 0u;
	}
	ack.history = cfg->history;
	codes = (size_t)kpnp_diag_count() + 1u;
	total = kpnp_size_add(sizeof(struct kpnp_delivery), kpnp_ackwin_size(&ack));
	total = kpnp_size_add(total, kpnp_pacing_size());
	total = kpnp_size_add(total, sent_bytes(cfg));
	total = kpnp_size_add(total, received_bytes(cfg));
	total = kpnp_size_add(total, cfg->direct_queue);
	total = kpnp_size_add(total, kpnp_size_mul(codes, sizeof(uint64_t) + sizeof(kpnp_time_us)));
	return kpnp_size_add(total, kpnp_size_mul(DELIVERY_ALIGN_BYTES, 8u));
}

/* The pieces of the block after the object, handed out in order, each aligned. */
typedef struct cursor {
	uint8_t *at;
	size_t left;
} cursor;

static void *cursor_take(cursor *c, size_t bytes)
{
	size_t pad = (DELIVERY_ALIGN_BYTES - (size_t)((uintptr_t)c->at % DELIVERY_ALIGN_BYTES)) % DELIVERY_ALIGN_BYTES;
	void *p;

	if (bytes > c->left || pad > c->left - bytes) {
		return NULL;
	}
	p = c->at + pad;
	c->at += pad + bytes;
	c->left -= pad + bytes;
	return p;
}

/* A configuration create can build: a side, and room for what each part needs to start. */
static bool config_ok(const kpnp_delivery_config *cfg)
{
	size_t i;

	if ((cfg->side != KPNP_FROM_CLIENT && cfg->side != KPNP_FROM_SERVER) || cfg->history == 0u ||
		cfg->own.window == 0u) {
		return false;
	}
	for (i = 0u; i < sent_streams(cfg); i++) {
		if (cfg->send_queue[i] == 0u) {
			return false;
		}
	}
	return true;
}

/* 4.5, REQ-HELLO-013: what holds until the peer's HELLO is given. */
static kpnp_delivery_limits pre_hello_limits(void)
{
	kpnp_delivery_limits p;

	p.mtu = KPNP_PRE_HELLO_MTU;
	p.rate = kpnp_rate_of(KPNP_PRE_HELLO_RATE);
	p.window = KPNP_PRE_HELLO_STREAM_OFFSET;
	p.max_message = KPNP_PRE_HELLO_MESSAGE_BODY;
	p.ack_delay = kpnp_dur_of(DEFAULT_PEER_ACK_DELAY_US);
	return p;
}

/* Places every part of the object in the block after it; false when the block is too small (it is sized by
   kpnp_delivery_size, so this does not happen). */
static bool place_parts(kpnp_delivery *d, cursor *c)
{
	size_t i;
	size_t codes = (size_t)kpnp_diag_count() + 1u;

	d->ack = cursor_take(c, kpnp_ackwin_size(&(kpnp_ackwin_config){d->cfg.history}));
	d->pacing = cursor_take(c, kpnp_pacing_size());
	for (i = 0u; i < sent_streams(&d->cfg); i++) {
		d->tx[i] = cursor_take(c, kpnp_stream_tx_size(d->cfg.send_queue[i], segments_of(&d->cfg)));
	}
	for (i = 0u; i < received_streams(&d->cfg); i++) {
		d->rx[i] = cursor_take(c, kpnp_stream_rx_size(d->cfg.own.window, d->cfg.own.max_message));
	}
	d->direct_cap = d->cfg.direct_queue;
	d->direct_buf = cursor_take(c, d->cfg.direct_queue);
	d->diag_counts = cursor_take(c, codes * sizeof *d->diag_counts);
	d->diag_last = cursor_take(c, codes * sizeof *d->diag_last);
	return d->ack != NULL && d->pacing != NULL && d->tx[0] != NULL && d->rx[0] != NULL &&
		(sent_streams(&d->cfg) < 2u || d->tx[1] != NULL) && (received_streams(&d->cfg) < 2u || d->rx[1] != NULL) &&
		(d->cfg.direct_queue == 0u || d->direct_buf != NULL) && d->diag_counts != NULL && d->diag_last != NULL;
}

/* Starts every part, at now. */
static kpnp_result init_parts(kpnp_delivery *d, kpnp_time_us now)
{
	kpnp_ackwin_config ack;
	kpnp_result r;
	size_t i;

	ack.history = d->cfg.history;
	r = kpnp_ackwin_init(d->ack, &ack, now);
	kpnp_pacing_init(d->pacing, &d->cfg.pacing, now);
	for (i = 0u; r == KPNP_OK && i < sent_streams(&d->cfg); i++) {
		r = kpnp_stream_tx_init(d->tx[i], kpnp_stream_id_of((uint32_t)i), d->cfg.send_queue[i], segments_of(&d->cfg));
	}
	for (i = 0u; r == KPNP_OK && i < received_streams(&d->cfg); i++) {
		r = kpnp_stream_rx_init(d->rx[i], kpnp_stream_id_of((uint32_t)i), d->cfg.own.window, d->cfg.own.max_message);
	}
	for (i = 0u; i <= (size_t)kpnp_diag_count(); i++) {
		d->diag_last[i] = kpnp_time_never();
	}
	return r;
}

kpnp_result kpnp_delivery_create(kpnp_arena *a, const kpnp_delivery_config *cfg, kpnp_time_us now,
	kpnp_delivery **out)
{
	void *block;
	kpnp_delivery *d;
	cursor c;
	kpnp_result r;

	if (out == NULL) {
		return KPNP_E_INVALID;
	}
	*out = NULL;
	if (a == NULL || cfg == NULL || !config_ok(cfg)) {
		return KPNP_E_INVALID;
	}
	r = kpnp_arena_alloc(a, kpnp_delivery_size(cfg), DELIVERY_ALIGN_BYTES, &block);
	if (r != KPNP_OK) {
		return r;
	}
	d = block;
	d->cfg = *cfg;
	d->peer = pre_hello_limits();
	d->state = KPNP_DSTATE_OPEN;
	d->opened = now;
	d->now = now;
	c.at = (uint8_t *)block + sizeof *d;
	c.left = kpnp_delivery_size(cfg) - sizeof *d;
	if (!place_parts(d, &c)) {
		return KPNP_E_NOMEM;
	}
	r = init_parts(d, now);
	if (r == KPNP_OK) {
		*out = d;
	}
	return r;
}

kpnp_result kpnp_delivery_end(const kpnp_delivery *d, kpnp_delivery_end_info *e)
{
	if (d == NULL || e == NULL) {
		return KPNP_E_INVALID;
	}
	if (d->state == KPNP_DSTATE_OPEN) {
		return KPNP_E_STATE;
	}
	*e = d->end;
	return KPNP_OK;
}

void kpnp_delivery_begin_close(kpnp_delivery *d, kpnp_delivery_cause cause, kpnp_close_reason r, uint32_t diag,
	kpnp_span text)
{
	if (text.n > 0u) {
		memcpy(d->end_text, text.p, text.n);
	}
	d->state = KPNP_DSTATE_CLOSING;
	d->tx_close_left = KPNP_DELIVERY_CLOSE_COPIES;
	d->end.cause = cause;
	d->end.reason = r;
	d->end.text = kpnp_span_of(d->end_text, text.n);
	d->end.diag = diag;
	d->end.when = d->now;
	d->tx_quiet = 0u;
}

kpnp_time_us kpnp_delivery_now(const kpnp_delivery *d)
{
	return d == NULL ? kpnp_time_of(0u) : d->now;
}

kpnp_stream_off kpnp_delivery_unacked(const kpnp_delivery *d, kpnp_stream_id s)
{
	if (d == NULL || s.v > 1u || d->tx[s.v] == NULL) {
		return kpnp_stream_off_of(0u);
	}
	return kpnp_stream_tx_unacked(d->tx[s.v]);
}

size_t kpnp_delivery_stream_room(const kpnp_delivery *d, kpnp_stream_id s)
{
	if (d == NULL || s.v > 1u || d->tx[s.v] == NULL || d->state != KPNP_DSTATE_OPEN) {
		return 0u;
	}
	return kpnp_stream_tx_room_under(d->tx[s.v], kpnp_delivery_send_limit(d, s));
}

bool kpnp_delivery_finished(const kpnp_delivery *d)
{
	return d != NULL && d->state == KPNP_DSTATE_ENDED;
}

size_t kpnp_delivery_out_need(const kpnp_delivery *d)
{
	return d == NULL ? 0u : (size_t)kpnp_pacing_mtu(d->pacing);
}

kpnp_stream_off kpnp_delivery_delivered(const kpnp_delivery *d, kpnp_stream_id s)
{
	if (d == NULL || s.v > 1u || d->rx[s.v] == NULL) {
		return kpnp_stream_off_of(0u);
	}
	return kpnp_stream_rx_delivered(d->rx[s.v]);
}

void kpnp_delivery_note_diag(kpnp_delivery *d, uint32_t diag, kpnp_result code, const kpnp_msg_type *type)
{
	const kpnp_diag_info *info = kpnp_diag_info_of(diag);
	bool ends;
	size_t slot;
	size_t n;

	if (info != NULL) {
		KPNP_COUNT(d->diag_counts[diag]++);
	}
	KPNP_COUNT(d->counts.diagnostics++);
	if (info == NULL || !kpnp_diag_is_event(diag)) {
		return;
	}
	ends = kpnp_diag_ends(diag);
	if (!ends && !kpnp_time_eq(d->diag_last[diag], kpnp_time_never()) &&
		kpnp_time_since(d->now, d->diag_last[diag]).v < DIAG_RATE_LIMIT_US) {
		return;
	}
	if (d->diag_count == KPNP_DELIVERY_DIAG_QUEUE) {
		if (!ends) {
			return;
		}
		d->diag_head = (d->diag_head + 1u) % KPNP_DELIVERY_DIAG_QUEUE;
		d->diag_count--;
	}
	slot = (d->diag_head + d->diag_count) % KPNP_DELIVERY_DIAG_QUEUE;
	n = info->text.n < KPNP_DELIVERY_TEXT_MAX ? info->text.n : KPNP_DELIVERY_TEXT_MAX;
	if (n > 0u) {
		memcpy(d->diag_text[slot], info->text.p, n);
	}
	d->diag_queue[slot].diag = diag;
	d->diag_queue[slot].code = code;
	d->diag_queue[slot].has_msg_type = type != NULL ? 1u : 0u;
	d->diag_queue[slot].msg_type = type != NULL ? *type : kpnp_msg_type_of(0u);
	d->diag_queue[slot].text = kpnp_span_of(d->diag_text[slot], n);
	d->diag_queue[slot].when = d->now;
	d->diag_count++;
	d->diag_last[diag] = d->now;
}

kpnp_result kpnp_delivery_note_survived(kpnp_delivery *d, uint32_t diag, kpnp_result code,
	const kpnp_msg_type *type, kpnp_time_us now)
{
	if (d == NULL || kpnp_diag_info_of(diag) == NULL || kpnp_diag_ends(diag) || kpnp_time_lt(now, d->now)) {
		return KPNP_E_INVALID;
	}
	d->now = now;
	kpnp_delivery_note_diag(d, diag, code, type);
	return KPNP_OK;
}

const uint64_t *kpnp_delivery_diag_counts(const kpnp_delivery *d, size_t *count)
{
	if (d == NULL) {
		if (count != NULL) {
			*count = 0u;
		}
		return NULL;
	}
	if (count != NULL) {
		*count = (size_t)kpnp_diag_count() + 1u;
	}
	return d->diag_counts;
}

kpnp_result kpnp_delivery_next_diag(kpnp_delivery *d, kpnp_delivery_diag *g)
{
	if (d == NULL || g == NULL) {
		return KPNP_E_INVALID;
	}
	if (d->diag_count == 0u) {
		return KPNP_EMPTY;
	}
	*g = d->diag_queue[d->diag_head];
	d->diag_head = (d->diag_head + 1u) % KPNP_DELIVERY_DIAG_QUEUE;
	d->diag_count--;
	return KPNP_OK;
}

static uint64_t sat_add(uint64_t a, uint64_t b)
{
	return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static void gather_streams(const kpnp_delivery *d, kpnp_conn_stats *src)
{
	uint64_t held_max = 0u;

	if (d->tx[0] != NULL) {
		const kpnp_stream_counts *tx0 = kpnp_stream_tx_counts(d->tx[0]);

		src->stream0_sent = sat_add(tx0->sent, tx0->resent);
		src->stream0_resent = tx0->resent;
	}
	if (d->tx[1] != NULL) {
		const kpnp_stream_counts *tx1 = kpnp_stream_tx_counts(d->tx[1]);

		src->stream1_sent = sat_add(tx1->sent, tx1->resent);
		src->stream1_resent = tx1->resent;
	}
	if (d->rx[0] != NULL) {
		const kpnp_stream_counts *rx0 = kpnp_stream_rx_counts(d->rx[0]);

		src->stream0_delivered = rx0->delivered;
		held_max = rx0->held_max;
	}
	if (d->rx[1] != NULL) {
		const kpnp_stream_counts *rx1 = kpnp_stream_rx_counts(d->rx[1]);

		src->stream1_delivered = rx1->delivered;
		if (rx1->held_max > held_max) {
			held_max = rx1->held_max;
		}
	}
	src->stream_held_max = held_max;
}

kpnp_result kpnp_delivery_stats(const kpnp_delivery *d, kpnp_conn_stats *out)
{
	const kpnp_pacing_counts *pc;
	const kpnp_ackwin_counts *ac;
	kpnp_conn_stats src;
	kpnp_result r;

	if (d == NULL || out == NULL) {
		return KPNP_E_INVALID;
	}
	r = kpnp_stats_check(out->size);
	if (r != KPNP_OK) {
		return r;
	}
	memset(&src, 0, sizeof src);
	src.size = (uint32_t)sizeof src;
	src.opened = d->opened;
	src.age = kpnp_time_since(d->now, d->opened);
	src.datagrams_sent = d->counts.datagrams_sent;
	src.datagrams_received = d->counts.datagrams_received;
	src.datagrams_discarded = d->counts.datagrams_discarded;
	src.bytes_sent = d->counts.bytes_sent;
	src.bytes_received = d->counts.bytes_received;
	src.direct_dropped = d->counts.direct_dropped;
	src.direct_to_stream = d->counts.direct_to_stream;
	src.diagnostics = d->counts.diagnostics;
	kpnp_time_us stall_end = d->state == KPNP_DSTATE_OPEN ? d->now : d->end.when;
	src.window_stalled = kpnp_dur_of(sat_add(d->counts.window_stalled.v,
		d->tx_stalled != 0u ? kpnp_time_since(stall_end, d->tx_stalled_since).v : 0u));
	pc = kpnp_pacing_counts_of(d->pacing);
	src.empty_sent = pc->empty_sent;
	src.paced = pc->paced;
	ac = kpnp_ackwin_counts_of(d->ack);
	src.lost_by_count = ac->lost_by_count;
	src.lost_by_time = ac->lost_by_time;
	src.reorder_max = ac->reorder_max;
	src.rtt_latest = ac->rtt_latest;
	src.rtt_min = ac->rtt_min;
	src.rtt_max = ac->rtt_max;
	src.rtt_smoothed = ac->rtt_smoothed;
	src.rtt_sum = ac->rtt_sum;
	src.rtt_samples = ac->rtt_samples;
	src.peer_ack_delay_max = ac->peer_ack_delay_max;
	gather_streams(d, &src);
	return kpnp_stats_fill(out, &src, sizeof src, sizeof src);
}
