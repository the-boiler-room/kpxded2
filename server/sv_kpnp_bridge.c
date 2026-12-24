/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * server/sv_kpnp_bridge.c -- Production bridge connecting kpxded2 to
 * sv_codec_kpnp.{h,c} and vendored libkpnp (KPNP v1).
 *
 * Zero-cost guarantees:
 *   - When sv_kpnp == 0 or active+pending KPNP clients == 0, SV_ReadPackets,
 *     SV_SendClientMessages, and SV_StartSound skip all KPNP work in 1 branch.
 *   - Scratch tick entity/visibility buffers are lazily heap-allocated on demand
 *     and freed on SV_KPNP_OnIdle() / SV_KPNP_Shutdown() (0 static BSS).
 *   - SV_KPNP_OnIdle() calls SV_CodecKPNP_OnIdle() -> 0 live libkpnp bytes.
 */

#include "server.h"
#include "sv_kpnp_bridge.h"
#include "../qcommon/pmove_rules.h"

cvar_t *sv_kpnp = NULL;

static sv_kpnp_ctx_t	*sv_kpnp_ctx = NULL;
static client_t			*kpnp_slot_to_cl[SV_KPNP_MAX_CLIENTS];
static uint64_t			kpnp_slot_last_rx_dgrams[SV_KPNP_MAX_CLIENTS];
static int				kpnp_slot_pending_subtick_time[SV_KPNP_MAX_CLIENTS];

static void SV_KPNP_SyncSlotStats (int slot)
{
	client_t		*cl;
	kpnp_conn_stats	st;

	if (!sv_kpnp_ctx || slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot)
		return;

	if (!SV_CodecKPNP_GetConnStats (sv_kpnp_ctx, slot, &st))
		return;

	if (st.rtt_samples > 0u)
	{
		int ping_ms = (int)(st.rtt_smoothed.v / 1000u);
		if (ping_ms < 0)
			ping_ms = 0;
		else if (ping_ms > 999)
			ping_ms = 999;
		cl->ping = ping_ms;
		if (cl->edict && cl->edict->client)
			cl->edict->client->ping = cl->ping;
	}

	if (st.datagrams_received > kpnp_slot_last_rx_dgrams[slot])
	{
		kpnp_slot_last_rx_dgrams[slot] = st.datagrams_received;
		cl->lastmessage = svs.realtime;
	}
}

/* Lazy per-tick scratch buffers (freed on SV_KPNP_OnIdle & SV_KPNP_Shutdown -> 0 static BSS) */
static sv_kpnp_entity_t	*kpnp_tick_ents = NULL;
static kpnp_class_id	*kpnp_tick_classes = NULL;
static kpnp_entity		*kpnp_vis_list = NULL;
static int				kpnp_tick_cap = 0;
static qboolean			kpnp_tick_pushed = false;

static void SV_KPNP_FreeScratch (void)
{
	free (kpnp_tick_ents);
	kpnp_tick_ents = NULL;
	free (kpnp_tick_classes);
	kpnp_tick_classes = NULL;
	free (kpnp_vis_list);
	kpnp_vis_list = NULL;
	kpnp_tick_cap = 0;
	kpnp_tick_pushed = false;
}

static qboolean SV_KPNP_EnsureScratch (int needed)
{
	sv_kpnp_entity_t	*ne;
	kpnp_class_id		*nc;
	kpnp_entity			*nv;

	if (needed <= 0)
		return false;
	if (needed <= kpnp_tick_cap && kpnp_tick_ents && kpnp_tick_classes && kpnp_vis_list)
		return true;

	ne = (sv_kpnp_entity_t *)realloc (kpnp_tick_ents, (size_t)needed * sizeof(*ne));
	if (!ne)
		return false;
	kpnp_tick_ents = ne;

	nc = (kpnp_class_id *)realloc (kpnp_tick_classes, (size_t)needed * sizeof(*nc));
	if (!nc)
		return false;
	kpnp_tick_classes = nc;

	nv = (kpnp_entity *)realloc (kpnp_vis_list, (size_t)needed * sizeof(*nv));
	if (!nv)
		return false;
	kpnp_vis_list = nv;

	kpnp_tick_cap = needed;
	return true;
}

static void SV_KPNP_NetAdrToKpnp (const netadr_t *src, kpnp_addr *dst)
{
	memset (dst, 0, sizeof(*dst));
	dst->size = (uint32_t)sizeof(*dst);
	dst->family = KPNP_AF_IPV4;
	if (src->type == NA_LOOPBACK)
	{
		dst->ip[0] = 127;
		dst->ip[1] = 0;
		dst->ip[2] = 0;
		dst->ip[3] = 1;
	}
	else
	{
		dst->ip[0] = src->ip[0];
		dst->ip[1] = src->ip[1];
		dst->ip[2] = src->ip[2];
		dst->ip[3] = src->ip[3];
	}
	dst->port = (uint16_t)ShortSwap ((int16)src->port);
}

static void SV_KPNP_KpnpToNetAdr (const kpnp_addr *src, netadr_t *dst)
{
	memset (dst, 0, sizeof(*dst));
	dst->type = NA_IP;
	dst->ip[0] = src->ip[0];
	dst->ip[1] = src->ip[1];
	dst->ip[2] = src->ip[2];
	dst->ip[3] = src->ip[3];
	dst->port = (uint16)ShortSwap ((int16)src->port);
}

static uint64_t SV_KPNP_NowUs (void)
{
	int64 us = Sys_Microseconds ();
	return (us > 0) ? (uint64_t)us : 1u;
}

