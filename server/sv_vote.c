/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_vote.c: Authoritative KPX server-side voting engine for kpded2.
 *
 * Handles:
 *   - "\x7fp vmaps", "\x7fp vcall <map|server|kick|restart|cvar>", "\x7fp vcast <yes|no|abstain>"
 *   - Backwards-compatible console commands: votemap, voteserver/votemove, votekick, voterestart,
 *     voteset/votecvar, "vote set <cvar> <val>", callvote, votecommands/votecmds, plus
 *     yes/no/abstain while a KPX vote is active.
 *   - Bare "vote" opens F4 GUI on KPX clients (via "votemenu") or a weapon-key (1-8) paginated
 *     text vote menu via svc_centerprint + console output on non-KPX / stock / MH-patched clients.
 *   - Leaves JoyBots / MonkeyMod bot votes ("vote bots|nobots|levelbots|botskill|botchat|morebots|lessbots|botcount")
 *     and admin commands untouched so mods keep full ownership of bot & mod-specific votes.
 */
#if KINGPIN

#include "server.h"
#include "../qcommon/cl_votecore.h"
#include "sv_vote.h"

#include <ctype.h>

static cvar_t	*sv_allow_vote = NULL;
static cvar_t	*sv_allow_vote_server = NULL;
static cvar_t	*sv_vote_duration = NULL;
static cvar_t	*sv_vote_maplist = NULL;
static cvar_t	*sv_vote_servers = NULL;

static void SV_Vote_TextMenuResetAll (void);
static void SV_Vote_TextMenuClearSlot (client_t *cl);
static void SV_Vote_TextMenuClose (client_t *cl, qboolean clear_centerprint);
static void SV_Vote_TextMenuFrame (void);
static void SV_Vote_TextMenuOnVoteStarted (void);
static void SV_Vote_TextMenuOnVoteEnded (void);

typedef struct
{
	qboolean	active;
	int			kind;					/* KP_VKIND_* */
	char		arg[MAX_QPATH];			/* map bsp name, server addr, kick target, or cvar name */
	char		arg2[64];				/* cvar value for KP_VKIND_CVAR */
	int			kick_slot;
	char		desc[KP_VOTE_DESC_LEN];
	int			caller_slot;
	int			start_ms;
	int			duration_ms;
	int			choices[KP_VOTE_MAX_VOTERS];
	int			last_active_players;
	int			last_spec_players;
	qboolean	pending_move;
	int			pending_move_ms;
	char		pending_move_addr[KP_VOTE_ADDR_LEN];
	char		pending_move_desc[KP_VOTE_DESC_LEN];
} sv_vote_state_t;

static sv_vote_state_t	sv_vote;
static kp_vote_map_t	*sv_vote_maps = NULL;
static int				sv_vote_map_count = 0;
static unsigned int		sv_vote_map_hash = 0u;
static int				sv_vote_cache_dm = -1;
static int				sv_vote_cache_tp = -1;
static char				sv_vote_cache_gamedir[MAX_OSPATH];
static char				sv_vote_cache_maplist[256];
static unsigned int		sv_vote_cache_explicit_hash = 0u;
static qboolean			sv_vote_cache_valid = false;
static kp_vote_map_t	*sv_vote_scan_all = NULL;
static int				sv_vote_scan_all_count = 0;
static char				**sv_vote_scan_files = NULL;
static int				sv_vote_scan_num = 0;
static int				sv_vote_scan_pos = 0;
static qboolean			sv_vote_scan_active = false;
static int				sv_vote_scan_dm = -1;
static int				sv_vote_scan_tp = -1;
static char				sv_vote_scan_gamedir[MAX_OSPATH];
static char				sv_vote_scan_maplist[256];

/* Persistent per-gamedir BSP metadata disk scan cache (<gamedir>/kpx_mapcache.csv) */
#define SV_VOTE_DC_HASH_SIZE	8192
typedef struct
{
	char			bsp[KP_VOTE_BSP_LEN];
	unsigned int	filesize;
	unsigned int	mtime;
	int				flags;
	char			title[KP_VOTE_TITLE_LEN];
} sv_vote_dc_entry_t;

static sv_vote_dc_entry_t	*sv_vote_dc = NULL;
static int					sv_vote_dc_count = 0;
static int					*sv_vote_dc_hash = NULL;
static char					sv_vote_dc_gamedir[MAX_OSPATH];
static qboolean				sv_vote_dc_loaded = false;
static qboolean				sv_vote_dc_dirty = false;

static qboolean SV_Vote_EnsureMapsBuf (void)
{
	if (!sv_vote_maps)
		sv_vote_maps = (kp_vote_map_t *)calloc (KP_VOTE_MAX_MAPS, sizeof(kp_vote_map_t));
	return sv_vote_maps ? true : false;
}

static qboolean SV_Vote_EnsureScanBuf (void)
{
	if (!sv_vote_scan_all)
		sv_vote_scan_all = (kp_vote_map_t *)calloc (KP_VOTE_MAX_MAPS, sizeof(kp_vote_map_t));
	return sv_vote_scan_all ? true : false;
}

static qboolean SV_Vote_EnsureDiskCacheBuf (void)
{
	int i;
	if (!sv_vote_dc)
		sv_vote_dc = (sv_vote_dc_entry_t *)calloc (KP_VOTE_MAX_MAPS, sizeof(sv_vote_dc_entry_t));
	if (!sv_vote_dc_hash)
	{
		sv_vote_dc_hash = (int *)malloc (SV_VOTE_DC_HASH_SIZE * sizeof(int));
		if (sv_vote_dc_hash)
		{
			for (i = 0; i < SV_VOTE_DC_HASH_SIZE; i++)
				sv_vote_dc_hash[i] = -1;
		}
	}
	if (!sv_vote_dc || !sv_vote_dc_hash)
	{
		free (sv_vote_dc);
		free (sv_vote_dc_hash);
		sv_vote_dc = NULL;
		sv_vote_dc_hash = NULL;
		return false;
	}
	return true;
}

static unsigned int SV_Vote_HashNameCI (const char *s)
{
	unsigned int h = 2166136261u;
	if (!s)
		return 0u;
	while (*s)
	{
		h ^= (unsigned int)(unsigned char)tolower ((unsigned char)*s++);
		h *= 16777619u;
	}
	return h;
}

static void SV_Vote_DiskCacheClear (void)
{
	int i;
	sv_vote_dc_count = 0;
	sv_vote_dc_dirty = false;
	if (!sv_vote_dc_hash)
		return;
	for (i = 0; i < SV_VOTE_DC_HASH_SIZE; i++)
		sv_vote_dc_hash[i] = -1;
}

static int SV_Vote_DiskCacheFind (const char *bsp)
{
	unsigned int mask = SV_VOTE_DC_HASH_SIZE - 1u;
	unsigned int slot;
	int probe;

	if (!sv_vote_dc || !sv_vote_dc_hash)
		return -1;
	slot = SV_Vote_HashNameCI (bsp) & mask;
	for (probe = 0; probe < SV_VOTE_DC_HASH_SIZE; probe++)
	{
		int idx = sv_vote_dc_hash[slot];
		if (idx < 0)
			return -1;
		if (Q_stricmp (sv_vote_dc[idx].bsp, bsp) == 0)
			return idx;
		slot = (slot + 1u) & mask;
	}
	return -1;
}

