/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
/*
 * server/sv_antilag_ext.c -- Step 5a Transport-Independent Extended Antilag:
 *   1. GMF_KPX_ANTILAG_SCOPE explicit weapon-fire rewind scope for MDX_HitCheck
 *   2. Moving SOLID_BSP bmodel 128-frame virtual history ring
 *   3. Fair sv_antilag_maxms (250ms default) & opt-in sv_antilag_cover_grace_ms (0 default)
 */

#include "server.h"
#include "sv_antilag_ext.h"

cvar_t *sv_antilag_maxms = NULL;
cvar_t *sv_antilag_cover_grace_ms = NULL;

/* Per-client extended pose history (origin, angles, frame, mins, maxs), lazy-allocated to maxclients */
static antilag_pose_t	(*pose_history)[NUM_ANTILAG_HISTORY] = NULL;
static int				pose_history_cap = 0;
static int				pose_head[MAX_CLIENTS];

/* Explicit fire-scope state (saved live poses + active virtual bounds) */
static qboolean			scope_active = false;
static int				scope_attacker_num = 0;
static int				scope_rewind_ms = 0;
static qboolean			scope_saved_valid[MAX_CLIENTS];
static antilag_pose_t	scope_saved[MAX_CLIENTS];
static antilag_virtual_t scope_virtual[MAX_CLIENTS];

/* Moving SOLID_BSP bmodel history ring (doors/lifts/trains), lazy-allocated on first movement */
typedef struct
{
	qboolean	seen;
	vec3_t		origin;
	vec3_t		angles;
	vec3_t		absmin;
	vec3_t		absmax;
	uint32		seen_time;
} bmodel_baseline_t;

typedef struct
{
	uint32	time;
	vec3_t	origin;
	vec3_t	angles;
	vec3_t	absmin;
	vec3_t	absmax;
} bmodel_sample_t;

typedef struct
{
	qboolean		inuse;
	int				entnum;
	uint32			last_move_time;
	int				head;
	bmodel_sample_t	samples[ANTILAG_BMODEL_HISTORY];
} bmodel_track_t;

static bmodel_baseline_t		*bmodel_baselines = NULL;
static int						bmodel_baselines_cap = 0;
static bmodel_track_t			*bmodel_tracks = NULL;
static antilag_bmodel_virtual_t	bmodel_virtual[ANTILAG_MAX_MOVING_BMODELS];
static int						bmodel_virtual_count = 0;
static qboolean					bmodel_virtual_active = false;

static qboolean EnsurePoseHistoryCap (int needed)
{
	antilag_pose_t (*grown)[NUM_ANTILAG_HISTORY];
	if (needed <= 0)
		return false;
	if (needed > MAX_CLIENTS)
		needed = MAX_CLIENTS;
	if (needed <= pose_history_cap && pose_history)
		return true;
	grown = (antilag_pose_t (*)[NUM_ANTILAG_HISTORY])realloc (pose_history,
		(size_t)needed * sizeof(*pose_history));
	if (!grown)
		return false;
	memset (grown + pose_history_cap, 0,
		(size_t)(needed - pose_history_cap) * sizeof(*pose_history));
	pose_history = grown;
	pose_history_cap = needed;
	return true;
}

static qboolean EnsureBmodelTracks (void)
{
	if (bmodel_tracks)
		return true;
	bmodel_tracks = (bmodel_track_t *)calloc (ANTILAG_MAX_MOVING_BMODELS, sizeof(bmodel_track_t));
	return bmodel_tracks != NULL;
}

static void EnsureBmodelBaselinesCap (int needed)
{
	bmodel_baseline_t *grown;
	if (needed <= bmodel_baselines_cap)
		return;
	grown = (bmodel_baseline_t *)realloc (bmodel_baselines, (size_t)needed * sizeof(bmodel_baseline_t));
	if (!grown)
		return;
	memset (grown + bmodel_baselines_cap, 0, (size_t)(needed - bmodel_baselines_cap) * sizeof(bmodel_baseline_t));
	bmodel_baselines = grown;
	bmodel_baselines_cap = needed;
}

void AntiLagExt_PurgeTransient (void)
{
	if (scope_active)
		AntiLagExt_EndFireScope ();
	free (pose_history);
	pose_history = NULL;
	pose_history_cap = 0;
	memset (pose_head, 0, sizeof(pose_head));
	free (bmodel_baselines);
	bmodel_baselines = NULL;
	bmodel_baselines_cap = 0;
	free (bmodel_tracks);
	bmodel_tracks = NULL;
	bmodel_virtual_count = 0;
	bmodel_virtual_active = false;
}

