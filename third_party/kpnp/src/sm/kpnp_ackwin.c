/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The acknowledgement window (Sections 5.3, 5.4), declared in sm/kpnp_ackwin.h. Integer arithmetic only, in
   microseconds, with the forms the delivery layer fixes: the smoothed round trip moves one eighth of the way to
   each sample (rounded toward the old value), the period is the round trip plus an eighth plus the peer's
   ack_delay, and the doubled period is capped at two seconds. */

#include "sm/kpnp_ackwin.h"

#include <string.h>

#include "base/kpnp_arith.h"

#define DEFAULT_ACK_DELAY_US UINT64_C(25000)  /* 5.3, 4.5: until a HELLO says otherwise */
#define DEFAULT_RTT_US UINT64_C(250000)       /* 5.4: before the first sample */
#define BACKOFF_CAP_US UINT64_C(2000000)      /* 5.4: the doubled period is at most two seconds */
#define COUNT_LOSS_GAP 3u                     /* 5.4: a datagram this much higher, acknowledged, makes it lost */
#define ACK_LATE_AFTER 16u                    /* 5.3: the datagram that makes an owed acknowledgement due */
#define DELAY_FIELD_MAX 255u                  /* 5.3: the "ack delay" byte stands for 255 or more */

/* One sent datagram that carried stream bytes and is neither acknowledged nor lost. */
typedef struct sent_entry {
	kpnp_seq seq;
	kpnp_time_us deadline; /* sent at + its period: when the time rule makes it lost */
	kpnp_dur_us period;
	bool backed_off; /* the period was given by the caller: a doubling of 5.4, kept until the bytes are acked */
	kpnp_ack_range ranges[KPNP_ACKWIN_RANGES];
	size_t n;
} sent_entry;

struct kpnp_ackwin {
	kpnp_rx_window rx;
	kpnp_tx_state tx;
	kpnp_ackwin_counts counts;
	size_t capacity; /* entries the history holds */
	size_t used;
	kpnp_time_us last_now;
	kpnp_time_us highest_arrival; /* when the datagram numbered "ack" arrived */
	kpnp_dur_us own_delay;
	kpnp_dur_us peer_delay;
	bool owed;
	kpnp_time_us ask_arrival; /* when the datagram that asked arrived */
	kpnp_time_us late_due;    /* arrival of the sixteenth datagram after it, or never */
	uint32_t after_ask;
	bool have_acked;
	kpnp_seq newest_acked;
	bool have_rtt;
	bool have_usable;
	kpnp_seq usable_newest;                  /* the newest datagram a usable "ack" field named */
	kpnp_time_us sent_at[KPNP_ACKWIN_TIMES]; /* by sequence modulo the ring size */
	uint64_t named;                          /* bit set: the "ack" field has named that slot's datagram */
};

_Static_assert(_Alignof(kpnp_ackwin) <= KPNP_ACKWIN_ALIGN && _Alignof(sent_entry) <= KPNP_ACKWIN_ALIGN,
	"a block aligned to KPNP_ACKWIN_ALIGN holds the window and its history");

static const kpnp_ackwin_counts no_counts = {0};

/* ---- layout ---- */

/* The history entries follow the structure in the same block. */
static size_t entries_offset(void)
{
	return (sizeof(kpnp_ackwin) + _Alignof(sent_entry) - 1u) / _Alignof(sent_entry) * _Alignof(sent_entry);
}

static sent_entry *entries_of(kpnp_ackwin *w)
{
	return (sent_entry *)((unsigned char *)w + entries_offset());
}

static const sent_entry *entries_of_const(const kpnp_ackwin *w)
{
	return (const sent_entry *)((const unsigned char *)w + entries_offset());
}

size_t kpnp_ackwin_size(const kpnp_ackwin_config *cfg)
{
	if (cfg == NULL) {
		return 0u;
	}
	return kpnp_size_add(entries_offset(), kpnp_size_mul(cfg->history, sizeof(sent_entry)));
}

kpnp_result kpnp_ackwin_init(kpnp_ackwin *w, const kpnp_ackwin_config *cfg, kpnp_time_us now)
{
	if (w == NULL || cfg == NULL) {
		return KPNP_E_INVALID;
	}
	memset(w, 0, sizeof *w);
	kpnp_rx_init(&w->rx);
	kpnp_tx_init(&w->tx);
	w->capacity = cfg->history;
	w->last_now = now;
	w->own_delay = kpnp_dur_of(DEFAULT_ACK_DELAY_US);
	w->peer_delay = kpnp_dur_of(DEFAULT_ACK_DELAY_US);
	w->late_due = kpnp_time_never();
	return KPNP_OK;
}

