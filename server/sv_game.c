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
// sv_game.c -- interface to the game dll

#include "server.h"
#include "sv_antilag_ext.h"
#include "sv_kpnp_bridge.h"
#include "sv_plugin.h"
#include <stddef.h>

game_export_t	*ge;


#if KINGPIN
#define	TAG_LEVEL	766		// clear when loading a new level
#define	MAX_OBJECT_BOUNDS	2048

typedef struct mdx_head_s
{
	int			ident;
	int			version;

	int			skinwidth;
	int			skinheight;
	int			framesize;

	int			num_skins;
	int			num_verts;
	int			num_tris;
	int			num_glcmds;
	int			num_frames;
	int			num_sfxdefs;
	int			num_sfxents;
	int			num_subobj;

	int			ofs_skins;
	int			ofs_tris;
	int			ofs_frames;
	int			ofs_glcmds;
	int			ofs_vertinfo;
	int			ofs_sfxdefs;
	int			ofs_sfxents;
	int			ofs_bboxs;
	int			ofs_dummyend;
	int			ofs_end;
} mdx_head_t;

static int objectc = 0;
static int objectbounds_cap = 0;
static char **objectbounds_filename = NULL;
static int (*object_bounds)[MAX_MODELPART_OBJECTS] = NULL;

static void MDX_EnsureObjectBoundsCap (int cap)
{
	if (cap <= objectbounds_cap)
		return;
	objectbounds_filename = (char **)Z_Realloc (objectbounds_filename, (size_t)cap * sizeof(char *));
	object_bounds = (int (*)[MAX_MODELPART_OBJECTS])Z_Realloc (object_bounds, (size_t)cap * sizeof(int[MAX_MODELPART_OBJECTS]));
	memset (objectbounds_filename + objectbounds_cap, 0, (size_t)(cap - objectbounds_cap) * sizeof(char *));
	memset (object_bounds + objectbounds_cap, 0, (size_t)(cap - objectbounds_cap) * sizeof(int[MAX_MODELPART_OBJECTS]));
	objectbounds_cap = cap;
}

void EXPORT MDX_ClearObjectBoundsCached(void)
{
	objectc = 0;
}

void EXPORT MDX_GetObjectBounds(const char *mdx_filename, model_part_t *model_part)
{
	int i, j;
	int max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;
	int max_bounds = svs.kpx_game_ex ? KPX_DEFAULT_MAX_OBJECT_BOUNDS : MAX_OBJECT_BOUNDS;

	MDX_EnsureObjectBoundsCap (max_models);
	for (i=0; i<objectc; i++)
	{
		if (!Q_stricmp(objectbounds_filename[i], mdx_filename))
			goto ok;
	}
	memset(model_part->object_bounds, 0, sizeof(model_part->object_bounds));
	if (objectc >= max_models)
	{
		Com_Printf ("ERROR: MDX_GetObjectBounds: Reached max_models (%d) limit, unable to load object-bounds\n", LOG_SERVER|LOG_ERROR, max_models);
		return;
	}
	else
	{
		void *data;
		int size = FS_LoadFile(mdx_filename, &data);
		if (!data)
		{
			Com_Printf ("WARNING: MDX_GetObjectBounds: Unable to find MDX file \"%s\", using simple collision detection\n", LOG_SERVER|LOG_WARNING, mdx_filename);
			return;
		}
		else
		{
			int *NumObjectBounds = ge->GetNumObjectBounds();
			void **ObjectBoundsPointer = ge->GetObjectBoundsPointer();
			mdx_head_t head;
			if (size < (int)sizeof(head))
			{
invalid:
				FS_FreeFile(data);
				Com_Printf("ERROR: MDX_GetObjectBounds: Invalid MDX file \"%s\"\n", LOG_SERVER|LOG_ERROR, mdx_filename);
				return;
			}
			for (j=0; j<(int)(sizeof(head)/4); j++)
				((int32*)&head)[j] = LittleLong(((int32*)data)[j]);
			if (head.ident != 0x58504449 || head.num_subobj < 0 || head.num_subobj > MAX_MODELPART_OBJECTS || head.ofs_bboxs + head.num_subobj * head.num_frames * 24 > size)
				goto invalid;
			if (*NumObjectBounds + head.num_subobj >= max_bounds)
			{
				FS_FreeFile(data);
				Com_Printf ("ERROR: MDX_GetObjectBounds: Out of ObjectBounds items\n", LOG_SERVER|LOG_ERROR);
				return;
			}
			objectbounds_filename[i] = strcpy((char*)Z_TagMallocGame(strlen(mdx_filename) + 1, TAG_LEVEL), mdx_filename);
			memset(object_bounds[i], 0, sizeof(object_bounds[i]));
			{
				void *d = Z_TagMallocGame(head.num_subobj * head.num_frames * 24, TAG_LEVEL);
				memcpy(d, (char*)data + head.ofs_bboxs, head.num_subobj * head.num_frames * 24);
				for (j=0; j<head.num_subobj; j++)
				{
					ObjectBoundsPointer[*NumObjectBounds] = (char*)d + j * head.num_frames * 24;
					object_bounds[i][j] = ++(*NumObjectBounds);
				}
			}
			FS_FreeFile(data);
		}
	}
	objectc++;

ok:
	memcpy(model_part->object_bounds, object_bounds[i], sizeof(model_part->object_bounds));
	model_part->objectbounds_filename = objectbounds_filename[i];
}

void EXPORT VID_StopRender(void)
{
}

void EXPORT SV_SaveNewLevel(void);
#endif