static void LerpVec3 (float frac, const vec3_t a, const vec3_t b, vec3_t out)
{
	out[0] = a[0] + frac * (b[0] - a[0]);
	out[1] = a[1] + frac * (b[1] - a[1]);
	out[2] = a[2] + frac * (b[2] - a[2]);
}

static float LerpAngleShort (float frac, float a, float b)
{
	float diff = b - a;
	while (diff > 180.0f)
		diff -= 360.0f;
	while (diff < -180.0f)
		diff += 360.0f;
	return a + frac * diff;
}

static void LerpAngles3 (float frac, const vec3_t a, const vec3_t b, vec3_t out)
{
	out[0] = LerpAngleShort (frac, a[0], b[0]);
	out[1] = LerpAngleShort (frac, a[1], b[1]);
	out[2] = LerpAngleShort (frac, a[2], b[2]);
}

void AntiLagExt_Init (void)
{
	sv_antilag_maxms = Cvar_Get ("sv_antilag_maxms", "300", 0);
	sv_antilag_maxms->help = "Maximum network RTT+jitter anti-lag allowance in ms ABOVE client interpolation delay (0 = use sv_antilag limit). Default 300.\n";

	sv_antilag_cover_grace_ms = Cvar_Get ("sv_antilag_cover_grace_ms", "0", 0);
	sv_antilag_cover_grace_ms->help = "Opt-in cover-grace ceiling in ms (0 = disabled). Rejects shots rewound beyond this threshold when victim's live pose is behind solid cover.\n";
}

int AntiLagExt_EffectiveLimitMs (void)
{
	int base_limit = (sv_antilag && sv_antilag->intvalue > 1) ? sv_antilag->intvalue : 500;
	int max_ms = sv_antilag_maxms ? sv_antilag_maxms->intvalue : 0;

	if (max_ms > 0)
	{
		if (max_ms > 1000)
			max_ms = 1000;
		if (max_ms < base_limit)
			return max_ms;
	}
	return base_limit;
}

/* Wave 2 A1: effective_limit = sv_antilag_maxms + framediv * tick_ms + clamped_interp_bias
 * so EU (140 ms) and AU (220-300 ms) players are NEVER clipped by 1-frame interpolation at 10 Hz or 40 Hz! */
int AntiLagExt_EffectiveLimitForClient (const client_t *cl)
{
	int rtt_cap = AntiLagExt_EffectiveLimitMs ();
	int sfps, tick_ms, fdiv, bias_ms, total;

	if (!cl)
		return rtt_cap;
	sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
	tick_ms = 1000 / sfps;
	if (tick_ms < 1)
		tick_ms = 1;
	fdiv = cl->framediv > 0 ? cl->framediv : 1;
	bias_ms = cl->interp_bias_ms;
	if (bias_ms < 0)
		bias_ms = 0;
	else if (bias_ms > 75)
		bias_ms = 75;

	total = rtt_cap + fdiv * tick_ms + bias_ms;
	if (total > 1000)
		total = 1000;
	return total;
}

void AntiLagExt_ResetAll (void)
{
	if (scope_active)
		AntiLagExt_EndFireScope ();

	AntiLagExt_PurgeTransient ();
	memset (scope_saved_valid, 0, sizeof(scope_saved_valid));
	memset (scope_saved, 0, sizeof(scope_saved));
	memset (scope_virtual, 0, sizeof(scope_virtual));
	memset (bmodel_virtual, 0, sizeof(bmodel_virtual));
	bmodel_virtual_count = 0;
	bmodel_virtual_active = false;
	scope_active = false;
	scope_attacker_num = 0;
	scope_rewind_ms = 0;
}

static bmodel_track_t *FindBmodelTrack (int entnum)
{
	int i;

	if (!bmodel_tracks)
		return NULL;

	for (i = 0; i < ANTILAG_MAX_MOVING_BMODELS; i++)
	{
		if (bmodel_tracks[i].inuse && bmodel_tracks[i].entnum == entnum)
			return &bmodel_tracks[i];
	}
	return NULL;
}