static void SV_Vote_DiskCacheInsertSlot (int idx)
{
	unsigned int mask = SV_VOTE_DC_HASH_SIZE - 1u;
	unsigned int slot;
	int probe;

	if (!sv_vote_dc || !sv_vote_dc_hash)
		return;
	slot = SV_Vote_HashNameCI (sv_vote_dc[idx].bsp) & mask;
	for (probe = 0; probe < SV_VOTE_DC_HASH_SIZE; probe++)
	{
		if (sv_vote_dc_hash[slot] < 0)
		{
			sv_vote_dc_hash[slot] = idx;
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static void SV_Vote_LoadDiskCache (void)
{
	const char	*gdir = FS_Gamedir ();
	char		path[MAX_OSPATH];
	FILE		*f;
	char		line[320];

	if (!gdir || !gdir[0])
		return;
	if (sv_vote_dc_loaded && sv_vote_dc && sv_vote_dc_hash && strcmp (sv_vote_dc_gamedir, gdir) == 0)
		return;
	if (!SV_Vote_EnsureDiskCacheBuf ())
		return;

	SV_Vote_DiskCacheClear ();
	strncpy (sv_vote_dc_gamedir, gdir, sizeof(sv_vote_dc_gamedir) - 1);
	sv_vote_dc_gamedir[sizeof(sv_vote_dc_gamedir) - 1] = 0;
	sv_vote_dc_loaded = true;

	Com_sprintf (path, sizeof(path), "%s/kpx_mapcache.csv", gdir);
	f = fopen (path, "r");
	if (!f)
		return;

	while (fgets (line, sizeof(line), f) && sv_vote_dc_count < KP_VOTE_MAX_MAPS)
	{
		char bsp[KP_VOTE_BSP_LEN];
		char title[KP_VOTE_TITLE_LEN];
		unsigned int fsize = 0u, mtime = 0u;
		int flags = 0, existing;

		if (!KP_Vote_ParseMapCacheLine (line, bsp, sizeof(bsp), &fsize, &mtime, &flags, title, sizeof(title)))
			continue;
		existing = SV_Vote_DiskCacheFind (bsp);
		if (existing >= 0)
		{
			sv_vote_dc[existing].filesize = fsize;
			sv_vote_dc[existing].mtime = mtime;
			sv_vote_dc[existing].flags = flags;
			strncpy (sv_vote_dc[existing].title, title, sizeof(sv_vote_dc[existing].title) - 1);
			sv_vote_dc[existing].title[sizeof(sv_vote_dc[existing].title) - 1] = 0;
		}
		else
		{
			sv_vote_dc_entry_t *e = &sv_vote_dc[sv_vote_dc_count];
			memset (e, 0, sizeof(*e));
			strncpy (e->bsp, bsp, sizeof(e->bsp) - 1);
			e->filesize = fsize;
			e->mtime = mtime;
			e->flags = flags;
			strncpy (e->title, title, sizeof(e->title) - 1);
			SV_Vote_DiskCacheInsertSlot (sv_vote_dc_count);
			sv_vote_dc_count++;
		}
	}
	fclose (f);
}

static void SV_Vote_SaveDiskCache (void)
{
	char	path[MAX_OSPATH];
	FILE	*f;
	int		i;

	if (!sv_vote_dc || !sv_vote_dc_loaded || !sv_vote_dc_dirty || !sv_vote_dc_gamedir[0])
		return;
	Com_sprintf (path, sizeof(path), "%s/kpx_mapcache.csv", sv_vote_dc_gamedir);
	FS_CreatePath (path);
	f = fopen (path, "w");
	if (!f)
		return;
	fprintf (f, "bsp,filesize,mtime,flags,title\n");
	for (i = 0; i < sv_vote_dc_count; i++)
	{
		char line[320];
		if (KP_Vote_FormatMapCacheLine (sv_vote_dc[i].bsp, sv_vote_dc[i].filesize,
			sv_vote_dc[i].mtime, sv_vote_dc[i].flags, sv_vote_dc[i].title, line, sizeof(line)) > 0)
			fprintf (f, "%s\n", line);
	}
	fclose (f);
	sv_vote_dc_dirty = false;
}

static void SV_Vote_SanitizeTitle (char *s);

static qboolean SV_Vote_ReadBspMetaCached (const char *bsp, char *out_title, int title_size, int *out_flags, unsigned int *out_mtime)
{
	unsigned int fsize = 0u, fmtime = 0u;
	qboolean have_stat;
	int idx;

	if (out_title && title_size > 0) out_title[0] = 0;
	if (out_flags) *out_flags = 0;
	if (out_mtime) *out_mtime = 0u;
	if (!bsp || !bsp[0])
		return false;

	SV_Vote_LoadDiskCache ();
	have_stat = FS_StatBsp (bsp, &fsize, &fmtime);
	if (have_stat)
	{
		idx = SV_Vote_DiskCacheFind (bsp);
		if (idx >= 0 && sv_vote_dc[idx].filesize == fsize && sv_vote_dc[idx].mtime == fmtime)
		{
			if (out_title && title_size > 0)
			{
				strncpy (out_title, sv_vote_dc[idx].title, (size_t)(title_size - 1));
				out_title[title_size - 1] = 0;
			}
			if (out_flags)
				*out_flags = sv_vote_dc[idx].flags;
			if (out_mtime)
				*out_mtime = KP_Vote_SanitizeMtime (sv_vote_dc[idx].mtime);
			return true;
		}
	}

	if (!FS_ReadBspMetaEx (bsp, out_title, title_size, out_flags, out_mtime))
		return false;
	if (out_title)
		SV_Vote_SanitizeTitle (out_title);

	if (have_stat && sv_vote_dc && sv_vote_dc_hash)
	{
		unsigned int store_mtime = (out_mtime && *out_mtime > 0u) ? *out_mtime : fmtime;
		int store_flags = out_flags ? *out_flags : 0;
		const char *store_title = out_title ? out_title : "";

		idx = SV_Vote_DiskCacheFind (bsp);
		if (idx >= 0)
		{
			sv_vote_dc[idx].filesize = fsize;
			sv_vote_dc[idx].mtime = store_mtime;
			sv_vote_dc[idx].flags = store_flags;
			strncpy (sv_vote_dc[idx].title, store_title, sizeof(sv_vote_dc[idx].title) - 1);
			sv_vote_dc[idx].title[sizeof(sv_vote_dc[idx].title) - 1] = 0;
			sv_vote_dc_dirty = true;
		}
		else if (sv_vote_dc_count < KP_VOTE_MAX_MAPS)
		{
			sv_vote_dc_entry_t *e = &sv_vote_dc[sv_vote_dc_count];
			memset (e, 0, sizeof(*e));
			strncpy (e->bsp, bsp, sizeof(e->bsp) - 1);
			e->filesize = fsize;
			e->mtime = store_mtime;
			e->flags = store_flags;
			strncpy (e->title, store_title, sizeof(e->title) - 1);
			SV_Vote_DiskCacheInsertSlot (sv_vote_dc_count);
			sv_vote_dc_count++;
			sv_vote_dc_dirty = true;
		}
	}
	if (out_mtime)
		*out_mtime = KP_Vote_SanitizeMtime (*out_mtime);
	return true;
}

/* Persistent per-gamedir map play counts for "Popular" sort in the F4 map voting menu */
typedef struct
{
	char	bsp[KP_VOTE_BSP_LEN];
	int		plays;
} sv_vote_play_t;

static sv_vote_play_t	*sv_vote_plays = NULL;
static int				sv_vote_play_count = 0;
static char				sv_vote_plays_gamedir[MAX_OSPATH];
static qboolean			sv_vote_plays_loaded = false;
static qboolean			sv_vote_map_counted = false;

static qboolean SV_Vote_EnsurePlaysBuf (void)
{
	if (!sv_vote_plays)
		sv_vote_plays = (sv_vote_play_t *)calloc (KP_VOTE_MAX_MAPS, sizeof(sv_vote_play_t));
	return sv_vote_plays ? true : false;
}

/* Empty-server option reset: snapshot server.cfg / startup defaults for all voteable cvars
 * and automatically restore them once all human players have disconnected (bots ignored). */
#define SV_VOTE_MAX_OPT_DEFAULTS	256
#define SV_VOTE_RECONNECT_GRACE_MS	20000
typedef struct
{
	char	name[64];
	char	value[64];
} sv_vote_opt_default_t;

static sv_vote_opt_default_t	sv_vote_opt_defaults[SV_VOTE_MAX_OPT_DEFAULTS];
static int						sv_vote_opt_default_count = 0;
static qboolean					sv_vote_opt_defaults_captured = false;
static char						sv_vote_opt_defaults_gamedir[MAX_OSPATH];
static qboolean					sv_vote_had_humans = false;
static qboolean					sv_vote_reconnect_grace = false;
static qboolean					sv_vote_reconnect_grace_started = false;
static int						sv_vote_reconnect_grace_start_ms = 0;

static qboolean SV_Vote_IsBotClient (const client_t *cl);
static int SV_Vote_CountHumans (const client_t *exclude_cl);
static qboolean SV_Vote_HasSpawnedHuman (const client_t *exclude_cl);
static void SV_Vote_ClearOptionDefaults (void);
static void SV_Vote_EnsureDefaultsCaptured (void);
static void SV_Vote_RecordPreVoteDefault (const char *name);
static void SV_Vote_CheckEmptyReset (const client_t *exclude_cl);

static void SV_Vote_LoadMapPlays (void)
{
	const char	*gdir = FS_Gamedir ();
	char		path[MAX_OSPATH];
	FILE		*f;
	char		line[160];

	if (!gdir || !gdir[0])
		return;
	if (sv_vote_plays_loaded && sv_vote_plays && strcmp (sv_vote_plays_gamedir, gdir) == 0)
		return;
	if (!SV_Vote_EnsurePlaysBuf ())
		return;

	sv_vote_play_count = 0;
	strncpy (sv_vote_plays_gamedir, gdir, sizeof(sv_vote_plays_gamedir) - 1);
	sv_vote_plays_gamedir[sizeof(sv_vote_plays_gamedir) - 1] = 0;
	sv_vote_plays_loaded = true;

	Com_sprintf (path, sizeof(path), "%s/kpx_mapplays.dat", gdir);
	f = fopen (path, "r");
	if (!f)
		return;

	while (fgets (line, sizeof(line), f) && sv_vote_play_count < KP_VOTE_MAX_MAPS)
	{
		char	bsp[KP_VOTE_BSP_LEN];
		int		cnt = 0;
		int		i;
		qboolean found = false;

		if (sscanf (line, "%63s %d", bsp, &cnt) != 2 || cnt <= 0)
			continue;
		for (i = 0; i < sv_vote_play_count; i++)
		{
			if (Q_stricmp (sv_vote_plays[i].bsp, bsp) == 0)
			{
				if (cnt > sv_vote_plays[i].plays)
					sv_vote_plays[i].plays = cnt;
				found = true;
				break;
			}
		}
		if (!found)
		{
			strncpy (sv_vote_plays[sv_vote_play_count].bsp, bsp, KP_VOTE_BSP_LEN - 1);
			sv_vote_plays[sv_vote_play_count].bsp[KP_VOTE_BSP_LEN - 1] = 0;
			sv_vote_plays[sv_vote_play_count].plays = cnt;
			sv_vote_play_count++;
		}
	}
	fclose (f);
}

static void SV_Vote_SaveMapPlays (void)
{
	char	path[MAX_OSPATH];
	FILE	*f;
	int		i;

	if (!sv_vote_plays || !sv_vote_plays_loaded || !sv_vote_plays_gamedir[0])
		return;
	Com_sprintf (path, sizeof(path), "%s/kpx_mapplays.dat", sv_vote_plays_gamedir);
	FS_CreatePath (path);
	f = fopen (path, "w");
	if (!f)
		return;
	for (i = 0; i < sv_vote_play_count; i++)
	{
		if (sv_vote_plays[i].bsp[0] && sv_vote_plays[i].plays > 0)
			fprintf (f, "%s %d\n", sv_vote_plays[i].bsp, sv_vote_plays[i].plays);
	}
	fclose (f);
}

static int SV_Vote_GetLiveMapPlays (const char *bsp)
{
	int i;
	if (!sv_vote_plays || !bsp || !bsp[0])
		return 0;
	for (i = 0; i < sv_vote_play_count; i++)
	{
		if (Q_stricmp (sv_vote_plays[i].bsp, bsp) == 0)
			return sv_vote_plays[i].plays;
	}
	return 0;
}

static int SV_Vote_GetTotalMapPlays (const char *bsp)
{
	if (!bsp || !bsp[0])
		return 0;
	return KP_Vote_BaselineMapPlays (bsp) + SV_Vote_GetLiveMapPlays (bsp);
}

static void SV_Vote_RefreshMapListHash (void)
{
	int i;
	SV_Vote_LoadMapPlays ();
	if (!sv_vote_maps)
	{
		sv_vote_map_hash = 0u;
		return;
	}
	for (i = 0; i < sv_vote_map_count; i++)
		sv_vote_maps[i].plays = SV_Vote_GetTotalMapPlays (sv_vote_maps[i].bsp);
	sv_vote_map_hash = KP_Vote_HashMapList (sv_vote_maps, sv_vote_map_count);
}

static qboolean SV_Vote_MapNameSafe (const char *name);

static void SV_Vote_RecordMapPlay (const char *mapname)
{
	int	i;

	if (!mapname || !mapname[0] || !SV_Vote_MapNameSafe (mapname))
		return;
	SV_Vote_LoadMapPlays ();
	if (!sv_vote_plays)
		return;
	for (i = 0; i < sv_vote_play_count; i++)
	{
		if (Q_stricmp (sv_vote_plays[i].bsp, mapname) == 0)
		{
			sv_vote_plays[i].plays++;
			SV_Vote_SaveMapPlays ();
			if (sv_vote_cache_valid)
				SV_Vote_RefreshMapListHash ();
			return;
		}
	}
	if (sv_vote_play_count < KP_VOTE_MAX_MAPS)
	{
		strncpy (sv_vote_plays[sv_vote_play_count].bsp, mapname, KP_VOTE_BSP_LEN - 1);
		sv_vote_plays[sv_vote_play_count].bsp[KP_VOTE_BSP_LEN - 1] = 0;
		sv_vote_plays[sv_vote_play_count].plays = 1;
		sv_vote_play_count++;
		SV_Vote_SaveMapPlays ();
		if (sv_vote_cache_valid)
			SV_Vote_RefreshMapListHash ();
	}
}

static void VoteStrCpy (char *dst, const char *src, size_t dst_size)
{
	if (!dst || dst_size == 0)
		return;
	if (!src)
	{
		dst[0] = 0;
		return;
	}
	strncpy (dst, src, dst_size - 1);
	dst[dst_size - 1] = 0;
}

static void SV_Vote_Stuff (client_t *cl, const char *text)
{
	if (!cl || !cl->has_vote_proto || cl->state < cs_connected || !text || !text[0])
		return;
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString (text);
	SV_AddMessage (cl, true);
}

static qboolean SV_Vote_ServerHasBots (void)
{
	if (Cvar_FindVar ("jb_enable") != NULL
		|| Cvar_FindVar ("jb_skill") != NULL
		|| Cvar_FindVar ("jb_min_players") != NULL
		|| Cvar_FindVar ("jb_bot_mode") != NULL)
		return true;
	return false;
}

static void SV_Vote_SendBotState (client_t *cl)
{
	cvar_t	*cv_en;
	cvar_t	*cv_mode;
	cvar_t	*cv_sk;
	cvar_t	*cv_ch;
	int		mode_wire = 0;
	float	skill = 1.0f;
	int		chat_on = 1;

	if (!cl || !SV_Vote_ServerHasBots ())
		return;

	cv_en   = Cvar_FindVar ("jb_enable");
	cv_mode = Cvar_FindVar ("jb_bot_mode");
	cv_sk   = Cvar_FindVar ("jb_skill");
	cv_ch   = Cvar_FindVar ("jb_chat");

	if ((cv_en && cv_en->string && cv_en->string[0] && atoi (cv_en->string) == 0)
		|| (cv_mode && cv_mode->string && Q_stricmp (cv_mode->string, "off") == 0))
		mode_wire = 1;
	else if (cv_mode && cv_mode->string && Q_stricmp (cv_mode->string, "level") == 0)
		mode_wire = 2;
	else
		mode_wire = 0;

	if (cv_sk && cv_sk->string && cv_sk->string[0])
	{
		double v = atof (cv_sk->string);
		if (v > 0.0)
			skill = (float)v;
	}

	if (cv_ch && cv_ch->string && cv_ch->string[0] && atoi (cv_ch->string) == 0)
		chat_on = 0;

	SV_Vote_Stuff (cl, va ("\x7fp vbots %d %.2f %d\n", mode_wire, skill, chat_on));
}

static void SV_Vote_SendConfig (client_t *cl)
{
	int allow = (sv_allow_vote && sv_allow_vote->intvalue != 0) ? 1 : 0;
	int allow_srv = (allow && sv_allow_vote_server && sv_allow_vote_server->intvalue != 0) ? 1 : 0;
	unsigned int mhash = (allow && sv_vote_cache_valid) ? sv_vote_map_hash : 0u;
	SV_Vote_Stuff (cl, va ("\x7fp vcfg %d %d %08x\n", allow, allow_srv, mhash));
	SV_Vote_SendBotState (cl);
}

static void SV_Vote_BroadcastConfig (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;
	max_ci = maxclients->intvalue;
	for (i = 0; i < max_ci; i++)
		SV_Vote_SendConfig (&svs.clients[i]);
}

static int SV_Vote_IsSpectator (const client_t *cl)
{
	const char *spec_val;
	int dm_on = Cvar_IntValue ("deathmatch");
	int tp_on = Cvar_IntValue ("teamplay");

	if (!cl || cl->state < cs_connected)
		return 0;

	spec_val = Info_ValueForKey (cl->userinfo, "spectator");
	if (spec_val && spec_val[0] && atoi (spec_val) != 0)
		return 1;

	if (cl->edict && cl->edict->client)
	{
		if (tp_on && (svs.game_features & GMF_CLIENTTEAM))
		{
			/* Team assignment is authoritative in teamplay mods (e.g. dead teammates
			 * chasing in Crash have PM_SPECTATOR while still active on team 1 or 2). */
			return (cl->edict->client->team == 0) ? 1 : 0;
		}
		if (dm_on && cl->edict->client->ps.pmove.pm_type == PM_SPECTATOR)
			return 1;
	}
	return 0;
}

static int SV_Vote_MapSortCmp (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	return Q_stricmp (ma->bsp, mb->bsp);
}

static qboolean SV_Vote_MapNameSafe (const char *name)
{
	const char *p;
	if (!name || !name[0] || strlen (name) >= KP_VOTE_BSP_LEN)
		return false;
	for (p = name; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c == '/' || c == '\\' || c == ':' || c == '"' || c == ';' || c == '|' || c == '\t' || c <= ' ')
			return false;
	}
	if (strstr (name, ".."))
		return false;
	return true;
}

static void SV_Vote_SanitizeTitle (char *s)
{
	char *p;
	if (!s)
		return;
	for (p = s; *p; p++)
	{
		if (*p == '\t' || *p == '|' || *p == '\r' || *p == '\n')
			*p = ' ';
	}
}

static void SV_Vote_AddMapEntry (const char *bsp)
{
	int i;
	kp_vote_map_t *m;

	if (sv_vote_map_count >= KP_VOTE_MAX_MAPS || !SV_Vote_MapNameSafe (bsp))
		return;
	if (!SV_Vote_EnsureMapsBuf ())
		return;
	if (KP_Vote_IsKpq2Map (bsp) && !KP_Vote_IsKpq2Gamedir (FS_Gamedir ()))
		return;
	for (i = 0; i < sv_vote_map_count; i++)
	{
		if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
			return;
	}

	m = &sv_vote_maps[sv_vote_map_count];
	memset (m, 0, sizeof(*m));
	VoteStrCpy (m->bsp, bsp, sizeof(m->bsp));
	if (!SV_Vote_ReadBspMetaCached (m->bsp, m->title, sizeof(m->title), &m->flags, &m->mtime))
		return;
	SV_Vote_SanitizeTitle (m->title);
	sv_vote_map_count++;
}

static qboolean SV_Vote_LoadExplicitListText (const char *text, int text_len)
{
	const char *p = text;
	const char *limit = (text && text_len >= 0) ? (text + text_len) : NULL;
	char line[256];
	int added_before = sv_vote_map_count;

	while (p && (!limit ? (*p != '\0') : (p < limit && *p != '\0')))
	{
		int n = 0;
		char *s, *end;
		char tok[KP_VOTE_BSP_LEN];
		int tn = 0;

		while ((!limit ? (*p != '\0') : (p < limit && *p != '\0')) && *p != '\n' && *p != '\r')
		{
			if (n + 1 < (int)sizeof(line))
				line[n++] = *p;
			p++;
		}
		line[n] = 0;
		while ((!limit ? (*p != '\0') : (p < limit && *p != '\0')) && (*p == '\n' || *p == '\r'))
			p++;

		s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!*s || (s[0] == '/' && s[1] == '/') || s[0] == '#')
			continue;

		end = s;
		while (*end && *end != ' ' && *end != '\t' && *end != ',' && *end != ';' && tn + 1 < (int)sizeof(tok))
			tok[tn++] = *end++;
		tok[tn] = 0;

		if (tn > 4 && Q_stricmp (tok + tn - 4, ".bsp") == 0)
			tok[tn - 4] = 0;

		if (SV_Vote_MapNameSafe (tok))
			SV_Vote_AddMapEntry (tok);
	}

	return (sv_vote_map_count > added_before) ? true : false;
}

static void SV_Vote_AbortScan (void)
{
	int i;

	if (sv_vote_scan_files)
	{
		for (i = 0; i < sv_vote_scan_num - 1; i++)
			free (sv_vote_scan_files[i]);
		free (sv_vote_scan_files);
		sv_vote_scan_files = NULL;
	}
	free (sv_vote_scan_all);
	sv_vote_scan_all = NULL;
	sv_vote_scan_num = 0;
	sv_vote_scan_pos = 0;
	sv_vote_scan_all_count = 0;
	sv_vote_scan_active = false;
}

static unsigned int SV_Vote_HashBytes (const char *buf, int len)
{
	unsigned int h = 2166136261u;
	int i;

	if (!buf || len <= 0)
		return 0u;
	for (i = 0; i < len; i++)
	{
		h ^= (unsigned int)(unsigned char)buf[i];
		h *= 16777619u;
	}
	return h ? h : 1u;
}

static qboolean SV_Vote_RelPathSafe (const char *relpath)
{
	if (!relpath || !relpath[0])
		return false;
	if (relpath[0] == '/' || relpath[0] == '\\' || strchr (relpath, ':') != NULL || strstr (relpath, "..") != NULL)
		return false;
	return true;
}

/* Read an explicit maplist file fresh from disk when present in FS_Gamedir() so edits to
 * bmmaps.txt / maplist.txt bypass fs_cache's cached file length; fall back to FS_LoadFile()
 * for inherited base/pak files and offline unit-test mocks. */
static qboolean SV_Vote_LoadExplicitFile (const char *relpath, char **out_buf, int *out_len, qboolean *out_heap)
{
	const char *gdir;
	char *fbuf = NULL;
	int flen;

	if (!out_buf || !out_len || !out_heap)
		return false;
	*out_buf = NULL;
	*out_len = 0;
	*out_heap = false;
	if (!relpath || !relpath[0])
		return false;

	gdir = FS_Gamedir ();
	if (gdir && gdir[0] && SV_Vote_RelPathSafe (relpath))
	{
		char ospath[MAX_OSPATH];
		FILE *fp;

		Com_sprintf (ospath, sizeof(ospath), "%s/%s", gdir, relpath);
		fp = fopen (ospath, "rb");
		if (fp)
		{
			long sz;
			if (fseek (fp, 0, SEEK_END) == 0 && (sz = ftell (fp)) > 0 && sz <= (256L * 1024L))
			{
				char *heap = (char *)malloc ((size_t)sz + 1u);
				if (heap)
				{
					size_t nread;
					rewind (fp);
					nread = fread (heap, 1, (size_t)sz, fp);
					fclose (fp);
					if (nread > 0)
					{
						heap[nread] = 0;
						*out_buf = heap;
						*out_len = (int)nread;
						*out_heap = true;
						return true;
					}
					free (heap);
					return false;
				}
			}
			fclose (fp);
		}
	}

	flen = FS_LoadFile (relpath, (void **)&fbuf);
	if (flen > 0 && fbuf)
	{
		*out_buf = fbuf;
		*out_len = flen;
		*out_heap = false;
		return true;
	}
	return false;
}

static void SV_Vote_FreeExplicitFile (char *buf, qboolean is_heap)
{
	if (!buf)
		return;
	if (is_heap)
		free (buf);
	else
		FS_FreeFile (buf);
}

static unsigned int SV_Vote_ExplicitSourceHash (int dm, const char *ml_cvar)
{
	char *buf = NULL;
	int flen = 0;
	qboolean is_heap = false;
	unsigned int h = 0u;

	if (ml_cvar && ml_cvar[0])
	{
		if (SV_Vote_LoadExplicitFile (ml_cvar, &buf, &flen, &is_heap))
		{
			h = SV_Vote_HashBytes (buf, flen);
			SV_Vote_FreeExplicitFile (buf, is_heap);
			return h;
		}
		return 0u;
	}

	if (dm != 0)
	{
		const char *mod_file = Cvar_VariableString ("custom_map_file");
		if (mod_file && mod_file[0] && SV_Vote_LoadExplicitFile (mod_file, &buf, &flen, &is_heap))
		{
			h = SV_Vote_HashBytes (buf, flen);
			SV_Vote_FreeExplicitFile (buf, is_heap);
			return h;
		}
		if (SV_Vote_LoadExplicitFile ("maplist.txt", &buf, &flen, &is_heap))
		{
			h = SV_Vote_HashBytes (buf, flen);
			SV_Vote_FreeExplicitFile (buf, is_heap);
			return h;
		}
	}
	return 0u;
}

static qboolean SV_Vote_CacheMatches (int dm, int tp, const char *gdir, const char *ml_cvar)
{
	if (!(sv_vote_cache_valid
		&& sv_vote_cache_dm == dm
		&& sv_vote_cache_tp == tp
		&& strcmp (sv_vote_cache_gamedir, gdir) == 0
		&& strcmp (sv_vote_cache_maplist, ml_cvar) == 0))
		return false;

	if ((ml_cvar && ml_cvar[0])
		|| sv_vote_cache_explicit_hash != 0u
		|| (dm != 0 && Cvar_VariableString ("custom_map_file")[0] != 0))
	{
		if (SV_Vote_ExplicitSourceHash (dm, ml_cvar) != sv_vote_cache_explicit_hash)
			return false;
	}
	return true;
}

static qboolean SV_Vote_ScanMatches (int dm, int tp, const char *gdir, const char *ml_cvar)
{
	return (sv_vote_scan_active
		&& sv_vote_scan_dm == dm
		&& sv_vote_scan_tp == tp
		&& strcmp (sv_vote_scan_gamedir, gdir) == 0
		&& strcmp (sv_vote_scan_maplist, ml_cvar) == 0) ? true : false;
}

static qboolean SV_Vote_MapMatchesMode (const kp_vote_map_t *m, int dm, int tp, const char *gdir)
{
	return KP_Vote_MapMatchesMode (m, dm, tp, gdir) ? true : false;
}

static void SV_Vote_FinalizeAutoScan (void)
{
	int i;

	sv_vote_map_count = 0;
	if (sv_vote_scan_all && SV_Vote_EnsureMapsBuf ())
	{
		for (i = 0; i < sv_vote_scan_all_count && sv_vote_map_count < KP_VOTE_MAX_MAPS; i++)
		{
			if (SV_Vote_MapMatchesMode (&sv_vote_scan_all[i], sv_vote_scan_dm, sv_vote_scan_tp, sv_vote_scan_gamedir))
				sv_vote_maps[sv_vote_map_count++] = sv_vote_scan_all[i];
		}

		if (sv_vote_map_count == 0)
		{
			for (i = 0; i < sv_vote_scan_all_count && sv_vote_map_count < KP_VOTE_MAX_MAPS; i++)
			{
				if (KP_Vote_IsKpq2Map (sv_vote_scan_all[i].bsp) && !KP_Vote_IsKpq2Gamedir (sv_vote_scan_gamedir))
					continue;
				sv_vote_maps[sv_vote_map_count++] = sv_vote_scan_all[i];
			}
		}

		if (sv_vote_map_count > 1)
			qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);
	}

	SV_Vote_SaveDiskCache ();
	SV_Vote_RefreshMapListHash ();

	sv_vote_cache_dm = sv_vote_scan_dm;
	sv_vote_cache_tp = sv_vote_scan_tp;
	VoteStrCpy (sv_vote_cache_gamedir, sv_vote_scan_gamedir, sizeof(sv_vote_cache_gamedir));
	VoteStrCpy (sv_vote_cache_maplist, sv_vote_scan_maplist, sizeof(sv_vote_cache_maplist));
	sv_vote_cache_explicit_hash = 0u;
	sv_vote_cache_valid = true;
	SV_Vote_AbortScan ();
}

static qboolean SV_Vote_TryLoadExplicitLists (int dm, const char *ml_cvar, unsigned int *out_hash)
{
	qboolean used_explicit = false;
	unsigned int src_hash = 0u;

	if (ml_cvar && ml_cvar[0])
	{
		char *buf = NULL;
		int flen = 0;
		qboolean is_heap = false;
		if (SV_Vote_LoadExplicitFile (ml_cvar, &buf, &flen, &is_heap))
		{
			src_hash = SV_Vote_HashBytes (buf, flen);
			used_explicit = SV_Vote_LoadExplicitListText (buf, flen);
			SV_Vote_FreeExplicitFile (buf, is_heap);
		}
		else
		{
			const char *p = ml_cvar;
			while (*p)
			{
				char tok[KP_VOTE_BSP_LEN];
				int tn = 0;
				while (*p && (*p == ' ' || *p == ',' || *p == ';'))
					p++;
				while (*p && *p != ' ' && *p != ',' && *p != ';' && tn + 1 < (int)sizeof(tok))
					tok[tn++] = *p++;
				tok[tn] = 0;
				if (tn > 4 && Q_stricmp (tok + tn - 4, ".bsp") == 0)
					tok[tn - 4] = 0;
				if (tok[0])
					SV_Vote_AddMapEntry (tok);
			}
			used_explicit = (sv_vote_map_count > 0) ? true : false;
		}
	}

	if (!used_explicit && dm != 0)
	{
		const char *mod_file = Cvar_VariableString ("custom_map_file");
		char *buf = NULL;
		int flen = 0;
		qboolean is_heap = false;

		if (mod_file && mod_file[0] && SV_Vote_LoadExplicitFile (mod_file, &buf, &flen, &is_heap))
		{
			src_hash = SV_Vote_HashBytes (buf, flen);
			used_explicit = SV_Vote_LoadExplicitListText (buf, flen);
			SV_Vote_FreeExplicitFile (buf, is_heap);
		}
		else if (SV_Vote_LoadExplicitFile ("maplist.txt", &buf, &flen, &is_heap))
		{
			src_hash = SV_Vote_HashBytes (buf, flen);
			used_explicit = SV_Vote_LoadExplicitListText (buf, flen);
			SV_Vote_FreeExplicitFile (buf, is_heap);
		}
	}

	if (out_hash)
		*out_hash = used_explicit ? src_hash : 0u;
	return used_explicit;
}

static void SV_Vote_StartMapCache (void)
{
	int dm = Cvar_IntValue ("deathmatch");
	int tp = Cvar_IntValue ("teamplay");
	const char *gdir = FS_Gamedir ();
	const char *ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	unsigned int explicit_hash = 0u;

	if (SV_Vote_CacheMatches (dm, tp, gdir, ml_cvar))
		return;
	if (SV_Vote_ScanMatches (dm, tp, gdir, ml_cvar))
		return;

	SV_Vote_AbortScan ();
	sv_vote_cache_valid = false;
	sv_vote_cache_explicit_hash = 0u;
	sv_vote_map_count = 0;

	if (SV_Vote_TryLoadExplicitLists (dm, ml_cvar, &explicit_hash))
	{
		if (sv_vote_map_count > 1)
			qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);

		SV_Vote_SaveDiskCache ();
		SV_Vote_RefreshMapListHash ();

		sv_vote_cache_dm = dm;
		sv_vote_cache_tp = tp;
		VoteStrCpy (sv_vote_cache_gamedir, gdir, sizeof(sv_vote_cache_gamedir));
		VoteStrCpy (sv_vote_cache_maplist, ml_cvar, sizeof(sv_vote_cache_maplist));
		sv_vote_cache_explicit_hash = explicit_hash;
		sv_vote_cache_valid = true;
		return;
	}

	sv_vote_scan_dm = dm;
	sv_vote_scan_tp = tp;
	VoteStrCpy (sv_vote_scan_gamedir, gdir, sizeof(sv_vote_scan_gamedir));
	VoteStrCpy (sv_vote_scan_maplist, ml_cvar, sizeof(sv_vote_scan_maplist));
	sv_vote_scan_all_count = 0;
	sv_vote_scan_pos = 0;
	if (!SV_Vote_EnsureScanBuf ())
	{
		SV_Vote_FinalizeAutoScan ();
		return;
	}
	sv_vote_scan_files = FS_ListMapsAll (&sv_vote_scan_num);
	sv_vote_scan_active = true;

	if (!sv_vote_scan_files || sv_vote_scan_num <= 1)
		SV_Vote_FinalizeAutoScan ();
}