/*
===============
PF_Unicast

Sends the contents of the mutlicast buffer to a single client
===============
*/
void EXPORT PF_Unicast (edict_t *ent, qboolean reliable)
{
	int		p;
	client_t	*client;

	if (!ent)
		return;

	p = NUM_FOR_EDICT(ent);
	if (p < 1 || p > maxclients->intvalue)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: Unicast to illegal entity index %d.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, p);

		if (sv_gamedebug->intvalue >= 3)
			Sys_DebugBreak ();
		return;
	}

	// MH: check we have data in the buffer
	if (!MSG_GetLength())
	{
		if (sv_gamedebug->intvalue)
		{
			Com_Printf ("GAME WARNING: Unicast to client %d with no data in buffer, ignored.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, p-1);
			if (sv_gamedebug->intvalue >= 2)
				Sys_DebugBreak ();
		}
		return;
	}

	client = svs.clients + (p-1);

	//r1: trap bad writes from game dll
	if (client->state <= cs_spawning)
	{
		Com_Printf ("GAME ERROR: Attempted to write %d byte %s to disconnected client %d, ignored.\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG, MSG_GetLength(), svc_strings[MSG_GetType()], p-1);
		
		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();

		MSG_FreeData();
		return;
	}

	//r1: workaround some buggy mods methods of disconnecting players
	if (sv_disconnect_hack->intvalue)
	{
		if ((MSG_GetLength () == 1 && MSG_GetData()[0] == svc_disconnect) ||
			(MSG_GetLength () > 11 && MSG_GetData()[0] == svc_stufftext && !strncmp ((char *)MSG_GetData()+1, "disconnect\n", 11)))
		{
			MSG_FreeData ();
			Com_Printf ("Dropping %s, sv_disconnect_hack\n", LOG_SERVER, client->name);
			//don't drop now as game dll could reference this client later
			//SV_DropClient (client, true);
			client->notes |= NOTE_DROPME;
			return;
		}
	}
#if KINGPIN
	if (SV_IsKPXPatchMsg (MSG_GetData (), MSG_GetLength ()))
	{
		const sv_codec_t *codec = SV_Codec_ForClient (client);
		if (!codec->accepts_kpx_patch)
		{
			char	patch_buf[256];
			int		plen = MSG_GetLength () - 1;
			if (plen > 0)
			{
				if (plen >= (int)sizeof(patch_buf))
					plen = (int)sizeof(patch_buf) - 1;
				memcpy (patch_buf, MSG_GetData () + 1, (size_t)plen);
				patch_buf[plen] = 0;
			}
			else
				patch_buf[0] = 0;

			MSG_FreeData ();
			if (patch_buf[0] && codec->handle_filtered_kpx_patch)
				codec->handle_filtered_kpx_patch (client, patch_buf);
			return;
		}
	}

	/* Wave 2 CR-1: guard binary svc_cradar (opcode 29) when client has not armed KPXNET_CRDR2 (WC-1 / sv_kpxnet 0) */
	if (MSG_GetLength () >= 1 && MSG_GetData ()[0] == svc_cradar && !(client->kpxnet_active & KPXNET_CRDR2))
	{
		if (SV_ClientAcceptsKPXPatch (client) && MSG_GetLength () >= 10)
		{
			const byte *d = MSG_GetData ();
			int mlen = MSG_GetLength ();
			int16 yaw_q4 = (int16)(d[1] | ((unsigned)d[2] << 8));
			uint16 range_u = (uint16)(d[3] | ((unsigned)d[4] << 8));
			int32 rflags = (int32)((uint32)d[5] | ((uint32)d[6] << 8) | ((uint32)d[7] << 16) | ((uint32)d[8] << 24));
			int bcnt = (int)d[9];
			char pkt[960];

			if (range_u == 0)
			{
				Q_strncpy (pkt, "\x7fp cradar off\n", sizeof(pkt) - 1);
				pkt[sizeof(pkt) - 1] = 0;
			}
			else
			{
				char blips_buf[768];
				int blips_len = 0, ascii_cnt = 0, bi;
				int yaw_deg = (int)(yaw_q4 / 16);

				if (bcnt > 48)
					bcnt = 48;
				blips_buf[0] = 0;
				for (bi = 0; bi < bcnt && (10 + (bi + 1) * 7) <= mlen && blips_len < (int)sizeof(blips_buf) - 40; bi++)
				{
					const byte *bp = d + 10 + bi * 7;
					int btype = (int)bp[0];
					int16 dx = (int16)(bp[1] | ((unsigned)bp[2] << 8));
					int16 dy = (int16)(bp[3] | ((unsigned)bp[4] << 8));
					int16 dz = (int16)(bp[5] | ((unsigned)bp[6] << 8));
					Com_sprintf (blips_buf + blips_len, sizeof(blips_buf) - blips_len,
						" %d,%d,%d,%d", btype, (int)dx, (int)dy, (int)dz);
					blips_len += (int)strlen (blips_buf + blips_len);
					ascii_cnt++;
				}
				Com_sprintf (pkt, sizeof(pkt), "\x7fp cradar %d %u %d %d%s\n",
					yaw_deg, (unsigned)range_u, (int)rflags, ascii_cnt, blips_buf);
			}

			MSG_FreeData ();
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (pkt);
			SV_AddMessage (client, reliable);
			return;
		}
		MSG_FreeData ();
		return;
	}
#endif
	SV_AddMessage (client, reliable);
}


/*
===============
PF_dprintf

Debug print to server console
===============
*/
void EXPORT PF_dprintf (const char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	
	va_start (argptr,fmt);
	if (Q_vsnprintf (msg, sizeof(msg)-1, fmt, argptr) < 0)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: dprintf: message overflow.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG);

		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();
	}
	va_end (argptr);

	msg[sizeof(msg)-1] = 0;

	Com_Printf ("%s", LOG_GAME|LOG_DEBUG, msg);
}


#if KINGPIN
static void SV_ApplyKillerStatsCodec (client_t *cl, edict_t *victim, int level, char *msg, size_t msg_size)
{
	const sv_codec_t	*codec;
	cvar_t				*ka;
	qboolean			ka_on;
	qboolean			has_stats = false;
	int					a1 = 0, a2 = 0, a3 = 0;
	char				killer_name[64];
	char				out[256];

	if (!cl || !victim || !msg || !msg[0] || (level & 3) != PRINT_MEDIUM)
		return;

	codec = SV_Codec_ForClient (cl);
	if (!codec || !codec->format_killer_stats)
		return;

	ka = Cvar_FindVar ("sv_killer_armor");
	ka_on = (ka && ka->value != 0.0f) ? true : false;

	if (ka_on && ge && ge->edicts && maxclients
		&& SV_Codec_ParseKillerPlainMsg (msg, killer_name, sizeof(killer_name), NULL, NULL))
	{
		size_t	klen = strlen (killer_name);
		int		i, mc = maxclients->intvalue;
		int		cs_ps = sv.kpx_active ? (int)sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
		edict_t	*killer = NULL;

		for (i = 0; i < mc && (i + 1) < ge->num_edicts; i++)
		{
			edict_t *ke = EDICT_NUM (i + 1);
			if (!ke->inuse || !ke->client || ke == victim)
				continue;

			if (sv.configstrings)
			{
				const char *ps = sv.configstrings[cs_ps + i];
				if (ps && ps[0])
				{
					const char *bs = strchr (ps, '\\');
					size_t plen = bs ? (size_t)(bs - ps) : strlen (ps);
					if (plen == klen && memcmp (ps, killer_name, klen) == 0)
					{
						killer = ke;
						break;
					}
				}
			}
			if (svs.clients && svs.clients[i].state >= cs_connected
				&& strcmp (svs.clients[i].name, killer_name) == 0)
			{
				killer = ke;
				break;
			}
		}

		if (killer && killer->client)
		{
			a1 = killer->client->ps.stats[STAT_ARMOR1];
			a2 = killer->client->ps.stats[STAT_ARMOR2];
			a3 = killer->client->ps.stats[STAT_ARMOR3];
			has_stats = true;
		}
	}

	if (codec->format_killer_stats (cl, level, msg, a1, a2, a3, has_stats, ka_on, out, sizeof(out)))
	{
		if (strlen (out) < msg_size)
			strcpy (msg, out);
	}
}
#endif

