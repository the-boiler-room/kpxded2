/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Size and rate (Sections 4.5, 5.5, 5.6), declared in sm/kpnp_pacing.h.

   The allowance is a token bucket in integers. The level is counted in units of one byte over a million, so a
   microsecond at a rate of r bytes a second adds r units and a datagram of n bytes costs n * 1000000 units. The
   bucket holds at most B * 1000000 units, B being the burst of 5.5. A rate is at most 4294967295 and a datagram at
   most the mtu, so the capacity is below 2^54 for any mtu a HELLO can carry, and the time added is limited to what
   fills the bucket before it is multiplied by the rate: no product here passes 2^64. */

#include "sm/kpnp_pacing.h"

#include "base/kpnp_arith.h"

/* 4.5, REQ-HELLO-013: what holds before the peer's HELLO. */
#define PACING_MTU_BEFORE_HELLO 576u
#define PACING_RATE_BEFORE_HELLO 25000u
/* 4.5: a "rate" below this is read as this; its upper bound is B.42's. */
#define PACING_RATE_FLOOR 2500u
#define PACING_RATE_CEILING 4294967295u
#define PACING_UNITS 1000000u /* units of the bucket in one byte */
#define PACING_BURST_DIVISOR 10u
#define PACING_BURST_DATAGRAMS 2u
/* 5.6, REQ-CLOSE-002: a connection is not given up for silence before this. */
#define PACING_IDLE_FLOOR_US 30000000u
/* 5.6: the copies of CLOSE are all sent within five seconds of the first. Three copies make two gaps of at most a
   second, so that the last is due with three seconds to spare for a late wake. */
#define PACING_CLOSE_COPIES 3u
#define PACING_CLOSE_GAP_CEILING_US 1000000u
/* The sender's defaults when no configuration is given. */
#define PACING_KEEPALIVE_US 1000000u
#define PACING_CLOSE_GAP_US 50000u

struct kpnp_pacing {
	kpnp_pacing_config cfg;
	kpnp_pacing_counts counts;
	uint64_t level;    /* units, as of bucket_at; never above cap */
	uint64_t cap;      /* units: the burst B times PACING_UNITS */
	uint64_t rate;     /* bytes a second of the peer, within the floor and the ceiling */
	uint64_t received; /* datagrams received (Section 2) */
	kpnp_time_us bucket_at;
	kpnp_time_us held_since; /* the first refusal for the rate since a datagram with a message left */
	bool held;
	kpnp_time_us last_sent;
	kpnp_time_us last_received;
	uint32_t mtu;
};

static const kpnp_pacing_counts no_counts = {0};

size_t kpnp_pacing_size(void)
{
	return sizeof(struct kpnp_pacing);
}

static uint64_t clamp_rate(kpnp_rate r)
{
	if (r.v < PACING_RATE_FLOOR) {
		return PACING_RATE_FLOOR;
	}
	return r.v > PACING_RATE_CEILING ? PACING_RATE_CEILING : r.v;
}

static uint32_t clamp_mtu(uint32_t mtu)
{
	return mtu < PACING_MTU_BEFORE_HELLO ? PACING_MTU_BEFORE_HELLO : mtu;
}

/* 5.5: B is one tenth of the rate or two datagrams of the mtu, whichever is larger; in units. */
static uint64_t burst_units(uint64_t rate, uint32_t mtu)
{
	uint64_t tenth = rate / PACING_BURST_DIVISOR;
	uint64_t datagrams = (uint64_t)PACING_BURST_DATAGRAMS * mtu;

	return (tenth > datagrams ? tenth : datagrams) * PACING_UNITS;
}

/* Whole microseconds that add at least `units` at the rate. */
static uint64_t wait_for(uint64_t units, uint64_t rate)
{
	return units / rate + (units % rate != 0u ? 1u : 0u);
}

/* The level at now without changing the bucket. */
static uint64_t level_at(const kpnp_pacing *p, kpnp_time_us now)
{
	uint64_t dt = kpnp_time_since(now, p->bucket_at).v;

	if (dt >= wait_for(p->cap - p->level, p->rate)) {
		return p->cap;
	}
	return p->level + p->rate * dt;
}