static bmodel_track_t *AllocOrEvictBmodelTrack (int entnum, const bmodel_baseline_t *base)
{
	int i;
	int slot = -1;
	uint32 oldest_time = 0xFFFFFFFFu;

	if (!EnsureBmodelTracks ())
		return NULL;

	for (i = 0; i < ANTILAG_MAX_MOVING_BMODELS; i++)
	{
		if (!bmodel_tracks[i].inuse)
		{
			slot = i;
			break;
		}
		if (bmodel_tracks[i].last_move_time <= oldest_time)
		{
			oldest_time = bmodel_tracks[i].last_move_time;
			slot = i;
		}
	}

	if (slot < 0)
		return NULL;

	if (bmodel_tracks[slot].inuse && bmodel_baselines
		&& bmodel_tracks[slot].entnum >= 0 && bmodel_tracks[slot].entnum < bmodel_baselines_cap)
		bmodel_baselines[bmodel_tracks[slot].entnum].seen = false;

	memset (&bmodel_tracks[slot], 0, sizeof(bmodel_tracks[slot]));
	bmodel_tracks[slot].inuse = true;
	bmodel_tracks[slot].entnum = entnum;
	bmodel_tracks[slot].last_move_time = sv.time;
	if (base && base->seen)
	{
		/* Seed initial closed/spawn pose as sample 0 so first tick of motion interpolates cleanly */
		bmodel_tracks[slot].head = 0;
		VectorCopy (base->origin, bmodel_tracks[slot].samples[0].origin);
		VectorCopy (base->angles, bmodel_tracks[slot].samples[0].angles);
		VectorCopy (base->absmin, bmodel_tracks[slot].samples[0].absmin);
		VectorCopy (base->absmax, bmodel_tracks[slot].samples[0].absmax);
		bmodel_tracks[slot].samples[0].time = base->seen_time;
	}
	return &bmodel_tracks[slot];
}

void AntiLagExt_Update (void)
{
	int i, mc;
	qboolean any_active = false;

	/* Wave 2 Part 1 CPU win: skip cleanly when antilag is off (and DLL doesn't use scope) or 0 players active */
	if ((!sv_antilag || !sv_antilag->intvalue) && !(svs.game_features & GMF_KPX_ANTILAG_SCOPE))
		return;

	mc = maxclients ? maxclients->intvalue : 0;
	if (mc > MAX_CLIENTS)
		mc = MAX_CLIENTS;

	if (svs.clients && mc > 0)
	{
		for (i = 0; i < mc; i++)
		{
			edict_t *e = svs.clients[i].edict;
			if (e && e->inuse && e->area.prev)
			{
				any_active = true;
				break;
			}
		}
	}
	if (!any_active)
		return;

	/* 1. Record extended player poses (origin, angles, frame, mins, maxs) */
	if (svs.clients && mc > 0 && EnsurePoseHistoryCap (mc))
	{
		for (i = 0; i < mc; i++)
		{
			client_t *cl = &svs.clients[i];
			edict_t *e = cl->edict;
			int head;

			if (!e)
				continue;

			if (!e->area.prev)
			{
				pose_history[i][pose_head[i]].time = 0;
				continue;
			}

			if (e->s.event == EV_PLAYER_TELEPORT
				|| e->s.event == EV_OTHER_TELEPORT
				|| (e->client && (e->client->ps.pmove.pm_flags & PMF_TIME_TELEPORT)))
			{
				pose_history[i][pose_head[i]].time = 0;
			}

			pose_head[i]++;
			if (pose_head[i] >= NUM_ANTILAG_HISTORY)
				pose_head[i] = 0;
			head = pose_head[i];

			VectorCopy (e->s.origin, pose_history[i][head].origin);
			VectorCopy (e->s.angles, pose_history[i][head].angles);
			VectorCopy (e->mins, pose_history[i][head].mins);
			VectorCopy (e->maxs, pose_history[i][head].maxs);
			pose_history[i][head].frame = e->s.frame;
			pose_history[i][head].time = sv.time;
		}
	}

	/* 2. Track & record moving SOLID_BSP bmodels (doors/lifts/trains) */
	if (!ge || !ge->edicts || ge->edict_size <= 0)
		return;

	{
		int need_cap = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
		if (ge->num_edicts > need_cap)
			need_cap = ge->num_edicts;
		EnsureBmodelBaselinesCap (need_cap);
	}

	for (i = mc + 1; i < ge->num_edicts; i++)
	{
		edict_t *e = EDICT_NUM (i);
		bmodel_track_t *tr;
		bmodel_baseline_t *base = (bmodel_baselines && i < bmodel_baselines_cap) ? &bmodel_baselines[i] : NULL;

		if (!e->inuse || e->solid != SOLID_BSP || !e->area.prev)
		{
			if (base)
				base->seen = false;
			continue;
		}

		tr = FindBmodelTrack (i);
		if (!tr)
		{
			if (!base)
				continue;
			if (!base->seen)
			{
				base->seen = true;
				VectorCopy (e->s.origin, base->origin);
				VectorCopy (e->s.angles, base->angles);
				VectorCopy (e->absmin, base->absmin);
				VectorCopy (e->absmax, base->absmax);
				base->seen_time = sv.time;
				continue;
			}
			if (VectorCompare (e->s.origin, base->origin)
				&& VectorCompare (e->s.angles, base->angles))
			{
				base->seen_time = sv.time;
				continue;
			}
			/* Only allocate/LRU-evict a bmodel_tracks[] ring AFTER real movement from spawn pose */
			tr = AllocOrEvictBmodelTrack (i, base);
			if (!tr)
				continue;
		}

		if (!VectorCompare (e->s.origin, tr->samples[tr->head].origin)
			|| !VectorCompare (e->s.angles, tr->samples[tr->head].angles))
		{
			tr->last_move_time = sv.time;
		}

		tr->head++;
		if (tr->head >= ANTILAG_BMODEL_HISTORY)
			tr->head = 0;

		VectorCopy (e->s.origin, tr->samples[tr->head].origin);
		VectorCopy (e->s.angles, tr->samples[tr->head].angles);
		VectorCopy (e->absmin, tr->samples[tr->head].absmin);
		VectorCopy (e->absmax, tr->samples[tr->head].absmax);
		tr->samples[tr->head].time = sv.time;
	}

	/* Invalidate tracks for bmodels that were freed or unlinked */
	if (!bmodel_tracks)
		return;
	for (i = 0; i < ANTILAG_MAX_MOVING_BMODELS; i++)
	{
		bmodel_track_t *tr = &bmodel_tracks[i];
		edict_t *e;
		if (!tr->inuse)
			continue;
		if (tr->entnum <= mc || tr->entnum >= ge->num_edicts)
		{
			if (bmodel_baselines && tr->entnum >= 0 && tr->entnum < bmodel_baselines_cap)
				bmodel_baselines[tr->entnum].seen = false;
			tr->inuse = false;
			continue;
		}
		e = EDICT_NUM (tr->entnum);
		if (!e->inuse || e->solid != SOLID_BSP)
		{
			if (bmodel_baselines && tr->entnum >= 0 && tr->entnum < bmodel_baselines_cap)
				bmodel_baselines[tr->entnum].seen = false;
			tr->inuse = false;
			continue;
		}
		if (!e->area.prev)
			tr->samples[tr->head].time = 0;
	}
}

