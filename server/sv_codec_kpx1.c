/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_codec_kpx1.c: KPX v1 protocol boundary adapters (Protocol 32 & Protocol 33)
 * and codec selection dispatch.
 */
#include "server.h"
#include "sv_codec.h"

extern const sv_codec_t sv_codec_legacy_stock;
extern const sv_codec_t sv_codec_legacy_mh;

static qboolean KPX1_CheckMapCompatP32 (const client_t *cl, qboolean kpx_active,
	const char *kpx_reason, const char *mapname, int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	const char *mname = (mapname && mapname[0]) ? mapname : "current";

	(void)cl;
	(void)lightmap_bytes;
	(void)num_faces;
	(void)num_verts;

	if (kpx_active)
	{
		/* Full KPX clients (kpx_capable=true) on a P32 map seamlessly promote to P33 on map change;
		   clients without kp_extlimits_game=1 (kpx_capable=false) cannot enter a P33 map. */
		if (cl && cl->kpx_capable)
			return true;
		if (reject_msg && reject_size > 0)
			Com_sprintf (reject_msg, (int)reject_size,
				"Map '%s' requires KPX Protocol 33 (%s). Update KPX or enable Full KPX at %s\n",
				mname, (kpx_reason && kpx_reason[0]) ? kpx_reason : "extended limits", KPX_UPDATE_SITE_URL);
		return false;
	}
	return true;
}

static qboolean KPX1_CheckMapCompatP33 (const client_t *cl, qboolean kpx_active,
	const char *kpx_reason, const char *mapname, int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	(void)cl;
	(void)kpx_active;
	(void)kpx_reason;
	(void)mapname;
	(void)lightmap_bytes;
	(void)num_faces;
	(void)num_verts;
	(void)reject_msg;
	(void)reject_size;
	return true;
}

static void KPX1_SanitizeEntityStateP32 (const client_t *cl, entity_state_t *state)
{
	if (!state)
		return;
	/* Strip KPX RF2 high bits 16..31 if client did not negotiate kpxopts=1 */
	if (cl && !cl->has_kpxopts)
		state->renderfx2 &= 0xFFFF;
	/* Clamp scale for P32 wire byte */
	if (state->scale < -1.0f)
		state->scale = -1.0f;
	else if (state->scale > (255.0f / 127.0f - 1.0f))
		state->scale = (255.0f / 127.0f - 1.0f);
}

static void KPX1_SanitizeEntityStateP33 (const client_t *cl, entity_state_t *state)
{
	(void)cl;
	(void)state;
	/* Protocol 33 transmits full 32-bit renderfx2 and float scale natively */
}

static qboolean KPX1_FormatKillerStats (const client_t *cl, int print_level, const char *in_msg,
	int armor_head_raw, int armor_body_raw, int armor_legs_raw,
	qboolean has_killer_armor_stats, qboolean sv_killer_armor_on,
	char *out_msg, size_t out_size)
{
	char		killer_name[64];
	int			hp = 0;
	qboolean	had_nl = false;
	const char	*htag, *btag, *ltag;
	int			hval, bval, lval;
	size_t		pos;

	if (!cl || !cl->has_kpxopts || (print_level & 3) != PRINT_MEDIUM)
		return false;
	if (!sv_killer_armor_on || !has_killer_armor_stats || !in_msg || !out_msg || out_size < 32)
		return false;

	if (!SV_Codec_ParseKillerPlainMsg (in_msg, killer_name, sizeof(killer_name), &hp, &had_nl))
		return false;

	SV_Codec_DecodeArmorStat (armor_head_raw, "LH", "HH", &htag, &hval);
	SV_Codec_DecodeArmorStat (armor_body_raw, "LB", "HB", &btag, &bval);
	SV_Codec_DecodeArmorStat (armor_legs_raw, "LL", "HL", &ltag, &lval);
	if (!htag && !btag && !ltag)
		return false;

	Com_sprintf (out_msg, (int)out_size, "%s had + %i", killer_name, hp);
	if (htag)
	{
		pos = strlen (out_msg);
		Com_sprintf (out_msg + pos, (int)(out_size - pos), "  %s %i", htag, hval);
	}
	if (btag)
	{
		pos = strlen (out_msg);
		Com_sprintf (out_msg + pos, (int)(out_size - pos), "  %s %i", btag, bval);
	}
	if (ltag)
	{
		pos = strlen (out_msg);
		Com_sprintf (out_msg + pos, (int)(out_size - pos), "  %s %i", ltag, lval);
	}
	if (had_nl)
	{
		pos = strlen (out_msg);
		if (pos + 2 <= out_size)
		{
			out_msg[pos] = '\n';
			out_msg[pos + 1] = 0;
		}
	}
	return true;
}