static void settle(kpnp_pacing *p, kpnp_time_us now)
{
	p->level = level_at(p, now);
	if (p->bucket_at.v < now.v) {
		p->bucket_at = now;
	}
}

static void set_limits(kpnp_pacing *p, uint64_t rate, uint32_t mtu)
{
	p->rate = rate;
	p->mtu = mtu;
	p->cap = burst_units(rate, mtu);
}

void kpnp_pacing_init(kpnp_pacing *p, const kpnp_pacing_config *cfg, kpnp_time_us now)
{
	if (p == NULL) {
		return;
	}
	p->cfg.keepalive = kpnp_dur_of(PACING_KEEPALIVE_US);
	p->cfg.idle = kpnp_dur_of(PACING_IDLE_FLOOR_US);
	p->cfg.close_gap = kpnp_dur_of(PACING_CLOSE_GAP_US);
	p->cfg.ignore_rate = 0u;
	if (cfg != NULL) {
		p->cfg = *cfg;
	}
	if (p->cfg.idle.v < PACING_IDLE_FLOOR_US) {
		p->cfg.idle = kpnp_dur_of(PACING_IDLE_FLOOR_US);
	}
	if (p->cfg.close_gap.v > PACING_CLOSE_GAP_CEILING_US) {
		p->cfg.close_gap = kpnp_dur_of(PACING_CLOSE_GAP_CEILING_US);
	}
	p->counts = no_counts;
	p->received = 0u;
	p->held = false;
	p->held_since = now;
	set_limits(p, PACING_RATE_BEFORE_HELLO, PACING_MTU_BEFORE_HELLO);
	p->level = p->cap;
	p->bucket_at = now;
	p->last_sent = now;
	p->last_received = now;
}

/* REQ-RATE-010, -011: the new rate and burst hold from now on. The level is what the old rate has made of it by
   now and is never raised by the change, only cut to a smaller burst: what leaves in a period that spans the
   change is then bounded by each rate's allowance for its part plus the larger burst. */
static void change_limits(kpnp_pacing *p, uint64_t rate, uint32_t mtu, kpnp_time_us now)
{
	settle(p, now);
	set_limits(p, rate, mtu);
	if (p->level > p->cap) {
		p->level = p->cap;
	}
}

void kpnp_pacing_peer_hello(kpnp_pacing *p, uint32_t mtu, kpnp_rate rate, kpnp_time_us now)
{
	if (p != NULL) {
		change_limits(p, clamp_rate(rate), clamp_mtu(mtu), now);
	}
}

void kpnp_pacing_peer_rate(kpnp_pacing *p, kpnp_rate rate, kpnp_time_us now)
{
	if (p != NULL) {
		change_limits(p, clamp_rate(rate), p->mtu, now);
	}
}

uint32_t kpnp_pacing_mtu(const kpnp_pacing *p)
{
	return p == NULL ? PACING_MTU_BEFORE_HELLO : p->mtu;
}

/* The time `wait` microseconds after now, or never. */
static kpnp_time_us after(kpnp_time_us now, uint64_t wait)
{
	kpnp_time_us t;

	return kpnp_time_add(now, kpnp_dur_of(wait), &t) ? t : kpnp_time_never();
}

/* The sender is held by the rate from its first refusal on. */
static void hold(kpnp_pacing *p, kpnp_time_us now)
{
	if (!p->held) {
		p->held = true;
		p->held_since = now;
	}
}