static qboolean SV_KPNP_MapConfigstringToTable (int index, uint32_t *out_table, uint32_t *out_idx)
{
	int cs_models      = sv.kpx_active ? sv.kpx_caps.cs_models      : CS_MODELS;
	int cs_sounds      = sv.kpx_active ? sv.kpx_caps.cs_sounds      : CS_SOUNDS;
	int cs_images      = sv.kpx_active ? sv.kpx_caps.cs_images      : CS_IMAGES;
	int cs_modelskins  = sv.kpx_active ? sv.kpx_caps.cs_modelskins  : CS_MODELSKINS;
	int cs_lights      = sv.kpx_active ? sv.kpx_caps.cs_lights      : CS_LIGHTS;
	int cs_items       = sv.kpx_active ? sv.kpx_caps.cs_items       : CS_ITEMS;
	int cs_playerskins = sv.kpx_active ? sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
	int cs_lightflares = sv.kpx_active ? sv.kpx_caps.cs_lightflares : CS_LIGHTFLARES;
	int cs_juniors     = sv.kpx_active ? sv.kpx_caps.cs_juniors     : CS_JUNIORS;
	int cs_general     = sv.kpx_active ? sv.kpx_caps.cs_general     : CS_GENERAL;
	int max_cs         = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;

	if (index < 0 || index >= max_cs)
		return false;

	if (index < cs_models)
	{
		*out_table = SV_KPNP_TBL_LEVEL;
		*out_idx = (uint32_t)index;
	}
	else if (index < cs_sounds)
	{
		*out_table = SV_KPNP_TBL_MODELS;
		*out_idx = (uint32_t)(index - cs_models);
	}
	else if (index < cs_images)
	{
		*out_table = SV_KPNP_TBL_SOUNDS;
		*out_idx = (uint32_t)(index - cs_sounds);
	}
	else if (index < cs_modelskins)
	{
		*out_table = SV_KPNP_TBL_IMAGES;
		*out_idx = (uint32_t)(index - cs_images);
	}
	else if (index < cs_lights)
	{
		*out_table = SV_KPNP_TBL_MODELSKINS;
		*out_idx = (uint32_t)(index - cs_modelskins);
	}
	else if (index < cs_items)
	{
		*out_table = SV_KPNP_TBL_LIGHTSTYLES;
		*out_idx = (uint32_t)(index - cs_lights);
	}
	else if (index < cs_playerskins)
	{
		*out_table = SV_KPNP_TBL_ITEMS;
		*out_idx = (uint32_t)(index - cs_items);
	}
	else if (index < cs_lightflares)
	{
		*out_table = SV_KPNP_TBL_PLAYERSKINS;
		*out_idx = (uint32_t)(index - cs_playerskins);
	}
	else if (index < cs_juniors)
	{
		*out_table = SV_KPNP_TBL_LIGHTFLARES;
		*out_idx = (uint32_t)(index - cs_lightflares);
	}
	else if (index < cs_general)
	{
		*out_table = SV_KPNP_TBL_JUNIORS;
		*out_idx = (uint32_t)(index - cs_juniors);
	}
	else
	{
		*out_table = SV_KPNP_TBL_GENERAL;
		*out_idx = (uint32_t)(index - cs_general);
	}
	return true;
}

static void SV_KPNP_PackEntityState (const entity_state_t *src, uint32 rf2_override, sv_kpnp_entity_t *dst)
{
	int p;

	memset (dst, 0, sizeof(*dst));
	dst->origin[0] = src->origin[0];
	dst->origin[1] = src->origin[1];
	dst->origin[2] = src->origin[2];
	dst->old_origin[0] = src->old_origin[0];
	dst->old_origin[1] = src->old_origin[1];
	dst->old_origin[2] = src->old_origin[2];
	dst->angles[0] = src->angles[0];
	dst->angles[1] = src->angles[1];
	dst->angles[2] = src->angles[2];
	dst->scale = src->scale;
	dst->modelindex = src->modelindex;
	dst->frame = src->frame;
	dst->skinnum = src->skinnum;
	dst->effects = (uint32_t)src->effects;
	dst->renderfx = (uint32_t)src->renderfx;
	dst->renderfx2 = rf2_override ? (uint32_t)rf2_override : (uint32_t)src->renderfx2;
	dst->solid = src->solid;
	dst->sound = src->sound;
	dst->event = src->event;

	if (src->num_parts > 0)
	{
		int nparts = src->num_parts;
		if (nparts > MAX_MODEL_PARTS)
			nparts = MAX_MODEL_PARTS;
		dst->parts.data[0] = (uint8_t)nparts;
		dst->parts.len = 1u;
		for (p = 0; p < nparts && dst->parts.len + 4u <= SV_KPNP_BYTES_CAP; p++)
		{
			const model_part_t *mp = &src->model_parts[p];
			dst->parts.data[dst->parts.len++] = (uint8_t)(mp->modelindex & 0xFF);
			dst->parts.data[dst->parts.len++] = (uint8_t)(mp->invisible_objects & 0xFF);
			dst->parts.data[dst->parts.len++] = (uint8_t)(mp->skinnum[0] & 0xFF);
			dst->parts.data[dst->parts.len++] = (uint8_t)(mp->skinnum[1] & 0xFF);
		}
	}
}

/* ---- Adapter Event Callbacks ---- */

static void kpnp_cb_on_connected (void *user, int slot, const sv_kpnp_client_info_t *info)
{
	client_t *cl;
	(void)user;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS || !info)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot)
		return;

	cl->state = cs_spawning;
	cl->tracked_state = cs_spawning;
	cl->tracked_spawncount = svs.spawncount;
	cl->state_time = curtime;
	cl->lastmessage = svs.realtime;
	cl->verified = true;
	cl->nonce_verified = true;
	cl->has_kpxopts = info->has_kpx_sideband ? true : false;
	cl->has_vote_proto = info->has_kpx_sideband ? true : false;
	kpnp_slot_pending_subtick_time[slot] = 0;
}

static void kpnp_cb_on_entered (void *user, int slot, kpnp_level_serial serial)
{
	client_t	*cl;
	int			sfps;
	(void)user;
	(void)serial;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot)
		return;

	sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
	cl->settings[CLSET_FPS] = sfps;
	if ((svs.game_features & GMF_VARIABLE_FPS) && cl->edict && cl->edict->client)
		cl->edict->client->framerate = sfps;
	if (cl->edict && cl->edict->client)
		cl->edict->client->ping = cl->ping;

	cl->state = cs_spawned;
	cl->tracked_state = cs_spawned;
	cl->tracked_spawncount = svs.spawncount;
	cl->state_time = curtime;
	cl->lastmessage = svs.realtime;
	cl->lastcmd_time = 0;
	cl->commandMsec = 0;
	cl->idletime = 0;
	cl->spawncount = svs.spawncount;
	cl->framediv = 1;
	kpnp_slot_pending_subtick_time[slot] = 0;

	SV_NotifyClientVerified (cl);

	if (ge && ge->ClientBegin && cl->edict)
		ge->ClientBegin (cl->edict);

	SV_SendKPXOptionsToClient (cl);
	SV_ItemTimers_SyncClient (cl);
	SV_Vote_ClientBegin (cl);
	SV_AutoRecordCheckHumans ();
	SV_InvalidateStatusCache ();
}