static void KPX1_TranslateTempEntity (const client_t *cl, byte *data, int len)
{
	(void)cl;
	(void)data;
	(void)len;
	/* KPX client renders TE_SPLASH(SPLASH_ARMOR=8) natively */
}

static qboolean KPX1_HandleFilteredKPXPatch (client_t *cl, const char *patch_str)
{
	(void)cl;
	(void)patch_str;
	return false;
}

static qboolean KPX1_FilterDlConfigstring (const client_t *cl, const char *dl_path)
{
	if (!dl_path || !dl_path[0])
		return false;
	if (dl_path[0] == '@' && (!cl || !cl->has_modstack))
		return false;
	return true;
}

static int KPX1_ClampLayoutP32 (const client_t *cl, int netchan_buffsize)
{
	int max_l = netchan_buffsize - 16;
	(void)cl;
	if (max_l > 1350)
		max_l = 1350;
	if (max_l < 1024)
		max_l = 1024;
	return max_l;
}

static int KPX1_ClampLayoutP33 (const client_t *cl, int netchan_buffsize)
{
	(void)cl;
	(void)netchan_buffsize;
	return KPX_MAX_LAYOUT;
}

const sv_codec_t sv_codec_kpx1_p32 = {
	SV_CODEC_KPX1_P32,
	"kpx1-p32",
	PROTOCOL_ORIGINAL,
	KPX_P32_MAX_VISIBLE_ENTS,
	1350,
	true,	/* accepts_kpx_patch */
	true,	/* allow_team_outline_pvs */
	true,	/* keep_rf2_high_bits */
	true,	/* allow_modern_audio_dl */
	true,	/* allow_modstack_dl */
	KPX1_CheckMapCompatP32,
	KPX1_SanitizeEntityStateP32,
	KPX1_FormatKillerStats,
	KPX1_TranslateTempEntity,
	KPX1_HandleFilteredKPXPatch,
	KPX1_FilterDlConfigstring,
	NULL,	/* translate_playerskin */
	KPX1_ClampLayoutP32
};

const sv_codec_t sv_codec_kpx1_p33 = {
	SV_CODEC_KPX1_P33,
	"kpx1-p33",
	PROTOCOL_KPX,
	KPX_P33_MAX_VISIBLE_ENTS,
	KPX_MAX_LAYOUT,
	true,	/* accepts_kpx_patch */
	true,	/* allow_team_outline_pvs */
	true,	/* keep_rf2_high_bits */
	true,	/* allow_modern_audio_dl */
	true,	/* allow_modstack_dl */
	KPX1_CheckMapCompatP33,
	KPX1_SanitizeEntityStateP33,
	KPX1_FormatKillerStats,
	KPX1_TranslateTempEntity,
	KPX1_HandleFilteredKPXPatch,
	KPX1_FilterDlConfigstring,
	NULL,	/* translate_playerskin */
	KPX1_ClampLayoutP33
};