static qboolean SampleClientPose (int clientnum, const edict_t *e, uint32 target_time, uint32 live_time, antilag_pose_t *out)
{
	int head;
	int j, k;
	const antilag_pose_t *hist;
	const antilag_pose_t *head_rec;

	if (!pose_history || clientnum < 0 || clientnum >= pose_history_cap)
		return false;

	head = pose_head[clientnum];
	j = k = head;
	hist = pose_history[clientnum];
	head_rec = &hist[head];

	do
	{
		if (hist[j].time <= target_time)
			break;
		k = j;
		j--;
		if (j < 0)
			j = NUM_ANTILAG_HISTORY - 1;
	}
	while (j != head);

	if (!hist[j].time)
		return false; /* hidden / unspawned / teleported */

	if (j == k && j == head && target_time > head_rec->time)
	{
		int dt = (int)(live_time - head_rec->time);
		if (dt > 0)
		{
			float frac = (float)(target_time - head_rec->time) / (float)dt;
			if (frac < 0.0f) frac = 0.0f;
			else if (frac > 1.0f) frac = 1.0f;

			LerpVec3 (frac, head_rec->origin, e->s.origin, out->origin);
			LerpAngles3 (frac, head_rec->angles, e->s.angles, out->angles);
			LerpVec3 (frac, head_rec->mins, e->mins, out->mins);
			LerpVec3 (frac, head_rec->maxs, e->maxs, out->maxs);
			out->frame = (frac >= 0.5f) ? e->s.frame : head_rec->frame;
		}
		else
		{
			VectorCopy (e->s.origin, out->origin);
			VectorCopy (e->s.angles, out->angles);
			VectorCopy (e->mins, out->mins);
			VectorCopy (e->maxs, out->maxs);
			out->frame = e->s.frame;
		}
	}
	else if (j != k && j != head)
	{
		int dt = (int)(hist[k].time - hist[j].time);
		if (dt > 0)
		{
			float frac = (float)(target_time - hist[j].time) / (float)dt;
			if (frac < 0.0f) frac = 0.0f;
			else if (frac > 1.0f) frac = 1.0f;

			LerpVec3 (frac, hist[j].origin, hist[k].origin, out->origin);
			LerpAngles3 (frac, hist[j].angles, hist[k].angles, out->angles);
			LerpVec3 (frac, hist[j].mins, hist[k].mins, out->mins);
			LerpVec3 (frac, hist[j].maxs, hist[k].maxs, out->maxs);
			out->frame = (frac >= 0.5f) ? hist[k].frame : hist[j].frame;
		}
		else
		{
			VectorCopy (hist[k].origin, out->origin);
			VectorCopy (hist[k].angles, out->angles);
			VectorCopy (hist[k].mins, out->mins);
			VectorCopy (hist[k].maxs, out->maxs);
			out->frame = hist[k].frame;
		}
	}
	else
	{
		if (!hist[k].time)
			return false;
		VectorCopy (hist[k].origin, out->origin);
		VectorCopy (hist[k].angles, out->angles);
		VectorCopy (hist[k].mins, out->mins);
		VectorCopy (hist[k].maxs, out->maxs);
		out->frame = hist[k].frame;
	}

	out->time = target_time;
	return true;
}