static void kpnp_cb_on_closed (void *user, int slot, uint32_t cause, kpnp_close_reason reason)
{
	client_t *cl;
	(void)user;
	(void)cause;
	(void)reason;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS)
		return;
	cl = kpnp_slot_to_cl[slot];
	kpnp_slot_to_cl[slot] = NULL;
	kpnp_slot_last_rx_dgrams[slot] = 0u;
	kpnp_slot_pending_subtick_time[slot] = 0;
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot)
		return;

	cl->kpnp_slot = -1;
	if (cl->state > cs_zombie)
		SV_DropClient (cl, false);
}

static void kpnp_cb_on_input (void *user, int slot, kpnp_cmd_num cmd_num, const sv_kpnp_usercmd_t *kcmd)
{
	client_t	*cl;
	usercmd_t	ucmd;
	(void)user;
	(void)cmd_num;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS || !kcmd)
		return;
	if (kcmd->msec > 250)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot || cl->state != cs_spawned)
		return;

	memset (&ucmd, 0, sizeof(ucmd));
	ucmd.msec = kcmd->msec;
	ucmd.buttons = kcmd->buttons;
	ucmd.impulse = kcmd->impulse;
	ucmd.lightlevel = kcmd->lightlevel;
	ucmd.angles[0] = kcmd->angles[0];
	ucmd.angles[1] = kcmd->angles[1];
	ucmd.angles[2] = kcmd->angles[2];
	ucmd.forwardmove = kcmd->forwardmove;
	ucmd.sidemove = kcmd->sidemove;
	ucmd.upmove = kcmd->upmove;

	/* Replenish sv_enforcetime commandMsec budget (mirrors SV_ExecuteClientMessage) */
	if (cl->lastcmd_time)
	{
		if (curtime > cl->lastcmd_time)
		{
			cl->commandMsec += (int)(curtime - cl->lastcmd_time);
			if (cl->commandMsec > 100 && !(cl->edict && (cl->edict->svflags & SVF_NOCLIENT)))
				cl->commandMsec = 100;
		}
	}
	else
	{
		cl->commandMsec = (int)ucmd.msec;
	}
	cl->lastcmd_time = curtime;

	if (ucmd.buttons != cl->lastcmd.buttons
		|| ucmd.forwardmove != cl->lastcmd.forwardmove
		|| ucmd.sidemove != cl->lastcmd.sidemove
		|| ucmd.upmove != cl->lastcmd.upmove)
	{
		cl->idletime = 0;
	}
	cl->moved = true;
	cl->lastmessage = svs.realtime;
	cl->lastcmd = ucmd;

	if (sv_antilag && sv_antilag->intvalue)
	{
		int target_time;
		if (kpnp_slot_pending_subtick_time[slot] > 0)
		{
			target_time = kpnp_slot_pending_subtick_time[slot];
			kpnp_slot_pending_subtick_time[slot] = 0;
		}
		else
		{
			target_time = (int)sv.time - cl->ping;
			if (target_time < 1)
				target_time = 1;
		}
		/* Pre-offset by ucmd.msec because SV_ClientThink adds cmd->msec */
		cl->antilag_time = target_time - (int)ucmd.msec;
	}

	sv_client = cl;
	sv_player = cl->edict;
	SV_ClientThink (cl, &ucmd);
}

static void kpnp_cb_on_subtick_fire (void *user, int slot, kpnp_cmd_num after_cmd, const sv_kpnp_subtick_fire_t *fire)
{
	client_t	*cl;
	int			sfps, tick_ms, sub_ms, sub_time;
	(void)user;
	(void)after_cmd;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS || !fire)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot || cl->state != cs_spawned)
		return;

	if (sv_antilag && sv_antilag->intvalue)
	{
		sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
		tick_ms = 1000 / sfps;
		if (tick_ms < 1)
			tick_ms = 1;
		sub_ms = (int)(((uint32_t)fire->subtick_frac * (uint32_t)tick_ms) >> 16);
		sub_time = (int)sv.time - cl->ping - tick_ms + sub_ms;
		if (sub_time < 1)
			sub_time = 1;
		kpnp_slot_pending_subtick_time[slot] = sub_time;
	}
}

static void kpnp_cb_on_vote_cmd (void *user, int slot, const sv_kpnp_vote_cmd_t *vcmd)
{
	client_t	*cl;
	char		cmdline[256];
	(void)user;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS || !vcmd)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot || cl->state != cs_spawned)
		return;

	if (!SV_CodecKPNP_FormatVoteCmd (vcmd, cmdline, sizeof(cmdline)))
		return;

	Cmd_TokenizeString (cmdline, false);
	sv_client = cl;
	sv_player = cl->edict;
	SV_Vote_HandlePatchCmd (cl);
}

static void kpnp_cb_on_command (void *user, int slot, const char *text, size_t len)
{
	client_t	*cl;
	char		buf[512];
	size_t		copy_len;
	(void)user;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS || !text || len == 0)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot || cl->state <= cs_zombie)
		return;

	copy_len = len;
	if (copy_len >= sizeof(buf))
		copy_len = sizeof(buf) - 1;
	memcpy (buf, text, copy_len);
	buf[copy_len] = '\0';

	cl->lastmessage = svs.realtime;
	sv_client = cl;
	sv_player = cl->edict;
	SV_ExecuteUserCommand (buf);
}

static void kpnp_cb_on_userinfo (void *user, int slot, const char *text, size_t len)
{
	client_t	*cl;
	char		uinfo[MAX_INFO_STRING];
	size_t		copy_len;
	(void)user;

	if (slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS || !text || len == 0)
		return;
	cl = kpnp_slot_to_cl[slot];
	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot != slot || cl->state <= cs_zombie)
		return;

	if (len >= sizeof(uinfo) - 25u)
		return;
	copy_len = len;
	memcpy (uinfo, text, copy_len);
	uinfo[copy_len] = '\0';

	if (!Info_Validate (uinfo) || !SV_UserinfoValidate (uinfo) || strchr (uinfo, '\xFF'))
		return;

	strcpy (cl->userinfo, uinfo);
	SV_UpdateUserinfo (cl, false);
}

