/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_movers.c: Wave 2 KPXNET_MOVERS (svc_movers opcode 31)
 * Tracks active SOLID_BSP moving doors, lifts, trains, and rotating platforms at full
 * sv_fps across every game DLL (no gamex86.dll changes required) and emits compact
 * velocity & immediate-stop hints to negotiated KPX clients.
 */
#include "server.h"
#include <math.h>

typedef struct
{
	vec3_t	last_origin;
	vec3_t	last_angles;
	vec3_t	vel;
	vec3_t	avel;
	int		last_framenum;
	int		last_modelindex;
	byte	active;
	byte	moving;
	byte	mflags;
	byte	stop_ttl;
	uint16	remain_ms;
} sv_mover_track_t;

static sv_mover_track_t	*sv_movers = NULL;
static int				sv_movers_cap = 0;
static int				sv_movers_spawncount = -1;
static qboolean			sv_movers_any_active = false;

static float SV_MoverAngleDelta (float from, float to)
{
	float d = fmodf (to - from, 360.0f);
	if (d > 180.0f)
		d -= 360.0f;
	else if (d < -180.0f)
		d += 360.0f;
	return d;
}

static int16 SV_MoverQuantShort (float v, float scale)
{
	float q = v * scale;
	if (!(q == q))
		return 0;
	if (q >= 32767.0f)
		return 32767;
	if (q <= -32767.0f)
		return -32767;
	return (int16)(q >= 0.0f ? (q + 0.5f) : (q - 0.5f));
}

void SV_ResetMoverTrack (void)
{
	free (sv_movers);
	sv_movers = NULL;
	sv_movers_cap = 0;
	sv_movers_spawncount = -1;
	sv_movers_any_active = false;
}

void SV_UpdateMoverTrack (void)
{
	int		num_edicts, e, fps;
	float	inv_dt;

	sv_movers_any_active = false;
	if (!ge || !ge->edicts || sv.state != ss_game)
		return;

	num_edicts = ge->num_edicts;
	if (num_edicts <= 1)
		return;
	if (num_edicts > KPX_DEFAULT_MAX_EDICTS)
		num_edicts = KPX_DEFAULT_MAX_EDICTS;

	if (sv_movers_spawncount != svs.spawncount)
	{
		if (sv_movers && sv_movers_cap > 0)
			memset (sv_movers, 0, (size_t)sv_movers_cap * sizeof(sv_mover_track_t));
		sv_movers_spawncount = svs.spawncount;
	}

	if (num_edicts > sv_movers_cap)
	{
		int newcap = sv_movers_cap ? sv_movers_cap : MAX_EDICTS;
		sv_mover_track_t *grown;
		while (newcap < num_edicts)
			newcap *= 2;
		if (newcap > KPX_DEFAULT_MAX_EDICTS)
			newcap = KPX_DEFAULT_MAX_EDICTS;
		grown = (sv_mover_track_t *)realloc (sv_movers, (size_t)newcap * sizeof(sv_mover_track_t));
		if (!grown)
			return;
		memset (grown + sv_movers_cap, 0, (size_t)(newcap - sv_movers_cap) * sizeof(sv_mover_track_t));
		sv_movers = grown;
		sv_movers_cap = newcap;
	}

	fps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
	inv_dt = (float)fps;

	for (e = 1; e < num_edicts; e++)
	{
		const edict_t		*ent = EDICT_NUM (e);
		sv_mover_track_t	*tr = &sv_movers[e];

		if (!ent->inuse || ent->solid != SOLID_BSP || ent->s.modelindex <= 0 || (ent->svflags & SVF_NOCLIENT))
		{
			if (tr->active)
				memset (tr, 0, sizeof(*tr));
			continue;
		}

		if (tr->active && tr->last_framenum == sv.framenum - 1 && tr->last_modelindex == ent->s.modelindex)
		{
			vec3_t		vel, avel;
			float		lin_spd, ang_spd;
			qboolean	has_lin, has_ang;
			int			k;

			VectorSubtract (ent->s.origin, tr->last_origin, vel);
			VectorScale (vel, inv_dt, vel);
			lin_spd = VectorLength (vel);
			has_lin = (lin_spd > 0.5f && lin_spd <= 2000.0f) ? true : false;
			if (!has_lin)
				VectorClear (vel);

			for (k = 0; k < 3; k++)
				avel[k] = SV_MoverAngleDelta (tr->last_angles[k], ent->s.angles[k]) * inv_dt;
			ang_spd = VectorLength (avel);
			has_ang = (ang_spd > 1.0f && ang_spd <= 720.0f) ? true : false;
			if (!has_ang)
				VectorClear (avel);

			if (has_lin || has_ang)
			{
				tr->moving = 1;
				tr->stop_ttl = 0;
				tr->mflags = (byte)((has_lin ? KPX_MOVER_LINEAR : 0u) | (has_ang ? KPX_MOVER_ANGULAR : 0u));
				VectorCopy (vel, tr->vel);
				VectorCopy (avel, tr->avel);
				tr->remain_ms = 0;
				sv_movers_any_active = true;
			}
			else if (tr->moving)
			{
				int ttl = (fps + 4) / 5; /* >= 200 ms across any sv_fps (covers >=2 10Hz snapshots) */
				if (ttl < 4)
					ttl = 4;
				else if (ttl > 255)
					ttl = 255;
				tr->moving = 0;
				tr->stop_ttl = (byte)ttl;
				tr->mflags = (byte)KPX_MOVER_STOPPED;
				VectorClear (tr->vel);
				VectorClear (tr->avel);
				tr->remain_ms = 0;
				sv_movers_any_active = true;
			}
			else if (tr->stop_ttl > 0)
			{
				tr->stop_ttl--;
				if (tr->stop_ttl > 0)
				{
					tr->mflags = (byte)KPX_MOVER_STOPPED;
					sv_movers_any_active = true;
				}
				else
				{
					tr->mflags = 0;
				}
			}
			else
			{
				tr->mflags = 0;
			}
		}
		else
		{
			tr->moving = 0;
			tr->stop_ttl = 0;
			tr->mflags = 0;
			VectorClear (tr->vel);
			VectorClear (tr->avel);
			tr->remain_ms = 0;
		}

		VectorCopy (ent->s.origin, tr->last_origin);
		VectorCopy (ent->s.angles, tr->last_angles);
		tr->last_framenum = sv.framenum;
		tr->last_modelindex = ent->s.modelindex;
		tr->active = 1;
	}
}