const sv_codec_t sv_codec_kpnp = {
	SV_CODEC_KPNP,
	"kpnp-v1",
	PROTOCOL_KPNP,
	KPX_P33_MAX_VISIBLE_ENTS,
	KPX_MAX_LAYOUT,
	true,	/* accepts_kpx_patch (intercepted to native KPNP TABLESET/EVENT, 0 stuffed text!) */
	true,	/* allow_team_outline_pvs */
	true,	/* keep_rf2_high_bits */
	true,	/* allow_modern_audio_dl */
	true,	/* allow_modstack_dl */
	KPX1_CheckMapCompatP33,
	KPX1_SanitizeEntityStateP33,
	KPX1_FormatKillerStats,
	KPX1_TranslateTempEntity,
	KPX1_HandleFilteredKPXPatch,
	KPX1_FilterDlConfigstring,
	NULL,	/* translate_playerskin */
	KPX1_ClampLayoutP33
};

const sv_codec_t *SV_Codec_Get (sv_codec_id_t id)
{
	switch (id)
	{
	case SV_CODEC_LEGACY_STOCK: return &sv_codec_legacy_stock;
	case SV_CODEC_LEGACY_MH:    return &sv_codec_legacy_mh;
	case SV_CODEC_KPX1_P32:     return &sv_codec_kpx1_p32;
	case SV_CODEC_KPX1_P33:     return &sv_codec_kpx1_p33;
	case SV_CODEC_KPNP:         return &sv_codec_kpnp;
	default:                    return &sv_codec_legacy_stock;
	}
}

const sv_codec_t *SV_Codec_SelectForClient (const client_t *cl)
{
	if (!cl)
		return &sv_codec_legacy_stock;

	if (cl->protocol == PROTOCOL_KPNP)
		return &sv_codec_kpnp;

	if (cl->protocol == PROTOCOL_KPX)
		return &sv_codec_kpx1_p33;

	if (cl->has_kpxopts || cl->has_vote_proto)
		return &sv_codec_kpx1_p32;

	if (cl->patched >= 4 || cl->has_xdownload)
		return &sv_codec_legacy_mh;

	return &sv_codec_legacy_stock;
}

const sv_codec_t *SV_Codec_ForClient (const client_t *cl)
{
	if (cl && cl->codec)
		return cl->codec;
	return SV_Codec_SelectForClient (cl);
}

/*
 * Rebind all svs.clients[i].edict pointers (and ent->s.number = i + 1) into the
 * current ge->edicts table. Must be called immediately after SetLevelMode
 * reallocates g_edicts (2048 <-> 16384) and SV_PluginSyncExports() syncs ge.
 */
void SV_RebindClientEdicts (void)
{
	int i;

	if (!ge || !ge->edicts || ge->edict_size <= 0 || !svs.clients || !maxclients)
		return;

	for (i = 0; i < maxclients->intvalue; i++)
	{
		edict_t *ent = EDICT_NUM (i + 1);
		ent->s.number = i + 1;
		svs.clients[i].edict = ent;
	}
}

/*
 * Allocate, resize, or refresh per-client buffers for the client's active protocol.
 * Safe across all connected-client gamemap transitions (P32->P32, P32->P33, P33->P33, P33->P32):
 *  - Always refreshes cl->lastlines = sv.kpx_baselines on P33 (prevents UAF after SV_FreeLevelBuffers)
 *  - Reallocates cl->entities and cl->entity_state whenever protocol, max_edicts, or ring size changes
 */
