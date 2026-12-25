// Based on Unlagged by Neil Toronto. Adapted and modified for Kingpin/Q2 by Monkey Harris.
// Zero-relink virtual antilag & timing fixes for kpded2-optimized.

#include "server.h"
#include "sv_antilag_ext.h"

static qboolean				antilag_virtual_active = false;
static int					antilag_last_rewind_ms = 0;
static antilag_virtual_t	antilag_virtual[MAX_CLIENTS];

int AntiLag_LastRewindMs(void)
{
	return antilag_virtual_active ? antilag_last_rewind_ms : 0;
}

qboolean AntiLag_IsActive(void)
{
	return antilag_virtual_active;
}

const antilag_virtual_t *AntiLag_GetVirtualClient(int clientnum)
{
	if (!antilag_virtual_active || clientnum < 0 || clientnum >= MAX_CLIENTS)
		return NULL;
	return &antilag_virtual[clientnum];
}

void AntiLag_ResetAll(void)
{
	antilag_virtual_active = false;
	antilag_last_rewind_ms = 0;
	memset(antilag_virtual, 0, sizeof(antilag_virtual));
	AntiLagExt_ResetAll();
}

void AntiLag_Update(void)
{
	int i, head;
	client_t *client;

	for (i = 0; i < maxclients->intvalue; i++)
	{
		client = &svs.clients[i];
		if (!client->edict)
			continue;

		// clear history if they can't be hit (unlinked)
		if (!client->edict->area.prev)
		{
			client->antilag_history[client->antilag_head].time = 0;
			continue;
		}

		// don't go back past this time if they teleported/respawned
		if (client->edict->s.event == EV_PLAYER_TELEPORT
			|| client->edict->s.event == EV_OTHER_TELEPORT
			|| (client->edict->client && (client->edict->client->ps.pmove.pm_flags & PMF_TIME_TELEPORT)))
			client->antilag_history[client->antilag_head].time = 0;

		client->antilag_head++;
		if (client->antilag_head >= NUM_ANTILAG_HISTORY)
			client->antilag_head = 0;

		head = client->antilag_head;

		// store all the collision-detection info and the time
		VectorCopy(client->edict->mins, client->antilag_history[head].mins);
		VectorCopy(client->edict->maxs, client->antilag_history[head].maxs);
		VectorCopy(client->edict->s.origin, client->antilag_history[head].origin);
		client->antilag_history[head].time = sv.time;
	}

	AntiLagExt_Update();
}

static void TimeShiftLerp(float frac, const vec3_t start, const vec3_t end, vec3_t result)
{
	result[0] = start[0] + frac * (end[0] - start[0]);
	result[1] = start[1] + frac * (end[1] - start[1]);
	result[2] = start[2] + frac * (end[2] - start[2]);
}

static void TimeShiftClientVirtual(client_t *client, uint32 time, uint32 live_time, antilag_virtual_t *v)
{
	int j, k;
	const antilag_state_t *head_rec;

	v->active = true;
	v->hidden = false;

	// find two entries in the history whose times sandwich "time"
	j = k = client->antilag_head;
	do
	{
		if (client->antilag_history[j].time <= time)
			break;

		k = j;
		j--;
		if (j < 0)
			j = NUM_ANTILAG_HISTORY - 1;
	}
	while (j != client->antilag_head);

	// if they didn't exist (or teleported/unlinked) at the time, hide them from trace
	if (!client->antilag_history[j].time)
	{
		v->hidden = true;
		return;
	}

	head_rec = &client->antilag_history[client->antilag_head];

	if (j == k && j == client->antilag_head && time > head_rec->time)
	{
		// live-head interpolation between newest history entry and live inter-tick position
		int dt = (int)(live_time - head_rec->time);
		if (dt > 0)
		{
			float frac = (float)(time - head_rec->time) / (float)dt;
			if (frac < 0.0f)
				frac = 0.0f;
			else if (frac > 1.0f)
				frac = 1.0f;

			TimeShiftLerp(frac, head_rec->origin, client->edict->s.origin, v->origin);
			TimeShiftLerp(frac, head_rec->mins, client->edict->mins, v->mins);
			TimeShiftLerp(frac, head_rec->maxs, client->edict->maxs, v->maxs);
		}
		else
		{
			VectorCopy(client->edict->s.origin, v->origin);
			VectorCopy(client->edict->mins, v->mins);
			VectorCopy(client->edict->maxs, v->maxs);
		}
	}
	else if (j != k && j != client->antilag_head)
	{
		int dt = (int)(client->antilag_history[k].time - client->antilag_history[j].time);
		if (dt > 0)
		{
			float frac = (float)(time - client->antilag_history[j].time) / (float)dt;
			if (frac < 0.0f)
				frac = 0.0f;
			else if (frac > 1.0f)
				frac = 1.0f;

			// interpolate between the two origins to give position at time index "time"
			TimeShiftLerp(frac, client->antilag_history[j].origin, client->antilag_history[k].origin, v->origin);

			// lerp these too, just for fun (and ducking)
			TimeShiftLerp(frac, client->antilag_history[j].mins, client->antilag_history[k].mins, v->mins);
			TimeShiftLerp(frac, client->antilag_history[j].maxs, client->antilag_history[k].maxs, v->maxs);
		}
		else
		{
			VectorCopy(client->antilag_history[k].origin, v->origin);
			VectorCopy(client->antilag_history[k].mins, v->mins);
			VectorCopy(client->antilag_history[k].maxs, v->maxs);
		}
	}
	else
	{
		// otherwise use the closest that we have (may be latest or earliest)
		if (!client->antilag_history[k].time)
		{
			v->hidden = true;
			return;
		}
		VectorCopy(client->antilag_history[k].origin, v->origin);
		VectorCopy(client->antilag_history[k].mins, v->mins);
		VectorCopy(client->antilag_history[k].maxs, v->maxs);
	}

	// compute virtual absmin/absmax matching SV_LinkEdict's +/-1 padding (single-assignment to avoid MSVC SLP hazard)
	v->absmin[0] = v->origin[0] + v->mins[0] - 1.0f;
	v->absmin[1] = v->origin[1] + v->mins[1] - 1.0f;
	v->absmin[2] = v->origin[2] + v->mins[2] - 1.0f;
	v->absmax[0] = v->origin[0] + v->maxs[0] + 1.0f;
	v->absmax[1] = v->origin[1] + v->maxs[1] + 1.0f;
	v->absmax[2] = v->origin[2] + v->maxs[2] + 1.0f;
}

