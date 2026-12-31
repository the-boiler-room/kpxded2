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

#include "server.h"
#include "sv_kpnp_bridge.h"
#include "sv_plugin.h"

#ifdef _WIN32
#include <process.h>
#endif

extern	time_t	server_start_time;

server_static_t	svs;				// persistant server info
server_t		sv;					// local server

static qboolean	sv_kpx_load_overflow = false;

void SV_FreeLevelBuffers (void)
{
	SV_PurgeTickEntities ();
	free (sv.models);
	sv.models = NULL;
	free (sv.configstrings);
	sv.configstrings = NULL;
	sv.dlconfigstrings = NULL;
	free (sv.kpx_baselines);
	sv.kpx_baselines = NULL;
}

void SV_AllocLevelBuffers (qboolean kpx_active)
{
	kpx_caps_t	caps;

	SV_FreeLevelBuffers ();
	if (kpx_active)
		KPX_CapsInitExtended (&caps);
	else
		KPX_CapsInitStock (&caps);

	sv.kpx_active = kpx_active;
	sv.kpx_caps = caps;

	sv.models = (struct cmodel_s **)calloc ((size_t)caps.max_models, sizeof(struct cmodel_s *));
	sv.configstrings = (char (*)[MAX_QPATH])calloc ((size_t)(caps.max_configstrings + caps.max_images), MAX_QPATH);
	sv.dlconfigstrings = sv.configstrings + caps.max_configstrings;

	if (kpx_active)
		sv.kpx_baselines = (entity_state_t *)calloc ((size_t)caps.max_edicts, sizeof(entity_state_t));

	if (!sv.models || !sv.configstrings || (kpx_active && !sv.kpx_baselines))
		Com_Error (ERR_FATAL, "SV_AllocLevelBuffers: out of memory");
}

static qboolean SV_WorldspawnRequestsKPX (const char *entstr)
{
	const char	*p = entstr;
	char		key[64], val[64];

	if (!p)
		return false;

	/* Parse only the first entity block (worldspawn) */
	while (*p && *p != '{')
		p++;
	if (*p != '{')
		return false;
	p++;

	while (*p)
	{
		size_t n;
		while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
			p++;
		if (*p == '}' || !*p)
			break;
		if (*p != '"')
		{
			while (*p && *p != '\n' && *p != '}')
				p++;
			continue;
		}
		p++;
		n = 0;
		while (*p && *p != '"' && n + 1 < sizeof(key))
			key[n++] = *p++;
		key[n] = 0;
		while (*p && *p != '"')
			p++;
		if (*p == '"')
			p++;

		while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
			p++;
		if (*p != '"')
			continue;
		p++;
		n = 0;
		while (*p && *p != '"' && n + 1 < sizeof(val))
			val[n++] = *p++;
		val[n] = 0;
		while (*p && *p != '"')
			p++;
		if (*p == '"')
			p++;

		if ((!Q_stricmp (key, "kpx_only") || !Q_stricmp (key, "kpx_require") || !Q_stricmp (key, "kpx"))
			&& atoi (val) != 0)
			return true;
	}
	return false;
}

qboolean SV_MapRequiresKPX (server_state_t serverstate, const char **out_reason)
{
	if (out_reason)
		*out_reason = "";

	if (!svs.kpx_game_ex)
		return false;

	/* Legacy KPX v4 DLL without SetLevelMode stays fixed in P33 mode */
	if (!svs.kpx_set_level_mode)
	{
		if (out_reason)
			*out_reason = "kpx_v4_fixed";
		return true;
	}

	if (sv_kpx_force && sv_kpx_force->intvalue != 0)
	{
		if (out_reason)
			*out_reason = "sv_kpx_force";
		return true;
	}

	if (maxclients && maxclients->intvalue > MAX_CLIENTS)
	{
		if (out_reason)
			*out_reason = "maxclients > 256";
		return true;
	}

	if (serverstate == ss_game)
	{
		if (CM_IsQBSP ())
		{
			if (out_reason)
				*out_reason = "QBSP map";
			return true;
		}
		/*
		 * Do NOT promote standard IBSP v38 maps based on CM_WorldBounds():
		 * CMod_LoadSubmodels pads model[0] bounds by +-1 (turning 4095 into 4096),
		 * and many stock-playable IBSP maps have sky/outer brushes or compiler
		 * sentinel bounds (+-4096, +-8192, +-32768, +-99999) that load and play
		 * cleanly on Protocol 32 in kpded2 and stock/MH Kingpin clients.
		 * Genuine extended-world KPX maps use QBSP or worldspawn "kpx_only" "1".
		 */
		if (CM_NumInlineModels >= 254)
		{
			if (out_reason)
				*out_reason = "inline models >= 254";
			return true;
		}
		if (CM_NumAreas () > MAX_MAP_AREAS)
		{
			if (out_reason)
				*out_reason = "areas > 256";
			return true;
		}
		if (SV_WorldspawnRequestsKPX (CM_EntityString ()))
		{
			if (out_reason)
				*out_reason = "worldspawn kpx_only";
			return true;
		}
	}

	return false;
}