/* ---- Public Lifecycle ---- */

static void _sv_kpnp_changed (cvar_t *self, char *oldvalue, char *newvalue)
{
	(void)oldvalue;
	(void)newvalue;
	Cvar_FullSet ("kpnp", (self && self->intvalue) ? "1" : "0", CVAR_SERVERINFO | CVAR_NOSET);
}

static void SV_KPNP_Status_f (void)
{
	sv_kpnp_alloc_stats_t	st;
	int						allocated = 0;
	unsigned int			active = 0, pending = 0;
	unsigned long long		ticks = 0;

	memset (&st, 0, sizeof(st));
	if (sv_kpnp_ctx)
	{
		allocated = SV_CodecKPNP_IsAllocated (sv_kpnp_ctx) ? 1 : 0;
		active = (unsigned int)SV_CodecKPNP_ActiveClients (sv_kpnp_ctx);
		pending = (unsigned int)SV_CodecKPNP_PendingClients (sv_kpnp_ctx);
		SV_CodecKPNP_GetAllocStats (sv_kpnp_ctx, &st);
		ticks = (unsigned long long)SV_CodecKPNP_TicksPushedCount (sv_kpnp_ctx);
	}
	Com_Printf ("sv_kpnp=%d allocated=%d active=%u pending=%u live_bytes=%u ticks_pushed=%llu\n",
		LOG_SERVER,
		(sv_kpnp && sv_kpnp->intvalue) ? 1 : 0,
		allocated, active, pending, (unsigned int)st.live_bytes, ticks);
}

void SV_KPNP_Init (void)
{
	sv_kpnp_config_t cfg;

	if (!sv_kpnp)
	{
		sv_kpnp = Cvar_Get ("sv_kpnp", "1", 0);
		sv_kpnp->changed = _sv_kpnp_changed;
		sv_kpnp->help = "Enable same-UDP-port KPNP v1 coexistence protocol (0=off, 1=on). Default 1.\n";
		Cvar_Get ("kpnp", sv_kpnp->intvalue ? "1" : "0", CVAR_SERVERINFO | CVAR_NOSET);
		Cvar_FullSet ("kpnp", sv_kpnp->intvalue ? "1" : "0", CVAR_SERVERINFO | CVAR_NOSET);
		Cmd_AddCommand ("sv_kpnp_status", SV_KPNP_Status_f);
	}

	if (sv_kpnp_ctx)
		return;

	memset (kpnp_slot_to_cl, 0, sizeof(kpnp_slot_to_cl));
	memset (kpnp_slot_last_rx_dgrams, 0, sizeof(kpnp_slot_last_rx_dgrams));
	memset (kpnp_slot_pending_subtick_time, 0, sizeof(kpnp_slot_pending_subtick_time));
	memset (&cfg, 0, sizeof(cfg));
	cfg.max_connections = SV_KPNP_MAX_CLIENTS;
	cfg.mtu = 1392u;
	cfg.server_rate_cap = 250000u;
	cfg.software = "kpxded2";
	cfg.random = NULL; /* OS CSPRNG (BCryptGenRandom / /dev/urandom) */
	cfg.cb.user = NULL;
	cfg.cb.on_connected = kpnp_cb_on_connected;
	cfg.cb.on_entered = kpnp_cb_on_entered;
	cfg.cb.on_closed = kpnp_cb_on_closed;
	cfg.cb.on_input = kpnp_cb_on_input;
	cfg.cb.on_subtick_fire = kpnp_cb_on_subtick_fire;
	cfg.cb.on_vote_cmd = kpnp_cb_on_vote_cmd;
	cfg.cb.on_command = kpnp_cb_on_command;
	cfg.cb.on_userinfo = kpnp_cb_on_userinfo;

	sv_kpnp_ctx = SV_CodecKPNP_Create (&cfg);
}

void SV_KPNP_Shutdown (void)
{
	int i;

	if (sv_kpnp_ctx)
	{
		SV_CodecKPNP_Destroy (sv_kpnp_ctx);
		sv_kpnp_ctx = NULL;
	}
	for (i = 0; i < (int)SV_KPNP_MAX_CLIENTS; i++)
	{
		if (kpnp_slot_to_cl[i])
		{
			kpnp_slot_to_cl[i]->kpnp_slot = -1;
			kpnp_slot_to_cl[i] = NULL;
		}
		kpnp_slot_last_rx_dgrams[i] = 0u;
		kpnp_slot_pending_subtick_time[i] = 0;
	}
	SV_KPNP_FreeScratch ();
}

void SV_KPNP_OnIdle (void)
{
	SV_KPNP_FreeScratch ();
	if (sv_kpnp_ctx)
		SV_CodecKPNP_OnIdle (sv_kpnp_ctx);
}

qboolean SV_KPNP_HasLivePeers (void)
{
	if (!sv_kpnp_ctx)
		return false;
	return (SV_CodecKPNP_ActiveClients (sv_kpnp_ctx) > 0u
		|| SV_CodecKPNP_PendingClients (sv_kpnp_ctx) > 0u) ? true : false;
}

uint32 SV_KPNP_ActiveClients (void)
{
	return sv_kpnp_ctx ? (uint32)SV_CodecKPNP_ActiveClients (sv_kpnp_ctx) : 0u;
}

qboolean SV_KPNP_IsAllocated (void)
{
	return (sv_kpnp_ctx && SV_CodecKPNP_IsAllocated (sv_kpnp_ctx)) ? true : false;
}

void SV_KPNP_OnConfigstring (int index, const char *value)
{
	uint32_t tbl, idx;

	/* Never push next-map configstrings onto the old map's stream 0 during ss_loading;
	 * SV_KPNP_OnLevelStart() populates all sv.configstrings[] right after BeginLevel. */
	if (!sv_kpnp_ctx || sv.state != ss_game)
		return;
	if (SV_KPNP_MapConfigstringToTable (index, &tbl, &idx))
		SV_CodecKPNP_SetTableEntry (sv_kpnp_ctx, tbl, idx, value ? value : "");
}