void AntiLagExt_RewindBmodels (uint32 target_time, uint32 live_time)
{
	int i;

	bmodel_virtual_count = 0;
	bmodel_virtual_active = false;

	if (!bmodel_tracks || !ge || !ge->edicts || ge->edict_size <= 0)
		return;

	for (i = 0; i < ANTILAG_MAX_MOVING_BMODELS; i++)
	{
		const bmodel_track_t *tr = &bmodel_tracks[i];
		edict_t *e;
		int head, j, k;
		const bmodel_sample_t *head_rec;
		antilag_bmodel_virtual_t *bv;

		if (!tr->inuse)
			continue;
		if (tr->entnum < 1 || tr->entnum >= ge->num_edicts)
			continue;

		e = EDICT_NUM (tr->entnum);
		if (!e->inuse || e->solid != SOLID_BSP || !e->area.prev)
			continue;

		head = tr->head;
		j = k = head;
		do
		{
			if (tr->samples[j].time <= target_time)
				break;
			k = j;
			j--;
			if (j < 0)
				j = ANTILAG_BMODEL_HISTORY - 1;
		}
		while (j != head);

		bv = &bmodel_virtual[bmodel_virtual_count];
		bv->active = true;
		bv->hidden = false;
		bv->entnum = tr->entnum;
		bv->edict = e;

		if (!tr->samples[j].time)
		{
			bv->hidden = true;
			bmodel_virtual_count++;
			continue;
		}

		head_rec = &tr->samples[head];
		if (j == k && j == head && target_time > head_rec->time)
		{
			int dt = (int)(live_time - head_rec->time);
			if (dt > 0)
			{
				float frac = (float)(target_time - head_rec->time) / (float)dt;
				if (frac < 0.0f) frac = 0.0f;
				else if (frac > 1.0f) frac = 1.0f;
				LerpVec3 (frac, head_rec->origin, e->s.origin, bv->origin);
				LerpAngles3 (frac, head_rec->angles, e->s.angles, bv->angles);
				LerpVec3 (frac, head_rec->absmin, e->absmin, bv->absmin);
				LerpVec3 (frac, head_rec->absmax, e->absmax, bv->absmax);
			}
			else
			{
				VectorCopy (e->s.origin, bv->origin);
				VectorCopy (e->s.angles, bv->angles);
				VectorCopy (e->absmin, bv->absmin);
				VectorCopy (e->absmax, bv->absmax);
			}
		}
		else if (j != k && j != head)
		{
			int dt = (int)(tr->samples[k].time - tr->samples[j].time);
			if (dt > 0)
			{
				float frac = (float)(target_time - tr->samples[j].time) / (float)dt;
				if (frac < 0.0f) frac = 0.0f;
				else if (frac > 1.0f) frac = 1.0f;
				LerpVec3 (frac, tr->samples[j].origin, tr->samples[k].origin, bv->origin);
				LerpAngles3 (frac, tr->samples[j].angles, tr->samples[k].angles, bv->angles);
				LerpVec3 (frac, tr->samples[j].absmin, tr->samples[k].absmin, bv->absmin);
				LerpVec3 (frac, tr->samples[j].absmax, tr->samples[k].absmax, bv->absmax);
			}
			else
			{
				VectorCopy (tr->samples[k].origin, bv->origin);
				VectorCopy (tr->samples[k].angles, bv->angles);
				VectorCopy (tr->samples[k].absmin, bv->absmin);
				VectorCopy (tr->samples[k].absmax, bv->absmax);
			}
		}
		else
		{
			if (!tr->samples[k].time)
			{
				bv->hidden = true;
				bmodel_virtual_count++;
				continue;
			}
			VectorCopy (tr->samples[k].origin, bv->origin);
			VectorCopy (tr->samples[k].angles, bv->angles);
			VectorCopy (tr->samples[k].absmin, bv->absmin);
			VectorCopy (tr->samples[k].absmax, bv->absmax);
		}

		bmodel_virtual_count++;
	}

	bmodel_virtual_active = (bmodel_virtual_count > 0);
}