/*
================
SV_FindIndex

================
*/
int SV_FindIndex (const char *name, int start, int maxIndex, qboolean create)
{
	int		i;
	int		cs_sounds = sv.kpx_active ? sv.kpx_caps.cs_sounds : CS_SOUNDS;
	int		cs_models = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;
	int		cs_items = sv.kpx_active ? sv.kpx_caps.cs_items : CS_ITEMS;
	int		cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
	int		cs_lights = sv.kpx_active ? sv.kpx_caps.cs_lights : CS_LIGHTS;
	int		cs_general = sv.kpx_active ? sv.kpx_caps.cs_general : CS_GENERAL;
	int		max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;
	int		max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;
	int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
	
	if (!name || !name[0])
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: SV_FindIndex: NULL or empty name, ignored\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG);

		if (sv_gamedebug->intvalue >= 3)
			Sys_DebugBreak ();
		return 0;
	}

	for (i=1 ; i<maxIndex && sv.configstrings[start+i][0] ; i++)
	{
		if (!strcmp(sv.configstrings[start+i], name)) {
			return i;
		}
	}

	if (!create)
		return 0;

	if (i == maxIndex) {
		/* 2-pass P32 -> P33 auto-promotion when map precaches exceed stock limits */
		if (sv.state == ss_loading && !sv.kpx_active && svs.kpx_game_ex && svs.kpx_set_level_mode)
		{
			sv_kpx_load_overflow = true;
			return 0;
		}
		Com_Printf ("ERROR: Ran out of configstrings while attempting to add '%s' (%d,%d)\n", LOG_SERVER|LOG_ERROR, name, start, maxIndex);
		Com_Printf ("Dumping configstrings in use to 'configstrings.txt'...", LOG_SERVER|LOG_ERROR);
		{
			FILE *cs;
			cs = fopen ("configstrings.txt", "wb");
			if (!cs) {
				Com_Printf ("failed.\n", LOG_SERVER|LOG_ERROR);
			} else {
				fprintf (cs, "configstring dump:\n\nCS_SOUNDS:\n");
				for (i = cs_sounds; i < cs_sounds+max_sounds; i++)
					fprintf (cs, "%i: %s\n", i, sv.configstrings[i]);

				fprintf (cs, "\nCS_MODELS:\n");
				for (i = cs_models; i < cs_models+max_models; i++)
					fprintf (cs, "%i: %s\n", i, sv.configstrings[i]);

				fprintf (cs, "\nCS_ITEMS:\n");
				for (i = cs_items; i < cs_items+MAX_ITEMS; i++)
					fprintf (cs, "%i: %s\n", i, sv.configstrings[i]);

				fprintf (cs, "\nCS_IMAGES:\n");
				for (i = cs_images; i < cs_images+max_images; i++)
					fprintf (cs, "%i: %s\n", i, sv.configstrings[i]);

				fprintf (cs, "\nCS_LIGHTS:\n");
				for (i = cs_lights; i < cs_lights+MAX_LIGHTSTYLES; i++)
					fprintf (cs, "%i: %s\n", i, sv.configstrings[i]);

				fprintf (cs, "\nCS_GENERAL:\n");
				for (i = cs_general; i < cs_general+MAX_GENERAL; i++)
					fprintf (cs, "%i: %s\n", i, sv.configstrings[i]);

				fclose (cs);
				Com_Printf ("done.\n", LOG_SERVER|LOG_ERROR);
			}
		}
		Com_Error (ERR_GAME, "SV_FindIndex: overflow finding index for %s", name);
	}

	strncpy (sv.configstrings[start+i], name, sizeof(sv.configstrings[i])-1);

	if (sv.state != ss_loading)
	{	// send the update to everyone

		//r1: why clear?
		//SZ_Clear (&sv.multicast);
		if (sv.state == ss_game)
			SV_KPNP_OnConfigstring (start+i, sv.configstrings[start+i]);

		MSG_BeginWriting (svc_configstring);
		MSG_WriteShort (start+i);
		MSG_WriteString (sv.configstrings[start+i]);
		SV_Multicast (NULL, MULTICAST_ALL_R);
		return i;
	}

	return i;
}


#if KINGPIN
/*
	MH: The unpatched Kingpin client can download models/skins/maps/textures but its
	support for sounds/images/skies is broken. The broken image download support can
	be taken advantage of though to allow those things to be downloaded, which is what
	the code below does. The "imageindex" function can be used by the game to add any
	files to the downloadable list (only files starting with "/pics/" will be added
	to the image list).
	
	When a client connects,	the server sends the downloadable files list in place
	of the image list. The image list is then sent when the client has finished
	connecting.
*/

qboolean SV_IsBlockedDownloadExt (const char *name)
{
	static const char *blocked_exts[] = {
		"dll", "exe", "bat", "cmd", "com", "msi", "ps1", "vbs",
		"js", "scr", "pif", "reg", "sys", "ocx", "cpl", "lnk", "hta", "so", "sh", NULL
	};
	const char *ext;
	int i;

	if (!name || !name[0])
		return true;
	ext = strrchr(name, '.');
	if (!ext)
		return false;
	ext++;
	for (i = 0; blocked_exts[i]; i++)
	{
		if (!Q_stricmp(ext, blocked_exts[i]))
			return true;
	}
	return false;
}

qboolean SV_ParseModStackPath (const char *path, char *moddir, int moddir_size, const char **relpath_out)
{
	int count, i, best_idx = -1;
	size_t best_len = 0;
	const char *p, *rel;

	if (moddir && moddir_size > 0)
		moddir[0] = 0;
	if (relpath_out)
		*relpath_out = NULL;
	if (!path || path[0] != '@')
		return false;

	p = path + 1;
	count = FS_GetPackDirCount();
	for (i = 0; i < count; i++)
	{
		const char *m = FS_GetPackDir(i);
		size_t len;
		if (!m || !m[0])
			continue;
		len = strlen(m);
		if (len > best_len && !Q_strncasecmp(p, m, (int)len) && p[len] == '/')
		{
			best_len = len;
			best_idx = i;
		}
	}
	if (best_idx < 0)
		return false;

	rel = p + best_len + 1;
	if (!rel[0] || strstr(rel, "..") || strchr(rel, '\\') || strchr(rel, ':') || rel[0] == '/')
		return false;
	if (SV_IsBlockedDownloadExt(rel))
		return false;

	if (moddir && moddir_size > 0)
	{
		Q_strncpy(moddir, FS_GetPackDir(best_idx), (size_t)(moddir_size - 1));
		moddir[moddir_size - 1] = 0;
	}
	if (relpath_out)
		*relpath_out = rel;
	return true;
}