void SV_EnsureClientBuffers (client_t *cl)
{
	int			max_edicts = (cl->protocol == PROTOCOL_KPX) ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	uint32		want_num_entities;
	qboolean	need_realloc_ents = false;

	if (max_edicts < MAX_EDICTS)
		max_edicts = MAX_EDICTS;

	if (cl->protocol == PROTOCOL_KPX)
		want_num_entities = (uint32)KPX_P33_CLIENT_ENTITIES;
	else if (cl->kpxnet_active & KPXNET_RING64)
		want_num_entities = (uint32)(KPX_UPDATE_BACKUP_MAX * 128);	/* 8192: power-of-2 ring for 64-frame Wave 2 KPX */
	else if (cl->has_kpxopts)
		want_num_entities = (uint32)(UPDATE_BACKUP * 256);			/* 4096: Wave 2 A3.1 fixes KPX P32 192-vis 10.3-frame cliff! */
	else
		want_num_entities = (uint32)(cl->has_varfps ? (UPDATE_BACKUP * 128) : (UPDATE_BACKUP * 64)); /* 2048 MH / 1024 Stock */

	if (!cl->messageListData)
	{
		cl->messageListData = Z_TagMalloc (sizeof(messagelist_t) * MAX_MESSAGES_PER_LIST, TAGMALLOC_CL_MESSAGES);
		memset (cl->messageListData, 0, sizeof(messagelist_t) * MAX_MESSAGES_PER_LIST);
		cl->msgListEnd = cl->msgListStart = cl->messageListData;
		cl->msgListStart->data = NULL;
	}

	if (!cl->entities || cl->num_entities != want_num_entities)
		need_realloc_ents = true;
	else if (cl->protocol == PROTOCOL_KPX && cl->lastlines == cl->entities + cl->num_entities)
		need_realloc_ents = true;
	else if (cl->protocol != PROTOCOL_KPX && cl->lastlines != cl->entities + cl->num_entities)
		need_realloc_ents = true;

	if (need_realloc_ents)
	{
		entity_state_t	*new_ents;
		entity_state_t	*new_lastlines;
		qboolean		had_p32_lastlines = (cl->entities && cl->lastlines == cl->entities + cl->num_entities) ? true : false;

		if (cl->protocol == PROTOCOL_KPX)
		{
			/* Cap P33 per-client entity ring at 8192 (16 * 512, power-of-2; delta-safe with KPX 32768 ring) */
			new_ents = Z_TagMalloc (sizeof(entity_state_t) * want_num_entities, TAGMALLOC_CL_ENTS);
			memset (new_ents, 0, sizeof(entity_state_t) * want_num_entities);
			new_lastlines = sv.kpx_baselines;
		}
		else
		{
			new_ents = Z_TagMalloc (sizeof(entity_state_t) * (want_num_entities + MAX_EDICTS), TAGMALLOC_CL_ENTS);
			memset (new_ents, 0, sizeof(entity_state_t) * (want_num_entities + MAX_EDICTS));
			new_lastlines = new_ents + want_num_entities;
			/* Preserve P32 spawn baselines sent during SV_Baselines_f across mid-spawn RING64 ring upgrade! */
			if (had_p32_lastlines)
				memcpy (new_lastlines, cl->lastlines, sizeof(entity_state_t) * MAX_EDICTS);
		}

		if (cl->entities)
			Z_Free (cl->entities);

		cl->num_entities = want_num_entities;
		cl->entities = new_ents;
		cl->lastlines = new_lastlines;
		cl->next_entities = 0;
		cl->invalid_entities = 0;
		memset (cl->frames, 0, sizeof(cl->frames));
		cl->lastframe = -1;
	}
	else if (cl->protocol == PROTOCOL_KPX)
	{
		/* Always refresh across P33 -> P33 map changes (SV_FreeLevelBuffers reallocates sv.kpx_baselines) */
		cl->lastlines = sv.kpx_baselines;
	}

	if (!cl->entity_state || cl->entity_state_count != max_edicts)
	{
		if (cl->entity_state)
		{
			Z_Free (cl->entity_state);
			cl->entity_state = NULL;
		}
		cl->entity_state_count = max_edicts;
		cl->entity_state = Z_TagMalloc (sizeof(*cl->entity_state) * (size_t)cl->entity_state_count, TAGMALLOC_CL_ENTS);
		memset (cl->entity_state, 0, sizeof(*cl->entity_state) * (size_t)cl->entity_state_count);
		cl->num_dirty_ents = 0;
	}
}

/*
 * Check map compatibility and dynamically switch connected clients between
 * Protocol 32 and Protocol 33 across gamemap transitions inside SV_New_f.
 * Returns true if the client may proceed to spawn (buffers ready); returns
 * false with reject_msg populated if the client must be cleanly dropped.
 */