void AntiLagExt_ClearVirtualBmodels (void)
{
	bmodel_virtual_count = 0;
	bmodel_virtual_active = false;
}

int AntiLagExt_GetVirtualBmodelCount (void)
{
	return bmodel_virtual_active ? bmodel_virtual_count : 0;
}

const antilag_bmodel_virtual_t *AntiLagExt_GetVirtualBmodelAt (int idx)
{
	if (!bmodel_virtual_active || idx < 0 || idx >= bmodel_virtual_count)
		return NULL;
	return &bmodel_virtual[idx];
}

const antilag_bmodel_virtual_t *AntiLagExt_FindVirtualBmodel (int entnum)
{
	int i;
	if (!bmodel_virtual_active)
		return NULL;
	for (i = 0; i < bmodel_virtual_count; i++)
	{
		if (bmodel_virtual[i].entnum == entnum)
			return &bmodel_virtual[i];
	}
	return NULL;
}

qboolean AntiLagExt_BeginFireScope (edict_t *attacker, qboolean useping)
{
	int i, mc, sfps, cfps, tick_ms, elapsed, limit, target_time;
	uint32 now_time, live_time;
	client_t *att_cl;

	if (scope_active)
		AntiLagExt_EndFireScope ();

	if (!sv_antilag || !sv_antilag->intvalue || !svs.clients || !attacker)
		return false;

	mc = maxclients ? maxclients->intvalue : 0;
	if (mc > MAX_CLIENTS)
		mc = MAX_CLIENTS;

	if (attacker->s.number < 1 || attacker->s.number > mc)
		return false;

	/* Respect sv_thinking_client guard so victim hit-reactions never trigger rewinds */
	if (sv_thinking_client && attacker != sv_thinking_client->edict)
		return false;

	att_cl = &svs.clients[attacker->s.number - 1];
	if (!att_cl->antilag_time)
		return false;

	sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
	tick_ms = 1000 / sfps;
	if (tick_ms < 1)
		tick_ms = 1;

	now_time = sv.time;
	if (sv.tick_start_us > 0)
	{
		int64 el_us = Sys_Microseconds () - sv.tick_start_us;
		elapsed = (int)(el_us / 1000LL);
	}
	else
		elapsed = svs.realtime - ((int)now_time - tick_ms);
	if (elapsed < 0)
		elapsed = 0;
	else if (elapsed > tick_ms)
		elapsed = tick_ms;
	live_time = now_time + (uint32)elapsed;

	{
		int bias_ms = att_cl->interp_bias_ms;
		int fdiv = att_cl->framediv > 0 ? att_cl->framediv : 1;
		int net_ping = att_cl->ping_net_ms > 0 ? att_cl->ping_net_ms : att_cl->ping;
		if (bias_ms < 0)
			bias_ms = 0;
		else if (bias_ms > 75)
			bias_ms = 75;

		if (att_cl->has_subtick_fire)
		{
			int max_claim = net_ping + fdiv * tick_ms + bias_ms + 40;
			int t_view = (att_cl->subtick_render_frame - sv.randomframe) * fdiv * tick_ms + att_cl->subtick_render_offset_ms;
			if (t_view < (int)now_time - max_claim)
				t_view = (int)now_time - max_claim;
			if (t_view > (int)now_time)
				t_view = (int)now_time;
			target_time = t_view;
		}
		else if (useping)
		{
			cfps = (int)att_cl->settings[CLSET_FPS];
			if (cfps <= 0)
			{
				cfps = sfps / fdiv;
				if (cfps < 1)
					cfps = 1;
			}
			target_time = (int)now_time - (net_ping + 1000 / cfps + bias_ms);
		}
		else
		{
			target_time = att_cl->antilag_time - bias_ms;
		}
	}

	limit = AntiLagExt_EffectiveLimitForClient (att_cl);
	if (target_time < (int)now_time - limit)
		target_time = (int)now_time - limit;
	if (target_time < 1)
		target_time = 1;

	scope_rewind_ms = (int)now_time - target_time;
	if (scope_rewind_ms < 0)
		scope_rewind_ms = 0;

	memset (scope_saved_valid, 0, sizeof(scope_saved_valid));
	memset (scope_virtual, 0, sizeof(scope_virtual));

	for (i = 0; i < mc; i++)
	{
		client_t *cl = &svs.clients[i];
		edict_t *e = cl->edict;
		antilag_pose_t rewound;

		if (!e || e == attacker || !e->area.prev)
			continue;

		scope_virtual[i].active = true;
		if (!SampleClientPose (i, e, (uint32)target_time, live_time, &rewound))
		{
			scope_virtual[i].hidden = true;
			continue;
		}

		/* Save exact live pose so AntiLagExt_EndFireScope restores before T_Damage */
		VectorCopy (e->s.origin, scope_saved[i].origin);
		VectorCopy (e->s.angles, scope_saved[i].angles);
		VectorCopy (e->mins, scope_saved[i].mins);
		VectorCopy (e->maxs, scope_saved[i].maxs);
		scope_saved[i].frame = e->s.frame;
		scope_saved_valid[i] = true;

		/* Expose rewound pose on the edict WITHOUT calling SV_LinkEdict so MDX_HitCheck
		 * constructs mdx_bbox[] at the exact rewound origin, angles, and animation frame. */
		VectorCopy (rewound.origin, e->s.origin);
		VectorCopy (rewound.angles, e->s.angles);
		VectorCopy (rewound.mins, e->mins);
		VectorCopy (rewound.maxs, e->maxs);
		e->s.frame = rewound.frame;

		/* Populate virtual AABB for SV_ClipMoveToEntities using single-assignment
		 * expressions (avoids MSVC 19.51 /O2 /arch:SSE2 SLP vectorizer miscompilation
		 * on VectorAdd followed by in-place += 1.0f that corrupted absmax[1] to 1.0f). */
		scope_virtual[i].hidden = false;
		VectorCopy (rewound.origin, scope_virtual[i].origin);
		VectorCopy (rewound.mins, scope_virtual[i].mins);
		VectorCopy (rewound.maxs, scope_virtual[i].maxs);
		scope_virtual[i].absmin[0] = rewound.origin[0] + rewound.mins[0] - 1.0f;
		scope_virtual[i].absmin[1] = rewound.origin[1] + rewound.mins[1] - 1.0f;
		scope_virtual[i].absmin[2] = rewound.origin[2] + rewound.mins[2] - 1.0f;
		scope_virtual[i].absmax[0] = rewound.origin[0] + rewound.maxs[0] + 1.0f;
		scope_virtual[i].absmax[1] = rewound.origin[1] + rewound.maxs[1] + 1.0f;
		scope_virtual[i].absmax[2] = rewound.origin[2] + rewound.maxs[2] + 1.0f;
	}

	AntiLagExt_RewindBmodels ((uint32)target_time, live_time);

	sv.antilag_lastclient = 0;
	VectorClear (sv.antilag_lastdelta);
	scope_attacker_num = attacker->s.number;
	scope_active = true;
	return true;
}