void kpnp_ackwin_own_ack_delay(kpnp_ackwin *w, kpnp_dur_us d)
{
	if (w != NULL) {
		w->own_delay = d;
	}
}

void kpnp_ackwin_peer_ack_delay(kpnp_ackwin *w, kpnp_dur_us d)
{
	if (w != NULL) {
		w->peer_delay = d;
	}
}

/* ---- time ---- */

/* The calls that cannot fail clamp a time that went backwards to the last one seen. */
static kpnp_time_us clamp_now(kpnp_ackwin *w, kpnp_time_us now)
{
	if (kpnp_time_lt(now, w->last_now)) {
		return w->last_now;
	}
	w->last_now = now;
	return now;
}

/* False, with nothing changed, when now is earlier than the last time given. */
static bool advance_now(kpnp_ackwin *w, kpnp_time_us now)
{
	if (kpnp_time_lt(now, w->last_now)) {
		return false;
	}
	w->last_now = now;
	return true;
}

static uint64_t sat_add(uint64_t a, uint64_t b)
{
	return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static kpnp_time_us time_plus(kpnp_time_us t, kpnp_dur_us d)
{
	kpnp_time_us out;

	return kpnp_time_add(t, d, &out) ? out : kpnp_time_never();
}

/* ---- the round trip and the period ---- */

/* 5.4: the larger of the latest sample and the smoothed value; 250 ms before the first sample. */
kpnp_dur_us kpnp_ackwin_rtt(const kpnp_ackwin *w)
{
	if (w == NULL || !w->have_rtt) {
		return kpnp_dur_of(DEFAULT_RTT_US);
	}
	return kpnp_dur_lt(w->counts.rtt_smoothed, w->counts.rtt_latest) ? w->counts.rtt_latest : w->counts.rtt_smoothed;
}

/* 5.4: P of the moment. */
static kpnp_dur_us period_now(const kpnp_ackwin *w)
{
	uint64_t r = kpnp_ackwin_rtt(w).v;

	return kpnp_dur_of(sat_add(sat_add(r, r / 8u), w->peer_delay.v));
}

/* 5.4: the period a lost datagram's resend gets: twice the one that ran out, at most two seconds, and never
   below P as it now stands. */
static kpnp_dur_us backoff_after(const kpnp_ackwin *w, kpnp_dur_us ran_out)
{
	uint64_t doubled = ran_out.v > BACKOFF_CAP_US / 2u ? BACKOFF_CAP_US : 2u * ran_out.v;
	kpnp_dur_us floor_p = period_now(w);

	return kpnp_dur_of(doubled < floor_p.v ? floor_p.v : doubled);
}

/* 3.6: smoothed = s for the first sample, then one eighth of the way to s, rounded toward the old value. */
static void smooth(kpnp_ackwin *w, uint64_t s)
{
	uint64_t old = w->counts.rtt_smoothed.v;
	uint64_t next;

	if (!w->have_rtt) {
		next = s;
	} else if (s >= old) {
		next = old + (s - old) / 8u;
	} else {
		next = old - (old - s) / 8u;
	}
	w->counts.rtt_smoothed = kpnp_dur_of(next);
}

static void add_sample(kpnp_ackwin *w, uint64_t s)
{
	kpnp_ackwin_counts *c = &w->counts;

	smooth(w, s);
	if (!w->have_rtt || s < c->rtt_min.v) {
		c->rtt_min = kpnp_dur_of(s);
	}
	if (!w->have_rtt || s > c->rtt_max.v) {
		c->rtt_max = kpnp_dur_of(s);
	}
	c->rtt_latest = kpnp_dur_of(s);
	c->rtt_sum = kpnp_dur_of(sat_add(c->rtt_sum.v, s));
	c->rtt_samples++;
	w->have_rtt = true;
}

/* ---- the receive side ---- */

kpnp_rx_class kpnp_ackwin_classify(const kpnp_ackwin *w, kpnp_seq16 s)
{
	return w == NULL ? KPNP_RX_NEWER : kpnp_rx_classify(&w->rx, s);
}

kpnp_seq kpnp_ackwin_extend(const kpnp_ackwin *w, kpnp_seq16 s)
{
	return w == NULL ? kpnp_seq_of(0u) : kpnp_rx_extend(&w->rx, s);
}

/* The distance below the highest of an older sequence. */
static uint64_t reorder_distance(const kpnp_ackwin *w, kpnp_seq16 s)
{
	return (uint64_t)((kpnp_seq_low16(w->rx.highest).v - s.v) & 0xFFFFu);
}

/* 5.3: a datagram that arrived after the one that asked, counted toward the sixteenth. */
static void count_after_ask(kpnp_ackwin *w, kpnp_time_us now)
{
	if (w->after_ask < ACK_LATE_AFTER) {
		w->after_ask++;
		if (w->after_ask == ACK_LATE_AFTER) {
			w->late_due = now;
		}
	}
}

static void note_asking(kpnp_ackwin *w, kpnp_time_us now)
{
	w->owed = true;
	w->ask_arrival = now;
	w->late_due = kpnp_time_never();
	w->after_ask = 0u;
}

/* 5.3, REQ-ACK-002, REQ-ACK-007 */
void kpnp_ackwin_record(kpnp_ackwin *w, kpnp_seq16 s, bool asks_ack, kpnp_time_us now)
{
	kpnp_rx_class c;
	kpnp_seq before;

	if (w == NULL) {
		return;
	}
	now = clamp_now(w, now);
	c = kpnp_rx_classify(&w->rx, s);
	if (c == KPNP_RX_DUPLICATE || c == KPNP_RX_TOO_OLD) {
		if (c == KPNP_RX_DUPLICATE) {
			w->counts.discarded_duplicate++;
		} else {
			w->counts.discarded_too_old++;
		}
		return;
	}
	before = w->rx.highest;
	if (c == KPNP_RX_OLDER && reorder_distance(w, s) > w->counts.reorder_max) {
		w->counts.reorder_max = reorder_distance(w, s);
	}
	kpnp_rx_record(&w->rx, s);
	if (!kpnp_seq_eq(before, w->rx.highest)) {
		w->highest_arrival = now;
	}
	if (w->owed) {
		count_after_ask(w, now);
	} else if (asks_ack) {
		note_asking(w, now);
	}
}

/* 5.3, REQ-ACK-005 */
kpnp_time_us kpnp_ackwin_ack_due(const kpnp_ackwin *w)
{
	kpnp_time_us by_delay;

	if (w == NULL || !w->owed) {
		return kpnp_time_never();
	}
	by_delay = time_plus(w->ask_arrival, w->own_delay);
	return kpnp_time_lt(w->late_due, by_delay) ? w->late_due : by_delay;
}

/* 5.3, REQ-ACK-001: whole milliseconds, 255 for 255 or more. */
static uint32_t delay_field(const kpnp_ackwin *w, kpnp_time_us now)
{
	uint64_t ms = kpnp_time_since(now, w->highest_arrival).v / 1000u;

	return ms > DELAY_FIELD_MAX ? DELAY_FIELD_MAX : (uint32_t)ms;
}

void kpnp_ackwin_ack_fields(kpnp_ackwin *w, kpnp_time_us now, kpnp_header *h)
{
	kpnp_seq16 ack = kpnp_seq16_of(0u);
	uint32_t bits = 0u;

	if (w == NULL || h == NULL) {
		return;
	}
	now = clamp_now(w, now);
	h->ack = ack;
	h->ack_bits = 0u;
	h->ack_delay_ms = 0u;
	if (w->rx.any == 0u) {
		h->flags &= ~KPNP_HEADER_ACK;
		return;
	}
	kpnp_rx_ack_fields(&w->rx, &ack, &bits);
	h->flags |= KPNP_HEADER_ACK;
	h->ack = ack;
	h->ack_bits = bits;
	h->ack_delay_ms = delay_field(w, now);
	w->owed = false;
	w->after_ask = 0u;
	w->late_due = kpnp_time_never();
}

/* ---- the send side ---- */

/* 5.3, REQ-ACK-004: whether 16384 datagrams have been sent since the newest acknowledged, or in all when none is. */
bool kpnp_ackwin_lost(const kpnp_ackwin *w)
{
	uint64_t sent_since;

	if (w == NULL) {
		return false;
	}
	sent_since = w->have_acked ? w->tx.next.v - 1u - w->newest_acked.v : w->tx.next.v;
	return sent_since >= KPNP_ACK_RANGE_MAX;
}

static void note_sent_time(kpnp_ackwin *w, kpnp_seq seq, kpnp_time_us now)
{
	size_t slot = (size_t)(seq.v % KPNP_ACKWIN_TIMES);

	w->sent_at[slot] = now;
	w->named &= ~(UINT64_C(1) << slot);
}

static sent_entry *new_entry(kpnp_ackwin *w, kpnp_seq seq, kpnp_time_us now, kpnp_dur_us period)
{
	sent_entry *e = &entries_of(w)[w->used++];

	e->seq = seq;
	e->backed_off = period.v != 0u;
	e->period = e->backed_off ? period : period_now(w);
	e->deadline = time_plus(now, e->period);
	return e;
}

kpnp_seq kpnp_ackwin_next_seq(const kpnp_ackwin *w)
{
	return w == NULL ? kpnp_seq_of(0u) : w->tx.next;
}

bool kpnp_ackwin_history_full(const kpnp_ackwin *w)
{
	return w == NULL || w->used >= w->capacity;
}

/* 5.1, 5.3, 5.4, REQ-ACK-004, REQ-LOSS-001 */
kpnp_result kpnp_ackwin_sent(kpnp_ackwin *w, kpnp_seq seq, kpnp_time_us now, const kpnp_ack_range *r, size_t n,
	kpnp_dur_us period)
{
	kpnp_seq taken;

	if (w == NULL || (r == NULL && n != 0u) || n > KPNP_ACKWIN_RANGES || !kpnp_seq_eq(seq, w->tx.next) ||
		kpnp_time_lt(now, w->last_now)) {
		return KPNP_E_INVALID;
	}
	if (kpnp_ackwin_lost(w)) {
		return KPNP_E_CLOSED;
	}
	if (n > 0u && kpnp_ackwin_history_full(w)) {
		return KPNP_E_LIMIT;
	}
	if (!kpnp_tx_take(&w->tx, &taken)) {
		return KPNP_E_CLOSED;
	}
	w->last_now = now;
	note_sent_time(w, seq, now);
	if (n > 0u) {
		sent_entry *e = new_entry(w, seq, now, period);

		e->n = n;
		memcpy(e->ranges, r, n * sizeof r[0]);
	}
	return KPNP_OK;
}

/* ---- what an acknowledgement says ---- */

/* The acknowledgement fields of one received datagram. The "ack" field may name a sequence not sent: each
   sequence the fields name is judged on its own (5.3, REQ-ACK-003). */
typedef struct ack_view {
	kpnp_seq acked; /* the "ack" field, extended against the last sequence sent */
	uint32_t bits;
	kpnp_seq last; /* the last sequence sent */
} ack_view;

/* Whether the "ack" or a bit of "ack bits" names s, a sequence that was sent and is at most 16384 older than the
   last sent; any other acknowledgement is ignored (REQ-ACK-003). */
static bool names(const ack_view *v, kpnp_seq s)
{
	uint64_t d;

	if (s.v > v->acked.v || s.v > v->last.v || v->last.v - s.v > KPNP_ACK_RANGE_MAX) {
		return false;
	}
	d = v->acked.v - s.v;
	if (d == 0u) {
		return true;
	}
	return d <= KPNP_ACK_BITS && ((v->bits >> (d - 1u)) & 1u) != 0u;
}

/* The newest sequence the fields name that names() accepts; false when they name none. */
static bool newest_named(const ack_view *v, kpnp_seq *out)
{
	uint64_t d = v->acked.v > v->last.v ? v->acked.v - v->last.v : 0u;

	for (; d <= KPNP_ACK_BITS && d <= v->acked.v; d++) {
		kpnp_seq s = kpnp_seq_of(v->acked.v - d);

		if (names(v, s)) {
			*out = s;
			return true;
		}
	}
	return false;
}

/* Whether the "ack" names a datagram whose send time the ring still holds. */
static bool in_ring(const ack_view *v)
{
	return v->last.v - v->acked.v < KPNP_ACKWIN_TIMES;
}

/* 5.3: whether a usable "ack" names its datagram for the first time: within the ring, as its slot records; older,
   when it is newer than every usable "ack" before. */
static bool names_first(const kpnp_ackwin *w, const ack_view *v)
{
	if (in_ring(v)) {
		return (w->named & (UINT64_C(1) << (v->acked.v % KPNP_ACKWIN_TIMES))) == 0u;
	}
	return !w->have_usable || kpnp_seq_lt(w->usable_newest, v->acked);
}

/* 3.6: the sample of an "ack" that names its datagram for the first time; false when it gives none (5.3). */
static bool take_sample(kpnp_ackwin *w, const ack_view *v, uint32_t field, kpnp_time_us now)
{
	size_t slot = (size_t)(v->acked.v % KPNP_ACKWIN_TIMES);
	uint64_t elapsed;
	uint64_t held = (uint64_t)field * 1000u;

	if (!in_ring(v)) {
		return false;
	}
	w->named |= UINT64_C(1) << slot;
	elapsed = kpnp_time_since(now, w->sent_at[slot]).v;
	if (field >= DELAY_FIELD_MAX || held > elapsed) {
		return false;
	}
	add_sample(w, elapsed - held);
	return true;
}

static void note_ack_delay(kpnp_ackwin *w, uint32_t field)
{
	uint64_t us = (uint64_t)(field > DELAY_FIELD_MAX ? DELAY_FIELD_MAX : field) * 1000u;

	if (us > w->counts.peer_ack_delay_max.v) {
		w->counts.peer_ack_delay_max = kpnp_dur_of(us);
	}
}

/* 5.3: a usable "ack" field: its delay, its sample, and whether it gave none where it could have. */
static void take_usable(kpnp_ackwin *w, const ack_view *v, uint32_t field, kpnp_time_us now, kpnp_ack_report *rep)
{
	note_ack_delay(w, field);
	if (names_first(w, v)) {
		rep->rtt_no_sample = !take_sample(w, v, field, now);
	}
	if (!w->have_usable || kpnp_seq_lt(w->usable_newest, v->acked)) {
		w->have_usable = true;
		w->usable_newest = v->acked;
	}
}

typedef enum fate { FATE_KEEP, FATE_ACKED, FATE_LOST_COUNT, FATE_LOST_TIME } fate;

/* What an entry's datagram has become; *backoff is set for a loss (zero: the resend takes P of the moment). */
typedef fate (*fate_fn)(const kpnp_ackwin *w, const void *ctx, const sent_entry *e, kpnp_dur_us *backoff);

/* 5.4: the period a resend gets when the first rule finds its datagram lost. The rule does not double, but a
   doubling the bytes carry ends only when they are acknowledged, so a datagram sent with a back-off passes it on
   (never below P as it now stands); one sent with P of the moment passes on nothing. */
static kpnp_dur_us backoff_kept(const kpnp_ackwin *w, const sent_entry *e)
{
	kpnp_dur_us floor_p;

	if (!e->backed_off) {
		return kpnp_dur_of(0u);
	}
	floor_p = period_now(w);
	return kpnp_dur_lt(e->period, floor_p) ? floor_p : e->period;
}

/* 5.4, first rule: acknowledged, or at least three below the newest acknowledged. */
static fate fate_by_ack(const kpnp_ackwin *w, const void *ctx, const sent_entry *e, kpnp_dur_us *backoff)
{
	if (names((const ack_view *)ctx, e->seq)) {
		return FATE_ACKED;
	}
	if (w->have_acked && e->seq.v <= w->newest_acked.v && w->newest_acked.v - e->seq.v >= COUNT_LOSS_GAP) {
		*backoff = backoff_kept(w, e);
		return FATE_LOST_COUNT;
	}
	return FATE_KEEP;
}

/* 5.4, second rule: the period ran out. */
static fate fate_by_time(const kpnp_ackwin *w, const void *ctx, const sent_entry *e, kpnp_dur_us *backoff)
{
	if (kpnp_time_lt(*(const kpnp_time_us *)ctx, e->deadline)) {
		return FATE_KEEP;
	}
	*backoff = backoff_after(w, e->period);
	return FATE_LOST_TIME;
}

static bool report_fits(const kpnp_ack_report *rep, fate f, const sent_entry *e)
{
	size_t have = f == FATE_ACKED ? rep->acked_n : rep->lost_n;

	return have + e->n <= KPNP_ACKWIN_REPORT;
}

static void report_entry(kpnp_ackwin *w, kpnp_ack_report *rep, fate f, const sent_entry *e, kpnp_dur_us backoff)
{
	size_t i;

	for (i = 0; i < e->n; i++) {
		if (f == FATE_ACKED) {
			rep->acked[rep->acked_n++] = e->ranges[i];
		} else {
			rep->lost[rep->lost_n].range = e->ranges[i];
			rep->lost[rep->lost_n++].backoff = backoff;
		}
	}
	if (f == FATE_LOST_COUNT) {
		w->counts.lost_by_count++;
	} else if (f == FATE_LOST_TIME) {
		w->counts.lost_by_time++;
	}
}

/* Reports and removes, in sending order, the entries the rule says are acknowledged or lost; from the first entry
   that does not fit the report, every entry stays and more is set, so the next call goes on in sending order. */
static void sweep(kpnp_ackwin *w, kpnp_ack_report *rep, fate_fn rule, const void *ctx)
{
	sent_entry *all = entries_of(w);
	size_t i;
	size_t kept = 0u;

	for (i = 0; i < w->used; i++) {
		kpnp_dur_us backoff = kpnp_dur_of(0u);
		fate f = rep->more ? FATE_KEEP : rule(w, ctx, &all[i], &backoff);

		if (f != FATE_KEEP && !report_fits(rep, f, &all[i])) {
			rep->more = true;
			f = FATE_KEEP;
		}
		if (f == FATE_KEEP) {
			all[kept++] = all[i];
		} else {
			report_entry(w, rep, f, &all[i], backoff);
		}
	}
	w->used = kept;
}

/* 5.3, 5.4, REQ-ACK-003, REQ-LOSS-001 */
kpnp_result kpnp_ackwin_on_ack(kpnp_ackwin *w, const kpnp_header *h, kpnp_time_us now, kpnp_ack_report *rep)
{
	ack_view v;
	kpnp_seq newest;

	if (w == NULL || h == NULL || rep == NULL || !advance_now(w, now)) {
		return KPNP_E_INVALID;
	}
	memset(rep, 0, sizeof *rep);
	if ((h->flags & KPNP_HEADER_ACK) == 0u) {
		return KPNP_OK;
	}
	v.bits = h->ack_bits;
	v.last = kpnp_seq_of(w->tx.next.v - 1u);
	if (w->tx.next.v == 0u || !kpnp_seq_extend(h->ack, v.last, &v.acked)) {
		w->counts.acks_ignored++;
		rep->ack_ignored = true;
		return KPNP_OK;
	}
	if (!kpnp_tx_ack_usable(&w->tx, h->ack, NULL)) {
		w->counts.acks_ignored++;
		rep->ack_ignored = true;
	} else {
		take_usable(w, &v, h->ack_delay_ms, now, rep);
	}
	if (!newest_named(&v, &newest)) {
		return KPNP_OK;
	}
	if (!w->have_acked || kpnp_seq_lt(w->newest_acked, newest)) {
		w->have_acked = true;
		w->newest_acked = newest;
	}
	sweep(w, rep, fate_by_ack, &v);
	return KPNP_OK;
}

/* 5.4, REQ-LOSS-001, REQ-LOSS-002 */
kpnp_result kpnp_ackwin_on_time(kpnp_ackwin *w, kpnp_time_us now, kpnp_ack_report *rep)
{
	if (w == NULL || rep == NULL || !advance_now(w, now)) {
		return KPNP_E_INVALID;
	}
	memset(rep, 0, sizeof *rep);
	sweep(w, rep, fate_by_time, &now);
	return KPNP_OK;
}

kpnp_time_us kpnp_ackwin_wake(const kpnp_ackwin *w)
{
	kpnp_time_us t;
	const sent_entry *all;
	size_t i;

	if (w == NULL) {
		return kpnp_time_never();
	}
	t = kpnp_ackwin_ack_due(w);
	all = entries_of_const(w);
	for (i = 0; i < w->used; i++) {
		if (kpnp_time_lt(all[i].deadline, t)) {
			t = all[i].deadline;
		}
	}
	return t;
}

const kpnp_ackwin_counts *kpnp_ackwin_counts_of(const kpnp_ackwin *w)
{
	return w == NULL ? &no_counts : &w->counts;
}