static void DownloadIndex(const char *name)
{
	char lwrname[MAX_QPATH], moddir[64], owner[64];
	const char *relpath = NULL;
	qboolean ismodpath = false;
	int i, max_dl;

	// only add to the downloadable files list during the map loading phase
	if (!allow_download->intvalue || sv.state != ss_loading)
		return;
	if (!name || !name[0] || strlen(name) >= sizeof(lwrname))
		return;
	strcpy(lwrname, name);
	Q_strlwr(lwrname);

	if (strstr(lwrname, ".."))
	{
		Com_Printf("WARNING: '%s' will not be downloadable.\n", LOG_SERVER | LOG_WARNING, lwrname);
		return;
	}

	if (SV_IsBlockedDownloadExt(lwrname))
	{
		Com_Printf ("WARNING: '%s' will not be downloadable because its file type is blocked.\n", LOG_SERVER|LOG_WARNING, lwrname);
		return;
	}

	if (lwrname[0] == '@')
	{
		size_t rlen;
		qboolean ispak;

		if (!SV_ParseModStackPath(lwrname, moddir, sizeof(moddir), &relpath))
			return;
		if (FS_OpenFileInModDir(moddir, relpath, NULL, HANDLE_NONE, NULL) <= 0)
			return;
		rlen = strlen(relpath);
		ispak = (rlen == 8 && !strncmp(relpath, "pak", 3) && relpath[3] >= '0' && relpath[3] <= '9' && !strcmp(relpath + 4, ".pak"));
		if (!ispak && lastpakfile)
			return;
		ismodpath = true;
	}
	else
	{
		if (!strchr(lwrname, '/') && !Cvar_VariableString("clientdir")[0])
		{
			Com_Printf ("WARNING: '%s' will not be downloadable because it is not in a subdirectory.\n", LOG_SERVER|LOG_WARNING, lwrname);
			return;
		}

		// don't add files that are in a PAK
		if (FS_LoadFile(lwrname, NULL) > 0 && lastpakfile)
			return;
	}

	max_dl = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;

	for (i=0; i<max_dl && sv.dlconfigstrings[i][0]; i++)
		if (!strcmp(sv.dlconfigstrings[i], lwrname))
			return;
	if (i == max_dl)
	{
		Com_Printf ("WARNING: Ran out of download configstrings while attempting to add '%s'\n", LOG_SERVER|LOG_WARNING, lwrname);
		return;
	}

	strcpy(sv.dlconfigstrings[i], lwrname);

	if (!ismodpath && FS_FindFileOwnerModDir(lwrname, owner, sizeof(owner)))
	{
		if (1 + strlen(owner) + 1 + strlen(lwrname) < sizeof(lwrname))
			DownloadIndex(va("@%s/%s", owner, lwrname));
	}
}

int EXPORT SV_ModelIndex (const char *name)
{
	char lwrname[MAX_QPATH];
	int cs_models = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;
	int max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;

	if (!name || !name[0] || strlen(name) >= sizeof(sv.configstrings[0]))
		return 0;
	strcpy(lwrname, name);
	Q_strlwr(lwrname);
	if (sv.kpx_active && strcmp(lwrname, KPX_RESERVED_PLAYER_MODEL_NAME) == 0)
		return KPX_RESERVED_PLAYER_MODEL_INDEX;

	return SV_FindIndex (lwrname, cs_models, max_models, true);
}

int EXPORT SV_SoundIndex (const char *name)
{
	char lwrname[MAX_QPATH];
	int i;
	int cs_sounds = sv.kpx_active ? sv.kpx_caps.cs_sounds : CS_SOUNDS;
	int max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;

	if (!name || !name[0] || strlen(name) >= sizeof(lwrname))
		return 0;
	strcpy(lwrname, name);
	Q_strlwr(lwrname);

	i = SV_FindIndex (lwrname, cs_sounds, max_sounds, true);
	if (i && lwrname[0] != '*')
	{
		char buf[MAX_QPATH + 1];
		Com_sprintf(buf, sizeof(buf), "sound/%s", lwrname);
		DownloadIndex(buf);
	}

	// keep the "standing in lava/slime" sound index for sv_underwater_sound check
	if (!strcmp(name, "actors/player/male/fry.wav"))
		sv.snd_fry = i;

	return i;
}

int EXPORT SV_ImageIndex (const char *name)
{
	char lwrname[MAX_QPATH];
	int i;
	int cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
	int max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;

	if (!name || !name[0] || !strchr(name+1,'/') || strlen(name) >= sizeof(lwrname))
		return 0;
	strcpy(lwrname, name);
	Q_strlwr(lwrname);

	// Kingpin always begins image files with "/pics/"
	if (!strncmp(lwrname, "/pics/", 6))
		i = SV_FindIndex (lwrname, cs_images, max_images, true);
	else
		i = 0;
	DownloadIndex(lwrname[0] == '/' ? lwrname+1 : lwrname);
	return i;
}

int	EXPORT SV_SkinIndex(int modelindex, const char *name)
{
	char lwrname[MAX_QPATH];
	int i, len, len2;
	int cs_models = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;
	int cs_modelskins = sv.kpx_active ? sv.kpx_caps.cs_modelskins : CS_MODELSKINS;
	int max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;

	if ((uint32)modelindex >= (uint32)max_models)
		return 0;

	len = strlen(name);
	if (len != 3)
	{
		if (sv_gamedebug->intvalue)
		{
			Com_Printf("GAME WARNING: skinindex: Abnormal skin length (%d) for model %s\n", LOG_WARNING | LOG_GAMEDEBUG | LOG_SERVER, len, sv.configstrings[cs_models + modelindex]);
			if (sv_gamedebug->intvalue >= 3)
				Sys_DebugBreak();
		}
		if (len >= sizeof(lwrname))
			return 0;
	}
	strcpy(lwrname, name);
	Q_strlwr(lwrname);

	len2 = strlen(sv.configstrings[cs_modelskins + modelindex]);
	for (i = 0; i < len2; i += len)
		if (!strncmp(sv.configstrings[cs_modelskins + modelindex] + i, lwrname, len))
			return i;

	if (len2 + len >= MAX_QPATH)
	{
		Com_Printf("GAME ERROR: skinindex: Too many skins for model %s\n", LOG_ERROR | LOG_GAMEDEBUG | LOG_SERVER, sv.configstrings[cs_models + modelindex]);
		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak();
		return 0;
	}

	strcpy(sv.configstrings[cs_modelskins + modelindex] + len2, lwrname);

	if (sv.state != ss_loading)
	{
		if (sv.state == ss_game)
			SV_KPNP_OnConfigstring (cs_modelskins + modelindex, sv.configstrings[cs_modelskins + modelindex]);
		MSG_BeginWriting (svc_configstring);
		MSG_WriteShort (cs_modelskins + modelindex);
		MSG_WriteString (sv.configstrings[cs_modelskins + modelindex]);
		MSG_WriteByte (len);
		SV_Multicast (NULL, MULTICAST_ALL_R);
	}
	return i;
}
#else
int EXPORT SV_ModelIndex (const char *name)
{
	return SV_FindIndex (name, CS_MODELS, MAX_MODELS, true);
}