void AntiLagExt_EndFireScope (void)
{
	int i, mc;

	if (!scope_active)
		return;

	mc = maxclients ? maxclients->intvalue : 0;
	if (mc > MAX_CLIENTS)
		mc = MAX_CLIENTS;

	if (svs.clients)
	{
		for (i = 0; i < mc; i++)
		{
			edict_t *e = svs.clients[i].edict;
			if (!scope_saved_valid[i] || !e)
				continue;

			VectorCopy (scope_saved[i].origin, e->s.origin);
			VectorCopy (scope_saved[i].angles, e->s.angles);
			VectorCopy (scope_saved[i].mins, e->mins);
			VectorCopy (scope_saved[i].maxs, e->maxs);
			e->s.frame = scope_saved[i].frame;
			scope_saved_valid[i] = false;
		}
	}

	AntiLagExt_ClearVirtualBmodels ();
	scope_active = false;
	scope_attacker_num = 0;
	scope_rewind_ms = 0;
}

qboolean AntiLagExt_InFireScope (void)
{
	return scope_active;
}

int AntiLagExt_ScopeRewindMs (void)
{
	return scope_active ? scope_rewind_ms : 0;
}

const antilag_virtual_t *AntiLagExt_GetScopeClient (int clientnum)
{
	if (!scope_active || clientnum < 0 || clientnum >= MAX_CLIENTS)
		return NULL;
	return &scope_virtual[clientnum];
}