void SV_KPNP_OnLevelStart (void)
{
	sv_kpnp_level_cfg_t	lvl;
	int					i, sfps, max_cs, num_edicts;
	const char			*gamedir;

	if (!sv_kpnp_ctx)
		SV_KPNP_Init ();
	if (!sv_kpnp_ctx)
		return;

	memset (kpnp_slot_pending_subtick_time, 0, sizeof(kpnp_slot_pending_subtick_time));

	sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
	gamedir = Cvar_VariableString ("clientdir");
	if (!gamedir || !gamedir[0])
		gamedir = BASEDIRNAME;

	memset (&lvl, 0, sizeof(lvl));
	lvl.tick_len_us = (uint64_t)(1000000 / sfps);
	lvl.open_level = (sv.state == ss_game) ? true : false;
	lvl.kpx_extended = sv.kpx_active ? true : false;
	Com_sprintf (lvl.game, sizeof(lvl.game), "%s", gamedir);
	Com_sprintf (lvl.map, sizeof(lvl.map), "%s", sv.name);
	if (sv.configstrings && sv.configstrings[CS_NAME][0])
		Com_sprintf (lvl.title, sizeof(lvl.title), "%s", sv.configstrings[CS_NAME]);
	else
		Com_sprintf (lvl.title, sizeof(lvl.title), "%s", sv.name);
	Com_sprintf (lvl.movement, sizeof(lvl.movement), "kp.pmove");

	SV_CodecKPNP_BeginLevel (sv_kpnp_ctx, &lvl);

	/* Sync non-empty configstrings into adapter table cache (0 kpnp_server bytes while 0 peers) */
	if (sv.configstrings)
	{
		max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
		for (i = 0; i < max_cs; i++)
		{
			if (i > CS_STATUSBAR && i < CS_SERVER_VERSION)
				continue;
			if (sv.configstrings[i][0])
				SV_KPNP_OnConfigstring (i, sv.configstrings[i]);
		}
	}

	/* Sync KPX_opts defaults/values into adapter cache */
	{
		int opt_count = SV_KPXSyncOptCount ();
		if (opt_count > (int)SV_KPNP_MAX_CACHED_OPTS)
			opt_count = (int)SV_KPNP_MAX_CACHED_OPTS;
		for (i = 0; i < opt_count; i++)
		{
			const char *opt_name = SV_KPXSyncOptName (i);
			cvar_t *v = Cvar_FindVar (opt_name);
			const char *val = (v && v->string && v->string[0]) ? v->string : SV_KPXSyncOptDefault (i);
			if (opt_name && val && val[0])
			{
				char pair[64];
				Com_sprintf (pair, sizeof(pair), "%s=%s", opt_name, val);
				SV_CodecKPNP_SetTableEntry (sv_kpnp_ctx, SV_KPNP_TBL_KPX_OPTS, (uint32_t)(i + 1), pair);
			}
		}
	}

	/* Cache static entity baselines (up to SV_KPNP_MAX_CACHED_BASELINES = 16384) */
	if (ge && ge->edicts && ge->edict_size > 0)
	{
		num_edicts = ge->num_edicts;
		if (num_edicts > (int)SV_KPNP_MAX_CACHED_BASELINES)
			num_edicts = (int)SV_KPNP_MAX_CACHED_BASELINES;
		for (i = 1; i < num_edicts; i++)
		{
			const edict_t *e = EDICT_NUM (i);
			if (!e->inuse)
				continue;
			if (!e->s.modelindex && !e->s.sound && !e->s.effects && !e->s.num_parts)
				continue;
			{
				sv_kpnp_entity_t ke;
				SV_KPNP_PackEntityState (&e->s, 0, &ke);
				SV_CodecKPNP_SetStaticBaseline (sv_kpnp_ctx, (uint32_t)i, &ke);
			}
		}
	}

	/* Commit level to already-connected KPNP peers ONLY AFTER all tables, KPX_opts,
	 * and static baselines have been populated (so READY follows declarations). */
	SV_CodecKPNP_CommitLevel (sv_kpnp_ctx);
	if (SV_KPNP_HasLivePeers ())
	{
		for (i = 0; i < (int)SV_KPNP_MAX_CLIENTS; i++)
		{
			client_t *cl = kpnp_slot_to_cl[i];
			if (cl && cl->protocol == PROTOCOL_KPNP && cl->kpnp_slot == i
				&& (cl->state == cs_connected || cl->state == cs_spawning))
			{
				cl->state = cs_spawning;
				cl->tracked_state = cs_spawning;
				cl->tracked_spawncount = svs.spawncount;
				cl->state_time = curtime;
			}
		}
		SV_KPNP_PollTx ();
	}
}

/* ---- Coexistence Connect & Datagram Demux ---- */

/* RFC 0003 Sec 4.1.1 fast token check (only scans arg index >= 5 outside quoted userinfo) */
qboolean SV_KPNP_RequestMentionsKPNP (const byte *raw_req, int raw_len)
{
	int i = 0;
	int arg = 0;

	if (!raw_req || raw_len < 16)
		return false;
	if (raw_req[0] == 0xFF && raw_req[1] == 0xFF && raw_req[2] == 0xFF && raw_req[3] == 0xFF)
		i = 4;

	while (i < raw_len)
	{
		int start, len;
		while (i < raw_len && (raw_req[i] == ' ' || raw_req[i] == '\t'))
			i++;
		if (i >= raw_len || raw_req[i] == '\r' || raw_req[i] == '\n')
			break;

		if (raw_req[i] == '"')
		{
			i++;
			while (i < raw_len && raw_req[i] != '"' && raw_req[i] != '\r' && raw_req[i] != '\n')
				i++;
			if (i < raw_len && raw_req[i] == '"')
				i++;
			arg++;
			continue;
		}

		start = i;
		while (i < raw_len && raw_req[i] != ' ' && raw_req[i] != '\t' && raw_req[i] != '\r' && raw_req[i] != '\n')
			i++;
		len = i - start;
		if (arg >= 5 && len >= 5 && memcmp (raw_req + start, "kpnp=", 5) == 0)
			return true;
		arg++;
	}
	return false;
}