int EXPORT SV_SoundIndex (const char *name)
{
	return SV_FindIndex (name, CS_SOUNDS, MAX_SOUNDS, true);
}

int EXPORT SV_ImageIndex (const char *name)
{
	return SV_FindIndex (name, CS_IMAGES, MAX_IMAGES, true);
}
#endif

/*
=================
SV_CheckForSavegame
=================
*/
static void SV_CheckForSavegame (void)
{
	char		name[MAX_OSPATH];
	FILE		*f;
	int			i;

	if (sv_noreload->intvalue)
		return;

	if (Cvar_IntValue ("deathmatch"))
		return;

	Com_sprintf (name, sizeof(name), "%s/save/current/%s.sav", FS_Gamedir(), sv.name);
	f = fopen (name, "rb");
	if (!f)
		return;		// no savegame

	fclose (f);

	SV_ClearWorld ();

	// get configstrings and areaportals
	SV_ReadLevelFile ();

	if (!sv.loadgame)
	{	// coming back to a level after being in a different
		// level, so run it for ten seconds

		// rlava2 was sending too many lightstyles, and overflowing the
		// reliable data. temporarily changing the server state to loading
		// prevents these from being passed down.
		server_state_t		previousState;		// PGM

		previousState = sv.state;				// PGM
		sv.state = ss_loading;					// PGM
		for (i=0 ; i<100 ; i++)
			ge->RunFrame ();

		sv.state = previousState;				// PGM
	}
}


