/*
 * sv_perf.h -- Performance, timing, virtual antilag, and visibility helpers
 *              for kpded2-optimized (Tier 1).
 */
#ifndef _SV_PERF_H
#define _SV_PERF_H

/*
 * Active client inside ge->ClientThink (defined in sv_user.c on sec-wd;
 * defined in sv_init.c for standalone core-perf builds until merge).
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

#endif /* _SV_PERF_H */