qboolean SV_KPNP_RetryPendingConnect (client_t *cl, const netadr_t *adr,
									  const byte *raw_req, int raw_len)
{
	kpnp_addr			from;
	kpnp_connect_ans	ans;
	int					slot = -1;
	kpnp_result			rc;

	if (!sv_kpnp || !sv_kpnp->intvalue || !sv_kpnp_ctx || !cl || !adr || !raw_req || raw_len <= 0)
		return false;
	if (cl->protocol != PROTOCOL_KPNP || cl->state != cs_connected || cl->kpnp_slot < 0)
		return false;
	if (!SV_KPNP_RequestMentionsKPNP (raw_req, raw_len))
		return false;

	SV_KPNP_NetAdrToKpnp (adr, &from);
	memset (&ans, 0, sizeof(ans));
	rc = SV_CodecKPNP_HandleConnect (sv_kpnp_ctx, &from, raw_req, (size_t)raw_len,
		(uint32_t)((cl - svs.clients) + 1), SV_KPNP_NowUs (), &ans, &slot);
	if (kpnp_ok (rc) && ans.kind == KPNP_ANS_ACCEPT && slot >= 0 && slot < (int)SV_KPNP_MAX_CLIENTS)
	{
		netadr_t send_adr = *adr;
		cl->kpnp_slot = slot;
		kpnp_slot_to_cl[slot] = cl;
		cl->lastmessage = svs.realtime;
		Netchan_OutOfBandPrint (NS_SERVER, &send_adr, "client_connect%s", ans.text);
		SV_KPNP_PollTx ();
		return true;
	}
	return false;
}

sv_kpnp_connect_res_t SV_KPNP_TryAcceptConnect (client_t *cl, const netadr_t *adr,
												const byte *raw_req, int raw_len,
												unsigned edictnum)
{
	kpnp_addr			from;
	kpnp_connect_ans	ans;
	int					slot = -1;
	kpnp_result			rc;

	if (!sv_kpnp || !sv_kpnp->intvalue || !raw_req || raw_len <= 0)
		return SV_KPNP_CONNECT_FALLBACK_P32;

	if (!SV_KPNP_RequestMentionsKPNP (raw_req, raw_len))
		return SV_KPNP_CONNECT_FALLBACK_P32;

	if (!sv_kpnp_ctx)
		SV_KPNP_Init ();
	if (!sv_kpnp_ctx)
		return SV_KPNP_CONNECT_FALLBACK_P32;

	SV_KPNP_NetAdrToKpnp (adr, &from);
	memset (&ans, 0, sizeof(ans));
	rc = SV_CodecKPNP_HandleConnect (sv_kpnp_ctx, &from, raw_req, (size_t)raw_len,
		(uint32_t)edictnum, SV_KPNP_NowUs (), &ans, &slot);

	if (!kpnp_ok (rc) || ans.kind == KPNP_ANS_P32)
		return SV_KPNP_CONNECT_FALLBACK_P32;

	if (ans.kind == KPNP_ANS_REFUSE)
	{
		netadr_t send_adr = *adr;
		Netchan_OutOfBandPrint (NS_SERVER, &send_adr, "print\n%s", ans.text);
		return SV_KPNP_CONNECT_REJECTED;
	}

	if (ans.kind == KPNP_ANS_SILENT)
		return SV_KPNP_CONNECT_REJECTED;

	if (ans.kind != KPNP_ANS_ACCEPT || slot < 0 || slot >= (int)SV_KPNP_MAX_CLIENTS)
		return SV_KPNP_CONNECT_REJECTED;

	cl->protocol = PROTOCOL_KPNP;
	cl->kpnp_slot = slot;
	cl->codec = SV_Codec_Get (SV_CODEC_KPNP);
	cl->netchan.remote_address = *adr;
	cl->netchan.protocol = PROTOCOL_KPNP;
	cl->state = cs_connected;
	cl->tracked_state = cs_connected;
	cl->tracked_spawncount = svs.spawncount;
	cl->state_time = curtime;
	cl->lastmessage = svs.realtime;
	cl->verified = true;
	cl->nonce_verified = true;
	cl->messageListData = cl->msgListEnd = cl->msgListStart = NULL;
	cl->entities = cl->lastlines = NULL;
	cl->entity_state = NULL;
	kpnp_slot_to_cl[slot] = cl;
	kpnp_slot_last_rx_dgrams[slot] = 0u;
	kpnp_slot_pending_subtick_time[slot] = 0;

	{
		netadr_t send_adr = *adr;
		Netchan_OutOfBandPrint (NS_SERVER, &send_adr, "client_connect%s", ans.text);
	}
	SV_KPNP_PollTx ();
	return SV_KPNP_CONNECT_ACCEPTED;
}

sv_kpnp_demux_t SV_KPNP_RouteDatagram (const netadr_t *from, const byte *data, int len)
{
	kpnp_addr		kfrom;
	sv_kpnp_demux_t	res;

	if (!sv_kpnp_ctx || !from || !data || len <= 0)
		return SV_KPNP_DEMUX_LEGACY;

	SV_KPNP_NetAdrToKpnp (from, &kfrom);
	res = SV_CodecKPNP_RouteDatagram (sv_kpnp_ctx, &kfrom, data, (size_t)len, SV_KPNP_NowUs ());
	if (res == SV_KPNP_DEMUX_CONSUMED)
	{
		SV_CodecKPNP_DrainEvents (sv_kpnp_ctx);
		SV_KPNP_PollTx ();
	}
	return res;
}

void SV_KPNP_CloseClient (client_t *cl, kpnp_close_reason reason, const char *text)
{
	int slot;

	if (!cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot < 0)
		return;

	slot = cl->kpnp_slot;
	cl->kpnp_slot = -1;
	if (slot < (int)SV_KPNP_MAX_CLIENTS && kpnp_slot_to_cl[slot] == cl)
	{
		kpnp_slot_to_cl[slot] = NULL;
		kpnp_slot_last_rx_dgrams[slot] = 0u;
		kpnp_slot_pending_subtick_time[slot] = 0;
	}

	if (sv_kpnp_ctx)
	{
		SV_CodecKPNP_CloseClient (sv_kpnp_ctx, slot, reason, text);
		SV_KPNP_PollTx ();
	}
}

/* ---- Per-Tick State Push, Snapshots, Sound & Sideband ---- */