/*
================
SV_SpawnServer

Change the server to a new map, taking all connected
clients along with it.

================
*/
static void SV_SpawnServer (const char *server, const char *spawnpoint, server_state_t serverstate, qboolean attractloop, qboolean loadgame)
{
	int			i, pass;
	uint32		checksum = 0;
	char		*cmd;
	char		playerskins[KPX_DEFAULT_MAX_CLIENTS][MAX_QPATH];
	char		mapfile[MAX_QPATH];
	cmodel_t	*world_cmodel;
	qboolean	level_kpx;
	const char	*kpx_reason = "";
	int			ibsp_lm = 0, ibsp_faces = 0, ibsp_verts = 0;

#if KINGPIN
	// clear download cache
	ClearCachedDownloads();
	SV_Vote_Reset ();
#endif

	// MH: apply latched cvars with NORELOAD set
	Cvar_GetLatchedVars();

	Cvar_ForceSet ("$mapname", server);

	// MH: disable idle mode
	SV_ExitIdle ();

#ifndef DEDICATED_ONLY
	if (dedicated->intvalue)
	{
#endif
		cmd = Cmd_MacroExpandString("$sv_beginmapcmd");
		if (cmd)
		{
			Cbuf_AddText (cmd);
			Cbuf_AddText ("\n");
			Cbuf_Execute ();
		}
		else
			Com_Printf ("WARNING: Error expanding $sv_beginmapcmd, ignored.\n", LOG_SERVER|LOG_WARNING);
#ifndef DEDICATED_ONLY
	}
#endif

	Z_Verify("SV_SpawnServer:START");

	if (attractloop)
		Cvar_Set ("paused", "0");

	Com_Printf ("------- Server Initialization -------\n", LOG_SERVER);

	Com_Printf ("SpawnServer: %s\n", LOG_DEBUG, server); // MH: changed from Com_DPrintf
	if (sv.demofile)
		fclose (sv.demofile);

	svs.spawncount++;		// any partially connected client will be
							// restarted

	//lookup any possible new IP
	if (dedicated->intvalue && (svs.spawncount % 10) == 0)
	{
		if (sv_global_master->intvalue)
			NET_StringToAdr (GLOBAL_MASTER, &master_adr[0]);
	}

	sv.state = ss_dead;
	Com_SetServerState (sv.state);

	// MH: retain player skins for downloads at start of new map
	memset(playerskins, 0, sizeof(playerskins));
	if (sv.configstrings)
	{
		int prev_ps = sv.kpx_active ? sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
		int prev_mc = sv.kpx_active ? (int)sv.kpx_caps.max_clients : MAX_CLIENTS;
		if (prev_mc > KPX_DEFAULT_MAX_CLIENTS)
			prev_mc = KPX_DEFAULT_MAX_CLIENTS;
		memcpy(playerskins, sv.configstrings[prev_ps], (size_t)prev_mc * MAX_QPATH);
	}

	// Load collision map FIRST so SV_MapRequiresKPX inspects real QBSP/inline models/areas/worldspawn
	if (serverstate != ss_game)
	{
		mapfile[0] = 0;
		world_cmodel = CM_LoadMap ("", false, &checksum);
	}
	else
	{
		Com_sprintf (mapfile, sizeof(mapfile), "maps/%s.bsp", server);
		world_cmodel = CM_LoadMap (mapfile, false, &checksum);
		Q_strncpy (mapfile, CM_MapName (), sizeof(mapfile) - 1);
		mapfile[sizeof(mapfile) - 1] = 0;
	}
	CM_GetRenderLimits (&ibsp_lm, &ibsp_faces, &ibsp_verts);
	level_kpx = SV_MapRequiresKPX (serverstate, &kpx_reason);

	for (pass = 0; pass < 2; pass++)
	{
		int cs_models, cs_playerskins;

		// wipe the entire per-level structure and size buffers strictly to P32 or P33
		SV_FreeLevelBuffers ();
		memset (&sv, 0, sizeof(sv));
		SV_AllocLevelBuffers (level_kpx);
		sv.ibsp_lightmap_bytes = ibsp_lm;
		sv.ibsp_num_faces = ibsp_faces;
		sv.ibsp_num_verts = ibsp_verts;
		if (kpx_reason && kpx_reason[0])
		{
			Q_strncpy (sv.kpx_reason, kpx_reason, sizeof(sv.kpx_reason) - 1);
			sv.kpx_reason[sizeof(sv.kpx_reason) - 1] = 0;
		}

		AntiLag_ResetAll ();
		SV_ItemTimers_Reset ();
		sv_player = NULL;
		sv_thinking_client = NULL;

		if (svs.kpx_game_ex && svs.kpx_set_level_mode)
		{
			svs.kpx_set_level_mode (level_kpx, level_kpx ? &svs.kpx_ext_limits : &svs.kpx_stock_limits);
			SV_PluginSyncExports ();
			SV_RebindClientEdicts ();
		}

		sv_kpx_load_overflow = false;

		if (sv.kpx_active && sv.kpx_caps.max_models > KPX_RESERVED_PLAYER_MODEL_INDEX)
			strcpy (sv.configstrings[sv.kpx_caps.cs_models + KPX_RESERVED_PLAYER_MODEL_INDEX], KPX_RESERVED_PLAYER_MODEL_NAME);

		//r1: randomize serverframe to thwart some map timers
		if (sv_randomframe->intvalue)
			sv.randomframe = (int)(random() * 0xFFFF);

		svs.realtime = 0;
		sv.loadgame = loadgame;
		sv.attractloop = attractloop;

		// save name for levels that don't set message
		strncpy (sv.configstrings[CS_NAME], server, sizeof(sv.configstrings[0])-1);
		Com_sprintf(sv.configstrings[CS_SERVER_VERSION], sizeof(sv.configstrings[0]), "%.0f", atof(VERSION) * 100);
		strcpy (sv.name, server);

		cs_playerskins = sv.kpx_active ? sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
		cs_models = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;

		// leave slots at start for clients only
		for (i=0 ; i<maxclients->intvalue ; i++)
		{
			// needs to reconnect
			if (svs.clients[i].state == cs_spawned)
				svs.clients[i].state = cs_connected;
			svs.clients[i].lastframe = -1;
			svs.clients[i].packetCount = 0;

			// MH: retain player skins for downloads at start of new map
			if (svs.clients[i].state == cs_connected && i < KPX_DEFAULT_MAX_CLIENTS)
				strcpy(sv.configstrings[cs_playerskins + i], playerskins[i]);

			// MH: clear layout message buffer
			svs.clients[i].layout[0] = 0;

			// MH: don't count acks during reconnect
			svs.clients[i].netchan.countacks = false;

			// MH: reset command time measurement
			svs.clients[i].lastcmd_time = 0;

			// clear stale antilag timestamps and cached perf state from previous map
			svs.clients[i].antilag_time = 0;
			svs.clients[i].antilag_head = 0;
			memset(svs.clients[i].antilag_history, 0, sizeof(svs.clients[i].antilag_history));
			svs.clients[i].vis_leafnum = -1;
			svs.clients[i].num_dirty_ents = 0;
			svs.clients[i].msg_ring_cursor = 1;
			svs.clients[i].rate_last_us = 0;
			svs.clients[i].rate_tokens = 0.0;
			svs.clients[i].rate_ewma_us = 0;
			svs.clients[i].rate_bps_ewma = 0.0;
			memset(svs.clients[i].awh_last_corner, 0, sizeof(svs.clients[i].awh_last_corner));
		}
		AntiLag_ResetAll();

		sv.models[1] = world_cmodel;
		if (serverstate == ss_game)
			Q_strncpy (sv.configstrings[cs_models+1], mapfile, sizeof(sv.configstrings[0]) - 1);

		Com_sprintf (sv.configstrings[CS_MAPCHECKSUM], sizeof(sv.configstrings[0]), "%i", checksum);

		// clear physics interaction links
		SV_ClearWorld ();

		for (i=1 ; i< CM_NumInlineModels ; i++)
		{
			int slot = (sv.kpx_active && (i + 1) >= KPX_RESERVED_PLAYER_MODEL_INDEX) ? (i + 2) : (i + 1);
			if (slot >= (int)sv.kpx_caps.max_models)
				Com_Error (ERR_DROP, "SV_SpawnServer: inline brush model %i exceeds max_models %u", i, sv.kpx_caps.max_models);
			Com_sprintf (sv.configstrings[cs_models+slot], sizeof(sv.configstrings[0]), "*%i", i);
			sv.models[slot] = CM_InlineModel (sv.configstrings[cs_models+slot]);
		}

		// precache and static commands can be issued during map initialization
		sv.state = ss_loading;
		Com_SetServerState (sv.state);

		// MH: look for PAK files to make downloadable (but not in "main")
		if (allow_download_paks->intvalue && Cvar_VariableString("clientdir")[0])
		{
			for (i = 0; i < 10; i++)
			{
				int len;
				char pak[16], path[2 * MAX_QPATH];
				Com_sprintf(pak, sizeof(pak), "pak%d.pak", i);
				Com_sprintf(path, sizeof(path), "%s/%s", FS_Gamedir(), pak);
				len = Sys_FileLength(path);
				if (len > 0)
				{
					if (!i)
					{
						Com_Printf("WARNING: This game has a pak0.pak file but it will not be downloadable.\n", LOG_SERVER | LOG_WARNING);
						continue;
					}
					DownloadIndex(pak);
				}
			}
		}

		// MH: make other client files downloadable
		if (clientfiles.next)
		{
			linkednamelist_t *cf = &clientfiles;
			while (cf->next)
			{
				char path[2 * MAX_QPATH];
				cf = cf->next;
				Com_sprintf(path, sizeof(path), "%s/%s", FS_Gamedir(), cf->name);
				if (Sys_FileLength(path) > 0)
					DownloadIndex(cf->name);
			}
		}

		// Joyeuse: advertise PAKs, ragdoll.rgt, clientfiles.txt, and loose mod-owned map from stacked mod dirs
		{
			int p, npacks = FS_GetPackDirCount();
			char owner[64];

			for (p = 0; p < npacks; p++)
			{
				const char *moddir = FS_GetPackDir(p);
				char listpath[MAX_OSPATH];
				FILE *lf;

				if (!moddir || !moddir[0])
					continue;

				if (allow_download_paks->intvalue)
				{
					for (i = 0; i < 10; i++)
					{
						char diskpak[MAX_OSPATH], dlname[MAX_QPATH];
						Com_sprintf(diskpak, sizeof(diskpak), "%s/%s/pak%d.pak", FS_Basedir(), moddir, i);
						if (Sys_FileLength(diskpak) > 0)
						{
							Com_sprintf(dlname, sizeof(dlname), "@%s/pak%d.pak", moddir, i);
							DownloadIndex(dlname);
						}
					}
				}

				{
					char rgtdisk[MAX_OSPATH], rgtdl[MAX_QPATH];
					Com_sprintf(rgtdisk, sizeof(rgtdisk), "%s/%s/ragdoll.rgt", FS_Basedir(), moddir);
					if (Sys_FileLength(rgtdisk) > 0)
					{
						Com_sprintf(rgtdl, sizeof(rgtdl), "@%s/ragdoll.rgt", moddir);
						DownloadIndex(rgtdl);
					}
				}

				Com_sprintf(listpath, sizeof(listpath), "%s/%s/clientfiles.txt", FS_Basedir(), moddir);
				lf = fopen(listpath, "r");
				if (lf)
				{
					char line[MAX_QPATH];
					while (fgets(line, sizeof(line), lf))
					{
						char *s = line;
						size_t n;
						while (*s == ' ' || *s == '\t')
							s++;
						n = strlen(s);
						while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t'))
							s[--n] = 0;
						if (!s[0] || s[0] == '#' || (s[0] == '/' && s[1] == '/'))
							continue;
						if (1 + strlen(moddir) + 1 + n < MAX_QPATH)
							DownloadIndex(va("@%s/%s", moddir, s));
					}
					fclose(lf);
				}
			}

			if (sv.configstrings[cs_models + 1][0] &&
				FS_FindFileOwnerModDir(sv.configstrings[cs_models + 1], owner, sizeof(owner)))
			{
				if (1 + strlen(owner) + 1 + strlen(sv.configstrings[cs_models + 1]) < MAX_QPATH)
					DownloadIndex(va("@%s/%s", owner, sv.configstrings[cs_models + 1]));
			}
		}

		// load and spawn all other entities
		if (sv.attractloop)
		{
			strcpy (sv.configstrings[CS_MAXCLIENTS], "1");
			break;
		}
		else
		{
			char *entities = CM_EntityString();
			// MH: workaround for a bug that goes back to the original Kingpin SDK!
			char *p = entities;
			while ((p = strstr(p, "\"weapon_barmachinegun\"")) != NULL)
				memcpy(p, "\"weapon_flamethrower\" ", 22);

			SV_ItemTimers_Reset ();
			ge->SpawnEntities ( sv.name, entities, spawnpoint );

			if (pass == 0 && !level_kpx && svs.kpx_game_ex && svs.kpx_set_level_mode
				&& (sv_kpx_load_overflow || ge->num_edicts > MAX_EDICTS))
			{
				level_kpx = true;
				kpx_reason = sv_kpx_load_overflow ? "precaches overflowed P32" : "edicts > 2048";
				Com_Printf ("Map '%s' promoted to KPX Protocol 33 (%s); reloading entities.\n",
					LOG_SERVER | LOG_NOTICE, server, kpx_reason);
				continue;
			}

			//r1ch: override what the game dll may or may not have set for this with the true value
			Com_sprintf (sv.configstrings[CS_MAXCLIENTS], sizeof(sv.configstrings[0]), "%d", maxclients->intvalue);
			SV_RebindClientEdicts ();

			if (allow_download_maps->intvalue)
			{
				// MH: make sky files downloadable
				if (sv.configstrings[CS_SKY][0])
				{
					qboolean dodgy = !strncmp(sv.configstrings[CS_SKY], "../", 3); // for "../textures/" paths
					for (i = 0; i < 7; i++)
					{
						static const char *env_suf[7] = { "rt", "bk", "lf", "ft", "up", "dn", "winrefl" };
						char buf[MAX_QPATH];
						if (dodgy)
							Com_sprintf(buf, sizeof(buf), "%s%s.tga", sv.configstrings[CS_SKY] + 3, env_suf[i]);
						else
							Com_sprintf(buf, sizeof(buf), "env/%s%s.tga", sv.configstrings[CS_SKY], env_suf[i]);
						if (i < 6 || FS_LoadFile(buf, NULL) > 0)
							DownloadIndex(buf);
					}
				}
			}

			// run two frames to allow everything to settle
			ge->RunFrame ();
			ge->RunFrame ();
			// MH: keep server and game framenums in sync
			sv.framenum += 2;
			break;
		}
	}

	// MH: initialize server time
	sv.time = sv.framenum * (1000 / sv_fps->intvalue);
	sv.map_boot_time = curtime;

	//verify game didn't clobber important stuff
	if ((int)checksum != atoi(sv.configstrings[CS_MAPCHECKSUM]))
		Com_Error (ERR_DROP, "Game DLL corrupted server configstrings");

	// all precaches are complete
	sv.state = serverstate;
	Com_SetServerState (sv.state);
	if (sv.state == ss_game)
	{
		SV_ItemTimers_RunFrame ();
		SV_Vote_OnMapLoaded ();
	}
	SV_KPNP_OnLevelStart ();

	// check for a savegame
	SV_CheckForSavegame ();

	// set serverinfo variables (per-map kpx 0/1)
	Cvar_FullSet ("mapname", sv.name, CVAR_SERVERINFO | CVAR_NOSET);
	Cvar_FullSet ("kpx", sv.kpx_active ? "1" : "0", CVAR_SERVERINFO | CVAR_NOSET);

	SV_AutoRecordOnMapStart ();

#ifndef DEDICATED_ONLY
	if (dedicated->intvalue)
	{
#endif
		cmd = Cmd_MacroExpandString("$sv_postbeginmapcmd");
		if (cmd)
		{
			Cbuf_AddText (cmd);
			Cbuf_AddText ("\n");
			Cbuf_Execute ();
		}
		else
			Com_Printf ("WARNING: Error expanding $sv_postbeginmapcmd, ignored.\n", LOG_SERVER|LOG_WARNING);
#ifndef DEDICATED_ONLY
	}
#endif

	Com_Printf ("-------------------------------------\n", LOG_SERVER);
	Z_Verify("SV_SpawnServer:END");
}