static void SV_Vote_StepMapScan (void)
{
	int dm, tp, t0, processed = 0;
	const char *gdir, *ml_cvar;

	if (!sv_vote_scan_active)
		return;
	if (!sv_vote_scan_all && !SV_Vote_EnsureScanBuf ())
	{
		SV_Vote_AbortScan ();
		return;
	}

	dm = Cvar_IntValue ("deathmatch");
	tp = Cvar_IntValue ("teamplay");
	gdir = FS_Gamedir ();
	ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	if (!SV_Vote_ScanMatches (dm, tp, gdir, ml_cvar))
	{
		SV_Vote_StartMapCache ();
		return;
	}

	t0 = Sys_Milliseconds ();
	while (sv_vote_scan_pos < sv_vote_scan_num - 1 && sv_vote_scan_all_count < KP_VOTE_MAX_MAPS)
	{
		const char *fn = sv_vote_scan_files[sv_vote_scan_pos++];
		char bsp[KP_VOTE_BSP_LEN];
		size_t len;
		int k, dup = 0;

		if (!fn)
			continue;
		VoteStrCpy (bsp, fn, sizeof(bsp));
		len = strlen (bsp);
		if (len > 4 && Q_stricmp (bsp + len - 4, ".bsp") == 0)
			bsp[len - 4] = 0;
		if (!SV_Vote_MapNameSafe (bsp))
			continue;

		for (k = 0; k < sv_vote_scan_all_count; k++)
		{
			if (Q_stricmp (sv_vote_scan_all[k].bsp, bsp) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (dup)
			continue;

		memset (&sv_vote_scan_all[sv_vote_scan_all_count], 0, sizeof(sv_vote_scan_all[sv_vote_scan_all_count]));
		VoteStrCpy (sv_vote_scan_all[sv_vote_scan_all_count].bsp, bsp, sizeof(sv_vote_scan_all[sv_vote_scan_all_count].bsp));
		if (SV_Vote_ReadBspMetaCached (bsp, sv_vote_scan_all[sv_vote_scan_all_count].title,
			sizeof(sv_vote_scan_all[sv_vote_scan_all_count].title), &sv_vote_scan_all[sv_vote_scan_all_count].flags,
			&sv_vote_scan_all[sv_vote_scan_all_count].mtime))
		{
			SV_Vote_SanitizeTitle (sv_vote_scan_all[sv_vote_scan_all_count].title);
			sv_vote_scan_all_count++;
		}

		processed++;
		if (processed >= 256 || (Sys_Milliseconds () - t0) >= 6)
			break;
	}

	if (sv_vote_scan_pos >= sv_vote_scan_num - 1 || sv_vote_scan_all_count >= KP_VOTE_MAX_MAPS)
		SV_Vote_FinalizeAutoScan ();
}

static const kp_vote_map_t *SV_Vote_FindAllowedMap (const char *bsp)
{
	static kp_vote_map_t direct_map;
	int dm = Cvar_IntValue ("deathmatch");
	int tp = Cvar_IntValue ("teamplay");
	const char *gdir = FS_Gamedir ();
	const char *ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	int i;

	if (!SV_Vote_MapNameSafe (bsp))
		return NULL;
	if (KP_Vote_IsKpq2Map (bsp) && !KP_Vote_IsKpq2Gamedir (gdir))
		return NULL;

	if (SV_Vote_CacheMatches (dm, tp, gdir, ml_cvar))
	{
		if (sv_vote_maps)
		{
			for (i = 0; i < sv_vote_map_count; i++)
			{
				if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
					return &sv_vote_maps[i];
			}
		}
		return NULL;
	}

	sv_vote_cache_valid = false;
	sv_vote_cache_explicit_hash = 0u;
	sv_vote_map_count = 0;
	{
		unsigned int explicit_hash = 0u;
		if (SV_Vote_TryLoadExplicitLists (dm, ml_cvar, &explicit_hash))
		{
			SV_Vote_AbortScan ();
			if (sv_vote_map_count > 1)
				qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);
			SV_Vote_SaveDiskCache ();
			SV_Vote_RefreshMapListHash ();
			sv_vote_cache_dm = dm;
			sv_vote_cache_tp = tp;
			VoteStrCpy (sv_vote_cache_gamedir, gdir, sizeof(sv_vote_cache_gamedir));
			VoteStrCpy (sv_vote_cache_maplist, ml_cvar, sizeof(sv_vote_cache_maplist));
			sv_vote_cache_explicit_hash = explicit_hash;
			sv_vote_cache_valid = true;
			for (i = 0; i < sv_vote_map_count; i++)
			{
				if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
					return &sv_vote_maps[i];
			}
			return NULL;
		}
	}

	memset (&direct_map, 0, sizeof(direct_map));
	VoteStrCpy (direct_map.bsp, bsp, sizeof(direct_map.bsp));
	if (!SV_Vote_ReadBspMetaCached (bsp, direct_map.title, sizeof(direct_map.title), &direct_map.flags, &direct_map.mtime))
		return NULL;
	SV_Vote_SaveDiskCache ();
	SV_Vote_SanitizeTitle (direct_map.title);
	if (!SV_Vote_MapMatchesMode (&direct_map, dm, tp, gdir))
		return NULL;
	return &direct_map;
}

static qboolean SV_Vote_MapNeedsVmp (const kp_vote_map_t *m, qboolean use_cat, int *out_total_plays, qboolean *out_send_mtime)
{
	kp_vote_catalog_info_t cat;
	int cat_found = 0;
	int base_plays;
	int live_plays;
	int total_plays;

	if (!m || !m->bsp[0])
		return false;

	if (use_cat)
		cat_found = KP_Vote_LookupCatalog (m->bsp, &cat);
	base_plays = cat_found ? cat.base_plays : KP_Vote_BaselineMapPlays (m->bsp);
	live_plays = SV_Vote_GetLiveMapPlays (m->bsp);
	total_plays = base_plays + live_plays;

	if (use_cat && cat_found && live_plays == 0 && m->mtime == cat.base_mtime)
		return false; /* Client already filled exact baseline plays and mtime from baked catalog */
	if ((!use_cat || !cat_found) && total_plays <= 0 && m->mtime == 0u)
		return false;

	if (out_total_plays)
		*out_total_plays = total_plays;
	if (out_send_mtime)
		*out_send_mtime = (m->mtime > 0u || (use_cat && cat_found && cat.base_mtime > 0u)) ? true : false;
	return true;
}

static void SV_Vote_PumpMapList (client_t *cl)
{
	int			batches = 0;
	qboolean	use_cat;

	if (!cl || !cl->has_vote_proto || cl->state < cs_spawned || cl->vote_map_cursor < 0)
		return;
	if (sv_allow_vote && sv_allow_vote->intvalue == 0)
	{
		cl->vote_map_cursor = -1;
		return;
	}
	if (cl->lastframe <= 0 || cl->netchan.reliable_length > 0 || cl->netchan.message.cursize >= 256)
		return;

	SV_Vote_StartMapCache ();
	if (sv_vote_scan_active || !sv_vote_cache_valid)
		return;
	if (sv_vote_map_count > 0 && !sv_vote_maps)
	{
		cl->vote_map_cursor = -1;
		return;
	}
	SV_Vote_LoadMapPlays ();
	if (sv_vote_map_hash == 0u && sv_vote_map_count > 0)
		SV_Vote_RefreshMapListHash ();

	use_cat = cl->has_vote_mapcat;

	if (cl->vote_map_cursor == 0)
	{
		if (use_cat && cl->vote_map_req_hash != 0u && cl->vote_map_req_hash == sv_vote_map_hash)
		{
			SV_Vote_Stuff (cl, va ("\x7fp vmlh %08x\n", sv_vote_map_hash));
			cl->vote_map_cursor = -1;
			cl->vote_map_req_hash = 0u;
			return;
		}
		SV_Vote_Stuff (cl, va ("\x7fp vml0 %08x\n", sv_vote_map_hash));
	}

	while (cl->vote_map_cursor < sv_vote_map_count && batches < 1)
	{
		char	batch[512];
		int		len;
		int		sent = 0;

		Com_sprintf (batch, sizeof(batch), "\x7fp vmlb ");
		len = (int)strlen (batch);
		while (cl->vote_map_cursor < sv_vote_map_count && sent < 32)
		{
			const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor];
			char item[KP_VOTE_BSP_LEN + KP_VOTE_TITLE_LEN + 4];
			int ilen;
			kp_vote_catalog_info_t cat;

			if (use_cat && KP_Vote_LookupCatalog (m->bsp, &cat) && strcmp (m->title, cat.title) == 0)
				Com_sprintf (item, sizeof(item), "%s%s", sent ? "|" : "", m->bsp);
			else
				Com_sprintf (item, sizeof(item), "%s%s\t%s", sent ? "|" : "", m->bsp, m->title);
			ilen = (int)strlen (item);

			if (len + ilen + 2 >= (int)sizeof(batch))
				break;
			memcpy (batch + len, item, (size_t)ilen);
			len += ilen;
			batch[len] = 0;
			cl->vote_map_cursor++;
			sent++;
		}

		if (sent > 0)
		{
			batch[len++] = '\n';
			batch[len] = 0;
			SV_Vote_Stuff (cl, batch);
			batches++;
		}
		else
			break;
	}

	/* Skip any Phase-2 entries already covered by the baked catalog (allows immediate vml1 on final vmlb tick). */
	while (cl->vote_map_cursor >= sv_vote_map_count && cl->vote_map_cursor < sv_vote_map_count * 2)
	{
		const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor - sv_vote_map_count];
		if (SV_Vote_MapNeedsVmp (m, use_cat, NULL, NULL))
			break;
		cl->vote_map_cursor++;
	}

	/* Phase 2: stream map play counts (demo baseline + live) and BSP timestamps
	   ("\x7fp vmp bsp=plays[,mtime]|...") for Popular and Date sorts (delta-compressed for vmapcat clients). */
	while (cl->vote_map_cursor >= sv_vote_map_count
		&& cl->vote_map_cursor < sv_vote_map_count * 2
		&& batches < 1)
	{
		char	batch[512];
		int		len;
		int		sent = 0;

		Com_sprintf (batch, sizeof(batch), "\x7fp vmp ");
		len = (int)strlen (batch);
		while (cl->vote_map_cursor < sv_vote_map_count * 2 && sent < 32)
		{
			const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor - sv_vote_map_count];
			int total_plays = 0;
			qboolean send_mtime = false;
			char item[KP_VOTE_BSP_LEN + 32];
			int ilen;

			if (!SV_Vote_MapNeedsVmp (m, use_cat, &total_plays, &send_mtime))
			{
				cl->vote_map_cursor++;
				continue;
			}
			if (send_mtime)
				Com_sprintf (item, sizeof(item), "%s%s=%d,%u", sent ? "|" : "", m->bsp, total_plays, m->mtime);
			else
				Com_sprintf (item, sizeof(item), "%s%s=%d", sent ? "|" : "", m->bsp, total_plays);
			ilen = (int)strlen (item);

			if (len + ilen + 2 >= (int)sizeof(batch))
				break;
			memcpy (batch + len, item, (size_t)ilen);
			len += ilen;
			batch[len] = 0;
			cl->vote_map_cursor++;
			sent++;
		}

		if (sent > 0)
		{
			batch[len++] = '\n';
			batch[len] = 0;
			SV_Vote_Stuff (cl, batch);
			batches++;
		}
		else
			break;
	}

	while (cl->vote_map_cursor >= sv_vote_map_count && cl->vote_map_cursor < sv_vote_map_count * 2)
	{
		const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor - sv_vote_map_count];
		if (SV_Vote_MapNeedsVmp (m, use_cat, NULL, NULL))
			break;
		cl->vote_map_cursor++;
	}

	if (cl->vote_map_cursor >= sv_vote_map_count * 2)
	{
		SV_Vote_Stuff (cl, "\x7fp vml1\n");
		cl->vote_map_cursor = -1;
		cl->vote_map_req_hash = 0u;
	}
}

static void SV_Vote_BroadcastState (int status_override, const kp_vote_tally_t *tally)
{
	int i, max_ci;
	int msec_left = 0;
	int status = status_override;

	if (!svs.clients || !maxclients || !tally)
		return;

	if (status == KP_VSTAT_ACTIVE)
	{
		msec_left = sv_vote.duration_ms - (svs.realtime - sv_vote.start_ms);
		if (msec_left < 0)
			msec_left = 0;
	}
	else if (status == KP_VSTAT_PASSED && sv_vote.kind == KP_VKIND_SERVER)
	{
		msec_left = KP_VOTE_MOVE_DELAY_MS;
	}

	max_ci = maxclients->intvalue;
	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		int my_choice;
		int total_ms = (status == KP_VSTAT_PASSED && sv_vote.kind == KP_VKIND_SERVER)
			? KP_VOTE_MOVE_DELAY_MS
			: sv_vote.duration_ms;

		if (!cl->has_vote_proto || cl->state < cs_connected)
			continue;

		my_choice = (i < KP_VOTE_MAX_VOTERS) ? sv_vote.choices[i] : KP_VOTE_NONE;
		SV_Vote_Stuff (cl, va ("\x7fp vst %d %d %d %d %d %d %d %d %d %d %s\n",
			status,
			tally->yes_count,
			tally->no_count,
			tally->abstain_count,
			tally->needed,
			tally->score,
			tally->unvoted_count,
			msec_left,
			total_ms,
			my_choice,
			sv_vote.desc));
	}
}

static void SV_Vote_MoveAllClients (const char *addr)
{
	int i, max_ci;
	char stuff[128];

	if (!svs.clients || !maxclients || !KP_Vote_ServerAddrSafe (addr))
		return;

	Com_sprintf (stuff, sizeof(stuff), "connect %s\n", addr);
	max_ci = maxclients->intvalue;
	for (i = max_ci - 1; i >= 0; i--)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (stuff);
		SV_AddMessage (cl, true);
	}
}

static qboolean SV_Vote_IsAllowedLatchedCvar (const char *name)
{
	if (!name || !name[0])
		return false;
	return (Q_stricmp (name, "dm_realmode") == 0
		|| Q_stricmp (name, "teamplay") == 0) ? true : false;
}

static void SV_Vote_ExecuteAction (void)
{
	char cmd[256];

	switch (sv_vote.kind)
	{
	case KP_VKIND_MAP:
		if (SV_Vote_MapNameSafe (sv_vote.arg))
		{
			if (Cvar_IntValue ("deathmatch") != 0)
				Com_sprintf (cmd, sizeof(cmd), "gamemap \"%s\"\n", sv_vote.arg);
			else
				Com_sprintf (cmd, sizeof(cmd), "map \"%s\"\n", sv_vote.arg);
			Cbuf_AddText (cmd);
		}
		break;

	case KP_VKIND_KICK:
		if (svs.clients && maxclients && sv_vote.kick_slot >= 0 && sv_vote.kick_slot < maxclients->intvalue)
		{
			client_t *target = &svs.clients[sv_vote.kick_slot];
			if (target->state >= cs_connected)
			{
				SV_BroadcastPrintf (PRINT_HIGH, "%s was kicked by vote.\n", target->name);
				SV_DropClient (target, true);
			}
		}
		break;

	case KP_VKIND_RESTART:
		if (sv.name[0])
		{
			if (Cvar_IntValue ("deathmatch") != 0)
				Com_sprintf (cmd, sizeof(cmd), "gamemap \"%s\"\n", sv.name);
			else
				Com_sprintf (cmd, sizeof(cmd), "map \"%s\"\n", sv.name);
			Cbuf_AddText (cmd);
		}
		break;

	case KP_VKIND_SERVER:
		if (KP_Vote_ServerAddrSafe (sv_vote.arg))
		{
			sv_vote.pending_move = true;
			sv_vote.pending_move_ms = svs.realtime + KP_VOTE_MOVE_DELAY_MS;
			VoteStrCpy (sv_vote.pending_move_addr, sv_vote.arg, sizeof(sv_vote.pending_move_addr));
			VoteStrCpy (sv_vote.pending_move_desc, sv_vote.desc, sizeof(sv_vote.pending_move_desc));
			SV_BroadcastPrintf (PRINT_HIGH, "Moving all players to %s in %d seconds...\n",
				sv_vote.pending_move_addr, (KP_VOTE_MOVE_DELAY_MS + 999) / 1000);
		}
		break;

	case KP_VKIND_CVAR:
		if (KP_Vote_IsSafeServerCvar (sv_vote.arg, sv_vote.arg2))
		{
			cvar_t *cv = Cvar_FindVar (sv_vote.arg);
			qboolean allow_latch = SV_Vote_IsAllowedLatchedCvar (sv_vote.arg);
			if (cv && ((cv->flags & CVAR_NOSET) || ((cv->flags & CVAR_LATCH) && !allow_latch)))
				break;
			SV_Vote_EnsureDefaultsCaptured ();
			SV_Vote_RecordPreVoteDefault (sv_vote.arg);
			if (Q_stricmp (sv_vote.arg, "sv_reload_cancel") == 0)
				SV_Vote_RecordPreVoteDefault ("g_weapon_cancel");
			else if (Q_stricmp (sv_vote.arg, "g_weapon_cancel") == 0)
				SV_Vote_RecordPreVoteDefault ("sv_reload_cancel");
			Cvar_Set (sv_vote.arg, sv_vote.arg2);
			if (Q_stricmp (sv_vote.arg, "sv_reload_cancel") == 0)
				Cvar_Set ("g_weapon_cancel", sv_vote.arg2);
			else if (Q_stricmp (sv_vote.arg, "g_weapon_cancel") == 0)
				Cvar_Set ("sv_reload_cancel", sv_vote.arg2);
			if (Q_stricmp (sv_vote.arg, "sv_auto_balance") == 0)
			{
				int abm = atoi (sv_vote.arg2);
				const char *mname = (abm <= 0) ? "OFF" : ((abm >= 2) ? "PER ROUND" : "PER MAP");
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Auto-Balance Teams = %s (sv_auto_balance %s)\n",
					mname, sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_pointblank_2x") == 0)
			{
				int pbm = KP_Vote_PointBlankModeFromInt (atoi (sv_vote.arg2));
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: 2x Point Blank Damage = %s (crash_pointblank_2x %s)\n",
					KP_Vote_PointBlankModeLabel (pbm), sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_melee_50") == 0)
			{
				int on = (atoi (sv_vote.arg2) != 0);
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Increased Melee Damage = %s (crash_melee_50 %s)\n",
					on ? "ON" : "OFF", sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_backstab") == 0)
			{
				int on = (atoi (sv_vote.arg2) != 0);
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Backstab = %s (crash_backstab %s)\n",
					on ? "ON" : "OFF", sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_weap_order") == 0)
			{
				int on = (atoi (sv_vote.arg2) != 0);
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Key Weapon Order = %s (crash_weap_order %s)\n",
					on ? "ON" : "OFF", sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_round_hold") == 0)
			{
				int on = (atoi (sv_vote.arg2) != 0);
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Pre-Round Hold 3s = %s (crash_round_hold %s)\n",
					on ? "ON" : "OFF", sv_vote.arg2);
			}
			else
			{
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: %s = %s%s\n",
					sv_vote.arg, sv_vote.arg2, (cv && (cv->flags & CVAR_LATCH)) ? " (takes effect next map)" : "");
			}
		}
		break;
	}
}

static void SV_Vote_BuildVoters (kp_vote_voter_t *voters, int max_ci)
{
	int i;

	memset (voters, 0, sizeof(voters[0]) * (size_t)max_ci);
	if (!svs.clients)
		return;

	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state >= cs_connected && !SV_Vote_IsBotClient (cl))
		{
			voters[i].connected = 1;
			voters[i].is_spec = SV_Vote_IsSpectator (cl);
			voters[i].choice = sv_vote.choices[i];
		}
	}
}

static void SV_Vote_Evaluate (void)
{
	kp_vote_voter_t	voters[KP_VOTE_MAX_VOTERS];
	kp_vote_tally_t	tally;
	int max_ci;

	if (!sv_vote.active || !svs.clients || !maxclients)
		return;

	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	SV_Vote_BuildVoters (voters, max_ci);
	KP_Vote_ComputeTally (voters, max_ci, &tally);

	sv_vote.last_active_players = tally.active_players;
	sv_vote.last_spec_players = tally.spec_players;

	if (tally.status == KP_VSTAT_PASSED)
	{
		SV_BroadcastPrintf (PRINT_HIGH, "Vote PASSED (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_PASSED, &tally);
		sv_vote.active = false;
		SV_Vote_TextMenuOnVoteEnded ();
		SV_Vote_ExecuteAction ();
		return;
	}

	if (tally.status == KP_VSTAT_FAILED)
	{
		SV_BroadcastPrintf (PRINT_HIGH, "Vote FAILED (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_FAILED, &tally);
		sv_vote.active = false;
		SV_Vote_TextMenuOnVoteEnded ();
		return;
	}

	SV_Vote_BroadcastState (KP_VSTAT_ACTIVE, &tally);
}

static void SV_Vote_BroadcastCall (const client_t *caller)
{
	int i, max_ci;

	if (!caller || !svs.clients || !maxclients)
		return;

	Com_Printf ("%s called a vote: %s\n", LOG_SERVER, caller->name, sv_vote.desc);

	max_ci = maxclients->intvalue;
	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		if (cl->has_vote_proto)
			SV_ClientPrintf (cl, PRINT_HIGH, "%s called a vote: %s (F1 Yes / F2 No / F3 Abstain)\n",
				caller->name, sv_vote.desc);
		else
			SV_ClientPrintf (cl, PRINT_HIGH, "%s called a vote: %s (console: yes / no / abstain)\n",
				caller->name, sv_vote.desc);
	}

	SV_Vote_TextMenuOnVoteStarted ();
}

static int SV_Vote_ResolveKickTarget (const char *arg)
{
	int i, max_ci;
	int all_digits = 1;
	int sub_match = -1;
	int sub_count = 0;
	const char *p;

	if (!arg || !arg[0] || !svs.clients || !maxclients)
		return -1;

	max_ci = maxclients->intvalue;
	for (p = arg; *p; p++)
	{
		if (*p < '0' || *p > '9')
		{
			all_digits = 0;
			break;
		}
	}
	if (all_digits)
	{
		int slot = atoi (arg);
		if (slot >= 0 && slot < max_ci && svs.clients[slot].state >= cs_connected)
			return slot;
		return -1;
	}

	for (i = 0; i < max_ci; i++)
	{
		if (svs.clients[i].state >= cs_connected && Q_stricmp (svs.clients[i].name, arg) == 0)
			return i;
	}

	{
		size_t alen = strlen (arg);
		for (i = 0; i < max_ci; i++)
		{
			const char *n;
			if (svs.clients[i].state < cs_connected)
				continue;
			for (n = svs.clients[i].name; *n; n++)
			{
				size_t k = 0;
				while (k < alen && n[k] && tolower ((unsigned char)n[k]) == tolower ((unsigned char)arg[k]))
					k++;
				if (k == alen)
				{
					sub_match = i;
					sub_count++;
					break;
				}
			}
		}
	}
	return (sub_count == 1) ? sub_match : -1;
}

static void SV_Vote_JoinArgs (int start_arg, char *out, size_t out_size)
{
	int a;

	if (!out || out_size == 0)
		return;
	out[0] = 0;
	for (a = start_arg; a < Cmd_Argc (); a++)
	{
		const char *tok = Cmd_Argv (a);
		size_t cur = strlen (out);
		size_t tlen = strlen (tok);
		if (cur > 0 && cur + 2 < out_size)
		{
			out[cur++] = ' ';
			out[cur] = 0;
		}
		if (cur + tlen + 1 >= out_size)
			break;
		memcpy (out + cur, tok, tlen + 1);
	}
}

static void SV_Vote_Call (client_t *caller, int kind, const char *arg, const char *label)
{
	int caller_slot;
	int dur_sec;

	if (!caller || !svs.clients || !maxclients)
		return;

	if (!sv_allow_vote || !sv_allow_vote->intvalue)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "Voting is disabled on this server.\n");
		return;
	}

	if (sv_vote.pending_move)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "A server move is already in progress.\n");
		return;
	}

	if (sv_vote.active)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "A vote is already in progress.\n");
		return;
	}

	caller_slot = (int)(caller - svs.clients);
	if (caller_slot < 0 || caller_slot >= KP_VOTE_MAX_VOTERS)
		return;

	memset (&sv_vote, 0, sizeof(sv_vote));
	sv_vote.kind = kind;
	sv_vote.caller_slot = caller_slot;
	sv_vote.kick_slot = -1;

	if (kind == KP_VKIND_MAP)
	{
		const kp_vote_map_t *m = SV_Vote_FindAllowedMap (arg);
		if (!m)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Map '%s' is not allowed in this gamemode.\n", arg ? arg : "");
			return;
		}
		VoteStrCpy (sv_vote.arg, m->bsp, sizeof(sv_vote.arg));
		if (m->title[0])
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Change map: %s (%s)", m->bsp, m->title);
		else
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Change map: %s", m->bsp);
	}
	else if (kind == KP_VKIND_KICK)
	{
		int slot = SV_Vote_ResolveKickTarget (arg);
		int max_ci = maxclients->intvalue;
		client_t *target;

		if (slot < 0 || slot >= max_ci || svs.clients[slot].state < cs_connected)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Invalid player to kick.\n");
			return;
		}
		target = &svs.clients[slot];
		sv_vote.kick_slot = slot;
		VoteStrCpy (sv_vote.arg, target->name, sizeof(sv_vote.arg));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Kick player: %s", target->name);
	}
	else if (kind == KP_VKIND_RESTART)
	{
		VoteStrCpy (sv_vote.arg, sv.name, sizeof(sv_vote.arg));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Restart map: %s", sv.name[0] ? sv.name : "current");
	}
	else if (kind == KP_VKIND_SERVER)
	{
		netadr_t adr;
		char clean_label[KP_VOTE_SERVER_NAME_LEN];

		if (!sv_allow_vote_server || !sv_allow_vote_server->intvalue)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server-move voting is disabled on this server.\n");
			return;
		}
		if (!KP_Vote_ServerAddrSafe (arg) || !NET_StringToAdr (arg, &adr)
			|| adr.type == NA_BROADCAST)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Invalid server address '%s'.\n", arg ? arg : "");
			return;
		}

		VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
		KP_Vote_SanitizeText (label, clean_label, sizeof(clean_label));
		if (clean_label[0] && Q_stricmp (clean_label, arg) != 0)
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Move server: %s (%s)", clean_label, arg);
		else
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Move server: %s", arg);
	}
	else if (kind == KP_VKIND_CVAR)
	{
		cvar_t *cv;
		const char *val_use = label;
		if (!KP_Vote_IsSafeServerCvar (arg, label))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server setting '%s' cannot be changed by vote.\n", arg ? arg : "");
			return;
		}
		if (Q_stricmp (arg, "sv_antilag") == 0
			&& KP_Vote_IsCrashGamedir (FS_Gamedir ()))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Use 'antilag' instead of 'sv_antilag' in Crash mode.\n");
			return;
		}
		cv = Cvar_FindVar (arg);
		if (cv && ((cv->flags & CVAR_NOSET) || ((cv->flags & CVAR_LATCH) && !SV_Vote_IsAllowedLatchedCvar (arg))))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server setting '%s' is locked on this server.\n", arg);
			return;
		}
		if (Q_stricmp (arg, "sv_auto_balance") == 0)
		{
			int mode = KP_Vote_ParseAutoBalValue (label);
			if (mode < 0)
			{
				SV_ClientPrintf (caller, PRINT_HIGH, "Invalid sv_auto_balance mode '%s' (use 0=Off, 1=Per Map, 2=Per Round).\n", label);
				return;
			}
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, KP_Vote_AutoBalModeArg (mode), sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Auto-Balance Teams: %s",
				(mode == 0) ? "OFF" : ((mode == 1) ? "PER MAP" : "PER ROUND"));
		}
		else if (Q_stricmp (arg, "crash_pointblank_2x") == 0)
		{
			int mode = KP_Vote_ParsePointBlankValue (label);
			if (mode < 0)
			{
				SV_ClientPrintf (caller, PRINT_HIGH, "Invalid crash_pointblank_2x mode '%s' (use 0=Off, 1=Shotgun, 2=All).\n", label);
				return;
			}
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, KP_Vote_PointBlankModeArg (mode), sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "2x Point Blank Damage: %s",
				KP_Vote_PointBlankModeLabel (mode));
		}
		else if (Q_stricmp (arg, "crash_melee_50") == 0 || Q_stricmp (arg, "crash_backstab") == 0
			|| Q_stricmp (arg, "crash_weap_order") == 0 || Q_stricmp (arg, "crash_round_hold") == 0)
		{
			const char *title = "Backstab";
			int on = -1;
			if (Q_stricmp (label, "0") == 0 || Q_stricmp (label, "off") == 0)
				on = 0;
			else if (Q_stricmp (label, "1") == 0 || Q_stricmp (label, "on") == 0)
				on = 1;
			if (on < 0)
			{
				SV_ClientPrintf (caller, PRINT_HIGH, "Invalid %s value '%s' (use 0=Off, 1=On).\n", arg, label);
				return;
			}
			if (Q_stricmp (arg, "crash_melee_50") == 0)
				title = "Increased Melee Damage";
			else if (Q_stricmp (arg, "crash_weap_order") == 0)
				title = "Key Weapon Order";
			else if (Q_stricmp (arg, "crash_round_hold") == 0)
				title = "Pre-Round Hold 3s";
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, on ? "1" : "0", sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "%s: %s", title, on ? "ON" : "OFF");
		}
		else
		{
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, val_use, sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Set %s = %s", sv_vote.arg, sv_vote.arg2);
		}
	}
	else
	{
		return;
	}

	dur_sec = sv_vote_duration ? sv_vote_duration->intvalue : 30;
	if (dur_sec < 10)
		dur_sec = 10;
	else if (dur_sec > 120)
		dur_sec = 120;

	sv_vote.active = true;
	sv_vote.start_ms = svs.realtime;
	sv_vote.duration_ms = dur_sec * 1000;
	sv_vote.choices[caller_slot] = KP_VOTE_YES;
	if (!SV_Vote_IsBotClient (caller))
		sv_vote_had_humans = true;

	SV_Vote_BroadcastCall (caller);
	SV_Vote_Evaluate ();
}