void SV_KPNP_BeginTick (void)
{
	const sv_tick_ent_t	*tick_ents;
	int					tick_count = 0;
	int					num_edicts, world_cap, e;

	kpnp_tick_pushed = false;

	if (!sv_kpnp_ctx || SV_CodecKPNP_ActiveClients (sv_kpnp_ctx) == 0u)
		return;
	if (sv.state != ss_game || !ge || !ge->edicts || ge->edict_size <= 0)
		return;

	/* RFC 0003 / kpnp.h:1220: first stored tick fixes the level's world array count.
	 * Use fixed max_edicts (2048 P32 / 16384 P33) so later G_Spawn() never hits KPNP_E_INVALID! */
	num_edicts = ge->num_edicts;
	world_cap = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	if (num_edicts > world_cap)
		world_cap = num_edicts;
	if (world_cap <= 1)
		return;
	if (!SV_KPNP_EnsureScratch (world_cap))
		return;

	tick_ents = SV_GetTickEntities (&tick_count);

	memset (&kpnp_tick_ents[0], 0, sizeof(kpnp_tick_ents[0]));
	kpnp_tick_classes[0] = kpnp_class_id_of (0u);

	for (e = 1; e < num_edicts; e++)
	{
		const edict_t *ent = EDICT_NUM (e);
		uint32 rf2 = 0;

		if (!ent->inuse || (tick_ents && e < tick_count && tick_ents[e].skip_all))
		{
			kpnp_tick_classes[e] = kpnp_class_id_of (0u);
			continue;
		}
		if (tick_ents && e < tick_count && tick_ents[e].rf2_fallback)
			rf2 = tick_ents[e].rf2_fallback;

		SV_KPNP_PackEntityState (&ent->s, rf2, &kpnp_tick_ents[e]);
		kpnp_tick_classes[e] = kpnp_class_id_of (SV_KPNP_CLS_ENTITY);
	}
	for (e = num_edicts; e < world_cap; e++)
		kpnp_tick_classes[e] = kpnp_class_id_of (0u);

	if (SV_CodecKPNP_PushTick (sv_kpnp_ctx, (uint64_t)sv.framenum, kpnp_tick_ents, kpnp_tick_classes, (size_t)world_cap))
		kpnp_tick_pushed = true;
}

void SV_KPNP_SendSnapshotForClient (client_t *cl)
{
	const sv_kpnp_client_info_t	*ci;
	const sv_tick_ent_t			*tick_ents;
	sv_kpnp_kpx_player_t		kp;
	const edict_t				*clent;
	const byte					*pvs;
	byte						areabits[MAX_MAP_AREAS / 8];
	int							areabytes;
	int							pm_org32[3], pm_vel32[3];
	vec3_t						org;
	int							leafnum, clientarea;
	int							tick_count = 0;
	int							num_edicts, max_vis, e, i;
	size_t						vis_count = 0;

	if (!sv_kpnp_ctx || !kpnp_tick_pushed || !cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot < 0)
		return;

	clent = cl->edict;
	if (!clent || !clent->client)
		return;

	ci = SV_CodecKPNP_GetClient (sv_kpnp_ctx, cl->kpnp_slot);
	if (!ci || !ci->entered)
		return;

	SV_GetClientPmoveEx (clent, pm_org32, pm_vel32);

	memset (&kp, 0, sizeof(kp));
	for (i = 0; i < 3; i++)
	{
		kp.base.pm_origin[i] = clent->client->ps.pmove.origin[i];
		kp.base.pm_velocity[i] = clent->client->ps.pmove.velocity[i];
		kp.base.pm_delta_angles[i] = clent->client->ps.pmove.delta_angles[i];
		kp.base.viewangles[i] = clent->client->ps.viewangles[i];
		kp.base.viewoffset[i] = clent->client->ps.viewoffset[i];
		kp.base.kick_angles[i] = clent->client->ps.kick_angles[i];
		kp.base.gunangles[i] = clent->client->ps.gunangles[i];
		kp.base.gunoffset[i] = clent->client->ps.gunoffset[i];
		kp.kpx_pm_origin[i] = (float)pm_org32[i] * 0.125f;
		kp.kpx_pm_velocity[i] = (float)pm_vel32[i] * 0.125f;
		org[i] = kp.kpx_pm_origin[i] + clent->client->ps.viewoffset[i];
	}
	for (i = 0; i < 4; i++)
		kp.base.blend[i] = clent->client->ps.blend[i];
	for (i = 0; i < 32; i++)
		kp.base.stats[i] = clent->client->ps.stats[i];

	kp.base.pm_type = (uint8_t)clent->client->ps.pmove.pm_type;
	kp.base.pm_flags = (uint8_t)clent->client->ps.pmove.pm_flags;
	kp.base.pm_time = (uint8_t)clent->client->ps.pmove.pm_time;
	kp.base.pm_gravity = clent->client->ps.pmove.gravity;
	kp.base.fov = clent->client->ps.fov;
	kp.base.gunindex = clent->client->ps.gunindex;
	kp.base.gunframe = clent->client->ps.gunframe;
	kp.base.rdflags = (uint32_t)clent->client->ps.rdflags;
	kp.kpx_pm_rules = (uint32_t)PM_GetRulesMask ();

	leafnum = CM_PointLeafnum (org);
	clientarea = CM_LeafArea (leafnum);
	areabytes = CM_WriteAreaBits (areabits, clientarea);
	pvs = SV_ComputeFatPVS (org);

	num_edicts = ge ? ge->num_edicts : 0;
	if (num_edicts > kpnp_tick_cap)
		num_edicts = kpnp_tick_cap;

	max_vis = (ci->max_entities > 0u && ci->max_entities < (uint32_t)KPX_P33_MAX_VISIBLE_ENTS)
		? (int)ci->max_entities
		: KPX_P33_MAX_VISIBLE_ENTS;

	tick_ents = SV_GetTickEntities (&tick_count);
	if (!((svs.game_features & GMF_CLIENTNOENTS) && clent->client->noents))
	{
		for (e = 1; e < num_edicts && (int)vis_count < max_vis; e++)
		{
			const edict_t *ent = EDICT_NUM (e);
			qboolean in_pvs = false;

			if (kpnp_tick_classes[e].v == 0u)
				continue;
			if (ent == clent)
				continue;

			if (ent->num_clusters == -1)
			{
				in_pvs = CM_HeadnodeVisible (ent->headnode, (byte *)pvs);
			}
			else
			{
				if (CM_AreasConnected (clientarea, ent->areanum)
					|| (ent->areanum2 && CM_AreasConnected (clientarea, ent->areanum2)))
				{
					for (i = 0; i < ent->num_clusters; i++)
					{
						int cnum = ent->clusternums[i];
						if (pvs[cnum >> 3] & (1 << (cnum & 7)))
						{
							in_pvs = true;
							break;
						}
					}
				}
			}
			if (!in_pvs && !(ent->s.effects & EF_TELEPORTER)
				&& !(tick_ents && e < tick_count && tick_ents[e].alive_player && cl->has_kpxopts))
				continue;

			kpnp_vis_list[vis_count++] = kpnp_entity_of ((uint32_t)e);
		}
	}

	SV_CodecKPNP_SendSnapshot (sv_kpnp_ctx, cl->kpnp_slot, SV_KPNP_NowUs (),
		&kp, areabits, (size_t)areabytes, kpnp_vis_list, vis_count);
}