/*
==============
SV_InitGame

A brand new game has been started
==============
*/
void SV_InitGame (void)
{
	int		i;
	Z_Verify("SV_InitGame:START");

	if (svs.initialized)
	{
		// cause any connected clients to reconnect
		SV_Shutdown ("Server restarted\n", true, false);
	}
	else
	{
#ifndef DEDICATED_ONLY
		// make sure the client is down
		CL_Drop (false, true);
		SCR_BeginLoadingPlaque ();
#endif
		// MH: only reset uptime if server is just starting
		server_start_time = time(NULL);
	}

	svs.initialized = true;

	// get any latched variable changes (maxclients, etc)
	Cvar_GetLatchedVars ();

	if (Cvar_IntValue ("coop") && Cvar_IntValue ("deathmatch"))
	{
		Com_Printf("Deathmatch and Coop both set, disabling Coop\n", LOG_SERVER|LOG_NOTICE);
		Cvar_FullSet ("coop", "0",  CVAR_SERVERINFO | CVAR_LATCH);
	}

	// dedicated servers are can't be single player and are usually DM
	// so unless they explicity set coop, force it to deathmatch
	if (dedicated->intvalue)
	{
		if (!Cvar_IntValue ("coop"))
			Cvar_FullSet ("deathmatch", "1",  CVAR_SERVERINFO | CVAR_LATCH);
	}

	// init clients
	if (Cvar_IntValue ("deathmatch"))
	{
		if (maxclients->intvalue <= 1)
			Cvar_FullSet ("maxclients", "8", CVAR_SERVERINFO | CVAR_LATCH);
		else if (maxclients->intvalue > MAX_CLIENTS)
			Cvar_FullSet ("maxclients", va("%i", MAX_CLIENTS), CVAR_SERVERINFO | CVAR_LATCH);
	}
	else if (Cvar_IntValue ("coop"))
	{
		if (maxclients->intvalue <= 1 || maxclients->intvalue > MAX_CLIENTS)
			Cvar_FullSet ("maxclients", "4", CVAR_SERVERINFO | CVAR_LATCH);
	}
	else	// non-deathmatch, non-coop is one player
	{
		Cvar_FullSet ("maxclients", "1", CVAR_SERVERINFO | CVAR_LATCH);
	}

	// MH: validate sv_fps and include non-standard setting in serverinfo
	if (sv_fps->intvalue != 10)
	{
		if (sv_fps->intvalue < 10 || (sv_fps->intvalue % 10))
		{
			Com_Printf("Invalid sv_fps value, resetting to 10\n", LOG_SERVER | LOG_WARNING);
			Cvar_Set("sv_fps", "10");
		}
		else
			sv_fps->flags |= CVAR_SERVERINFO;
	}

	svs.ratelimit_badrcon.period = 1000;
	svs.ratelimit_status.period = 1000;

	svs.spawncount = randomMT()&0x7FFFFFFF;

	svs.clients = Z_TagMalloc (sizeof(client_t)*maxclients->intvalue, TAGMALLOC_CLIENTS);
	memset (svs.clients, 0, sizeof(client_t)*maxclients->intvalue);

	// MH: each client now has its own client_entities for better management

	// r1: spam warning for those stupid servers that run 250 maxclients and 32 player slots
	if (maxclients->intvalue > 64)
		Com_Printf ("WARNING: Setting maxclients higher than the maximum number of players you intend to have playing can negatively affect server performance and bandwidth use.\n", LOG_SERVER|LOG_WARNING);
	
	// init network stuff
	if (maxclients->intvalue > 1)
		NET_Config (NET_SERVER);

	// init game
	SV_InitGameProgs ();

	// MH: open GeoIP database
	sv_geoipdb->changed(sv_geoipdb, sv_geoipdb->string, sv_geoipdb->string);

	// heartbeats will always be sent to the id master
	svs.last_heartbeat = curtime - 295000;		// send immediately (r1: give few secs for configs to run) (MH: using wall clock (not server time))

	if (dedicated->intvalue)
	{
		if (sv_global_master->intvalue)
			NET_StringToAdr (GLOBAL_MASTER, &master_adr[0]);
	}

	//r1: ping masters now that the network is up
	if (Cvar_IntValue ("public") && dedicated->intvalue)
	{
		for (i=0 ; i<MAX_MASTERS ; i++)
		{
			if (master_adr[i].port)
			{
				Com_Printf ("Pinging master server %s\n", LOG_SERVER|LOG_NOTICE, NET_AdrToString (&master_adr[i]));
				Netchan_OutOfBandPrint (NS_SERVER, &master_adr[i], "ping");
			}
		}
	}

	Z_Verify("SV_InitGame:END");
}