bool kpnp_pacing_may_send(kpnp_pacing *p, size_t len, kpnp_time_us now, kpnp_time_us *at)
{
	uint64_t cost;
	uint64_t level;
	kpnp_time_us when = now;
	bool ok = false;

	if (p != NULL && len <= p->mtu) {
		cost = (uint64_t)len * PACING_UNITS;
		level = level_at(p, now);
		ok = p->cfg.ignore_rate != 0u || cost <= level;
		if (!ok) {
			kpnp_time_us base = kpnp_time_lt(now, p->bucket_at) ? p->bucket_at : now;

			when = after(base, wait_for(cost - level, p->rate));
			hold(p, base);
		}
	} else {
		when = kpnp_time_never(); /* a datagram larger than the mtu may never go (REQ-RATE-001) */
	}
	if (at != NULL) {
		*at = when;
	}
	return ok;
}

size_t kpnp_pacing_allowance(const kpnp_pacing *p, kpnp_time_us now)
{
	uint64_t bytes;

	if (p == NULL) {
		return 0u;
	}
	if (p->cfg.ignore_rate != 0u) {
		return SIZE_MAX;
	}
	bytes = level_at(p, now) / PACING_UNITS;
	return bytes < (uint64_t)SIZE_MAX ? (size_t)bytes : SIZE_MAX;
}

bool kpnp_pacing_may_send_empty(const kpnp_pacing *p)
{
	return p != NULL && p->counts.empty_sent < p->received;
}

static void add_saturating(uint64_t *x, uint64_t n)
{
	*x = n > UINT64_MAX - *x ? UINT64_MAX : *x + n;
}

/* A datagram with a message ends the hold, which counts as paced, and spends its cost. A sender that spends more
   than the level holds (it did not ask may_send, or sent more than the mtu) empties the bucket and no more; the
   level is compared in whole bytes first so that no cost is multiplied out of range. */
static void spend(kpnp_pacing *p, size_t len, kpnp_time_us now)
{
	if (p->held) {
		add_saturating(&p->counts.paced.v, kpnp_time_since(now, p->held_since).v);
		p->held = false;
	}
	if (p->cfg.ignore_rate != 0u) {
		return;
	}
	settle(p, now);
	if ((uint64_t)len > p->level / PACING_UNITS) {
		p->level = 0u;
	} else {
		p->level -= (uint64_t)len * PACING_UNITS;
	}
}

void kpnp_pacing_sent(kpnp_pacing *p, size_t len, bool has_message, kpnp_time_us now)
{
	if (p == NULL) {
		return;
	}
	if (has_message) {
		spend(p, len, now);
	} else {
		add_saturating(&p->counts.empty_sent, 1u);
	}
	if (p->last_sent.v < now.v) {
		p->last_sent = now;
	}
}

void kpnp_pacing_received(kpnp_pacing *p, kpnp_time_us now)
{
	if (p == NULL) {
		return;
	}
	add_saturating(&p->received, 1u);
	if (p->last_received.v < now.v) {
		p->last_received = now;
	}
}

bool kpnp_pacing_keepalive_due(const kpnp_pacing *p, kpnp_time_us now)
{
	return p != NULL && !kpnp_dur_lt(kpnp_time_since(now, p->last_sent), p->cfg.keepalive);
}

bool kpnp_pacing_idle_expired(const kpnp_pacing *p, kpnp_time_us now)
{
	return p != NULL && !kpnp_dur_lt(kpnp_time_since(now, p->last_received), p->cfg.idle);
}

kpnp_time_us kpnp_pacing_wake(const kpnp_pacing *p)
{
	kpnp_time_us keep;
	kpnp_time_us idle;

	if (p == NULL) {
		return kpnp_time_never();
	}
	keep = after(p->last_sent, p->cfg.keepalive.v);
	idle = after(p->last_received, p->cfg.idle.v);
	return kpnp_time_lt(idle, keep) ? idle : keep;
}

kpnp_time_us kpnp_pacing_close_time(const kpnp_pacing *p, kpnp_time_us first, uint32_t copy)
{
	if (p == NULL || copy >= PACING_CLOSE_COPIES) {
		return kpnp_time_never();
	}
	return after(first, p->cfg.close_gap.v * copy);
}

const kpnp_pacing_counts *kpnp_pacing_counts_of(const kpnp_pacing *p)
{
	return p == NULL ? &no_counts : &p->counts;
}