void SV_KPNP_PollTx (void)
{
	int			s;
	uint64_t	now_us;
	uint8_t		out_buf[1500];
	size_t		out_len;
	kpnp_addr	out_to;
	netadr_t	to_adr;

	if (!SV_KPNP_HasLivePeers ())
		return;

	now_us = SV_KPNP_NowUs ();
	SV_CodecKPNP_DrainEvents (sv_kpnp_ctx);

	for (s = 0; s < (int)SV_KPNP_MAX_CLIENTS; s++)
	{
		int guard = 0;
		const sv_kpnp_client_info_t *ci = SV_CodecKPNP_GetClient (sv_kpnp_ctx, s);
		if (!ci || !ci->inuse)
			continue;

		SV_KPNP_SyncSlotStats (s);

		while (guard++ < 32)
		{
			kpnp_result rc;
			out_len = 0;
			rc = SV_CodecKPNP_Poll (sv_kpnp_ctx, s, now_us, out_buf, sizeof(out_buf), &out_len, &out_to);
			if (rc != KPNP_OK || out_len == 0)
				break;
			SV_KPNP_KpnpToNetAdr (&out_to, &to_adr);
			NET_SendPacket (NS_SERVER, (int)out_len, out_buf, &to_adr);
		}
	}
}

void SV_KPNP_SendSoundForClient (client_t *cl, int soundindex, int entnum,
								 int channel, int flags, const vec3_t origin,
								 float volume, float attenuation, float timeofs,
								 qboolean reliable)
{
	sv_kpnp_sound_t snd;

	if (!sv_kpnp_ctx || !cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot < 0)
		return;

	memset (&snd, 0, sizeof(snd));
	snd.index = (uint32_t)soundindex;
	snd.entity = (uint32_t)entnum;
	snd.channel = (uint8_t)(channel & 7);
	snd.flags = (uint8_t)(flags & 0xFF);
	if (origin)
	{
		snd.origin[0] = origin[0];
		snd.origin[1] = origin[1];
		snd.origin[2] = origin[2];
	}
	snd.volume = volume;
	snd.attenuation = attenuation;
	snd.offset = timeofs;

	SV_CodecKPNP_SendSound (sv_kpnp_ctx, cl->kpnp_slot, (uint64_t)sv.framenum,
		&snd, reliable ? true : false);
}

void SV_KPNP_InterceptEngineMessage (client_t *cl, const byte *data, int len, qboolean reliable)
{
	byte op;

	if (!sv_kpnp_ctx || !cl || cl->protocol != PROTOCOL_KPNP || cl->kpnp_slot < 0 || !data || len <= 0)
		return;

	op = data[0];
	if (op == svc_stufftext)
	{
		if (len >= 4 && data[1] == 0x7f && (data[2] == 'p' || data[2] == 'P') && data[3] == ' ')
		{
			char patch_buf[320];
			int copy_len = len - 1;
			if (copy_len >= (int)sizeof(patch_buf))
				copy_len = (int)sizeof(patch_buf) - 1;
			memcpy (patch_buf, data + 1, (size_t)copy_len);
			patch_buf[copy_len] = '\0';
			SV_CodecKPNP_TranslatePatch (sv_kpnp_ctx, cl->kpnp_slot, (uint64_t)sv.framenum, patch_buf);
			return;
		}
		if (len >= 2)
		{
			char text_buf[512];
			int copy_len = len - 1;
			if (copy_len >= (int)sizeof(text_buf))
				copy_len = (int)sizeof(text_buf) - 1;
			memcpy (text_buf, data + 1, (size_t)copy_len);
			text_buf[copy_len] = '\0';
			if (!SV_CodecKPNP_ShouldSuppressStufftext (text_buf))
				SV_CodecKPNP_SendLegacyBytes (sv_kpnp_ctx, cl->kpnp_slot, data, (size_t)len, reliable ? true : false);
		}
		return;
	}

	if (op == svc_configstring && len >= 4)
	{
		uint16 cs_idx = 0;
		char cs_val[1024];
		int vlen = len - 3;
		memcpy (&cs_idx, data + 1, sizeof(cs_idx));
		if (vlen >= (int)sizeof(cs_val))
			vlen = (int)sizeof(cs_val) - 1;
		memcpy (cs_val, data + 3, (size_t)vlen);
		cs_val[vlen] = '\0';
		SV_KPNP_OnConfigstring ((int)cs_idx, cs_val);
		return;
	}

	/* RFC 0003 Sec 9.2: forward legacy opcodes via KPNP_GB_LEGACY (muzzleflash1..3,
	 * temp_entity when P32-formatted, layout, inventory, statusbar, print, centerprint). */
	switch (op)
	{
	case svc_muzzleflash:
	case svc_muzzleflash2:
	case svc_muzzleflash3:
	case svc_layout:
	case svc_inventory:
	case svc_hud:
	case svc_print:
	case svc_centerprint:
		SV_CodecKPNP_SendLegacyBytes (sv_kpnp_ctx, cl->kpnp_slot, data, (size_t)len, reliable ? true : false);
		return;
	case svc_temp_entity:
		if (!sv.kpx_active)
			SV_CodecKPNP_SendLegacyBytes (sv_kpnp_ctx, cl->kpnp_slot, data, (size_t)len, reliable ? true : false);
		return;
	default:
		return;
	}
}