void AntiLagExt_RecordScopeHit (const trace_t *tr, const edict_t *passedict)
{
	int mc;

	if (!scope_active || !tr)
		return;

	mc = maxclients ? maxclients->intvalue : 0;
	if (mc > MAX_CLIENTS)
		mc = MAX_CLIENTS;

	if (tr->ent && tr->ent->s.number > 0 && tr->ent->s.number <= mc)
	{
		int idx = tr->ent->s.number - 1;
		if (scope_saved_valid[idx] && scope_virtual[idx].active && !scope_virtual[idx].hidden)
		{
			sv.antilag_lastclient = scope_attacker_num;
			VectorSubtract (scope_saved[idx].origin, scope_virtual[idx].origin, sv.antilag_lastdelta);
			return;
		}
	}

	/* Preserve lastdelta across MDX_HitCheck traces against non-player bbox edicts;
	 * clear only if a direct attacker shot missed into world (ent == NULL or world 0). */
	if (passedict && passedict->s.number == scope_attacker_num
		&& (!tr->ent || tr->ent->s.number == 0))
	{
		sv.antilag_lastclient = 0;
		VectorClear (sv.antilag_lastdelta);
	}
}

static qboolean TraceLineRespectingAlpha (const vec3_t start_in, const vec3_t end_in, antilag_world_trace_fn trace_fn)
{
	vec3_t cur_start, end;
	trace_t tr;
	int hops = 0;

	VectorCopy (start_in, cur_start);
	VectorCopy (end_in, end);

	tr = trace_fn (cur_start, end, NULL);
	if (tr.fraction == 1.0f)
		return true;

#if KINGPIN
	while (((tr.contents & CONTENTS_ALPHA) || (tr.ent && (tr.ent->s.renderfx2 & RF2_SURF_ALPHA))) && hops < 8)
	{
		vec3_t dir;
		float rem;
		if (tr.fraction <= 0.0f)
			break;
		VectorSubtract (end, tr.endpos, dir);
		rem = VectorLength (dir);
		if (rem <= 0.5f)
			return true;
		VectorMA (tr.endpos, 0.5f / rem, dir, cur_start);
		tr = trace_fn (cur_start, end, tr.ent);
		if (tr.fraction == 1.0f)
			return true;
		hops++;
	}
#else
	(void)hops;
#endif
	return false;
}

qboolean AntiLagExt_CheckCoverGrace (const vec3_t shooter_eye, const edict_t *victim,
	int rewind_ms, antilag_world_trace_fn trace_fn)
{
	int grace_ms;
	vec3_t live_origin, live_mins, live_maxs;
	vec3_t center, head;

	grace_ms = sv_antilag_cover_grace_ms ? sv_antilag_cover_grace_ms->intvalue : 0;
	if (grace_ms <= 0 || rewind_ms <= grace_ms || !victim || !trace_fn)
		return true;

	/* If currently in a fire scope, check cover against the victim's SAVED LIVE pose */
	if (scope_active && victim->s.number >= 1 && victim->s.number <= MAX_CLIENTS
		&& scope_saved_valid[victim->s.number - 1])
	{
		int idx = victim->s.number - 1;
		VectorCopy (scope_saved[idx].origin, live_origin);
		VectorCopy (scope_saved[idx].mins, live_mins);
		VectorCopy (scope_saved[idx].maxs, live_maxs);
	}
	else
	{
		VectorCopy (victim->s.origin, live_origin);
		VectorCopy (victim->mins, live_mins);
		VectorCopy (victim->maxs, live_maxs);
	}

	/* Center of live torso */
	center[0] = live_origin[0] + (live_mins[0] + live_maxs[0]) * 0.5f;
	center[1] = live_origin[1] + (live_mins[1] + live_maxs[1]) * 0.5f;
	center[2] = live_origin[2] + (live_mins[2] + live_maxs[2]) * 0.5f;
	if (TraceLineRespectingAlpha (shooter_eye, center, trace_fn))
		return true;

	/* Upper head check so peeking players are never falsely rejected */
	head[0] = center[0];
	head[1] = center[1];
	head[2] = live_origin[2] + live_maxs[2] - 4.0f;
	if (TraceLineRespectingAlpha (shooter_eye, head, trace_fn))
		return true;

	return false;
}