/*
===============
PF_cprintf

Print to a single client
===============
*/
void EXPORT PF_cprintf (edict_t *ent, int level, const char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	int			len;

	va_start (argptr,fmt);
	len = Q_vsnprintf (msg, sizeof (msg)-1, fmt, argptr);
	va_end (argptr);

	msg[sizeof(msg)-1] = 0;

	if (len < 0)
	{
		Com_Printf ("GAME ERROR: cprintf: message overflow.\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG);

		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();
		return;
	}

	if (ent)
	{
		int			n;
		client_t	*client;

		n = NUM_FOR_EDICT(ent);

		if (n < 1 || n > maxclients->intvalue)
		{
			if (sv_gamedebug->intvalue)
				Com_Printf ("GAME WARNING: cprintf to a non-client entity %d, ignored\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, n);

			if (sv_gamedebug->intvalue >= 3)
				Sys_DebugBreak ();
			return;
		}

		client = svs.clients + (n-1);

#if KINGPIN
		if (client->state < cs_connected)
#else
		if (client->state != cs_spawned)
#endif
		{
			Com_Printf ("GAME ERROR: cprintf to disconnected client %d, ignored\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG, n-1);

			if (sv_gamedebug->intvalue >= 2)
				Sys_DebugBreak ();
			return;
		}

#if KINGPIN
		SV_ApplyKillerStatsCodec (client, ent, level, msg, sizeof(msg));
#endif
		SV_ClientPrintf (client, level, "%s", msg);
	}
	else
	{
#if KINGPIN
		if ((level & 3) == PRINT_CHAT)
#else
		if (level == PRINT_CHAT)
#endif
			Com_Printf ("%s", LOG_GAME|LOG_CHAT, msg);
		else
			Com_Printf ("%s", LOG_GAME, msg);
	}
}


/*
===============
PF_centerprintf

centerprint to a single client
===============
*/
void EXPORT PF_centerprintf (edict_t *ent, const char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	int			n;
	client_t	*client;
	
	if (!ent)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: centerprintf to NULL ent, ignored\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG);

		if (sv_gamedebug->intvalue >= 3)
			Sys_DebugBreak ();
		return;
	}

	n = NUM_FOR_EDICT(ent);

	
	if (n < 1 || n > maxclients->intvalue)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: centerprintf to non-client entity %d, ignored\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, n);

		if (sv_gamedebug->intvalue >= 3)
			Sys_DebugBreak ();
		return;
	}

	client = svs.clients + (n-1);
	if (client->state != cs_spawned)
	{
		Com_Printf ("GAME ERROR: centerprintf to disconnected client %d, ignored\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG, n-1);

		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();
		return;
	}

	va_start (argptr,fmt);
	if (Q_vsnprintf (msg, sizeof(msg)-1, fmt, argptr) < 0)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: centerprintf message overflow.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG);

		if (sv_gamedebug->intvalue >= 3)
			Sys_DebugBreak ();
	}
	va_end (argptr);

	msg[sizeof(msg)-1] = 0;

	MSG_BeginWriting (svc_centerprint);
	MSG_WriteString (msg);
	PF_Unicast (ent, true);
}


/*
===============
PF_error

Abort the server with a game error
===============
*/
void EXPORT PF_error (const char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	
	va_start (argptr,fmt);
	vsnprintf (msg, sizeof(msg)-1, fmt, argptr);
	va_end (argptr);

	msg[sizeof(msg)-1] = 0;

	Com_Error (ERR_GAME, "Game Error: %s", msg);
}


/*
=================
PF_setmodel

Also sets mins and maxs for inline bmodels
=================
*/
void EXPORT PF_setmodel (edict_t *ent, const char *name)
{
	int		i;
	cmodel_t	*mod;

	if (!name)
		Com_Error (ERR_DROP, "PF_setmodel: NULL model name");

	if (!ent)
		Com_Error (ERR_DROP, "PF_setmodel: NULL entity");

	i = SV_ModelIndex (name);
		
//	ent->model = name;
	ent->s.modelindex = i;

// if it is an inline model, get the size information for it
	if (name[0] == '*')
	{
		mod = CM_InlineModel (name);
		FastVectorCopy (mod->mins, ent->mins);
		FastVectorCopy (mod->maxs, ent->maxs);
		SV_LinkEdict (ent);
	}

}

char *SV_FixPlayerSkin (char *val, char *player_name)
{
	static char	fixed_skin[MAX_QPATH];

#if KINGPIN
	Com_DPrintf ("PF_Configstring: Overriding malformed playerskin '%s' with '%s\\male_thug/009 019 017 0'\n", val, player_name);

	Q_strncpy (fixed_skin, player_name, MAX_QPATH - 30);
	strcat (fixed_skin, "\\male_thug/009 019 017 0");
#else
	Com_DPrintf ("PF_Configstring: Overriding malformed playerskin '%s' with '%s\\male/grunt'\n", val, player_name);

	Q_strncpy (fixed_skin, player_name, MAX_QPATH - 12);
	strcat (fixed_skin, "\\male/grunt");
#endif

	return fixed_skin;
}

