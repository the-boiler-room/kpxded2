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
		if (reject_msg && reject_size > 0)
			Com_sprintf (reject_msg, (int)reject_size,
				"Map '%s' requires KPX Protocol 33 (%s). Update KPX at %s\n",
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
	default:                    return &sv_codec_legacy_stock;
	}
}

const sv_codec_t *SV_Codec_SelectForClient (const client_t *cl)
{
	if (!cl)
		return &sv_codec_legacy_stock;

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