static void SV_Vote_Cast (client_t *voter, int choice)
{
	int slot;

	if (!voter || !svs.clients)
		return;
	if (!sv_vote.active)
	{
		SV_ClientPrintf (voter, PRINT_HIGH, "No vote is currently active.\n");
		return;
	}
	if (choice != KP_VOTE_YES && choice != KP_VOTE_NO && choice != KP_VOTE_ABSTAIN)
		return;

	slot = (int)(voter - svs.clients);
	if (slot < 0 || slot >= KP_VOTE_MAX_VOTERS)
		return;
	if (sv_vote.choices[slot] != KP_VOTE_NONE)
	{
		SV_ClientPrintf (voter, PRINT_HIGH, "You have already voted.\n");
		return;
	}

	sv_vote.choices[slot] = choice;
	SV_Vote_Evaluate ();
}

/* =========================================================================
 * Non-KPX Weapon-Key Paginated Text Vote Menu & `votecommands` / `votecmds`
 *
 * Works on 100% stock Kingpin 1.21 and MH Community Patch clients with zero
 * custom binds:
 *   - Keys 1-8 map natively to Kingpin & Crash "use <weapon>" binds
 *     (stock Kingpin binds 1-8; 9 and 0 are unbound in stock default.cfg).
 *   - Also accepts typed 1-8 / 0 / slot0-slot9 / vote_menu_pick <n> /
 *     putaway / inven / weapprev / weapnext / invprev / invnext while open.
 *   - Displays via svc_centerprint (kept <= 38 chars/line and <= 12 lines
 *     for stock 1.21 40-char centerprint compatibility) with 1.8s refresh
 *     and 30s inactivity timeout, plus matching console output on actions.
 * ========================================================================= */

#define SV_VOTE_TMENU_ITEMS_PER_PAGE	5
#define SV_VOTE_TMENU_REFRESH_MS		1800
#define SV_VOTE_TMENU_TIMEOUT_MS		30000
#define SV_VOTE_TMENU_SWALLOW_MS		250
#define SV_VOTE_MAX_CFG_SERVERS			64
#define SV_VOTE_MAX_SETTINGS			128

#define SV_VMODE_DM			1
#define SV_VMODE_BM			2
#define SV_VMODE_CRASH		4
#define SV_VMODE_TDM		8
#define SV_VMODE_NONCRASH	(SV_VMODE_DM | SV_VMODE_BM | SV_VMODE_TDM)
#define SV_VMODE_TEAM		(SV_VMODE_BM | SV_VMODE_CRASH | SV_VMODE_TDM)
#define SV_VMODE_TEAM_NC	(SV_VMODE_BM | SV_VMODE_TDM)
#define SV_VMODE_ALL		(SV_VMODE_DM | SV_VMODE_BM | SV_VMODE_CRASH | SV_VMODE_TDM)

typedef enum
{
	SV_VSET_NUMERIC = 0,
	SV_VSET_TOGGLE  = 1,
	SV_VSET_CHOICES = 2
} sv_vote_setting_kind_t;

#define SV_VOTE_OPT_MAX_CHOICES 7

typedef struct
{
	const char				*cvar;
	const char				*label;
	sv_vote_setting_kind_t	kind;
	const char				*fallback;
	const char				*unit;
	int						allow_zero;
	int						choice_count;
	const char				*choice_labels[SV_VOTE_OPT_MAX_CHOICES];
	const char				*choice_vals[SV_VOTE_OPT_MAX_CHOICES];
	int						mode_mask;
} sv_vote_setting_t;

