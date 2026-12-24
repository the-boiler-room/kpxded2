/*
 * sv_perf.h -- Performance, timing, virtual antilag, and visibility helpers
 *              for kpded2-optimized (Tier 1).
 */
#ifndef _SV_PERF_H
#define _SV_PERF_H

/*
 * Active client inside ge->ClientThink (defined in server/sv_user.c).
 * Used to prevent bogus victim-ping antilag rewinds during MDX_HitCheck.
 */
extern client_t *sv_thinking_client;

/*
 * Busy-spin budget before tick deadline in microseconds (default 0 = zero spin).
 * Registered in qcommon/common.c.
 */
extern cvar_t *sv_spin_us;

/*
 * Zero-relink virtual antilag state (implemented in server/sv_antilag.c).
 */
typedef struct
{
	qboolean	active;		/* true when this client slot is virtually rewound/hidden */
	qboolean	hidden;		/* true when history[j].time == 0 (unspawned/teleported) */
	vec3_t		origin;
	vec3_t		mins;
	vec3_t		maxs;
	vec3_t		absmin;
	vec3_t		absmax;
} antilag_virtual_t;

qboolean AntiLag_IsActive (void);
const antilag_virtual_t *AntiLag_GetVirtualClient (int clientnum);
void AntiLag_ResetAll (void);

/*
 * World-first solid line trace for antiwallhack fast-reject (implemented in server/sv_world.c).
 */
trace_t SV_TraceSolidLine (vec3_t start, vec3_t end, edict_t *passedict);

/*
 * Cached client (leafnum, cluster, area) invalidated on SV_LinkEdict & origin change.
 */
Q_INLINE void SV_GetClientVis (client_t *cl, int *cluster, int *area)
{
	edict_t *e = cl->edict;

	if (cl->vis_leafnum <= 0 || cl->vis_linkcount != e->linkcount || !Vec_RoughCompare (cl->vis_origin, e->s.origin))
	{
		int leaf = CM_PointLeafnum (e->s.origin);
		cl->vis_leafnum = leaf;
		cl->vis_cluster = CM_LeafCluster (leaf);
		cl->vis_area = CM_LeafArea (leaf);
		cl->vis_linkcount = e->linkcount;
		FastVectorCopy (e->s.origin, cl->vis_origin);
	}
	*cluster = cl->vis_cluster;
	*area = cl->vis_area;
}

/*
 * Dirty-list tracking for client->entity_state[].{muzzleflash,event} so
 * SV_BuildClientFrame avoids sweeping all 2048 edicts per client per tick.
 */
#define SV_DIRTY_ENT_LIST_MAX	64

Q_INLINE void SV_MarkDirtyEntityState (client_t *cl, int entnum)
{
	if (cl->num_dirty_ents < SV_DIRTY_ENT_LIST_MAX)
		cl->dirty_ents[cl->num_dirty_ents++] = (uint16)entnum;
	else
		cl->num_dirty_ents = SV_DIRTY_ENT_LIST_MAX + 1;
}

/*
 * Rational microsecond tick pacer (eliminates 1000/sv_fps integer truncation drift:
 * e.g., 30 Hz = 33,333.33 us/tick exact, 60 Hz = 16,666.67 us/tick exact)
 * with PID-based phase staggering for multi-instance VPS deployments.
 */
typedef struct
{
	int64	base_us;
	int64	tick_index;
	int64	phase_us;
	int		fps;
} sv_tick_clock_t;

Q_INLINE uint32 SV_PidHash (uint32 pid)
{
	pid = (pid ^ 61U) ^ (pid >> 16);
	pid += (pid << 3);
	pid ^= (pid >> 4);
	pid *= 0x27d4eb2dU;
	pid ^= (pid >> 15);
	return pid;
}

Q_INLINE int64 SV_TickClock_PidPhaseUs (int fps, uint32 pid)
{
	int64 tick_us;
	if (fps <= 0)
		fps = 10;
	tick_us = 1000000LL / fps;
	if (tick_us <= 1)
		return 0;
	return (int64)(SV_PidHash (pid) % (uint32)tick_us);
}

Q_INLINE void SV_TickClock_Reset (sv_tick_clock_t *clk, int64 now_us, int fps, uint32 pid)
{
	if (fps <= 0)
		fps = 10;
	clk->fps = fps;
	clk->phase_us = SV_TickClock_PidPhaseUs (fps, pid);
	clk->base_us = now_us + clk->phase_us;
	clk->tick_index = 0;
}

Q_INLINE int64 SV_TickClock_DeadlineUs (const sv_tick_clock_t *clk)
{
	return clk->base_us + (clk->tick_index * 1000000LL) / clk->fps;
}

Q_INLINE int64 SV_TickClock_RemainingUs (const sv_tick_clock_t *clk, int64 now_us)
{
	int64 rem = SV_TickClock_DeadlineUs (clk) - now_us;
	return rem > 0 ? rem : 0;
}