/*
======================
SV_Map

  the full syntax is:

  map [*]<map>$<startspot>+<nextserver>

command from the console or progs.
Map can also be a.cin, .pcx, or .dm2 file
Nextserver is used to allow a cinematic to play, then proceed to
another level:

	map tram.cin+jail_e3
======================
*/
void SV_Map (qboolean attractloop, const char *levelstring, qboolean loadgame)
{
	char	*cmd;
	char	level[MAX_QPATH-9]; //save space for maps/*.bsp
	char	*ch;
	char	spawnpoint[MAX_QPATH];
	size_t	l;

	Z_Verify("SV_Map:START");

#if KINGPIN
	// MH: moved here from SV_SpawnServer (needs to be before "changing" broadcast)
	if (Cvar_GetNumLatchedVars() || sv_recycle->intvalue)
	{
		Com_Printf ("Reloading Game DLL.\n", LOG_SERVER);
		sv.state = ss_dead; // triggers SV_InitGame below

		if (sv_recycle->intvalue != 2)
			Cvar_ForceSet ("sv_recycle", "0");
	}
#endif

	sv.loadgame = loadgame;
	sv.attractloop = attractloop;

	//r1: yet another buffer overflow was here.
	Q_strncpy (level, levelstring, sizeof(level)-1);

	//warning: macro expansion will overwrite cmd_argv == levelstring.
	if (sv.state != ss_dead)
	{
		cmd = Cmd_MacroExpandString("$sv_endmapcmd");
		if (cmd)
		{
			Cbuf_AddText (cmd);
			Cbuf_AddText ("\n");
			Cbuf_Execute ();
		}
		else
			Com_Printf ("WARNING: Error expanding $sv_endmapcmd, ignored.\n", LOG_SERVER|LOG_WARNING);
	}

	if (sv.state == ss_dead && !sv.loadgame)
	{
		// the game is just starting
		SV_InitGame ();
	}
	// MH: prevent a pointless final game frame and pending messages being sent
	else
	{
		int i;
		for (i=0 ; i<maxclients->intvalue ; i++)
		{
			if (svs.clients[i].state == cs_spawned)
			{
				svs.clients[i].state = cs_connected;
				SV_ClearMessageList(&svs.clients[i]);
			}
		}
	}

	// if there is a + in the map, set nextserver to the remainder
	ch = strchr(level, '+');
	if (ch)
	{
		*ch = 0;
		Cvar_Set ("nextserver", va("gamemap \"%s\"", ch+1));
	}
	else
		Cvar_Set ("nextserver", "");

#if !KINGPIN
	//ZOID special hack for end game screen in coop mode
	if (Cvar_IntValue ("coop") && !Q_stricmp(level, "victory.pcx"))
		Cvar_Set ("nextserver", "gamemap \"*base1\"");
#endif

	// if there is a $, use the remainder as a spawnpoint
	ch = strchr(level, '$');
	if (ch)
	{
		*ch = 0;
		strcpy (spawnpoint, ch+1);
	}
	else
		spawnpoint[0] = 0;

	// skip the end-of-unit flag if necessary
	//r1: should be using memmove for this, overlapping strcpy = unreliable
	if (level[0] == '*')
		//strcpy (level, level+1);
		memmove (level, level+1, strlen(level)+1);

	l = strlen(level);
	if (l > 4 && !strcmp (level+l-4, ".cin") )
	{
		if (attractloop)
			Com_Error (ERR_HARD, "Demomap may only be used to replay demos (*.dm2)");
#ifndef DEDICATED_ONLY
		SCR_BeginLoadingPlaque ();			// for local system
#endif
		SV_BroadcastCommand ("changing\n");
		SV_SpawnServer (level, spawnpoint, ss_cinematic, attractloop, loadgame);
	}
	else if (l > 4 && !strcmp (level+l-4, ".dm2") )
	{
		if (!attractloop)
			Com_Printf ("WARNING: Loading a Game DLL while playing back a demo. Use 'demomap' if you encounter problems.\n", LOG_GENERAL);
			//Com_Error (ERR_HARD, "Demos should be replayed using the 'demomap' command");
#ifndef DEDICATED_ONLY
		SCR_BeginLoadingPlaque ();			// for local system
#endif
		SV_BroadcastCommand ("changing\n");
		sv.attractloop = attractloop = 1;
		SV_SpawnServer (level, spawnpoint, ss_demo, attractloop, loadgame);
	}
#if KINGPIN
	else if (l > 4 && (!strcmp(level+l-4, ".pcx") || !strcmp(level+l-4, ".tga")))
#else
	else if (l > 4 && !strcmp (level+l-4, ".pcx") )
#endif
	{
		if (attractloop)
			Com_Error (ERR_HARD, "Demomap may only be used to replay demos (*.dm2)");
#ifndef DEDICATED_ONLY
		SCR_BeginLoadingPlaque ();			// for local system
#endif
		SV_BroadcastCommand ("changing\n");
		SV_SpawnServer (level, spawnpoint, ss_pic, attractloop, loadgame);
	}
	else
	{
		if (attractloop)
			Com_Error (ERR_HARD, "Demomap may only be used to replay demos (*.dm2)");
#ifndef DEDICATED_ONLY
		SCR_BeginLoadingPlaque ();			// for local system
#endif
		SV_BroadcastCommand ("changing\n");
		SV_SendClientMessages ();
		SV_SpawnServer (level, spawnpoint, ss_game, attractloop, loadgame);

		//r1: do we really need this?
		//Cbuf_CopyToDefer ();
	}

	//check the server is running proper Q2 physics model
	//if (!Sys_CheckFPUStatus ())
	//	Com_Error (ERR_FATAL, "FPU control word is not set as expected, Quake II physics model will break.");

	SV_BroadcastCommand ("reconnect\n");
	Z_Verify("SV_Map:END");
}