/* Mirrors cl_vote.c s_vote_settings[] so non-KPX text menu & KPX F4 menu stay 100% synced */
static const sv_vote_setting_t s_sv_vote_settings[] = {
	/* Match limits, game mode & physics (deathmatch intentionally omitted) */
	{ "map_timelimit",         "Map Time Limit",    SV_VSET_NUMERIC, "30",  "m", 1, 5, { "Unlimited (0)", "15 min", "20 min", "30 min", "45 min" },                    { "0", "15", "20", "30", "45" },               SV_VMODE_CRASH },
	{ "timelimit",             "Round Time Limit",  SV_VSET_NUMERIC, "4",   "m", 1, 5, { "Unlimited (0)", "2 min", "3 min", "4 min", "5 min" },                       { "0", "2", "3", "4", "5" },                   SV_VMODE_CRASH },
	{ "timelimit",             "Time Limit",        SV_VSET_NUMERIC, "20",  "m", 1, 7, { "Unlimited (0)", "5 min", "7 min", "10 min", "15 min", "20 min", "30 min" }, { "0", "5", "7", "10", "15", "20", "30" },     SV_VMODE_NONCRASH },
	{ "cashlimit",             "Cash Limit",        SV_VSET_NUMERIC, "0",   "$", 1, 6, { "Unlimited (0)", "$1000", "$2000", "$3000", "$4000", "$5000" },              { "0", "1000", "2000", "3000", "4000", "5000" }, SV_VMODE_NONCRASH },
	{ "fraglimit",             "Frag Limit",        SV_VSET_NUMERIC, "0",   "",  1, 5, { "Unlimited (0)", "25 Frags", "50 Frags", "75 Frags", "100 Frags" },          { "0", "25", "50", "75", "100" },              SV_VMODE_NONCRASH },
	{ "teamplay",              "Game Mode",         SV_VSET_CHOICES, "0",   "",  1, 3, { "Deathmatch (0)", "Bagman (1)", "Team DM (4)", NULL, NULL },                { "0", "1", "4", NULL, NULL },                 SV_VMODE_NONCRASH },
	{ "dmflags",               "DM Flags",          SV_VSET_NUMERIC, "788", "",  1, 5, { "KPX DM (788)", "NoFall+Stay (28)", "Inf Ammo (8980)", "Stock (16)", "Classic (0)" }, { "788", "28", "8980", "16", "0" }, SV_VMODE_NONCRASH },
	{ "sv_gravity",            "Gravity",           SV_VSET_NUMERIC, "800", "",  0, 5, { "200 (Low)", "400", "600", "800 (Default)", "1000" },                        { "200", "400", "600", "800", "1000" },        SV_VMODE_ALL },
	/* Core team & movement options */
	{ "sv_auto_balance",       "Auto-Balance",      SV_VSET_CHOICES, "1",   "",  1, 3, { "Off", "Per Map", "Per Round", NULL, NULL },                 { "0", "1", "2", NULL, NULL },         SV_VMODE_TEAM },
	{ "sv_reload_cancel",      "Reload Cancel",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	/* Crash-specific gameplay options */
	{ "crash_sniper_hs",       "Sniper 1-Shot HS",  SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_kick",            "Player Kicks",      SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_radar_teammates", "Team Radar Blips",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_team_outline",    "Teammate Outlines", SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "jb_crash_bot_vip",      "Bots Can Be VIP",   SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "jb_crash_bot_bomb",     "Bots Carry Bomb",   SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_pointblank_2x",   "2x Point Blank",    SV_VSET_CHOICES, "1",   "",  1, 3, { "Off", "Shotgun", "All", NULL, NULL },                       { "0", "1", "2", NULL, NULL },         SV_VMODE_CRASH },
	{ "crash_melee_50",        "50 Melee Damage",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_backstab",        "Backstab",          SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_quick_nade",      "Quick Grenade",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_fast_equip",      "Fast Weapon Equip", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_nade_sync",       "Grenade Arm Sync",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_easy_bomb",       "Easy Bomb Plant",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_bomb_retract",    "Retract Bomb Bars", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_fix_corpses",     "Corpse Reset Fix",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_extra_models",    "Extra Models",      SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_weap_order",      "Key Weapon Order",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	{ "crash_round_hold",      "Pre-Round Hold 3s", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_CRASH },
	/* Bagman & shared team options */
	{ "bm_cash_transfer",      "Cash Transfer",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_BM },
	{ "bm_cash_models",        "Cash Bag Models",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_BM },
	{ "bm_team_grenades",      "Team Grenades",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_TEAM_NC },
	{ "bm_cash_particles",     "Cash Bill Trails",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_BM },
	{ "bm_bag_return_near",    "Safe-Zone Return",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_BM },
	{ "bm_bag_return_auto",    "Instant Bag Ret",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_BM },
	{ "bm_team_softcoll",      "Soft Team Collide", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_TEAM },
	{ "sv_team_outline",       "Teammate Outlines", SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_TEAM_NC },
	/* Shared movement, door, and combat options */
	{ "sv_easy_ladders",       "Easy Ladders",      SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_stealth_doors",      "Slow Stealth Door", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_pull_doors",         "Pull-Open Doors",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_no_weapon_rng",      "No Weapon RNG",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_melee_balance",      "Balanced Melee",    SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_melee_cone",         "Cone Melee Hits",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_flame_hit",          "Better Flamethrow", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_activate_range",     "Short Activate",    SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_item_timers",        "Item Timers",       SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_respawn_time",       "Respawn Delay",     SV_VSET_NUMERIC, "1",   "s", 1, 5, { "Instant (0s)", "1s (Default)", "2s", "3s", "5s" },          { "0", "1", "2", "3", "5" },           SV_VMODE_NONCRASH },
	{ "sv_respawn_armor",      "Armor Respawn",     SV_VSET_CHOICES, "-1",  "",  0, 4, { "Stock (45s)", "15s", "30s", "60s", NULL },                      { "-1", "15", "30", "60", NULL },      SV_VMODE_NONCRASH },
	{ "sv_respawn_health",     "Health Respawn",    SV_VSET_CHOICES, "-1",  "",  0, 4, { "Stock (30/20s)", "15s", "30s", "45s", NULL },                   { "-1", "15", "30", "45", NULL },      SV_VMODE_NONCRASH },
	{ "sv_respawn_mods",       "Mods Respawn",      SV_VSET_CHOICES, "-1",  "",  0, 4, { "Stock (30s)", "15s", "45s", "60s", NULL },                      { "-1", "15", "45", "60", NULL },      SV_VMODE_NONCRASH },
	{ "sv_respawn_weapons",    "Weapon Respawn",    SV_VSET_CHOICES, "-1",  "",  0, 4, { "Stock (30s)", "15s", "45s", "60s", NULL },                      { "-1", "15", "45", "60", NULL },      SV_VMODE_NONCRASH },
	{ "sv_respawn_ammo",       "Ammo Respawn",      SV_VSET_CHOICES, "-1",  "",  0, 4, { "Stock (30s)", "15s", "45s", "60s", NULL },                      { "-1", "15", "45", "60", NULL },      SV_VMODE_NONCRASH },
	{ "sv_respawn_powerups",   "Powerup Respawn",   SV_VSET_CHOICES, "-1",  "",  0, 4, { "Stock (60/180s)", "15s", "30s", "45s", NULL },                  { "-1", "15", "30", "45", NULL },      SV_VMODE_NONCRASH },
	{ "sv_killer_armor",       "Show Killer Armor", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_killer_health",      "Show Killer HP",    SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_fall_impact",        "Velocity Fall Dmg", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_magmod_drop_invuln", "Mag Drops Shield",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_persist_pistol_mods","Keep Pistol Mods",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_dm_spawn_fix",       "DM Spawn Fix",      SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	/* Mod, MonkeyMod, kpded2 & map-entity options */
	{ "antilag",               "Mod Anti-Lag",      SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_antilag",            "Server Anti-Lag",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "dm_realmode",           "Realmode/Rocket",   SV_VSET_CHOICES, "0",   "",  1, 3, { "Off", "Realmode", "Rocket", NULL, NULL },                   { "0", "1", "2", NULL, NULL },         SV_VMODE_NONCRASH },
	{ "props",                 "MonkeyMod Props",   SV_VSET_CHOICES, "2",   "",  1, 3, { "Off", "Basic", "All", NULL, NULL },                         { "0", "1", "2", NULL, NULL },         SV_VMODE_NONCRASH },
	{ "bonus",                 "Bonus Hits",        SV_VSET_NUMERIC, "0",   "",  1, 5, { "Off (0)", "5 Frags", "10 Frags", "15 Frags", "20 Frags" },   { "0", "5", "10", "15", "20" },        SV_VMODE_DM | SV_VMODE_TDM },
	{ "no_zoom",               "Disable FOV Zoom",  SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "anti_spawncamp",        "Anti-Spawncamp",    SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "dm_ragdoll_corpses",    "Ragdoll Corpses",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "dm_gore",               "Gore & Pain Skins", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "dm_props",              "Map Props",         SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "dm_lightramp",          "MP Lightramps",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "dm_cast_bum",           "MP Sitting Bums",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "dm_jumppad_lock",       "Locked Jump Pads",  SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "dm_modern_entities",    "Modern Entities",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "dm_cast",               "MP Full Cast/AI",   SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "sv_allow_dm_entities",  "SP Ents in DM",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "sv_dm_cutscenes",       "MP Cutscenes",      SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "g_props_model",         "Generic Props",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "g_entity_scale",        "Uncapped Scale",    SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "g_unrestricted_keys",   "Unrestricted Keys", SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "g_rat_no_damage",       "Harmless Rats",     SV_VSET_TOGGLE,  "1",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	/* Additional classic server & physics options (deathmatch intentionally omitted) */
	{ "sv_maxvelocity",        "Max Velocity",      SV_VSET_NUMERIC, "2000","",  0, 4, { "1000", "2000 (Default)", "3000", "4000", NULL },                           { "1000", "2000", "3000", "4000", NULL },      SV_VMODE_ALL },
	{ "sv_airaccelerate",      "Air Accelerate",    SV_VSET_NUMERIC, "0",   "",  1, 4, { "0 (Default)", "5", "10", "20", NULL },                                     { "0", "5", "10", "20", NULL },                SV_VMODE_ALL },
	{ "g_select_empty",        "Select Empty Wpn",  SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_ALL },
	{ "idle_client",           "Idle Kick Timer",   SV_VSET_NUMERIC, "120", "s", 1, 5, { "Off (0)", "60s", "120s", "240s", "300s" },                                 { "0", "60", "120", "240", "300" },            SV_VMODE_NONCRASH },
	{ "no_spec",               "Disable Specs",     SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH },
	{ "weapon_spawn_delay",    "Weap Spawn Dly",    SV_VSET_NUMERIC, "0",   "s", 1, 5, { "Off (0)", "5s", "10s", "15s", "30s" },                                     { "0", "5", "10", "15", "30" },                SV_VMODE_NONCRASH },
	{ "g_cashspawndelay",      "Cash Spawn Dly",    SV_VSET_NUMERIC, "5",   "s", 1, 5, { "Off (0)", "5s", "10s", "15s", "30s" },                                     { "0", "5", "10", "15", "30" },                SV_VMODE_NONCRASH },
	{ "sv_fast_respawn",       "Fast Respawn",      SV_VSET_TOGGLE,  "0",   "",  1, 0, { NULL }, { NULL }, SV_VMODE_NONCRASH }
};
#define NUM_SV_VOTE_SETTINGS ((int)(sizeof(s_sv_vote_settings) / sizeof(s_sv_vote_settings[0])))

typedef struct
{
	char	addr[KP_VOTE_ADDR_LEN];
	char	label[KP_VOTE_SERVER_NAME_LEN];
} sv_vote_cfg_server_t;

static sv_vote_cfg_server_t	sv_vote_cfg_servers[SV_VOTE_MAX_CFG_SERVERS];
static int					sv_vote_cfg_server_count = 0;
static char					sv_vote_cfg_servers_cache[256];
static qboolean				sv_vote_cfg_servers_valid = false;

typedef enum
{
	TVM_NONE = 0,
	TVM_ROOT,
	TVM_ACTIVE_VOTE,
	TVM_OPTIONS,
	TVM_OPT_CHOICE,
	TVM_BOTS,
	TVM_BOT_SKILL,
	TVM_KICK,
	TVM_SERVERS
} sv_tmenu_screen_t;

typedef enum
{
	TVM_ROOT_ACT_MAP = 1,
	TVM_ROOT_ACT_OPTIONS,
	TVM_ROOT_ACT_BOTS,
	TVM_ROOT_ACT_KICK,
	TVM_ROOT_ACT_RESTART,
	TVM_ROOT_ACT_SERVERS,
	TVM_ROOT_ACT_COMMANDS
} sv_tmenu_root_act_t;

typedef struct
{
	qboolean			open;
	sv_tmenu_screen_t	screen;
	int					page;
	int					opt_index;
	int					opt_return_page;
	int					open_ms;
	int					last_refresh_ms;
	int					swallow_until_ms;
} sv_vote_tmenu_t;

static sv_vote_tmenu_t	sv_vote_tmenus[KP_VOTE_MAX_VOTERS];

static int SV_Vote_ClientSlot (const client_t *cl)
{
	int slot;

	if (!cl || !svs.clients || !maxclients)
		return -1;
	slot = (int)(cl - svs.clients);
	if (slot < 0 || slot >= maxclients->intvalue || slot >= KP_VOTE_MAX_VOTERS)
		return -1;
	return slot;
}

static int SV_Vote_CurrentModeBit (void)
{
	int tp = Cvar_IntValue ("teamplay");

	if (KP_Vote_IsCrashGamedir (FS_Gamedir ()))
		return SV_VMODE_CRASH;
	if (tp == 1)
		return SV_VMODE_BM;
	if (tp != 0)
		return SV_VMODE_TDM;
	return SV_VMODE_DM;
}

static const char *SV_Vote_CurrentModeName (int mode_bit)
{
	if (mode_bit == SV_VMODE_CRASH)
		return "Crash";
	if (mode_bit == SV_VMODE_BM)
		return "Bagman";
	if (mode_bit == SV_VMODE_TDM)
		return "Team DM";
	return "Deathmatch";
}

static void SV_Vote_GetLiveSettingStr (const sv_vote_setting_t *s, char *out, size_t out_sz)
{
	cvar_t *cv;

	if (!out || out_sz == 0)
		return;
	out[0] = 0;
	if (!s)
		return;

	cv = Cvar_FindVar (s->cvar);
	if (cv && cv->string && cv->string[0])
	{
		VoteStrCpy (out, cv->string, out_sz);
		return;
	}
	if (Q_stricmp (s->cvar, "sv_reload_cancel") == 0)
	{
		cv = Cvar_FindVar ("g_weapon_cancel");
		if (cv && cv->string && cv->string[0])
		{
			VoteStrCpy (out, cv->string, out_sz);
			return;
		}
	}
	if (s->fallback)
		VoteStrCpy (out, s->fallback, out_sz);
}

static int SV_Vote_GetSettingChoiceIdx (const sv_vote_setting_t *s)
{
	char raw[32];
	int i, v;

	if (!s || s->choice_count <= 0)
		return 0;
	SV_Vote_GetLiveSettingStr (s, raw, sizeof(raw));
	if (Q_stricmp (s->cvar, "sv_auto_balance") == 0)
		return KP_Vote_AutoBalModeFromInt (atoi (raw));
	if (Q_stricmp (s->cvar, "crash_pointblank_2x") == 0)
	{
		int parsed = KP_Vote_ParsePointBlankValue (raw);
		return (parsed >= 0) ? parsed : KP_Vote_PointBlankModeFromInt (atoi (raw));
	}
	for (i = 0; i < s->choice_count; i++)
	{
		if (s->choice_vals[i] && Q_stricmp (raw, s->choice_vals[i]) == 0)
			return i;
	}
	v = atoi (raw);
	if (v < 0) v = 0;
	if (v >= s->choice_count) v = s->choice_count - 1;
	return v;
}

static void SV_Vote_FormatSettingValue (const sv_vote_setting_t *s, char *out, size_t out_sz)
{
	char raw[32];

	if (!out || out_sz == 0)
		return;
	out[0] = 0;
	if (!s)
		return;

	SV_Vote_GetLiveSettingStr (s, raw, sizeof(raw));
	if (s->kind == SV_VSET_TOGGLE)
	{
		VoteStrCpy (out, (atof (raw) != 0.0) ? "ON" : "OFF", out_sz);
	}
	else if (s->kind == SV_VSET_CHOICES)
	{
		int ci = SV_Vote_GetSettingChoiceIdx (s);
		if (ci >= 0 && ci < s->choice_count && s->choice_labels[ci])
			VoteStrCpy (out, s->choice_labels[ci], out_sz);
		else
			VoteStrCpy (out, raw, out_sz);
	}
	else
	{
		int val = atoi (raw);
		if (s->allow_zero && val <= 0)
			VoteStrCpy (out, "Unlim", out_sz);
		else if (s->unit && s->unit[0] == '$')
			Com_sprintf (out, (int)out_sz, "$%d", val);
		else if (s->unit && s->unit[0])
			Com_sprintf (out, (int)out_sz, "%d%s", val, s->unit);
		else
			Com_sprintf (out, (int)out_sz, "%d", val);
	}
}

static qboolean SV_Vote_SettingAllowed (const sv_vote_setting_t *s, int mode_bit)
{
	cvar_t *cv;

	if (!s)
		return false;
	if (s->mode_mask && !(s->mode_mask & mode_bit))
		return false;
	if (!KP_Vote_IsSafeServerCvar (s->cvar, s->fallback ? s->fallback : "1"))
		return false;
	cv = Cvar_FindVar (s->cvar);
	if (cv && ((cv->flags & CVAR_NOSET)
		|| ((cv->flags & CVAR_LATCH) && !SV_Vote_IsAllowedLatchedCvar (s->cvar))))
		return false;
	return true;
}

static int SV_Vote_BuildSettingIndices (int *out_idx, int max_out)
{
	int mode_bit = SV_Vote_CurrentModeBit ();
	int i, n = 0;

	if (!out_idx || max_out <= 0)
		return 0;
	for (i = 0; i < NUM_SV_VOTE_SETTINGS && n < max_out; i++)
	{
		if (SV_Vote_SettingAllowed (&s_sv_vote_settings[i], mode_bit))
			out_idx[n++] = i;
	}
	return n;
}

static void SV_Vote_AddCfgServer (const char *addr, const char *label)
{
	int i;
	sv_vote_cfg_server_t *e;

	if (sv_vote_cfg_server_count >= SV_VOTE_MAX_CFG_SERVERS)
		return;
	if (!KP_Vote_ServerAddrSafe (addr))
		return;
	for (i = 0; i < sv_vote_cfg_server_count; i++)
	{
		if (Q_stricmp (sv_vote_cfg_servers[i].addr, addr) == 0)
			return;
	}
	e = &sv_vote_cfg_servers[sv_vote_cfg_server_count++];
	memset (e, 0, sizeof(*e));
	VoteStrCpy (e->addr, addr, sizeof(e->addr));
	KP_Vote_SanitizeText (label, e->label, sizeof(e->label));
	if (!e->label[0])
		VoteStrCpy (e->label, e->addr, sizeof(e->label));
}

static void SV_Vote_ParseCfgServersText (const char *text)
{
	const char *p = text;

	while (p && *p && sv_vote_cfg_server_count < SV_VOTE_MAX_CFG_SERVERS)
	{
		char entry[192];
		char *s, *sep, *end;
		char addr[KP_VOTE_ADDR_LEN];
		char label[KP_VOTE_SERVER_NAME_LEN];
		int n = 0;

		while (*p && *p != ';' && *p != ',' && *p != '\n' && *p != '\r' && n + 1 < (int)sizeof(entry))
			entry[n++] = *p++;
		entry[n] = 0;
		while (*p == ';' || *p == ',' || *p == '\n' || *p == '\r')
			p++;

		s = entry;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!*s || s[0] == '#' || (s[0] == '/' && s[1] == '/'))
			continue;

		sep = strchr (s, '|');
		if (!sep)
		{
			sep = s;
			while (*sep && *sep != ' ' && *sep != '\t')
				sep++;
			if (!*sep)
				sep = NULL;
		}

		if (sep)
		{
			end = sep;
			while (end > s && (end[-1] == ' ' || end[-1] == '\t'))
				end--;
			if ((size_t)(end - s) >= sizeof(addr))
				continue;
			memcpy (addr, s, (size_t)(end - s));
			addr[end - s] = 0;

			sep++;
			while (*sep == ' ' || *sep == '\t')
				sep++;
			VoteStrCpy (label, sep, sizeof(label));
		}
		else
		{
			end = s + strlen (s);
			while (end > s && (end[-1] == ' ' || end[-1] == '\t'))
				end--;
			if ((size_t)(end - s) >= sizeof(addr))
				continue;
			memcpy (addr, s, (size_t)(end - s));
			addr[end - s] = 0;
			label[0] = 0;
		}

		if (addr[0])
			SV_Vote_AddCfgServer (addr, label);
	}
}

static void SV_Vote_RefreshCfgServers (void)
{
	const char *cfg = (sv_vote_servers && sv_vote_servers->string) ? sv_vote_servers->string : "";

	if (sv_vote_cfg_servers_valid && strcmp (sv_vote_cfg_servers_cache, cfg) == 0)
		return;

	sv_vote_cfg_server_count = 0;
	VoteStrCpy (sv_vote_cfg_servers_cache, cfg, sizeof(sv_vote_cfg_servers_cache));
	sv_vote_cfg_servers_valid = true;

	if (!cfg[0])
		return;

	if (!strchr (cfg, ';') && !strchr (cfg, ',') && !strchr (cfg, '|')
		&& !strchr (cfg, ':') && !strchr (cfg, ' '))
	{
		char *buf = NULL;
		if (FS_LoadFile (cfg, (void **)&buf) > 0 && buf)
		{
			SV_Vote_ParseCfgServersText (buf);
			FS_FreeFile (buf);
			return;
		}
	}

	SV_Vote_ParseCfgServersText (cfg);
}

static qboolean SV_Vote_CanSwitchServers (void)
{
	if (!sv_allow_vote_server || !sv_allow_vote_server->intvalue)
		return false;
	SV_Vote_RefreshCfgServers ();
	return (sv_vote_cfg_server_count > 0) ? true : false;
}

static void SV_Vote_SendCenterPrint (client_t *cl, const char *text)
{
	if (!cl || cl->state != cs_spawned || !text)
		return;
	MSG_BeginWriting (svc_centerprint);
	MSG_WriteString (text);
	SV_AddMessage (cl, true);
}

static void SV_Vote_ForwardGameCmd (client_t *cl, const char *cmdline)
{
	char buf[128];

	if (!cl || !cl->edict || !ge || !ge->ClientCommand || !cmdline || !cmdline[0])
		return;
	VoteStrCpy (buf, cmdline, sizeof(buf));
	sv_client = cl;
	sv_player = cl->edict;
	Cmd_TokenizeString (buf, false);
	ge->ClientCommand (cl->edict);
}

static void SV_Vote_PrintOptionsList (client_t *cl)
{
	int idxs[SV_VOTE_MAX_SETTINGS];
	int count, i;
	int mode_bit = SV_Vote_CurrentModeBit ();
	char chunk[512];
	int len = 0;

	if (!cl)
		return;

	count = SV_Vote_BuildSettingIndices (idxs, SV_VOTE_MAX_SETTINGS);
	SV_ClientPrintf (cl, PRINT_HIGH,
		"Usage: voteset <cvar> <value> (or: vote set <cvar> <value>)\n"
		"Available %s options (%d):\n", SV_Vote_CurrentModeName (mode_bit), count);

	chunk[0] = 0;
	for (i = 0; i < count; i++)
	{
		const sv_vote_setting_t *s = &s_sv_vote_settings[idxs[i]];
		char val[24], line[96];
		int llen;

		SV_Vote_FormatSettingValue (s, val, sizeof(val));
		Com_sprintf (line, sizeof(line), "  %-22s = %-9s (%s)\n", s->cvar, val, s->label);
		llen = (int)strlen (line);
		if (len + llen + 1 >= (int)sizeof(chunk))
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "%s", chunk);
			len = 0;
			chunk[0] = 0;
		}
		memcpy (chunk + len, line, (size_t)llen + 1);
		len += llen;
	}
	if (len > 0)
		SV_ClientPrintf (cl, PRINT_HIGH, "%s", chunk);
}

static void SV_Vote_PrintCommands (client_t *cl)
{
	int idxs[SV_VOTE_MAX_SETTINGS];
	int count, i;
	int mode_bit = SV_Vote_CurrentModeBit ();
	qboolean has_bots = SV_Vote_ServerHasBots ();
	char opts_buf[512];
	int olen = 0, line_len = 0;

	if (!cl)
		return;

	SV_ClientPrintf (cl, PRINT_HIGH,
		"=== Vote Commands ===\n"
		"  vote                        - Open vote menu (F4 on KPX; weapon keys 1-8 on non-KPX)\n"
		"  votemap <mapname>           - Vote to change map\n"
		"  votekick <player|#slot>     - Vote to kick a player\n"
		"  voterestart                 - Vote to restart the current map/match\n");

	SV_ClientPrintf (cl, PRINT_HIGH,
		"  voteserver <addr:port> [nm] - Vote to move to another server (alias: votemove)%s\n"
		"  voteset <cvar> <value>      - Vote to change a server option (alias: vote set)\n"
		"                                (type 'voteset' alone to list all options & values)\n"
		"  yes / no / abstain          - Cast your vote during an active vote\n"
		"  votecommands / votecmds     - Show this command list\n",
		(sv_allow_vote_server && !sv_allow_vote_server->intvalue) ? " [disabled]" : "");

	if (has_bots)
	{
		SV_ClientPrintf (cl, PRINT_HIGH,
			"--- Bot Vote Commands ---\n"
			"  vote bots / nobots / levelbots       - Auto-fill / bots off / level teams only\n"
			"  vote botskill <soft|easy|medium|hard|real> - Set bot difficulty\n"
			"  vote botchat <on|off>                - Toggle bot chat\n"
			"  vote morebots / lessbots             - Increase or decrease bot count\n"
			"  vote botcount <N|default>            - Set target player count (2..24 or default)\n"
			"  vote addbot <name>                   - Summon a specific bot persona\n");
	}

	count = SV_Vote_BuildSettingIndices (idxs, SV_VOTE_MAX_SETTINGS);
	if (count > 0)
	{
		int shown = 0;
		Com_sprintf (opts_buf, sizeof(opts_buf), "--- %s Server Options (use: voteset <cvar> <val>) ---\n  ",
			SV_Vote_CurrentModeName (mode_bit));
		olen = (int)strlen (opts_buf);
		line_len = 2;

		for (i = 0; i < count; i++)
		{
			const char *cname = s_sv_vote_settings[idxs[i]].cvar;
			int clen = (int)strlen (cname);
			int need = clen + (shown > 0 ? 2 : 0);

			if (line_len + need > 74 && line_len > 2)
			{
				if (olen + 5 >= (int)sizeof(opts_buf))
				{
					SV_ClientPrintf (cl, PRINT_HIGH, "%s,\n", opts_buf);
					opts_buf[0] = ' ';
					opts_buf[1] = ' ';
					opts_buf[2] = 0;
					olen = 2;
				}
				else
				{
					memcpy (opts_buf + olen, ",\n  ", 5);
					olen += 4;
				}
				line_len = 2;
				shown = 0;
			}
			else if (shown > 0)
			{
				if (olen + clen + 4 >= (int)sizeof(opts_buf))
				{
					SV_ClientPrintf (cl, PRINT_HIGH, "%s,\n", opts_buf);
					opts_buf[0] = ' ';
					opts_buf[1] = ' ';
					opts_buf[2] = 0;
					olen = 2;
					line_len = 2;
					shown = 0;
				}
				else
				{
					memcpy (opts_buf + olen, ", ", 3);
					olen += 2;
					line_len += 2;
				}
			}

			if (olen + clen + 2 >= (int)sizeof(opts_buf))
			{
				SV_ClientPrintf (cl, PRINT_HIGH, "%s\n", opts_buf);
				olen = 0;
				opts_buf[0] = 0;
				line_len = 0;
			}
			memcpy (opts_buf + olen, cname, (size_t)clen + 1);
			olen += clen;
			line_len += clen;
			shown++;
		}
		if (olen > 0)
			SV_ClientPrintf (cl, PRINT_HIGH, "%s\n", opts_buf);
	}
}

static int SV_Vote_BuildRootActions (sv_tmenu_root_act_t *acts, int max_acts)
{
	int n = 0;

	if (!acts || max_acts <= 0)
		return 0;
	if (n < max_acts) acts[n++] = TVM_ROOT_ACT_MAP;
	if (n < max_acts) acts[n++] = TVM_ROOT_ACT_OPTIONS;
	if (SV_Vote_ServerHasBots () && n < max_acts)
		acts[n++] = TVM_ROOT_ACT_BOTS;
	if (n < max_acts) acts[n++] = TVM_ROOT_ACT_KICK;
	if (n < max_acts) acts[n++] = TVM_ROOT_ACT_RESTART;
	if (SV_Vote_CanSwitchServers () && n < max_acts)
		acts[n++] = TVM_ROOT_ACT_SERVERS;
	if (n < max_acts) acts[n++] = TVM_ROOT_ACT_COMMANDS;
	return n;
}

static int SV_Vote_BuildKickSlots (const client_t *caller, int *out_slots, int max_out)
{
	int i, max_ci, caller_slot, n = 0;

	if (!out_slots || max_out <= 0 || !svs.clients || !maxclients)
		return 0;
	caller_slot = SV_Vote_ClientSlot (caller);
	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	for (i = 0; i < max_ci && n < max_out; i++)
	{
		const client_t *c = &svs.clients[i];
		if (i == caller_slot)
			continue;
		if (c->state < cs_connected || !c->name[0])
			continue;
		if ((c->name[0] & 0x7f) == '+')
			continue;
		out_slots[n++] = i;
	}
	return n;
}

static void SV_Vote_AppendLine (char *buf, size_t buf_sz, int *len, const char *line)
{
	int llen;

	if (!buf || !len || !line)
		return;
	llen = (int)strlen (line);
	if (*len + llen + 2 >= (int)buf_sz)
		return;
	memcpy (buf + *len, line, (size_t)llen);
	*len += llen;
	buf[(*len)++] = '\n';
	buf[*len] = 0;
}

static void SV_Vote_FormatTruncatedRow (char *out, size_t out_sz, int key_num, const char *label, const char *tag)
{
	char clean_label[64];
	int max_label;
	size_t tag_len = 0;

	VoteStrCpy (clean_label, label ? label : "", sizeof(clean_label));
	if (tag && tag[0])
		tag_len = strlen (tag) + 3; /* " [" + tag + "]" */
	max_label = 38 - 3 - (int)tag_len; /* "1. " is 3 chars; keep total <= 38 chars */
	if (max_label < 4)
		max_label = 4;
	if ((int)strlen (clean_label) > max_label)
		clean_label[max_label] = 0;

	if (tag && tag[0])
		Com_sprintf (out, (int)out_sz, "%d. %s [%s]", key_num, clean_label, tag);
	else
		Com_sprintf (out, (int)out_sz, "%d. %s", key_num, clean_label);
}

static void SV_Vote_AppendNavFooter (char *buf, size_t buf_sz, int *len, int page, int total_pages)
{
	char line[48];

	SV_Vote_AppendLine (buf, buf_sz, len, "");
	if (total_pages > 1)
	{
		if (page > 0 && page + 1 < total_pages)
			Com_sprintf (line, sizeof(line), "6. Prev  7. Next  8. Back");
		else if (page > 0)
			Com_sprintf (line, sizeof(line), "6. Prev           8. Back");
		else
			Com_sprintf (line, sizeof(line), "         7. Next  8. Back");
	}
	else
	{
		Com_sprintf (line, sizeof(line), "8. Back");
	}
	SV_Vote_AppendLine (buf, buf_sz, len, line);
	SV_Vote_AppendLine (buf, buf_sz, len, "Weapon keys 1-8 (0/Esc to close)");
}

static void SV_Vote_TextMenuBuildPage (client_t *cl, sv_vote_tmenu_t *tm, char *out, size_t out_sz)
{
	int len = 0;
	char line[64];

	if (!out || out_sz == 0)
		return;
	out[0] = 0;
	if (!cl || !tm)
		return;

	if (tm->screen == TVM_ACTIVE_VOTE)
	{
		int slot = SV_Vote_ClientSlot (cl);
		int my_choice = (slot >= 0 && slot < KP_VOTE_MAX_VOTERS) ? sv_vote.choices[slot] : KP_VOTE_NONE;
		kp_vote_voter_t voters[KP_VOTE_MAX_VOTERS];
		kp_vote_tally_t tally;
		int mc = (maxclients && maxclients->intvalue < KP_VOTE_MAX_VOTERS) ? maxclients->intvalue : KP_VOTE_MAX_VOTERS;
		int sec_left;
		char short_desc[40];

		SV_Vote_BuildVoters (voters, mc);
		KP_Vote_ComputeTally (voters, mc, &tally);
		sec_left = KP_Vote_RemainingSeconds (sv_vote.duration_ms - (svs.realtime - sv_vote.start_ms), 0);

		VoteStrCpy (short_desc, sv_vote.desc, sizeof(short_desc));
		if (strlen (short_desc) > 38)
			short_desc[38] = 0;

		SV_Vote_AppendLine (out, out_sz, &len, "=== ACTIVE VOTE ===");
		SV_Vote_AppendLine (out, out_sz, &len, short_desc);
		Com_sprintf (line, sizeof(line), "Yes:%d No:%d Need:%d (%ds)",
			tally.yes_count, tally.no_count, tally.needed, sec_left);
		SV_Vote_AppendLine (out, out_sz, &len, line);
		SV_Vote_AppendLine (out, out_sz, &len, "");
		if (my_choice == KP_VOTE_NONE)
		{
			SV_Vote_AppendLine (out, out_sz, &len, "1. Vote YES");
			SV_Vote_AppendLine (out, out_sz, &len, "2. Vote NO");
			SV_Vote_AppendLine (out, out_sz, &len, "3. Abstain");
		}
		else
		{
			Com_sprintf (line, sizeof(line), "You voted: %s",
				(my_choice == KP_VOTE_YES) ? "YES" : ((my_choice == KP_VOTE_NO) ? "NO" : "ABSTAIN"));
			SV_Vote_AppendLine (out, out_sz, &len, line);
		}
		SV_Vote_AppendLine (out, out_sz, &len, "4. Vote Commands");
		SV_Vote_AppendLine (out, out_sz, &len, "8. Close Menu");
		SV_Vote_AppendLine (out, out_sz, &len, "");
		SV_Vote_AppendLine (out, out_sz, &len, "Weapon keys 1-8 (or type 1-8)");
		return;
	}

	if (tm->screen == TVM_ROOT)
	{
		sv_tmenu_root_act_t acts[7];
		int count = SV_Vote_BuildRootActions (acts, 7);
		int i;

		SV_Vote_AppendLine (out, out_sz, &len, "=== VOTE MENU ===");
		for (i = 0; i < count; i++)
		{
			const char *txt = "";
			switch (acts[i])
			{
			case TVM_ROOT_ACT_MAP:      txt = "Change Map (votemap <name>)"; break;
			case TVM_ROOT_ACT_OPTIONS:  txt = "Server Options"; break;
			case TVM_ROOT_ACT_BOTS:     txt = "Bot Options"; break;
			case TVM_ROOT_ACT_KICK:     txt = "Kick Player"; break;
			case TVM_ROOT_ACT_RESTART:  txt = "Restart Map"; break;
			case TVM_ROOT_ACT_SERVERS:  txt = "Switch Server"; break;
			case TVM_ROOT_ACT_COMMANDS: txt = "Vote Commands"; break;
			}
			Com_sprintf (line, sizeof(line), "%d. %s", i + 1, txt);
			SV_Vote_AppendLine (out, out_sz, &len, line);
		}
		SV_Vote_AppendLine (out, out_sz, &len, "8. Close Menu");
		SV_Vote_AppendLine (out, out_sz, &len, "");
		SV_Vote_AppendLine (out, out_sz, &len, "Weapon keys 1-8 (or type 1-8)");
		return;
	}

	if (tm->screen == TVM_OPTIONS)
	{
		int idxs[SV_VOTE_MAX_SETTINGS];
		int count = SV_Vote_BuildSettingIndices (idxs, SV_VOTE_MAX_SETTINGS);
		int total_pages = (count > 0) ? ((count + SV_VOTE_TMENU_ITEMS_PER_PAGE - 1) / SV_VOTE_TMENU_ITEMS_PER_PAGE) : 1;
		int start, end, i;

		if (tm->page < 0) tm->page = 0;
		if (tm->page >= total_pages) tm->page = total_pages - 1;

		Com_sprintf (line, sizeof(line), "=== SERVER OPTIONS (%d/%d) ===", tm->page + 1, total_pages);
		SV_Vote_AppendLine (out, out_sz, &len, line);

		start = tm->page * SV_VOTE_TMENU_ITEMS_PER_PAGE;
		end = start + SV_VOTE_TMENU_ITEMS_PER_PAGE;
		if (end > count) end = count;

		if (count == 0)
		{
			SV_Vote_AppendLine (out, out_sz, &len, "(No voteable options)");
		}
		else
		{
			for (i = start; i < end; i++)
			{
				const sv_vote_setting_t *s = &s_sv_vote_settings[idxs[i]];
				char val[24];
				SV_Vote_FormatSettingValue (s, val, sizeof(val));
				SV_Vote_FormatTruncatedRow (line, sizeof(line), (i - start) + 1, s->label, val);
				SV_Vote_AppendLine (out, out_sz, &len, line);
			}
		}
		SV_Vote_AppendNavFooter (out, out_sz, &len, tm->page, total_pages);
		return;
	}

	if (tm->screen == TVM_OPT_CHOICE)
	{
		const sv_vote_setting_t *s;
		char cur_raw[32], cur_val[24];
		int i, cur_choice = -1;

		if (tm->opt_index < 0 || tm->opt_index >= NUM_SV_VOTE_SETTINGS)
		{
			tm->screen = TVM_OPTIONS;
			SV_Vote_TextMenuBuildPage (cl, tm, out, out_sz);
			return;
		}
		s = &s_sv_vote_settings[tm->opt_index];
		SV_Vote_GetLiveSettingStr (s, cur_raw, sizeof(cur_raw));
		SV_Vote_FormatSettingValue (s, cur_val, sizeof(cur_val));
		if (s->kind == SV_VSET_CHOICES)
			cur_choice = SV_Vote_GetSettingChoiceIdx (s);

		Com_sprintf (line, sizeof(line), "=== %s [%s] ===", s->label, cur_val);
		if (strlen (line) > 38)
			line[38] = 0;
		SV_Vote_AppendLine (out, out_sz, &len, line);

		for (i = 0; i < s->choice_count && i < SV_VOTE_OPT_MAX_CHOICES; i++)
		{
			qboolean is_cur = false;
			if (s->kind == SV_VSET_CHOICES)
				is_cur = (i == cur_choice) ? true : false;
			else if (s->choice_vals[i])
				is_cur = (atoi (cur_raw) == atoi (s->choice_vals[i])) ? true : false;

			SV_Vote_FormatTruncatedRow (line, sizeof(line), i + 1, s->choice_labels[i], is_cur ? "now" : NULL);
			SV_Vote_AppendLine (out, out_sz, &len, line);
		}

		SV_Vote_AppendLine (out, out_sz, &len, "");
		SV_Vote_AppendLine (out, out_sz, &len, "8. Back");
		if (s->kind == SV_VSET_NUMERIC)
		{
			Com_sprintf (line, sizeof(line), "Custom: voteset %s <n>", s->cvar);
			if (strlen (line) > 38)
				line[38] = 0;
			SV_Vote_AppendLine (out, out_sz, &len, line);
		}
		else
		{
			SV_Vote_AppendLine (out, out_sz, &len, "Weapon keys 1-8 (0/Esc to close)");
		}
		return;
	}

	if (tm->screen == TVM_BOTS)
	{
		cvar_t *cv_en = Cvar_FindVar ("jb_enable");
		cvar_t *cv_sk = Cvar_FindVar ("jb_skill");
		cvar_t *cv_ch = Cvar_FindVar ("jb_chat");
		qboolean bots_off = (cv_en && cv_en->intvalue == 0) ? true : false;
		int skill_tier = KP_Vote_BotSkillTierFromFloat ((cv_sk && cv_sk->string[0]) ? (float)atof (cv_sk->string) : 1.0f);
		qboolean chat_on = (!cv_ch || cv_ch->intvalue != 0) ? true : false;
		int total_pages = 2;

		if (tm->page < 0) tm->page = 0;
		if (tm->page >= total_pages) tm->page = total_pages - 1;

		Com_sprintf (line, sizeof(line), "=== BOT OPTIONS (%d/%d) ===", tm->page + 1, total_pages);
		SV_Vote_AppendLine (out, out_sz, &len, line);

		if (tm->page == 0)
		{
			SV_Vote_FormatTruncatedRow (line, sizeof(line), 1, "Bots Off", bots_off ? "now" : NULL);
			SV_Vote_AppendLine (out, out_sz, &len, line);
			SV_Vote_AppendLine (out, out_sz, &len, "2. Bots On (Auto-Fill)");
			SV_Vote_AppendLine (out, out_sz, &len, "3. Bots Level Teams");
			SV_Vote_FormatTruncatedRow (line, sizeof(line), 4, "Bot Skill", KP_Vote_BotSkillTierLabel (skill_tier));
			SV_Vote_AppendLine (out, out_sz, &len, line);
			SV_Vote_FormatTruncatedRow (line, sizeof(line), 5, "Bot Chat", chat_on ? "ON" : "OFF");
			SV_Vote_AppendLine (out, out_sz, &len, line);
		}
		else
		{
			SV_Vote_AppendLine (out, out_sz, &len, "1. More Bots (+2)");
			SV_Vote_AppendLine (out, out_sz, &len, "2. Fewer Bots (-2)");
			SV_Vote_AppendLine (out, out_sz, &len, "3. Bot Count: Auto");
			SV_Vote_AppendLine (out, out_sz, &len, "4. Bot Count: 4 Players");
			SV_Vote_AppendLine (out, out_sz, &len, "5. Bot Count: 8 Players");
		}
		SV_Vote_AppendNavFooter (out, out_sz, &len, tm->page, total_pages);
		return;
	}

	if (tm->screen == TVM_BOT_SKILL)
	{
		cvar_t *cv_sk = Cvar_FindVar ("jb_skill");
		int cur_tier = KP_Vote_BotSkillTierFromFloat ((cv_sk && cv_sk->string[0]) ? (float)atof (cv_sk->string) : 1.0f);
		static const char *const tier_desc[KP_VOTE_BOTSKILL_COUNT] = {
			"Soft (0.65)", "Easy (0.85)", "Medium (1.00)", "Hard (1.25)", "Real (1.50)"
		};
		int i;

		SV_Vote_AppendLine (out, out_sz, &len, "=== BOT SKILL ===");
		for (i = 0; i < KP_VOTE_BOTSKILL_COUNT; i++)
		{
			SV_Vote_FormatTruncatedRow (line, sizeof(line), i + 1, tier_desc[i], (i == cur_tier) ? "now" : NULL);
			SV_Vote_AppendLine (out, out_sz, &len, line);
		}
		SV_Vote_AppendNavFooter (out, out_sz, &len, 0, 1);
		return;
	}

	if (tm->screen == TVM_KICK)
	{
		int slots[KP_VOTE_MAX_VOTERS];
		int count = SV_Vote_BuildKickSlots (cl, slots, KP_VOTE_MAX_VOTERS);
		int total_pages = (count > 0) ? ((count + SV_VOTE_TMENU_ITEMS_PER_PAGE - 1) / SV_VOTE_TMENU_ITEMS_PER_PAGE) : 1;
		int start, end, i;

		if (tm->page < 0) tm->page = 0;
		if (tm->page >= total_pages) tm->page = total_pages - 1;

		Com_sprintf (line, sizeof(line), "=== KICK PLAYER (%d/%d) ===", tm->page + 1, total_pages);
		SV_Vote_AppendLine (out, out_sz, &len, line);

		if (count == 0)
		{
			SV_Vote_AppendLine (out, out_sz, &len, "(No other players connected)");
		}
		else
		{
			start = tm->page * SV_VOTE_TMENU_ITEMS_PER_PAGE;
			end = start + SV_VOTE_TMENU_ITEMS_PER_PAGE;
			if (end > count) end = count;
			for (i = start; i < end; i++)
			{
				char plabel[40];
				Com_sprintf (plabel, sizeof(plabel), "#%d %s", slots[i], svs.clients[slots[i]].name);
				SV_Vote_FormatTruncatedRow (line, sizeof(line), (i - start) + 1, plabel, NULL);
				SV_Vote_AppendLine (out, out_sz, &len, line);
			}
		}
		SV_Vote_AppendNavFooter (out, out_sz, &len, tm->page, total_pages);
		return;
	}

	if (tm->screen == TVM_SERVERS)
	{
		int count, total_pages, start, end, i;

		SV_Vote_RefreshCfgServers ();
		count = sv_vote_cfg_server_count;
		total_pages = (count > 0) ? ((count + SV_VOTE_TMENU_ITEMS_PER_PAGE - 1) / SV_VOTE_TMENU_ITEMS_PER_PAGE) : 1;

		if (tm->page < 0) tm->page = 0;
		if (tm->page >= total_pages) tm->page = total_pages - 1;

		Com_sprintf (line, sizeof(line), "=== SWITCH SERVER (%d/%d) ===", tm->page + 1, total_pages);
		SV_Vote_AppendLine (out, out_sz, &len, line);

		if (count == 0)
		{
			SV_Vote_AppendLine (out, out_sz, &len, "(No servers configured)");
		}
		else
		{
			start = tm->page * SV_VOTE_TMENU_ITEMS_PER_PAGE;
			end = start + SV_VOTE_TMENU_ITEMS_PER_PAGE;
			if (end > count) end = count;
			for (i = start; i < end; i++)
			{
				SV_Vote_FormatTruncatedRow (line, sizeof(line), (i - start) + 1, sv_vote_cfg_servers[i].label, NULL);
				SV_Vote_AppendLine (out, out_sz, &len, line);
			}
		}
		SV_Vote_AppendNavFooter (out, out_sz, &len, tm->page, total_pages);
		return;
	}
}

static void SV_Vote_TextMenuRender (client_t *cl, sv_vote_tmenu_t *tm, qboolean echo_console)
{
	char text[768];

	if (!cl || !tm || !tm->open)
		return;
	SV_Vote_TextMenuBuildPage (cl, tm, text, sizeof(text));
	tm->last_refresh_ms = svs.realtime;
	SV_Vote_SendCenterPrint (cl, text);
	if (echo_console)
		SV_ClientPrintf (cl, PRINT_HIGH, "\n%s", text);
}

static void SV_Vote_TextMenuOpen (client_t *cl)
{
	int slot = SV_Vote_ClientSlot (cl);
	sv_vote_tmenu_t *tm;

	if (slot < 0)
		return;
	tm = &sv_vote_tmenus[slot];
	tm->open = true;
	tm->screen = sv_vote.active ? TVM_ACTIVE_VOTE : TVM_ROOT;
	tm->page = 0;
	tm->opt_index = -1;
	tm->opt_return_page = 0;
	tm->open_ms = svs.realtime;
	tm->last_refresh_ms = svs.realtime;
	SV_Vote_TextMenuRender (cl, tm, true);
}

static void SV_Vote_TextMenuClose (client_t *cl, qboolean clear_centerprint)
{
	int slot = SV_Vote_ClientSlot (cl);

	if (slot < 0)
		return;
	if (!sv_vote_tmenus[slot].open)
		return;
	sv_vote_tmenus[slot].open = false;
	sv_vote_tmenus[slot].screen = TVM_NONE;
	sv_vote_tmenus[slot].page = 0;
	sv_vote_tmenus[slot].opt_index = -1;
	if (clear_centerprint)
		SV_Vote_SendCenterPrint (cl, "");
}

static void SV_Vote_TextMenuClearSlot (client_t *cl)
{
	int slot = SV_Vote_ClientSlot (cl);
	if (slot >= 0)
		memset (&sv_vote_tmenus[slot], 0, sizeof(sv_vote_tmenus[slot]));
}

static void SV_Vote_TextMenuResetAll (void)
{
	memset (sv_vote_tmenus, 0, sizeof(sv_vote_tmenus));
	sv_vote_cfg_servers_valid = false;
}

static void SV_Vote_TextMenuOnVoteStarted (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;
	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	for (i = 0; i < max_ci; i++)
	{
		if (sv_vote_tmenus[i].open && sv_vote_tmenus[i].screen == TVM_ROOT)
		{
			sv_vote_tmenus[i].screen = TVM_ACTIVE_VOTE;
			sv_vote_tmenus[i].page = 0;
			SV_Vote_TextMenuRender (&svs.clients[i], &sv_vote_tmenus[i], false);
		}
	}
}

static void SV_Vote_TextMenuOnVoteEnded (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;
	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	for (i = 0; i < max_ci; i++)
	{
		if (sv_vote_tmenus[i].open && sv_vote_tmenus[i].screen == TVM_ACTIVE_VOTE)
			SV_Vote_TextMenuClose (&svs.clients[i], true);
	}
}

static void SV_Vote_TextMenuFrame (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;
	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	for (i = 0; i < max_ci; i++)
	{
		sv_vote_tmenu_t *tm = &sv_vote_tmenus[i];
		client_t *cl = &svs.clients[i];

		if (!tm->open)
			continue;
		if (cl->state != cs_spawned || (sv_allow_vote && !sv_allow_vote->intvalue))
		{
			tm->open = false;
			tm->screen = TVM_NONE;
			continue;
		}
		if (svs.realtime - tm->open_ms >= SV_VOTE_TMENU_TIMEOUT_MS)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_ClientPrintf (cl, PRINT_HIGH, "Vote menu closed (timed out).\n");
			continue;
		}
		if (svs.realtime - tm->last_refresh_ms >= SV_VOTE_TMENU_REFRESH_MS)
		{
			SV_Vote_TextMenuRender (cl, tm, false);
		}
	}
}

static void SV_Vote_ShowMapConsoleHint (client_t *cl)
{
	int mode_bit = SV_Vote_CurrentModeBit ();
	const char *fallback_example = (mode_bit == SV_VMODE_CRASH) ? "bom_factory"
		: ((mode_bit == SV_VMODE_BM) ? "team_rc" : "kpdm1");

	SV_Vote_StartMapCache ();
	SV_Vote_SendCenterPrint (cl,
		"Too many maps for text menu!\n"
		"Open console (~) and type:\n"
		"votemap <mapname>");

	SV_ClientPrintf (cl, PRINT_HIGH,
		"Map voting uses console because there are too many maps for a text menu.\n"
		"Usage: votemap <mapname>\n");

	if (sv_vote_cache_valid && sv_vote_maps && sv_vote_map_count > 0)
	{
		char sample[320];
		int n, show = sv_vote_map_count < 8 ? sv_vote_map_count : 8;
		int len;

		Com_sprintf (sample, sizeof(sample), "Sample maps (%d available): ", sv_vote_map_count);
		len = (int)strlen (sample);
		for (n = 0; n < show; n++)
		{
			const char *bsp = sv_vote_maps[n].bsp;
			int blen = (int)strlen (bsp);
			if (len + blen + 4 >= (int)sizeof(sample))
				break;
			if (n > 0)
			{
				sample[len++] = ',';
				sample[len++] = ' ';
			}
			memcpy (sample + len, bsp, (size_t)blen + 1);
			len += blen;
		}
		SV_ClientPrintf (cl, PRINT_HIGH, "%s\n", sample);
	}
	else
	{
		SV_ClientPrintf (cl, PRINT_HIGH, "Example: votemap %s\n", fallback_example);
	}
}

/* Parses weapon keys / console slot picks when the text vote menu is open.
   Returns:
     1..8 : numbered slot choice
     0    : close menu (0, slot0, putaway, inven, Crash 9/0 bomb/defuse)
    -2    : prev page (weapprev / invprev)
    -3    : next page (weapnext / invnext)
    -1    : not a menu navigation command (pass through to game) */
static int SV_Vote_ParseMenuKey (qboolean *out_is_bomb_pair)
{
	const char *cmd = Cmd_Argv (0);

	if (out_is_bomb_pair)
		*out_is_bomb_pair = false;
	if (!cmd || !cmd[0])
		return -1;

	if (Q_stricmp (cmd, "putaway") == 0 || Q_stricmp (cmd, "inven") == 0)
		return 0;
	if (Q_stricmp (cmd, "weapprev") == 0 || Q_stricmp (cmd, "invprev") == 0)
		return -2;
	if (Q_stricmp (cmd, "weapnext") == 0 || Q_stricmp (cmd, "invnext") == 0)
		return -3;

	if (cmd[0] >= '0' && cmd[0] <= '9' && cmd[1] == 0 && Cmd_Argc () == 1)
	{
		int d = cmd[0] - '0';
		return (d == 9) ? 0 : d;
	}
	if ((cmd[0] == 's' || cmd[0] == 'S')
		&& (cmd[1] == 'l' || cmd[1] == 'L')
		&& (cmd[2] == 'o' || cmd[2] == 'O')
		&& (cmd[3] == 't' || cmd[3] == 'T')
		&& cmd[4] >= '0' && cmd[4] <= '9' && cmd[5] == 0)
	{
		int d = cmd[4] - '0';
		return (d == 9) ? 0 : d;
	}
	if (Q_stricmp (cmd, "vote_menu_pick") == 0 && Cmd_Argc () >= 2)
	{
		const char *a = Cmd_Argv (1);
		if (a && a[0] >= '0' && a[0] <= '9' && a[1] == 0)
		{
			int d = a[0] - '0';
			return (d == 9) ? 0 : d;
		}
		return -1;
	}

	if (Q_stricmp (cmd, "use") == 0 && Cmd_Argc () >= 2)
	{
		char item[64];
		char *s, *end;

		SV_Vote_JoinArgs (1, item, sizeof(item));
		s = item;
		while (*s == ' ' || *s == '\t' || *s == '"')
			s++;
		end = s + strlen (s);
		while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '"'))
			*--end = 0;

		if (Q_stricmp (s, "pipe") == 0 || Q_stricmp (s, "crowbar") == 0 || Q_stricmp (s, "blackjack") == 0)
			return 1;
		if (Q_stricmp (s, "pistol") == 0)
			return 2;
		if (Q_stricmp (s, "shotgun") == 0)
			return 3;
		if (Q_stricmp (s, "tommygun") == 0 || Q_stricmp (s, "automatic") == 0
			|| Q_stricmp (s, "mp5") == 0 || Q_stricmp (s, "uzi") == 0)
			return 4;
		if (Q_stricmp (s, "heavy machinegun") == 0 || Q_stricmp (s, "rifle") == 0
			|| Q_stricmp (s, "hmg") == 0 || Q_stricmp (s, "m4") == 0 || Q_stricmp (s, "ak47") == 0)
			return 5;
		if (Q_stricmp (s, "grenade launcher") == 0 || Q_stricmp (s, "projectile") == 0
			|| Q_stricmp (s, "grenade") == 0 || Q_stricmp (s, "molotov") == 0)
			return 6;
		if (Q_stricmp (s, "bazooka") == 0 || Q_stricmp (s, "sniper") == 0
			|| Q_stricmp (s, "rocket launcher") == 0 || Q_stricmp (s, "awsm") == 0 || Q_stricmp (s, "msg90") == 0)
			return 7;
		if (Q_stricmp (s, "flamethrower") == 0 || Q_stricmp (s, "mk98") == 0)
			return 8;
		if (Q_stricmp (s, "bomb") == 0 || Q_stricmp (s, "defuse") == 0)
		{
			if (out_is_bomb_pair)
				*out_is_bomb_pair = true;
			return 0;
		}
	}

	return -1;
}