/*
===============
PF_Configstring

===============
*/
void EXPORT PF_Configstring (int index, char *val)
{
	char	safestring[MAX_QPATH];
	size_t	length;
	int		max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
	int		cs_playerskins = sv.kpx_active ? sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
	int		cs_models = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;
	int		cs_general = sv.kpx_active ? sv.kpx_caps.cs_general : CS_GENERAL;
			

	if (index < 0 || index >= max_cs)
		Com_Error (ERR_DROP, "configstring: bad index %i (data: %s)", index, MakePrintable(val, 0));

	if (!val)
		val = "";

	if (sv.state == ss_dead)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: configstring index %i (%s) set before server startup will not be saved.\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, index, MakePrintable(val, 0));

		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();
	}

	//r1: note, only checking up to maxclients. some mod authors are unaware of CS_GENERAL
	//and override playerskins with custom info, ugh :(
	if (val[0] && sv_validate_playerskins->intvalue && index >= cs_playerskins && index < cs_playerskins + maxclients->intvalue)
	{
		char	*p;
		char	*player_name;
		char	*model_name;
		char	*skin_name;
		char	pname[MAX_QPATH];
		size_t	i;

		Q_strncpy (pname, val, sizeof(pname)-1);

		player_name = pname;
		
		p = strchr (pname, '\\');

		if (!p)
		{
			val = SV_FixPlayerSkin (val, pname);
			goto fixed;
		}

		p[0] = 0;
		p++;
		model_name = p;
		if (!model_name[0])
		{
			val = SV_FixPlayerSkin (val, player_name);
			goto fixed;
		}

		p = strchr (model_name+1, '/');
		if (!p)
			p = strchr (model_name+1, '\\');

		if (!p)
		{
			val = SV_FixPlayerSkin (val, player_name);
			goto fixed;
		}

		p[0] = 0;
		p++;
		skin_name = p;

		if (!skin_name[0])
		{
			val = SV_FixPlayerSkin (val, player_name);
			goto fixed;
		}

		// MH: check the length here so the name gets cropped instead of the skin (if needed)
		if (strlen(val) >= sizeof(sv.configstrings[index]))
		{
			val = SV_FixPlayerSkin(val, pname);
			goto fixed;
		}

		length = strlen (model_name);
		for (i = 0; i < length; i++)
		{
			if (!isvalidchar(model_name[i]))
			{
				Com_DPrintf ("PF_Configstring: Illegal character '%c' in playerskin '%s'\n", model_name[i], val);
				val = SV_FixPlayerSkin (val, player_name);
				goto fixed;
			}
		}

		length = strlen (skin_name);
#if KINGPIN
		if (length < 12 || skin_name[3] != ' ' || skin_name[7] != ' ' || skin_name[11] != ' ')
		{
			val = SV_FixPlayerSkin (val, player_name);
			goto fixed;
		}
#endif
		for (i = 0; i < length; i++)
		{
#if KINGPIN
			if (i == 3 || i == 7 || i == 11)
				continue;
			if (!isalnum(skin_name[i]))
			{
				// MH: just replace the bad character
				if (val != safestring)
				{
					Com_DPrintf("PF_Configstring: Illegal character '%c' in playerskin '%s'\n", skin_name[i], val);
					val = strcpy(safestring, val);
				}
				val[skin_name - pname + i] = '0';
			}
#else
			if (!isvalidchar(skin_name[i]))
			{
				Com_DPrintf ("PF_Configstring: Illegal character '%c' in playerskin '%s'\n", skin_name[i], val);
				val = SV_FixPlayerSkin (val, player_name);
				break;
			}
#endif
		}
	}

fixed:

	length = strlen(val);

	if (index > cs_models && index < cs_general)
	{
		//r1: more configstring validation - some mods don't check the name\model/skin lengths and
		//this results in overwrite of CS_PLAYERSKINS subscripts.
		if (length > sizeof(sv.configstrings[index])-1)
		{
			Com_Printf ("GAME ERROR: configstring %d ('%.32s...') exceeds maximum allowed length, truncated.\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG, index, MakePrintable(val, 0));
			if (sv_gamedebug->intvalue > 1)
				Sys_DebugBreak ();
			Q_strncpy (safestring, val, sizeof(safestring)-1);
			val = safestring;
		}
	}
	else if (length > (sizeof(sv.configstrings[index])*(max_cs-index))-1)
	{
		//way too long, bail out
		Com_Error (ERR_DROP, "configstring: index %d, '%s': too long", index, val);
	}
	else if (length > sizeof(sv.configstrings[index])-1)
	{
		//"harmless" overflow?
		if (index == CS_STATUSBAR)
		{
			//max allowed for statusbar space
#if KINGPIN
			if (length > (sizeof(sv.configstrings[0]) * (CS_SERVER_VERSION-CS_STATUSBAR))-1)
#else
			if (length > (sizeof(sv.configstrings[0]) * (CS_AIRACCEL-CS_STATUSBAR))-1)
#endif
				Com_Error (ERR_DROP, "CS_STATUSBAR configstring %d length %d exceeds maximum allowed length", index, (int)length);
		}
#if KINGPIN
		else if (index > CS_STATUSBAR && index < CS_SERVER_VERSION)
#else
		else if (index > CS_STATUSBAR && index < CS_AIRACCEL)
#endif
		{
			//game dll is trying to set status bar one by one, WTF? just error out completely here.
			Com_Error (ERR_DROP, "CS_STATUSBAR configstring %d length %d exceeds maximum allowed length", index, (int)length);
		}
		else if (index == CS_NAME)
		{
			//some map names overflow this - i allow for one index overflow since
			//its only the cd audio that gets overwritten and seriously, how many maps set cd
			//audio to something other than 0?
#if KINGPIN
			if (length > (sizeof(sv.configstrings[0]) * (CS_DENSITY-CS_NAME))-1)
#else
			if (length > (sizeof(sv.configstrings[0]) * (CS_SKY-CS_NAME))-1)
#endif
			{
				Com_Error (ERR_DROP, "Map name exceeds maximum allowed length");
			}
#if !KINGPIN
			else if (length > sizeof(sv.configstrings[CS_NAME])-1)
			{
				Com_Printf ("WARNING: Map name exceeds maximum allowed length of 63 characters. R1Q2 will try to accomodate it anyway.\n", LOG_SERVER|LOG_WARNING);
			}
#endif
		}
		else
		{
			Com_Printf ("WARNING: configstring %d ('%.32s...') spans more than one subscript.\n", LOG_SERVER|LOG_WARNING, index, MakePrintable(val, 0));
		}
	}

	if (index == CS_CDTRACK)
	{
		int		track;

		track = atoi(val);

		//only accept this if its non-zero to allow for extended map name
		if (sv.configstrings[CS_CDTRACK][0])
		{
			if (!track && atoi(sv.configstrings[CS_CDTRACK]) == 0)
			{
//				Com_Printf ("WARNING: Ignoring CS_CDTRACK to allow for extended map name length\n", LOG_SERVER|LOG_WARNING); // MH: unimportant
				// MH: just return here, surely?
				return;
/*				index = -1;
				val = "";*/
			}
			else
			{
				//the map name overflowed and we have a valid cd track so lets terminate it
				sv.configstrings[CS_NAME][sizeof(sv.configstrings[CS_NAME])-1] = 0;
			}
		}
	}
	else if (index == CS_MAPCHECKSUM)
	{
		//shouldn't touch this!
		Com_Error (ERR_HARD, "Game DLL tried to set CS_MAPCHECKSUM");
	}
#if !KINGPIN
	else if (index == CS_SKYROTATE)
	{
		//optimize to save space
		sprintf (safestring, "%g", atof(val));
		val = safestring;
	}
	else if (index == CS_SKYAXIS)
	{
		//optimize to save space
		vec3_t	axis;
		if (sscanf (val, "%f %f %f", &axis[0], &axis[1], &axis[2]) != 3)
		{
			Com_Printf ("GAME ERROR: Invalid CS_SKYAXIS configstring '%s'!\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG, val);
			if (sv_gamedebug->intvalue > 1)
				Sys_DebugBreak ();
			VectorClear (axis);
		}
		val = safestring;
		sprintf (safestring, "%g %g %g", axis[0], axis[1], axis[2]);
	}
#endif

	if (!strcmp (sv.configstrings[index], val))
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: Redundant update of configstring index %d (%s).\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, index, MakePrintable(val, 0));

		if (sv_gamedebug->intvalue >= 3)
			Sys_DebugBreak ();

		return;
	}

	if (index != -1)
	{
		strcpy (sv.configstrings[index], val);
		SV_KPNP_OnConfigstring (index, val);
	}

	// send the update to everyone
	if (sv.state != ss_loading)
	{
		//r1: why clear?
		//SZ_Clear (&sv.multicast);
		MSG_BeginWriting (svc_configstring);
		MSG_WriteShort (index);
		MSG_WriteString (val);
		SV_Multicast (NULL, MULTICAST_ALL_R);
	}
}