qboolean SV_TransitionClientProtocol (client_t *cl,
	qboolean kpx_active, const char *kpx_reason, const char *mapname,
	int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	const sv_codec_t	*codec;
	uint32				want_proto;

	if (!cl)
		return false;

	if (reject_msg && reject_size > 0)
		reject_msg[0] = 0;

	codec = SV_Codec_ForClient (cl);
	if (codec->check_map_compat && !codec->check_map_compat (cl, kpx_active, kpx_reason, mapname,
		lightmap_bytes, num_faces, num_verts, reject_msg, reject_size))
	{
		return false;
	}

	if (kpx_active && !cl->kpx_capable)
	{
		const sv_codec_t *leg = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
		if (leg->check_map_compat)
			leg->check_map_compat (cl, true, kpx_reason, mapname, lightmap_bytes, num_faces, num_verts, reject_msg, reject_size);
		return false;
	}

	want_proto = kpx_active ? (uint32)PROTOCOL_KPX : (uint32)PROTOCOL_ORIGINAL;
	if (cl->protocol != want_proto)
	{
		if (want_proto == PROTOCOL_KPX)
		{
			int msglen = (sv.kpx_caps.max_msglen >= MAX_MSGLEN) ? (int)sv.kpx_caps.max_msglen : KPX_MAX_MSGLEN;
			if (!Netchan_EnableKPX (&cl->netchan, msglen))
			{
				if (reject_msg && reject_size > 0)
					Com_sprintf (reject_msg, (int)reject_size, "Server out of memory.\n");
				return false;
			}
		}
		else
		{
			/* Rebind net_message before freeing kpx_frag_recv_buf so SV_ExecuteClientMessage
			   never reads freed memory if this "new" command arrived in a fragmented KPX packet. */
			if (cl->netchan.kpx_frag_recv_buf && net_message.data == cl->netchan.kpx_frag_recv_buf)
			{
				int copy_len = net_message.cursize;
				if (copy_len < 0)
					copy_len = 0;
				if (copy_len > (int)sizeof(net_message_buffer))
					copy_len = (int)sizeof(net_message_buffer);
				if (copy_len > 0)
					memcpy (net_message_buffer, net_message.data, (size_t)copy_len);
				net_message.data = net_message_buffer;
				net_message.maxsize = (int)sizeof(net_message_buffer);
				net_message.buffsize = (int)sizeof(net_message_buffer);
				net_message.cursize = copy_len;
				if (net_message.readcount > copy_len)
					net_message.readcount = copy_len;
			}
			Netchan_FreeKPX (&cl->netchan);
		}

		cl->protocol = want_proto;
		cl->netchan.protocol = want_proto;
		cl->codec = SV_Codec_SelectForClient (cl);

		if (cl->entities)
		{
			Z_Free (cl->entities);
			cl->entities = NULL;
		}
		cl->lastlines = NULL;
		if (cl->entity_state)
		{
			Z_Free (cl->entity_state);
			cl->entity_state = NULL;
		}
		cl->entity_state_count = 0;
		cl->next_entities = 0;
		cl->invalid_entities = 0;
		cl->num_dirty_ents = 0;
		memset (cl->frames, 0, sizeof(cl->frames));
	}

	return true;
}

/*
 * KPX Option Sync registry (lockstep with KPX client kp_features.c KP_SYNC_SERVER_OPT
 * plus live vote-menu, JoyBots, VR, and Xmas cvars).
 */
typedef struct {
	const char	*cvar;
	const char	*stock_default;
} kpx_sync_opt_t;