static qboolean SV_Vote_TextMenuHandleCmd (client_t *cl)
{
	int slot = SV_Vote_ClientSlot (cl);
	sv_vote_tmenu_t *tm;
	qboolean is_bomb_pair = false;
	int key;

	if (slot < 0)
		return false;
	tm = &sv_vote_tmenus[slot];

	/* Swallow the second command of Crash's default "use defuse;wait;use bomb" bind on keys 9/0 */
	if (!tm->open)
	{
		if (tm->swallow_until_ms > svs.realtime && Q_stricmp (Cmd_Argv (0), "use") == 0 && Cmd_Argc () >= 2)
		{
			const char *a = Cmd_Argv (1);
			if (Q_stricmp (a, "bomb") == 0 || Q_stricmp (a, "defuse") == 0)
			{
				tm->swallow_until_ms = 0;
				return true;
			}
		}
		return false;
	}

	key = SV_Vote_ParseMenuKey (&is_bomb_pair);
	if (key == -1)
		return false;

	tm->open_ms = svs.realtime;

	if (key == 0)
	{
		if (is_bomb_pair)
			tm->swallow_until_ms = svs.realtime + SV_VOTE_TMENU_SWALLOW_MS;
		SV_Vote_TextMenuClose (cl, true);
		return true;
	}

	if (tm->screen == TVM_ACTIVE_VOTE)
	{
		if (key == 8)
		{
			SV_Vote_TextMenuClose (cl, true);
		}
		else if (key == 1)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Cast (cl, KP_VOTE_YES);
		}
		else if (key == 2)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Cast (cl, KP_VOTE_NO);
		}
		else if (key == 3)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
		}
		else if (key == 4)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_PrintCommands (cl);
		}
		return true;
	}

	if (tm->screen == TVM_ROOT)
	{
		sv_tmenu_root_act_t acts[7];
		int count = SV_Vote_BuildRootActions (acts, 7);

		if (key == 8)
		{
			SV_Vote_TextMenuClose (cl, true);
			return true;
		}
		if (key < 1 || key > count)
			return true;

		switch (acts[key - 1])
		{
		case TVM_ROOT_ACT_MAP:
			SV_Vote_TextMenuClose (cl, false);
			SV_Vote_ShowMapConsoleHint (cl);
			break;
		case TVM_ROOT_ACT_OPTIONS:
			tm->screen = TVM_OPTIONS;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			break;
		case TVM_ROOT_ACT_BOTS:
			tm->screen = TVM_BOTS;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			break;
		case TVM_ROOT_ACT_KICK:
			tm->screen = TVM_KICK;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			break;
		case TVM_ROOT_ACT_RESTART:
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
			break;
		case TVM_ROOT_ACT_SERVERS:
			tm->screen = TVM_SERVERS;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			break;
		case TVM_ROOT_ACT_COMMANDS:
			SV_Vote_TextMenuClose (cl, false);
			SV_Vote_SendCenterPrint (cl, "Vote commands printed to console.");
			SV_Vote_PrintCommands (cl);
			break;
		}
		return true;
	}

	if (tm->screen == TVM_OPTIONS)
	{
		int idxs[SV_VOTE_MAX_SETTINGS];
		int count = SV_Vote_BuildSettingIndices (idxs, SV_VOTE_MAX_SETTINGS);
		int total_pages = (count > 0) ? ((count + SV_VOTE_TMENU_ITEMS_PER_PAGE - 1) / SV_VOTE_TMENU_ITEMS_PER_PAGE) : 1;

		if (key == 8)
		{
			tm->screen = TVM_ROOT;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			return true;
		}
		if (key == 6 || key == -2)
		{
			if (tm->page > 0)
			{
				tm->page--;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key == 7 || key == -3)
		{
			if (tm->page + 1 < total_pages)
			{
				tm->page++;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key >= 1 && key <= SV_VOTE_TMENU_ITEMS_PER_PAGE)
		{
			int pick = tm->page * SV_VOTE_TMENU_ITEMS_PER_PAGE + (key - 1);
			if (pick >= 0 && pick < count)
			{
				const sv_vote_setting_t *s = &s_sv_vote_settings[idxs[pick]];
				if (s->kind == SV_VSET_TOGGLE)
				{
					char raw[32];
					int cur_on;
					SV_Vote_GetLiveSettingStr (s, raw, sizeof(raw));
					cur_on = (atof (raw) != 0.0) ? 1 : 0;
					SV_Vote_TextMenuClose (cl, true);
					SV_Vote_Call (cl, KP_VKIND_CVAR, s->cvar, KP_Vote_ToggleOppositeValue (cur_on));
				}
				else
				{
					tm->opt_index = idxs[pick];
					tm->opt_return_page = tm->page;
					tm->screen = TVM_OPT_CHOICE;
					tm->page = 0;
					SV_Vote_TextMenuRender (cl, tm, true);
				}
			}
		}
		return true;
	}

	if (tm->screen == TVM_OPT_CHOICE)
	{
		if (key == 8)
		{
			tm->screen = TVM_OPTIONS;
			tm->page = tm->opt_return_page;
			SV_Vote_TextMenuRender (cl, tm, true);
			return true;
		}
		if (tm->opt_index >= 0 && tm->opt_index < NUM_SV_VOTE_SETTINGS && key >= 1 && key <= SV_VOTE_OPT_MAX_CHOICES)
		{
			const sv_vote_setting_t *s = &s_sv_vote_settings[tm->opt_index];
			if (key <= s->choice_count && s->choice_vals[key - 1])
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_Call (cl, KP_VKIND_CVAR, s->cvar, s->choice_vals[key - 1]);
			}
		}
		return true;
	}

	if (tm->screen == TVM_BOTS)
	{
		if (key == 8)
		{
			tm->screen = TVM_ROOT;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			return true;
		}
		if (key == 6 || key == -2)
		{
			if (tm->page > 0)
			{
				tm->page--;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key == 7 || key == -3)
		{
			if (tm->page < 1)
			{
				tm->page++;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (tm->page == 0)
		{
			if (key == 1)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote nobots");
			}
			else if (key == 2)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote bots");
			}
			else if (key == 3)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote levelbots");
			}
			else if (key == 4)
			{
				tm->screen = TVM_BOT_SKILL;
				tm->page = 0;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			else if (key == 5)
			{
				cvar_t *cv_ch = Cvar_FindVar ("jb_chat");
				qboolean chat_on = (!cv_ch || cv_ch->intvalue != 0) ? true : false;
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, chat_on ? "vote botchat off" : "vote botchat on");
			}
		}
		else
		{
			if (key == 1)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote morebots");
			}
			else if (key == 2)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote lessbots");
			}
			else if (key == 3)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote botcount default");
			}
			else if (key == 4)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote botcount 4");
			}
			else if (key == 5)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_ForwardGameCmd (cl, "vote botcount 8");
			}
		}
		return true;
	}

	if (tm->screen == TVM_BOT_SKILL)
	{
		if (key == 8)
		{
			tm->screen = TVM_BOTS;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			return true;
		}
		if (key >= 1 && key <= KP_VOTE_BOTSKILL_COUNT)
		{
			char cmdbuf[64];
			Com_sprintf (cmdbuf, sizeof(cmdbuf), "vote botskill %s", KP_Vote_BotSkillTierArg (key - 1));
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_ForwardGameCmd (cl, cmdbuf);
		}
		return true;
	}

	if (tm->screen == TVM_KICK)
	{
		int slots[KP_VOTE_MAX_VOTERS];
		int count = SV_Vote_BuildKickSlots (cl, slots, KP_VOTE_MAX_VOTERS);
		int total_pages = (count > 0) ? ((count + SV_VOTE_TMENU_ITEMS_PER_PAGE - 1) / SV_VOTE_TMENU_ITEMS_PER_PAGE) : 1;

		if (key == 8)
		{
			tm->screen = TVM_ROOT;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			return true;
		}
		if (key == 6 || key == -2)
		{
			if (tm->page > 0)
			{
				tm->page--;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key == 7 || key == -3)
		{
			if (tm->page + 1 < total_pages)
			{
				tm->page++;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key >= 1 && key <= SV_VOTE_TMENU_ITEMS_PER_PAGE)
		{
			int pick = tm->page * SV_VOTE_TMENU_ITEMS_PER_PAGE + (key - 1);
			if (pick >= 0 && pick < count)
			{
				char slot_str[16];
				Com_sprintf (slot_str, sizeof(slot_str), "%d", slots[pick]);
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_Call (cl, KP_VKIND_KICK, slot_str, NULL);
			}
		}
		return true;
	}

	if (tm->screen == TVM_SERVERS)
	{
		int count, total_pages;

		SV_Vote_RefreshCfgServers ();
		count = sv_vote_cfg_server_count;
		total_pages = (count > 0) ? ((count + SV_VOTE_TMENU_ITEMS_PER_PAGE - 1) / SV_VOTE_TMENU_ITEMS_PER_PAGE) : 1;

		if (key == 8)
		{
			tm->screen = TVM_ROOT;
			tm->page = 0;
			SV_Vote_TextMenuRender (cl, tm, true);
			return true;
		}
		if (key == 6 || key == -2)
		{
			if (tm->page > 0)
			{
				tm->page--;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key == 7 || key == -3)
		{
			if (tm->page + 1 < total_pages)
			{
				tm->page++;
				SV_Vote_TextMenuRender (cl, tm, true);
			}
			return true;
		}
		if (key >= 1 && key <= SV_VOTE_TMENU_ITEMS_PER_PAGE)
		{
			int pick = tm->page * SV_VOTE_TMENU_ITEMS_PER_PAGE + (key - 1);
			if (pick >= 0 && pick < count)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_Call (cl, KP_VKIND_SERVER, sv_vote_cfg_servers[pick].addr, sv_vote_cfg_servers[pick].label);
			}
		}
		return true;
	}

	return true;
}

qboolean SV_Vote_TextMenuActive (const client_t *cl)
{
	int slot = SV_Vote_ClientSlot (cl);
	if (slot < 0)
		return false;
	return sv_vote_tmenus[slot].open ? true : false;
}

static qboolean SV_Vote_IsBotClient (const client_t *cl)
{
	if (!cl)
		return false;
	if (cl->name[0] && (((unsigned char)cl->name[0] & 0x7f) == '+'))
		return true;
	return false;
}

static int SV_Vote_CountHumans (const client_t *exclude_cl)
{
	int i, max_ci, humans = 0;

	if (!svs.clients || !maxclients)
		return 0;
	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	for (i = 0; i < max_ci; i++)
	{
		const client_t *cl = &svs.clients[i];
		if (cl == exclude_cl)
			continue;
		/* Include cs_connected, cs_spawning (kpded2 map-change/download state), and cs_spawned. */
		if (cl->state < cs_connected)
			continue;
		if (SV_Vote_IsBotClient (cl))
			continue;
		humans++;
	}
	return humans;
}

static qboolean SV_Vote_HasSpawnedHuman (const client_t *exclude_cl)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return false;
	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	for (i = 0; i < max_ci; i++)
	{
		const client_t *cl = &svs.clients[i];
		if (cl == exclude_cl)
			continue;
		if (cl->state != cs_spawned)
			continue;
		if (SV_Vote_IsBotClient (cl))
			continue;
		return true;
	}
	return false;
}