void EXPORT PF_WriteChar (int c)
{
	if (sv_gamedebug->intvalue)
	{
		if (c > 127 || c < -128)
		{
			Com_Printf ("GAME WARNING: Called gi.WriteChar (%d) which exceeds range for char.\n", LOG_WARNING|LOG_SERVER|LOG_GAMEDEBUG, c);
			if (sv_gamedebug->intvalue > 1)
				Sys_DebugBreak ();
		}
	}
	MSG_WriteChar (c);
}

void EXPORT PF_WriteByte (int c)
{
	if (sv_gamedebug->intvalue)
	{
		if (c > 255 || c < 0)
		{
			Com_Printf ("GAME WARNING: Called gi.WriteByte (%d) which exceeds range for byte.\n", LOG_WARNING|LOG_SERVER|LOG_GAMEDEBUG, c);
			if (sv_gamedebug->intvalue > 1)
				Sys_DebugBreak ();
		}
	}
	MSG_WriteByte (c & 0xFF);
}

void EXPORT PF_WriteShort (int c) {
	MSG_WriteShort (c);
}

void EXPORT PF_WriteLong (int c) {
	MSG_WriteLong (c);
}

void EXPORT PF_WriteFloat (float f) {
	MSG_WriteFloat (f);
}

void EXPORT PF_WriteString (const char *s) {
	MSG_WriteString (s);
}

void EXPORT PF_WritePos (vec3_t pos) {
	int prev = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_ORIGINAL);
	MSG_WritePos (pos);
	MSG_SetWriteProtocol (prev);
}

void EXPORT PF_WriteDir (vec3_t dir) {
	MSG_WriteDir (dir);
}

void EXPORT PF_WriteAngle (float f)
{
	MSG_WriteAngle (f);
}


/*
=================
PF_inPVS

Also checks portalareas so that doors block sight
=================
*/
qboolean EXPORT  PF_inPVS (vec3_t p1, vec3_t p2)
{
	int		leafnum1, leafnum2;
	int		cluster1, cluster2;
	int		area1, area2;
	byte	*mask;

	leafnum1 = CM_PointLeafnum (p1);
	area1 = CM_LeafArea (leafnum1);
	leafnum2 = CM_PointLeafnum (p2);
	area2 = CM_LeafArea (leafnum2);

	if (!CM_AreasConnected (area1, area2))
		return false;		// a door blocks sight

	cluster1 = CM_LeafCluster (leafnum1);
	cluster2 = CM_LeafCluster (leafnum2);
	if (cluster1 < 0 || cluster2 < 0)
		return false;

	mask = CM_ClusterPVS (cluster1);
	if ( mask && (!(mask[cluster2>>3] & (1<<(cluster2&7)) ) ) )
		return false;
	return true;
}


/*
=================
PF_inPHS

Also checks portalareas so that doors block sound
=================
*/
qboolean EXPORT PF_inPHS (vec3_t p1, vec3_t p2)
{
	int		leafnum1, leafnum2;
	int		cluster1, cluster2;
	int		area1, area2;
	byte	*mask;

	leafnum1 = CM_PointLeafnum (p1);
	area1 = CM_LeafArea (leafnum1);
	leafnum2 = CM_PointLeafnum (p2);
	area2 = CM_LeafArea (leafnum2);

	if (!CM_AreasConnected (area1, area2))
		return false;		// a door blocks hearing

	cluster1 = CM_LeafCluster (leafnum1);
	cluster2 = CM_LeafCluster (leafnum2);
	if (cluster1 < 0 || cluster2 < 0)
		return false;

	mask = CM_ClusterPHS (cluster1);
	if ( mask && (!(mask[cluster2>>3] & (1<<(cluster2&7)) ) ) )
		return false;		// more than one bounce away

	return true;
}