static const kpx_sync_opt_t kpx_sync_opts[] = {
	{ "sv_no_weapon_rng",       "0"  },
	{ "sv_melee_balance",       "0"  },
	{ "sv_killer_armor",        "0"  },
	{ "sv_killer_health",       "0"  },
	{ "sv_respawn_time",        "1"  },
	{ "sv_item_timers",         "0"  },
	{ "sv_respawn_armor",       "-1" },
	{ "sv_respawn_health",      "-1" },
	{ "sv_respawn_mods",        "-1" },
	{ "sv_respawn_weapons",     "-1" },
	{ "sv_respawn_ammo",        "-1" },
	{ "sv_respawn_powerups",    "-1" },
	{ "sv_activate_range",      "0"  },
	{ "sv_melee_cone",          "0"  },
	{ "sv_flame_hit",           "0"  },
	{ "sv_magmod_drop_invuln",  "0"  },
	{ "sv_persist_pistol_mods", "0"  },
	{ "sv_allow_dm_entities",   "0"  },
	{ "sv_dm_cutscenes",        "0"  },
	{ "sv_fall_impact",         "0"  },
	{ "bm_cash_transfer",       "0"  },
	{ "bm_team_grenades",       "0"  },
	{ "bm_cash_particles",      "0"  },
	{ "bm_bag_return_near",     "0"  },
	{ "bm_bag_return_auto",     "0"  },
	{ "bm_team_softcoll",       "0"  },
	{ "sv_easy_ladders",        "1"  },
	{ "sv_stealth_doors",       "0"  },
	{ "sv_pull_doors",          "0"  },
	{ "sv_team_outline",        "0"  },
	{ "sv_auto_balance",        "0"  },
	{ "crash_quick_nade",       "0"  },
	{ "crash_fast_equip",       "0"  },
	{ "crash_nade_sync",        "0"  },
	{ "crash_sniper_hs",        "0"  },
	{ "crash_fix_corpses",      "0"  },
	{ "crash_bomb_retract",     "0"  },
	{ "crash_team_outline",     "0"  },
	{ "crash_kick",             "0"  },
	{ "sv_kpx_vr_cmds",         "0"  },
	{ "sv_xmas",                "0"  },
	{ "sv_pmove_rules",         "15" },
	/* Live vote-menu & bot state cvars (NULL stock_default = only emit when registered on server) */
	{ "timelimit",              NULL },
	{ "map_timelimit",          NULL },
	{ "cashlimit",              NULL },
	{ "fraglimit",              NULL },
	{ "sv_gravity",             NULL },
	{ "sv_reload_cancel",       NULL },
	{ "g_weapon_cancel",        NULL },
	{ "crash_easy_bomb",        NULL },
	{ "crash_extra_models",     NULL },
	{ "crash_pointblank_2x",    NULL },
	{ "crash_melee_50",         NULL },
	{ "crash_backstab",         NULL },
	{ "crash_radar_teammates",  NULL },
	{ "crash_weap_order",       NULL },
	{ "crash_round_hold",       NULL },
	{ "jb_crash_bot_vip",       NULL },
	{ "jb_crash_bot_bomb",      NULL },
	{ "dm_ragdoll_corpses",     NULL },
	{ "dm_gore",                NULL },
	{ "dm_realmode",            NULL },
	{ "dm_props",               NULL },
	{ "dm_lightramp",           NULL },
	{ "dm_cast_bum",            NULL },
	{ "dm_jumppad_lock",        NULL },
	{ "dm_modern_entities",     NULL },
	{ "dm_cast",                NULL },
	{ "bm_cash_models",         NULL },
	{ "sv_antilag",             NULL },
	{ "sv_dm_spawn_fix",        NULL },
	{ "g_props_model",          NULL },
	{ "g_entity_scale",         NULL },
	{ "g_unrestricted_keys",    NULL },
	{ "g_rat_no_damage",        NULL },
	{ "antilag",                NULL },
	{ "props",                  NULL },
	{ "bonus",                  NULL },
	{ "no_zoom",                NULL },
	{ "anti_spawncamp",         NULL },
	{ "jb_skill",               NULL },
	{ "jb_chat",                NULL },
	{ "jb_min_players",         NULL },
	{ "jb_bot_mode",            NULL }
};

int SV_KPXSyncOptCount (void)
{
	return (int)(sizeof(kpx_sync_opts) / sizeof(kpx_sync_opts[0]));
}

const char *SV_KPXSyncOptName (int index)
{
	if (index < 0 || index >= SV_KPXSyncOptCount ())
		return NULL;
	return kpx_sync_opts[index].cvar;
}

const char *SV_KPXSyncOptDefault (int index)
{
	if (index < 0 || index >= SV_KPXSyncOptCount ())
		return NULL;
	return kpx_sync_opts[index].stock_default;
}