void SV_WriteMoversForClient (client_t *client, sizebuf_t *msg)
{
	int				framenum, i, count = 0;
	unsigned int	upd_mask;
	uint32			entmask;
	client_frame_t	*frame;
	int				chosen[KPX_MAX_SVC_MOVERS];
	int				payload_bytes = 0;
	int				avail;

	if (!client || !msg || !sv_movers_any_active || !sv_movers || sv_movers_cap <= 0)
		return;
	if (client->nodata || client->protocol == PROTOCOL_KPNP || !(client->kpxnet_active & KPXNET_MOVERS))
		return;
	if (!client->edict || !client->edict->client || !client->entity_state)
		return;
	if (!client->entities || client->num_entities <= 0)
		return;

	/* Bound strictly against actual remaining post-reliable Netchan MTU budget so
	 * Netchan_Transmit can never overflow after SV_WriteReliableMessages packs bursts. */
	avail = msg->maxsize - msg->cursize;
	if (client->netchan.message.buffsize > 0)
	{
		int rel_bytes = (client->netchan.reliable_length > 0)
			? client->netchan.reliable_length
			: client->netchan.message.cursize;
		int chan_avail = (client->netchan.message.buffsize - rel_bytes) - msg->cursize;
		if (chan_avail < avail)
			avail = chan_avail;
	}
	if (avail < 16)
		return;

	framenum = sv.randomframe + sv.framenum / (client->framediv > 0 ? client->framediv : 1);
	upd_mask = SV_ClientUpdateMask (client);
	frame = &client->frames[framenum & upd_mask];
	entmask = client->num_entities - 1;

	for (i = 0; i < frame->num_entities && count < KPX_MAX_SVC_MOVERS; i++)
	{
		const entity_state_t *es = &client->entities[(frame->first_entity + i) & entmask];
		const sv_mover_track_t *tr;
		int entry_bytes;

		if (es->solid != 31 || es->number <= 0 || es->number >= sv_movers_cap)
			continue;
		tr = &sv_movers[es->number];
		if (!tr->active || tr->last_framenum != sv.framenum || tr->mflags == 0)
			continue;

		entry_bytes = 3;
		if (tr->mflags & KPX_MOVER_LINEAR)
			entry_bytes += 6;
		if (tr->mflags & KPX_MOVER_ANGULAR)
			entry_bytes += 6;
		if (tr->mflags & KPX_MOVER_HAS_REMAIN)
			entry_bytes += 2;

		if (6 + payload_bytes + entry_bytes + 8 > avail)
			break;

		chosen[count++] = es->number;
		payload_bytes += entry_bytes;
	}

	if (count <= 0)
		return;

	SZ_WriteByte (msg, svc_movers);
	SZ_WriteLong (msg, framenum);
	SZ_WriteByte (msg, count);

	for (i = 0; i < count; i++)
	{
		int entnum = chosen[i];
		const sv_mover_track_t *tr = &sv_movers[entnum];
		int k;

		SZ_WriteShort (msg, entnum);
		SZ_WriteByte (msg, tr->mflags);
		if (tr->mflags & KPX_MOVER_LINEAR)
		{
			for (k = 0; k < 3; k++)
				SZ_WriteShort (msg, SV_MoverQuantShort (tr->vel[k], 4.0f));
		}
		if (tr->mflags & KPX_MOVER_ANGULAR)
		{
			for (k = 0; k < 3; k++)
				SZ_WriteShort (msg, SV_MoverQuantShort (tr->avel[k], 16.0f));
		}
		if (tr->mflags & KPX_MOVER_HAS_REMAIN)
			SZ_WriteShort (msg, (int)tr->remain_ms);
	}
}