Q_INLINE void SV_TickClock_Advance (sv_tick_clock_t *clk, int64 now_us)
{
	int64 tick_us = 1000000LL / clk->fps;
	clk->tick_index++;
	if (now_us - SV_TickClock_DeadlineUs (clk) > tick_us * 2)
	{
		clk->base_us = now_us;
		clk->tick_index = 1;
	}
}

/*
 * Wall-clock token-bucket rate limiter (sv_fps-independent) with proportional
 * burst clamp(rate / 5, 1400, 4096) and rolling 1-second EWMA for packetdup.
 */
Q_INLINE int SV_RateBucket_Burst (int rate)
{
	int burst;
	if (rate < 1000)
		rate = 1000;
	burst = rate / 5;
	if (burst < 1400)
		burst = 1400;
	else if (burst > 4096)
		burst = 4096;
	return burst;
}

Q_INLINE qboolean SV_RateBucket_ShouldDrop (client_t *c, int64 now_us)
{
	int64	dt_us;
	int		rate = c->rate < 1000 ? 1000 : c->rate;
	int		burst = SV_RateBucket_Burst (rate);

	if (!c->rate_last_us || (now_us - c->rate_last_us) > 10000000LL)
	{
		c->rate_last_us = now_us;
		c->rate_tokens = (double)burst;
		c->rate_ewma_us = now_us;
		c->rate_bps_ewma = 0.0;
		c->message_total = 0;
		return false;
	}

	dt_us = now_us - c->rate_last_us;
	if (dt_us > 0)
	{
		c->rate_tokens += (double)rate * ((double)dt_us * 1e-6);
		if (c->rate_tokens > (double)burst)
			c->rate_tokens = (double)burst;
		c->rate_last_us = now_us;
	}

	if (c->rate_ewma_us)
	{
		double dt = (double)(now_us - c->rate_ewma_us) * 1e-6;
		if (dt >= 1.0)
			c->rate_bps_ewma = 0.0;
		else if (dt > 0.0)
			c->rate_bps_ewma *= (1.0 - dt);
		c->rate_ewma_us = now_us;
		c->message_total = (int)c->rate_bps_ewma;
	}

	if (c->rate_tokens < 0.0)
	{
		c->surpressCount++;
		return true;
	}

	return false;
}

Q_INLINE void SV_RateBucket_Debit (client_t *c, int bytes, int64 now_us)
{
	double dt;

	c->rate_tokens -= (double)bytes;

	if (!c->rate_ewma_us)
	{
		c->rate_ewma_us = now_us;
		c->rate_bps_ewma = (double)bytes;
	}
	else
	{
		dt = (double)(now_us - c->rate_ewma_us) * 1e-6;
		if (dt < 0.0)
			dt = 0.0;
		if (dt >= 1.0)
			c->rate_bps_ewma = (double)bytes;
		else
			c->rate_bps_ewma = c->rate_bps_ewma * (1.0 - dt) + (double)bytes;
		c->rate_ewma_us = now_us;
	}
	c->message_total = (int)c->rate_bps_ewma;
}

/*
==============================================================================
12-SERVER NEAR-FREE IDLE & UNIFIED AUTORECORD POLICY HELPERS
==============================================================================
*/

Q_INLINE qboolean SV_ShouldEnterAutoIdle (qboolean autoidle_on, qboolean already_idle, qboolean vote_pending_reset,
	int human_count, uint32 now_ms, uint32 map_boot_ms, uint32 last_human_dc_ms)
{
	if (!autoidle_on || already_idle || vote_pending_reset)
		return false;
	if (human_count > 0)
		return false;
	/* Gate 1: >= 10s post-map-boot so startup scripts, game timers, and initial bot spawns settle */
	if ((uint32)(now_ms - map_boot_ms) < 10000u)
		return false;
	/* Gate 2: >= 65s after last human disconnect (clears 15-20s SV_Vote_PendingEmptyReset + 60s mod ResetServer(true)) */
	if (last_human_dc_ms != 0 && (uint32)(now_ms - last_human_dc_ms) < 65000u)
		return false;
	return true;
}

/*
 * Unified sv_autorecord float semantics:
 *   0        -> disabled (returns 0)
 *  <0        -> unlimited (returns -1)
 *   1        -> enabled, honor sv_autorecord_max (default 50)
 *  >1        -> enabled, direct max demo count cap
 */
Q_INLINE int SV_AutoRecordEffectiveCap (float autorecord_val, int max_val)
{
	if (autorecord_val == 0.0f)
		return 0;
	if (autorecord_val < 0.0f)
		return -1;
	if ((int)autorecord_val == 1)
		return (max_val >= 1) ? max_val : 50;
	return (int)autorecord_val;
}

#endif /* _SV_PERF_H */