void EXPORT PF_StartSound (edict_t *entity, int channel, int sound_num, float volume,
    float attenuation, float timeofs)
{
#if !KINGPIN
	vec3_t		neworigin;
#endif

	if (!entity)
	{
		if (sv_gamedebug->intvalue)
			Com_Printf ("GAME WARNING: PF_StartSound: NULL entity, ignored\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG);

		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();
		return;
	}

	{
		int max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;
		int cs_sounds = sv.kpx_active ? sv.kpx_caps.cs_sounds : CS_SOUNDS;

		if (sound_num >= max_sounds || sound_num < 0)
		{
			Com_Printf ("GAME ERROR: PF_StartSound with illegal soundindex %d, ignored\n", LOG_SERVER|LOG_GAMEDEBUG|LOG_ERROR, sound_num);

			if (sv_gamedebug->intvalue >= 2)
				Sys_DebugBreak ();
			return;
		}

		channel &= ~CHAN_SERVER_ATTN_CALC;

#if KINGPIN
		{
			// MH: drop curse sounds when parental lock is enabled
			int p = NUM_FOR_EDICT(entity);
			if (p >= 1 && p <= maxclients->intvalue && svs.clients[p - 1].nocurse)
			{
				const char *path = sv.configstrings[cs_sounds + sound_num];
				if (((!strncmp(path, "actors/male/", 12) || !strncmp(path, "actors/female/", 14)) && strchr(path + 14, '/')) || !strncmp(path, "actors/player/male/profanity/", 29))
					return;
			}
		}
#endif
	}

#if !KINGPIN
	//r1: func_plat and friends trickery
	if (sv_func_plat_hack->intvalue)
	{
		if (entity->solid == SOLID_BSP && (channel & CHAN_NO_PHS_ADD))
		{
			const char	*s;
			int			type;

			type = 0;

			s = sv.configstrings[CS_SOUNDS + sound_num];

			//this is where the cvar gets its name :)
			if (!strcmp (s, "plats/pt1_strt.wav") || !strcmp (s, "plats/pt1_end.wav"))
				type = 1;
			else if (!strcmp (s, "doors/dr1_strt.wav") || !strcmp (s, "doors/dr1_end.wav"))
				type = 2;
			
			if (type)
			{
				//door or plat, do special attn. calculations serverside
				channel |= CHAN_SERVER_ATTN_CALC;
				channel &= ~CHAN_NO_PHS_ADD;
			
				//platform
				if (type == 1)
				{
					vec3_t	bounds;

					VectorSubtract (entity->maxs, entity->mins, bounds);

					neworigin[0] = entity->s.origin[0] + 0.5f * (entity->mins[0] + entity->maxs[0]);
					neworigin[1] = entity->s.origin[1] + 0.5f * (entity->mins[1] + entity->maxs[1]);
					neworigin[2] = entity->s.origin[2] + 0.5f * (entity->mins[2] + entity->maxs[2]);

					//r1: force the sound to the top of the actual platform (the bit you ride on)
					neworigin[2] += bounds[2] * 0.5f;

					SV_StartSound (neworigin, entity, channel, sound_num, volume, attenuation, timeofs);
					return;
				}
			}
		}
	}
#endif

	SV_StartSound (NULL, entity, channel, sound_num, volume, attenuation, timeofs);
}

//==============================================

/*
===============
SV_ShutdownGameProgs

Called when either the entire server is being killed, or
it is changing to a different game directory.
===============
*/
void SV_ShutdownGameProgs (void)
{
	int i;

	if (!ge)
		return;
	ge->Shutdown ();
	SV_PluginUnloadAll ();
	Sys_UnloadGame ();
	ge = NULL;
	sv_player = NULL;
	sv_thinking_client = NULL;
	if (svs.clients && maxclients)
	{
		for (i = 0; i < maxclients->intvalue; i++)
			svs.clients[i].edict = NULL;
	}
	svs.kpx_game_ex = false;
	svs.kpx_client_pmove_ex_offset = 0;
	svs.kpx_set_level_mode = NULL;

	Cvar_ForceSet ("g_features", "0");
	svs.game_features = 0;

	// MH: disable idle mode
	Cvar_ForceSet ("g_idle", "0");

	//r1: check all memory from game was cleaned.
	Z_CheckGameLeaks();
}

void SV_GetClientPmoveEx (const edict_t *ent, int out_origin[3], int out_velocity[3])
{
	if (!ent || !ent->client)
	{
		out_origin[0] = out_origin[1] = out_origin[2] = 0;
		out_velocity[0] = out_velocity[1] = out_velocity[2] = 0;
		return;
	}
	if (sv.kpx_active && svs.kpx_game_ex && svs.kpx_client_pmove_ex_offset > 0)
	{
		const kpx_pmove_coords_t *coords = (const kpx_pmove_coords_t *)((const byte *)ent->client + svs.kpx_client_pmove_ex_offset);
		out_origin[0] = coords->origin[0];
		out_origin[1] = coords->origin[1];
		out_origin[2] = coords->origin[2];
		out_velocity[0] = coords->velocity[0];
		out_velocity[1] = coords->velocity[1];
		out_velocity[2] = coords->velocity[2];
		return;
	}
	out_origin[0] = ent->client->ps.pmove.origin[0];
	out_origin[1] = ent->client->ps.pmove.origin[1];
	out_origin[2] = ent->client->ps.pmove.origin[2];
	out_velocity[0] = ent->client->ps.pmove.velocity[0];
	out_velocity[1] = ent->client->ps.pmove.velocity[1];
	out_velocity[2] = ent->client->ps.pmove.velocity[2];
}

void EXPORT SV_PmoveEx (pmove_t *pm, int origin32[3], int velocity32[3])
{
	PmoveEx (pm, origin32, velocity32);
}

static qboolean EXPORT SV_BeginFireScope (edict_t *attacker, qboolean useping)
{
	return AntiLagExt_BeginFireScope (attacker, useping);
}

static void EXPORT SV_EndFireScope (void)
{
	AntiLagExt_EndFireScope ();
}

/*
r1: pmove server wrapper.
any game DLL can supply a standard pmove_t which is then converted into an r1q2 enhanced
version (pmove_new_t) and passed onto pmove. think of it as a 'local version' of pmove - 
it allows the server to tag on extra data transparently to the game DLL, in this case,
the multiplier for clients running in the new protocol for fast spectator movement.
*/
void EXPORT SV_Pmove (pmove_t *pm)
{
#if KINGPIN
	Pmove (pm);
#else
	pmove_new_t epm;
	client_t	*cl;

	//transfer old pmove to new struct
	memcpy (&epm, pm, sizeof(pmove_t));

	//temporarily snap all other players to their final move positions so player clipping doesn't get screwed up
	if (sv_interpolated_pmove->intvalue && epm.s.pm_type != PM_SPECTATOR)
	{
		for (cl = svs.clients; cl < svs.clients + maxclients->intvalue; cl++)
		{
			if (cl->state < cs_spawned || cl == sv_client)
				continue;

			if (cl->current_move.elapsed < cl->current_move.msec)
			{
				FastVectorCopy (cl->edict->s.origin, cl->current_move.origin_saved);
				FastVectorCopy (cl->current_move.origin_end, cl->edict->s.origin);
				SV_LinkEdict (cl->edict);
			}
		}
	}

	//r1ch: allow non-client calls of this function
	if (sv_client && sv_client->protocol == PROTOCOL_R1Q2)
	{
		if (pm->s.pm_type == PM_SPECTATOR)
			epm.multiplier = 2;

		if (sv_strafejump_hack->intvalue)
			epm.strafehack = true;
		else
			epm.strafehack = false;
	}
	else
	{
		epm.multiplier = 1;
		if (sv_strafejump_hack->intvalue == 2)
			epm.strafehack = true;
		else
			epm.strafehack = false;
	}

#ifdef ENHANCED_SERVER
	epm.enhanced = true;
#else
	epm.enhanced = false;
#endif

	//pmove
	Pmove (&epm);

	//copy results back out
	memcpy (pm, &epm, sizeof(pmove_t));

	//restore old partial moves
	if (sv_interpolated_pmove->intvalue && epm.s.pm_type != PM_SPECTATOR)
	{
		for (cl = svs.clients; cl < svs.clients + maxclients->intvalue; cl++)
		{
			if (cl->state < cs_spawned || cl == sv_client)
				continue;

			if (cl->current_move.elapsed < cl->current_move.msec)
			{
				FastVectorCopy (cl->current_move.origin_saved, cl->edict->s.origin);
				SV_LinkEdict (cl->edict);
			}
		}
	}
#endif
}

/*
===============
SV_InitGameProgs

Init the game subsystem for a new map
===============
*/
#ifdef DEDICATED_ONLY
void EXPORT SCR_DebugGraph (float value, int color)
{
}
#endif

static void SV_FillGameLimitsFromCaps (kpx_game_limits_t *dst, const kpx_caps_t *caps, int max_object_bounds)
{
	memset (dst, 0, sizeof(*dst));
	dst->max_edicts = (int)caps->max_edicts;
	dst->max_models = (int)caps->max_models;
	dst->max_sounds = (int)caps->max_sounds;
	dst->max_images = (int)caps->max_images;
	dst->max_lightflares = (int)caps->max_lightflares;
	dst->max_juniors = (int)caps->max_juniors;
	dst->max_clients = (int)caps->max_clients;
	dst->max_object_bounds = max_object_bounds;
	dst->coord_bits = (int)caps->coord_bits;
	dst->cs_models = caps->cs_models;
	dst->cs_sounds = caps->cs_sounds;
	dst->cs_images = caps->cs_images;
	dst->cs_modelskins = caps->cs_modelskins;
	dst->cs_lights = caps->cs_lights;
	dst->cs_items = caps->cs_items;
	dst->cs_playerskins = caps->cs_playerskins;
	dst->cs_lightflares = caps->cs_lightflares;
	dst->cs_juniors = caps->cs_juniors;
	dst->cs_general = caps->cs_general;
	dst->max_configstrings = caps->max_configstrings;
}

void SV_InitGameProgs (void)
{
	edict_t			*ent;
	int				i;
	game_import_t	import;
	game_import_t	wrapped_import;
	game_export_t	*real_ge = NULL;
	kpx_caps_t		stock_caps;

	// unload anything we have now
	if (ge)
		SV_ShutdownGameProgs ();

	KPX_CapsInitStock (&stock_caps);
	SV_FillGameLimitsFromCaps (&svs.kpx_stock_limits, &stock_caps, MAX_OBJECT_BOUNDS);
	svs.kpx_set_level_mode = NULL;
	svs.kpx_game_ex = false;
	svs.kpx_client_pmove_ex_offset = 0;

	// load a new game dll
	import.multicast = SV_Multicast;
	import.unicast = PF_Unicast;
	import.bprintf = SV_BroadcastPrintf;
	import.dprintf = PF_dprintf;
	import.cprintf = PF_cprintf;
	import.centerprintf = PF_centerprintf;
	import.error = PF_error;

	import.linkentity = SV_LinkEdict;
	import.unlinkentity = SV_UnlinkEdict;
	import.BoxEdicts = SV_AreaEdicts;
	import.trace = SV_Trace;
	import.pointcontents = SV_PointContents;
	import.setmodel = PF_setmodel;
	import.inPVS = PF_inPVS;
	import.inPHS = PF_inPHS;
	import.Pmove = SV_Pmove;

	import.modelindex = SV_ModelIndex;
	import.soundindex = SV_SoundIndex;
	import.imageindex = SV_ImageIndex;

	import.configstring = PF_Configstring;
	import.sound = PF_StartSound;
	import.positioned_sound = SV_StartSound;

	import.WriteChar = PF_WriteChar;
	import.WriteByte = PF_WriteByte;
	import.WriteShort = PF_WriteShort;
	import.WriteLong = PF_WriteLong;
	import.WriteFloat = PF_WriteFloat;
	import.WriteString = PF_WriteString;
	import.WritePosition = PF_WritePos;
	import.WriteDir = PF_WriteDir;
	import.WriteAngle = PF_WriteAngle;

	import.TagMalloc = Z_TagMallocGame;
	import.TagFree = Z_FreeGame;
	import.FreeTags = Z_FreeTagsGame;

	import.cvar = Cvar_GameGet;
	import.cvar_set = Cvar_Set;
	import.cvar_forceset = Cvar_ForceSet;

	import.argc = Cmd_Argc;
	import.argv = Cmd_Argv;
	import.args = Cmd_Args;
	import.AddCommandString = Cbuf_AddText;

	import.DebugGraph = SCR_DebugGraph;
	import.SetAreaPortalState = CM_SetAreaPortalState;
	import.AreasConnected = CM_AreasConnected;

#if KINGPIN
	import.skinindex = SV_SkinIndex;
	import.ClearObjectBoundsCached = MDX_ClearObjectBoundsCached;
	import.StopRender = VID_StopRender;
	import.GetObjectBounds = MDX_GetObjectBounds;
	import.SaveCurrentGame = SV_SaveNewLevel;
#endif

	SV_PluginWrapImports (&import, &wrapped_import);

	if (kp_extlimits_game && kp_extlimits_game->value != 0)
	{
		game_import_ex_t	import_ex;
		game_export_ex_t	*ge_ex;
		qboolean			found_ex = false;
		kpx_caps_t			caps;

		KPX_CapsInitExtended (&caps);
		svs.kpx_caps = caps;
		SV_FillGameLimitsFromCaps (&svs.kpx_ext_limits, &caps, KPX_DEFAULT_MAX_OBJECT_BOUNDS);

		memset (&import_ex, 0, sizeof(import_ex));
		import_ex.apiversion = GAME_API_VERSION_KPX;
		import_ex.struct_size = (int)sizeof(import_ex);
		import_ex.base = wrapped_import;
		import_ex.limits = svs.kpx_ext_limits;
		import_ex.PmoveEx = SV_PmoveEx;
		import_ex.BeginFireScope = SV_BeginFireScope;
		import_ex.EndFireScope = SV_EndFireScope;

		ge_ex = (game_export_ex_t *)Sys_GetGameAPIEx (&import_ex, sv.attractloop, &found_ex);
		if (!found_ex)
		{
			/* Graceful v3 fallback: never crash stock/legacy v3 game DLLs when kp_extlimits_game is enabled */
			Com_Printf ("Note: Game DLL does not export GetGameAPIEx (v%i); falling back to Protocol 32 v3 API.\n",
				LOG_SERVER | LOG_NOTICE, GAME_API_VERSION_KPX);
		}
		else
		{
			if (!ge_ex)
				Com_Error (ERR_HARD, "failed to load KPX game DLL");
			if (ge_ex->apiversion != GAME_API_VERSION_KPX
				|| ge_ex->struct_size < (int)offsetof(game_export_ex_t, SetLevelMode))
			{
				Sys_UnloadGame ();
				ge = NULL;
				Com_Error (ERR_HARD, "KPX game DLL is API version %i (size %i), expected %i",
					ge_ex->apiversion, ge_ex->struct_size, GAME_API_VERSION_KPX);
				return;
			}
			svs.kpx_game_ex = true;
			svs.kpx_client_pmove_ex_offset = ge_ex->client_pmove_ex_offset;
			if (ge_ex->struct_size >= (int)sizeof(game_export_ex_t))
				svs.kpx_set_level_mode = ge_ex->SetLevelMode;
			real_ge = &ge_ex->base;
			Com_Printf ("Loaded KPX Game DLL, version %d%s\n", LOG_SERVER, ge_ex->apiversion,
				svs.kpx_set_level_mode ? " (per-map P32/P33 SetLevelMode)" : "");
		}
	}

	if (!real_ge)
	{
		KPX_CapsInitStock (&svs.kpx_caps);
		svs.kpx_game_ex = false;
		svs.kpx_client_pmove_ex_offset = 0;
		svs.kpx_set_level_mode = NULL;

		real_ge = (game_export_t *)Sys_GetGameAPI (&wrapped_import, sv.attractloop);

		if (!real_ge)
			Com_Error (ERR_HARD, "failed to load game DLL");

		i = real_ge->apiversion;

		if (i != GAME_API_VERSION)
		{
			//note, don't call usual unloadgame since that executes DLL code (which is invalid)
			Sys_UnloadGame ();
			ge = NULL;
			Com_Error (ERR_HARD, "Game is API version %i (not supported).", i);
			return;
		}

		Com_Printf ("Loaded Game DLL, version %d\n", LOG_SERVER, real_ge->apiversion);
	}

	//r1: verify we got essential exports
	if (!real_ge->ClientCommand || !real_ge->ClientBegin || !real_ge->ClientConnect || !real_ge->ClientDisconnect || !real_ge->ClientUserinfoChanged ||
		!real_ge->ReadGame || !real_ge->ReadLevel || !real_ge->RunFrame || !real_ge->ServerCommand || !real_ge->Shutdown || !real_ge->SpawnEntities ||
		!real_ge->WriteGame || !real_ge->WriteLevel || !real_ge->Init)
		Com_Error (ERR_HARD, "Game is missing required exports");

	ge = SV_PluginLoadAll (real_ge);

	ge->Init ();
	if (!ge->edicts)
		Com_Error (ERR_HARD, "Game failed to initialize globals.edicts");

	if (g_features->intvalue)
	{
		svs.game_features = g_features->intvalue;
		Com_Printf ("Extended game features enabled:%s%s%s%s%s%s%s\n", LOG_SERVER,
#if KINGPIN
			svs.game_features & GMF_CLIENTPOV ? " GMF_CLIENTPOV" : "", 
#else
			svs.game_features & GMF_CLIENTNUM ? " GMF_CLIENTNUM" : "", 
#endif
			svs.game_features & GMF_WANT_ALL_DISCONNECTS ? " GMF_WANT_ALL_DISCONNECTS" : "", 
#if KINGPIN
			svs.game_features & GMF_CLIENTTEAM ? " GMF_CLIENTTEAM" : "",
			svs.game_features & GMF_CLIENTNOENTS ? " GMF_CLIENTNOENTS" : "",
#else
			svs.game_features & GMF_PROPERINUSE ? " GMF_PROPERINUSE" : "", 
			svs.game_features & GMF_MVDSPEC ? " GMF_MVDSPEC" : "",
#endif
			svs.game_features & GMF_WANT_COUNTRY ? " GMF_WANT_COUNTRY" : "",
			svs.game_features & GMF_VARIABLE_FPS ? " GMF_VARIABLE_FPS" : "",
			svs.game_features & GMF_KPX_ANTILAG_SCOPE ? " GMF_KPX_ANTILAG_SCOPE" : "");
	}
	else
		svs.game_features = 0;

	// MH: disable variable FPS if not supported by game
	if (!(svs.game_features & GMF_VARIABLE_FPS) && sv_fps->intvalue != 10)
	{
		Com_Printf("Variable FPS unsupported by game, resetting sv_fps to 10\n", LOG_SERVER | LOG_WARNING);
		Cvar_Set("sv_fps", "10");
	}

	// MH: disable built-in antilag if game has its own enabled (unless Wave 2 A1 sv_antilag_force_engine=1)
	if (sv_antilag->intvalue)
	{
		cvar_t *antilag = Cvar_Get("antilag", NULL, 0);
		if (antilag && antilag->value)
		{
			if (sv_antilag_force_engine && sv_antilag_force_engine->intvalue)
			{
				Com_Printf("sv_antilag_force_engine=1: overriding game antilag=%g to 0 (unified engine sv_antilag active)\n", LOG_SERVER, antilag->value);
				Cvar_Set("antilag", "0");
			}
			else
			{
				Com_Printf("Game has its own antilag (antilag=%g), setting sv_antilag to 0\n", LOG_SERVER | LOG_WARNING, antilag->value);
				Cvar_Set("sv_antilag", "0");
			}
		}
	}

#if !KINGPIN
	memset (&svs.entities, 0, sizeof(svs.entities));
#endif

	//r1: moved from SV_InitGame to here.
	for (i=0 ; i<maxclients->intvalue ; i++)
	{
		ent = EDICT_NUM(i+1);
		ent->s.number = i+1;
		svs.clients[i].edict = ent;
		memset (&svs.clients[i].lastcmd, 0, sizeof(svs.clients[i].lastcmd));
	}
}