void AntiLag_Start(edict_t *ent, qboolean useping)
{
	int i, limit, time, sfps, cfps, tick_ms, elapsed;
	uint32 now_time, live_time;
	client_t *attacker, *client;

	antilag_virtual_active = false;

	if (!ent || ent->s.number < 1 || ent->s.number > maxclients->intvalue)
		return;

	attacker = &svs.clients[ent->s.number - 1];
	if (!attacker->antilag_time) // a bot?
		return;

	sfps = sv_fps->intvalue > 0 ? sv_fps->intvalue : 10;
	tick_ms = 1000 / sfps;
	if (tick_ms < 1)
		tick_ms = 1;

	// unify antilag time domain on sv.time (matching AntiLag_Update & SV_ClientThink)
	// Wave 2 A1: use exact sv.tick_start_us so the first packet after a tick never jumps +tick_ms!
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

	// get time of client's shot (within RTT-above-interp limit)
	{
		int bias_ms = attacker->interp_bias_ms;
		int fdiv = attacker->framediv > 0 ? attacker->framediv : 1;
		int net_ping = attacker->ping_net_ms > 0 ? attacker->ping_net_ms : attacker->ping;
		if (bias_ms < 0)
			bias_ms = 0;
		else if (bias_ms > 75)
			bias_ms = 75;

		if (attacker->has_subtick_fire)
		{
			int max_claim = net_ping + fdiv * tick_ms + bias_ms + 40;
			int t_view = (attacker->subtick_render_frame - sv.randomframe) * fdiv * tick_ms + attacker->subtick_render_offset_ms;
			if (t_view < (int)now_time - max_claim)
				t_view = (int)now_time - max_claim;
			if (t_view > (int)now_time)
				t_view = (int)now_time;
			time = t_view;
		}
		else if (useping)
		{
			/* Wave 2 A1: fix Stock 1.21 cfps fallback (sfps / framediv, not sfps!) */
			cfps = (int)attacker->settings[CLSET_FPS];
			if (cfps <= 0)
			{
				cfps = sfps / fdiv;
				if (cfps < 1)
					cfps = 1;
			}
			time = (int)now_time - (net_ping + 1000 / cfps + bias_ms);
		}
		else
		{
			time = attacker->antilag_time - bias_ms;
		}
	}

	limit = AntiLagExt_EffectiveLimitForClient (attacker);
	if (time < (int)now_time - limit)
		time = (int)now_time - limit;
	if (time < 1)
		time = 1;

	antilag_last_rewind_ms = (int)now_time - time;
	if (antilag_last_rewind_ms < 0)
		antilag_last_rewind_ms = 0;

	// compute virtual rewound positions for everyone else (hittable) with zero SV_LinkEdict calls
	for (i = 0; i < maxclients->intvalue; i++)
	{
		antilag_virtual[i].active = false;
		antilag_virtual[i].hidden = false;

		client = &svs.clients[i];
		if (client->edict && client->edict != ent && client->edict->area.prev)
			TimeShiftClientVirtual(client, (uint32)time, live_time, &antilag_virtual[i]);
	}

	AntiLagExt_RewindBmodels((uint32)time, live_time);
	antilag_virtual_active = true;
}

void AntiLag_Finish(trace_t *tr)
{
	VectorClear(sv.antilag_lastdelta);

	if (antilag_virtual_active && tr && tr->ent && tr->ent->s.number > 0 && tr->ent->s.number <= maxclients->intvalue)
	{
		const antilag_virtual_t *v = &antilag_virtual[tr->ent->s.number - 1];
		if (v->active && !v->hidden)
			VectorSubtract(tr->ent->s.origin, v->origin, sv.antilag_lastdelta);
	}

	AntiLagExt_ClearVirtualBmodels();
	antilag_virtual_active = false;
	antilag_last_rewind_ms = 0;
}