static qboolean SV_Vote_IsTrackableOptionCvar (const cvar_t *cv)
{
	if (!cv || !cv->name || !cv->name[0])
		return false;
	if (!KP_Vote_IsSafeServerCvar (cv->name, "1"))
		return false;
	if (cv->flags & CVAR_NOSET)
		return false;
	if ((cv->flags & CVAR_LATCH) && !SV_Vote_IsAllowedLatchedCvar (cv->name))
		return false;
	return true;
}

static qboolean SV_Vote_IsEmptyResetOnlyCvar (const cvar_t *cv)
{
	if (!cv || !cv->name || !cv->name[0])
		return false;
	if (cv->flags & CVAR_NOSET)
		return false;
	return (Q_stricmp (cv->name, "password") == 0
		|| Q_stricmp (cv->name, "cheats") == 0) ? true : false;
}

static qboolean SV_Vote_IsEmptyResetTrackable (const cvar_t *cv)
{
	return (SV_Vote_IsTrackableOptionCvar (cv) || SV_Vote_IsEmptyResetOnlyCvar (cv)) ? true : false;
}

static const char *SV_Vote_LookupSettingFallback (const char *name)
{
	int i;
	if (!name || !name[0])
		return "0";
	if (Q_stricmp (name, "g_weapon_cancel") == 0)
		return "1";
	for (i = 0; i < NUM_SV_VOTE_SETTINGS; i++)
	{
		if (Q_stricmp (s_sv_vote_settings[i].cvar, name) == 0 && s_sv_vote_settings[i].fallback)
			return s_sv_vote_settings[i].fallback;
	}
	return "0";
}

static void SV_Vote_StoreOptionDefault (const char *name, const char *val)
{
	int i;

	if (!name || !name[0] || sv_vote_opt_default_count >= SV_VOTE_MAX_OPT_DEFAULTS)
		return;
	for (i = 0; i < sv_vote_opt_default_count; i++)
	{
		if (Q_stricmp (sv_vote_opt_defaults[i].name, name) == 0)
			return;
	}
	VoteStrCpy (sv_vote_opt_defaults[sv_vote_opt_default_count].name, name,
		sizeof(sv_vote_opt_defaults[0].name));
	VoteStrCpy (sv_vote_opt_defaults[sv_vote_opt_default_count].value, val ? val : "",
		sizeof(sv_vote_opt_defaults[0].value));
	sv_vote_opt_default_count++;
}

static void SV_Vote_UpdateOptionDefault (const char *name, const char *val)
{
	int i;

	if (!name || !name[0])
		return;
	for (i = 0; i < sv_vote_opt_default_count; i++)
	{
		if (Q_stricmp (sv_vote_opt_defaults[i].name, name) == 0)
		{
			VoteStrCpy (sv_vote_opt_defaults[i].value, val ? val : "",
				sizeof(sv_vote_opt_defaults[0].value));
			return;
		}
	}
	SV_Vote_StoreOptionDefault (name, val);
}

static void SV_Vote_ClearOptionDefaults (void)
{
	sv_vote_opt_default_count = 0;
	sv_vote_opt_defaults_captured = false;
	sv_vote_opt_defaults_gamedir[0] = 0;
	sv_vote_had_humans = false;
	sv_vote_reconnect_grace = false;
	sv_vote_reconnect_grace_started = false;
	sv_vote_reconnect_grace_start_ms = 0;
}

static void SV_Vote_EnsureDefaultsCaptured (void)
{
	const char *gdir;
	cvar_t *cv;

	if (sv.state != ss_game)
		return;

	gdir = FS_Gamedir ();
	if (!gdir)
		gdir = "";

	if (sv_vote_opt_defaults_captured)
	{
		/* Keep original server.cfg defaults across same-gamedir map changes and
		 * latched-cvar Game DLL reloads (SV_InitGame reallocates svs.clients). */
		if (strcmp (sv_vote_opt_defaults_gamedir, gdir) == 0)
			return;
		SV_Vote_ClearOptionDefaults ();
	}

	sv_vote_opt_defaults_captured = true;
	VoteStrCpy (sv_vote_opt_defaults_gamedir, gdir, sizeof(sv_vote_opt_defaults_gamedir));

	for (cv = cvar_vars; cv; cv = cv->next)
	{
		if (SV_Vote_IsEmptyResetTrackable (cv))
			SV_Vote_StoreOptionDefault (cv->name, cv->string ? cv->string : "");
	}
}

void SV_Vote_OnMapLoaded (void)
{
	cvar_t *grav;

	if (sv.state != ss_game)
		return;

	SV_Vote_EnsureDefaultsCaptured ();

	/* Map worldspawn sets sv_gravity per map (e.g. 375 on team_embm_b10, 800 on
	 * stock maps). Refresh sv_gravity's baseline after SpawnEntities so emptying
	 * the server restores the current map's gravity rather than the boot map's. */
	grav = Cvar_FindVar ("sv_gravity");
	if (grav && SV_Vote_IsTrackableOptionCvar (grav))
		SV_Vote_UpdateOptionDefault ("sv_gravity", grav->string ? grav->string : "800");
}

static void SV_Vote_RecordPreVoteDefault (const char *name)
{
	cvar_t *cv;

	if (!name || !name[0])
		return;
	cv = Cvar_FindVar (name);
	if (cv)
	{
		if (SV_Vote_IsTrackableOptionCvar (cv))
			SV_Vote_StoreOptionDefault (cv->name, cv->string ? cv->string : "");
	}
	else if (KP_Vote_IsSafeServerCvar (name, "1"))
	{
		SV_Vote_StoreOptionDefault (name, SV_Vote_LookupSettingFallback (name));
	}
}

static void SV_Vote_RestoreOptionDefaults (void)
{
	int i, restored = 0;
	qboolean needs_map_reload = false;

	if (!sv_vote_opt_defaults_captured || sv_vote_opt_default_count <= 0)
		return;

	for (i = 0; i < sv_vote_opt_default_count; i++)
	{
		const sv_vote_opt_default_t *def = &sv_vote_opt_defaults[i];
		cvar_t *cv = Cvar_FindVar (def->name);
		const char *effective;

		if (!cv || !SV_Vote_IsEmptyResetTrackable (cv))
			continue;

		effective = (cv->latched_string && cv->latched_string[0])
			? cv->latched_string
			: (cv->string ? cv->string : "");

		if (strcmp (effective, def->value) != 0)
		{
			Cvar_Set (def->name, def->value);
			restored++;
			if ((cv->flags & CVAR_LATCH) && strcmp (cv->string ? cv->string : "", def->value) != 0)
				needs_map_reload = true;
		}
	}

	if (restored > 0)
	{
		Com_Printf ("Server empty (no humans): restored %d voteable option(s) to configured defaults.\n",
			LOG_SERVER, restored);
	}
	if (needs_map_reload && sv.state == ss_game && sv.name[0])
	{
		Com_Printf ("Server empty (no humans): reloading '%s' to apply restored latched setting(s).\n",
			LOG_SERVER, sv.name);
		Cbuf_AddText (va ("map \"%s\"\n", sv.name));
	}
}

static void SV_Vote_CheckEmptyReset (const client_t *exclude_cl)
{
	int humans;

	if (sv.state != ss_game)
		return;

	SV_Vote_EnsureDefaultsCaptured ();
	humans = SV_Vote_CountHumans (exclude_cl);
	if (humans > 0)
	{
		sv_vote_had_humans = true;
		if (sv_vote_reconnect_grace && SV_Vote_HasSpawnedHuman (exclude_cl))
		{
			sv_vote_reconnect_grace = false;
			sv_vote_reconnect_grace_started = false;
		}
		return;
	}

	if (!sv_vote_had_humans)
		return;

	/* Post-map-change / reconnect grace window: never treat transient reconnect states
	 * (SV_SpawnServer, latched-cvar SV_InitGame reload, or PAK-download reconnect) as
	 * an empty server until SV_VOTE_RECONNECT_GRACE_MS has elapsed with 0 humans. */
	if (sv_vote_reconnect_grace)
	{
		int now = Sys_Milliseconds ();
		if (!sv_vote_reconnect_grace_started)
		{
			sv_vote_reconnect_grace_started = true;
			sv_vote_reconnect_grace_start_ms = now;
			return;
		}
		if ((now - sv_vote_reconnect_grace_start_ms) < SV_VOTE_RECONNECT_GRACE_MS)
			return;
		sv_vote_reconnect_grace = false;
		sv_vote_reconnect_grace_started = false;
	}

	sv_vote_had_humans = false;
	SV_Vote_RestoreOptionDefaults ();
}

qboolean SV_Vote_PendingEmptyReset (void)
{
	return (sv_vote_had_humans && sv_vote_reconnect_grace) ? true : false;
}

void SV_Vote_Init (void)
{
	sv_allow_vote = Cvar_Get ("sv_allow_vote", "1", CVAR_ARCHIVE);
	sv_allow_vote_server = Cvar_Get ("sv_allow_vote_server", "1", CVAR_ARCHIVE);
	sv_vote_duration = Cvar_Get ("sv_vote_duration", "30", CVAR_ARCHIVE);
	sv_vote_maplist = Cvar_Get ("sv_vote_maplist", "", CVAR_ARCHIVE);
	sv_vote_servers = Cvar_Get ("sv_vote_servers", "", CVAR_ARCHIVE);
	SV_Vote_ClearOptionDefaults ();
	SV_Vote_Reset ();
}

void SV_Vote_Reset (void)
{
	memset (&sv_vote, 0, sizeof(sv_vote));
	SV_Vote_TextMenuResetAll ();
	sv_vote_map_counted = false;
	if (sv_vote_scan_active)
		SV_Vote_AbortScan ();
	/* Arm a reconnect grace window on map change / game-DLL reload whenever humans were
	 * active so voted server options persist across level transitions. */
	if (sv_vote_had_humans)
	{
		sv_vote_reconnect_grace = true;
		sv_vote_reconnect_grace_started = false;
		sv_vote_reconnect_grace_start_ms = 0;
	}
}

void SV_Vote_ClientBegin (client_t *cl)
{
	if (!cl)
		return;

	cl->vote_map_cursor = -1;
	cl->vote_map_req_hash = 0u;
	SV_Vote_TextMenuClearSlot (cl);
	SV_Vote_EnsureDefaultsCaptured ();
	if (!SV_Vote_IsBotClient (cl))
	{
		sv_vote_had_humans = true;
		sv_vote_reconnect_grace = false;
		sv_vote_reconnect_grace_started = false;
	}
	if (!cl->has_vote_proto)
		return;

	/* Warm disk-cached map metadata on spawn so vcfg carries the live maplist CRC32 immediately. */
	if (!sv_allow_vote || sv_allow_vote->intvalue != 0)
		SV_Vote_StartMapCache ();
	SV_Vote_SendConfig (cl);
	if (sv_vote.active)
		SV_Vote_Evaluate ();
}

void SV_Vote_ClientDrop (client_t *cl)
{
	int slot;

	if (!cl || !svs.clients)
		return;
	cl->has_vote_proto = false;
	cl->has_vote_mapcat = false;
	cl->vote_map_cursor = -1;
	cl->vote_map_req_hash = 0u;
	SV_Vote_TextMenuClearSlot (cl);

	slot = (int)(cl - svs.clients);
	if (slot >= 0 && slot < KP_VOTE_MAX_VOTERS)
		sv_vote.choices[slot] = KP_VOTE_NONE;

	/* kpded2 sets ping == -2 in ClientLoadNewPAK right before dropping to reconnect for a PAK. */
	if (cl->edict && cl->edict->client && cl->edict->client->ping == -2 && sv_vote_had_humans)
	{
		sv_vote_reconnect_grace = true;
		sv_vote_reconnect_grace_started = false;
		sv_vote_reconnect_grace_start_ms = 0;
	}

	if (sv_vote.active)
		SV_Vote_Evaluate ();
	SV_Vote_CheckEmptyReset (cl);
}

void SV_Vote_Frame (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;

	SV_Vote_CheckEmptyReset (NULL);

	if ((sv_allow_vote && sv_allow_vote->modified)
		|| (sv_allow_vote_server && sv_allow_vote_server->modified))
	{
		if (sv_allow_vote)
			sv_allow_vote->modified = false;
		if (sv_allow_vote_server)
			sv_allow_vote_server->modified = false;
		SV_Vote_BroadcastConfig ();
	}

	SV_Vote_StepMapScan ();

	max_ci = maxclients->intvalue;

	/* Count this map load once when at least one human (non-'+'-bot) player is spawned */
	if (!sv_vote_map_counted && sv.state == ss_game && sv.name[0])
	{
		for (i = 0; i < max_ci; i++)
		{
			const client_t *c = &svs.clients[i];
			if (c->state == cs_spawned && !SV_Vote_IsBotClient (c))
			{
				sv_vote_map_counted = true;
				SV_Vote_RecordMapPlay (sv.name);
				break;
			}
		}
	}

	for (i = 0; i < max_ci; i++)
	{
		if (svs.clients[i].vote_map_cursor >= 0)
			SV_Vote_PumpMapList (&svs.clients[i]);
	}

	SV_Vote_TextMenuFrame ();

	if (sv_vote.pending_move)
	{
		if (svs.realtime >= sv_vote.pending_move_ms)
		{
			char addr[KP_VOTE_ADDR_LEN];
			VoteStrCpy (addr, sv_vote.pending_move_addr, sizeof(addr));
			sv_vote.pending_move = false;
			SV_BroadcastPrintf (PRINT_HIGH, "Moving all players to %s...\n", addr);
			SV_Vote_MoveAllClients (addr);
		}
		return;
	}

	if (!sv_vote.active)
		return;

	if (svs.realtime - sv_vote.start_ms >= sv_vote.duration_ms)
	{
		kp_vote_voter_t voters[KP_VOTE_MAX_VOTERS];
		kp_vote_tally_t tally;
		int mc = max_ci > KP_VOTE_MAX_VOTERS ? KP_VOTE_MAX_VOTERS : max_ci;

		SV_Vote_BuildVoters (voters, mc);
		KP_Vote_ComputeTally (voters, mc, &tally);
		SV_BroadcastPrintf (PRINT_HIGH, "Vote timed out (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_TIMEOUT, &tally);
		sv_vote.active = false;
		SV_Vote_TextMenuOnVoteEnded ();
		return;
	}

	{
		int act = 0, spec = 0;
		for (i = 0; i < max_ci; i++)
		{
			if (svs.clients[i].state >= cs_connected
				&& !SV_Vote_IsBotClient (&svs.clients[i]))
			{
				if (SV_Vote_IsSpectator (&svs.clients[i]))
					spec++;
				else
					act++;
			}
		}
		if (act != sv_vote.last_active_players || spec != sv_vote.last_spec_players)
			SV_Vote_Evaluate ();
	}
}

qboolean SV_Vote_HandlePatchCmd (client_t *cl)
{
	const char *sub;

	if (!cl || Cmd_Argc () < 2)
		return false;

	sub = Cmd_Argv (1);
	if (strcmp (sub, "vmaps") == 0)
	{
		cl->has_vote_proto = true;
		if (Cmd_Argc () >= 3 && atoi (Cmd_Argv (2)) >= 2)
			cl->has_vote_mapcat = true;
		cl->vote_map_req_hash = (Cmd_Argc () >= 4) ? (unsigned int)strtoul (Cmd_Argv (3), NULL, 16) : 0u;
		SV_Vote_StartMapCache ();
		SV_Vote_SendConfig (cl);
		cl->vote_map_cursor = 0;
		return true;
	}
	if (strcmp (sub, "vcall") == 0 && Cmd_Argc () >= 3)
	{
		const char *kind = Cmd_Argv (2);
		const char *arg = (Cmd_Argc () >= 4) ? Cmd_Argv (3) : "";

		cl->has_vote_proto = true;
		if (Q_stricmp (kind, "map") == 0)
			SV_Vote_Call (cl, KP_VKIND_MAP, arg, NULL);
		else if (Q_stricmp (kind, "kick") == 0)
			SV_Vote_Call (cl, KP_VKIND_KICK, arg, NULL);
		else if (Q_stricmp (kind, "restart") == 0)
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		else if (Q_stricmp (kind, "server") == 0)
		{
			char label[KP_VOTE_SERVER_NAME_LEN];
			SV_Vote_JoinArgs (4, label, sizeof(label));
			SV_Vote_Call (cl, KP_VKIND_SERVER, arg, label);
		}
		else if ((Q_stricmp (kind, "cvar") == 0 || Q_stricmp (kind, "set") == 0) && Cmd_Argc () >= 5)
		{
			char val[64];
			SV_Vote_JoinArgs (4, val, sizeof(val));
			SV_Vote_Call (cl, KP_VKIND_CVAR, arg, val);
		}
		return true;
	}
	if (strcmp (sub, "vcast") == 0 && Cmd_Argc () >= 3)
	{
		const char *val = Cmd_Argv (2);
		if (Q_stricmp (val, "yes") == 0)
			SV_Vote_Cast (cl, KP_VOTE_YES);
		else if (Q_stricmp (val, "no") == 0)
			SV_Vote_Cast (cl, KP_VOTE_NO);
		else if (Q_stricmp (val, "abstain") == 0)
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
		return true;
	}
	return false;
}

qboolean SV_Vote_HandleClientCmd (client_t *cl)
{
	const char *cmd;

	if (!cl || Cmd_Argc () < 1)
		return false;

	cmd = Cmd_Argv (0);

	if (Q_stricmp (cmd, "votecommands") == 0 || Q_stricmp (cmd, "votecmds") == 0)
	{
		SV_Vote_TextMenuClose (cl, true);
		SV_Vote_PrintCommands (cl);
		return true;
	}

	if (Q_stricmp (cmd, "vote") == 0 && Cmd_Argc () == 1)
	{
		if (!sv_allow_vote || !sv_allow_vote->intvalue)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Voting is disabled on this server.\n");
			return true;
		}
		if (cl->has_vote_proto)
		{
			/* Current KPX clients intercept bare 'vote' locally; this opens F4 on older KPX clients too. */
			SV_Vote_Stuff (cl, "votemenu\n");
			return true;
		}
		if (SV_Vote_TextMenuActive (cl))
			SV_Vote_TextMenuClose (cl, true);
		else
			SV_Vote_TextMenuOpen (cl);
		return true;
	}

	if (sv_vote.active)
	{
		if (Q_stricmp (cmd, "yes") == 0)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Cast (cl, KP_VOTE_YES);
			return true;
		}
		if (Q_stricmp (cmd, "no") == 0)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Cast (cl, KP_VOTE_NO);
			return true;
		}
		if (Q_stricmp (cmd, "abstain") == 0)
		{
			SV_Vote_TextMenuClose (cl, true);
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
			return true;
		}
		if (Q_stricmp (cmd, "vote") == 0 && Cmd_Argc () >= 2)
		{
			const char *v = Cmd_Argv (1);
			if (Q_stricmp (v, "yes") == 0)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_Cast (cl, KP_VOTE_YES);
				return true;
			}
			if (Q_stricmp (v, "no") == 0)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_Cast (cl, KP_VOTE_NO);
				return true;
			}
			if (Q_stricmp (v, "abstain") == 0)
			{
				SV_Vote_TextMenuClose (cl, true);
				SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
				return true;
			}
		}
	}

	if (Q_stricmp (cmd, "votemap") == 0)
	{
		if ((!sv_allow_vote || !sv_allow_vote->intvalue)
			&& (KP_Vote_IsCrashGamedir (FS_Gamedir ())
				|| KP_Vote_IsCrashGamedir (Cvar_VariableString ("game"))))
		{
			return false; /* Let Crash's native Cmd_ChangeMap_f handle votemap when engine voting is disabled */
		}
		SV_Vote_TextMenuClose (cl, true);
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: votemap <mapname>\n");
			return true;
		}
		SV_Vote_Call (cl, KP_VKIND_MAP, Cmd_Argv (1), NULL);
		return true;
	}
	if (Q_stricmp (cmd, "voteserver") == 0 || Q_stricmp (cmd, "votemove") == 0)
	{
		char label[KP_VOTE_SERVER_NAME_LEN];
		const char *arg;
		SV_Vote_TextMenuClose (cl, true);
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: voteserver <address:port> [name]\n");
			if (SV_Vote_CanSwitchServers ())
			{
				int i;
				SV_ClientPrintf (cl, PRINT_HIGH, "Configured servers (use: voteserver <#>):\n");
				for (i = 0; i < sv_vote_cfg_server_count; i++)
					SV_ClientPrintf (cl, PRINT_HIGH, "  %d. %s (%s)\n",
						i + 1, sv_vote_cfg_servers[i].label, sv_vote_cfg_servers[i].addr);
			}
			return true;
		}
		arg = Cmd_Argv (1);
		if (SV_Vote_CanSwitchServers ())
		{
			const char *p = arg;
			qboolean all_digits = (arg[0] != 0) ? true : false;
			while (*p)
			{
				if (*p < '0' || *p > '9')
				{
					all_digits = false;
					break;
				}
				p++;
			}
			if (all_digits)
			{
				int idx = atoi (arg);
				if (idx >= 1 && idx <= sv_vote_cfg_server_count)
				{
					SV_Vote_Call (cl, KP_VKIND_SERVER, sv_vote_cfg_servers[idx - 1].addr,
						sv_vote_cfg_servers[idx - 1].label);
					return true;
				}
			}
		}
		SV_Vote_JoinArgs (2, label, sizeof(label));
		SV_Vote_Call (cl, KP_VKIND_SERVER, arg, label);
		return true;
	}
	if (Q_stricmp (cmd, "votekick") == 0)
	{
		char target[64];
		SV_Vote_TextMenuClose (cl, true);
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: votekick <slot or player name>\n");
			return true;
		}
		SV_Vote_JoinArgs (1, target, sizeof(target));
		SV_Vote_Call (cl, KP_VKIND_KICK, target, NULL);
		return true;
	}
	if (Q_stricmp (cmd, "voterestart") == 0)
	{
		SV_Vote_TextMenuClose (cl, true);
		SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		return true;
	}
	if (Q_stricmp (cmd, "voteset") == 0 || Q_stricmp (cmd, "votecvar") == 0)
	{
		char val[64];
		SV_Vote_TextMenuClose (cl, true);
		if (Cmd_Argc () < 3)
		{
			SV_Vote_PrintOptionsList (cl);
			return true;
		}
		SV_Vote_JoinArgs (2, val, sizeof(val));
		SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (1), val);
		return true;
	}
	if (Q_stricmp (cmd, "vote") == 0 && Cmd_Argc () >= 2
		&& (Q_stricmp (Cmd_Argv (1), "set") == 0 || Q_stricmp (Cmd_Argv (1), "cvar") == 0))
	{
		char val[64];
		SV_Vote_TextMenuClose (cl, true);
		if (Cmd_Argc () < 4)
		{
			SV_Vote_PrintOptionsList (cl);
			return true;
		}
		SV_Vote_JoinArgs (3, val, sizeof(val));
		SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (2), val);
		return true;
	}
	if (Q_stricmp (cmd, "callvote") == 0)
	{
		const char *kind;
		SV_Vote_TextMenuClose (cl, true);
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: callvote <map <name> | server <addr:port> [name] | kick <player> | restart | set <cvar> <value>>\n");
			return true;
		}
		kind = Cmd_Argv (1);
		if (Q_stricmp (kind, "map") == 0 && Cmd_Argc () >= 3)
			SV_Vote_Call (cl, KP_VKIND_MAP, Cmd_Argv (2), NULL);
		else if ((Q_stricmp (kind, "server") == 0 || Q_stricmp (kind, "move") == 0) && Cmd_Argc () >= 3)
		{
			char label[KP_VOTE_SERVER_NAME_LEN];
			SV_Vote_JoinArgs (3, label, sizeof(label));
			SV_Vote_Call (cl, KP_VKIND_SERVER, Cmd_Argv (2), label);
		}
		else if (Q_stricmp (kind, "kick") == 0 && Cmd_Argc () >= 3)
		{
			char target[64];
			SV_Vote_JoinArgs (2, target, sizeof(target));
			SV_Vote_Call (cl, KP_VKIND_KICK, target, NULL);
		}
		else if (Q_stricmp (kind, "restart") == 0)
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		else if ((Q_stricmp (kind, "set") == 0 || Q_stricmp (kind, "cvar") == 0) && Cmd_Argc () >= 4)
		{
			char val[64];
			SV_Vote_JoinArgs (3, val, sizeof(val));
			SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (2), val);
		}
		else
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: callvote <map <name> | server <addr:port> [name] | kick <player> | restart | set <cvar> <value>>\n");
		return true;
	}

	if (SV_Vote_TextMenuHandleCmd (cl))
		return true;

	return false;
}

/*
 * Release lazily heap-allocated vote catalog, scan, disk-cache, and play-count
 * tables (~2.37 MB) when entering near-free idle mode or shutting down.
 * Flushes any dirty disk-cache entries first and never disrupts an active vote.
 */
void SV_Vote_PurgeTransient (void)
{
	int i;

	if (sv_vote.active)
		return;

	SV_Vote_SaveDiskCache ();
	SV_Vote_AbortScan ();

	if (svs.clients && maxclients)
	{
		int max_ci = maxclients->intvalue;
		if (max_ci > 256)
			max_ci = 256;
		for (i = 0; i < max_ci; i++)
		{
			svs.clients[i].vote_map_cursor = -1;
			svs.clients[i].vote_map_req_hash = 0u;
		}
	}

	free (sv_vote_maps);
	sv_vote_maps = NULL;
	sv_vote_map_count = 0;
	sv_vote_map_hash = 0u;
	sv_vote_cache_valid = false;
	sv_vote_cache_explicit_hash = 0u;

	free (sv_vote_scan_all);
	sv_vote_scan_all = NULL;
	sv_vote_scan_all_count = 0;

	free (sv_vote_dc);
	sv_vote_dc = NULL;
	free (sv_vote_dc_hash);
	sv_vote_dc_hash = NULL;
	sv_vote_dc_count = 0;
	sv_vote_dc_loaded = false;
	sv_vote_dc_dirty = false;
	sv_vote_dc_gamedir[0] = 0;

	free (sv_vote_plays);
	sv_vote_plays = NULL;
	sv_vote_play_count = 0;
	sv_vote_plays_loaded = false;
	sv_vote_plays_gamedir[0] = 0;
}

#endif /* KINGPIN */
