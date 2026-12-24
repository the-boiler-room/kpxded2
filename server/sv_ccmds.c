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
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif
#include <time.h>

/*
===============================================================================

OPERATOR CONSOLE ONLY COMMANDS

These commands can only be entered from stdin or by a remote operator datagram
===============================================================================
*/

/*
====================
SV_SetMaster_f

Specify a list of master servers
====================
*/
static void SV_SetMaster_f (void)
{
	int		i, slot;
	extern cvar_t	*public_server; // MH: should heartbeats be sent
#if KINGPIN
	extern qboolean	master_gs[MAX_MASTERS];		// MH: master servers are Gamespy?
#endif

	// only dedicated servers send heartbeats
	if (!dedicated->intvalue)
	{
		Com_Printf ("Only dedicated servers use masters.\n", LOG_GENERAL);
		return;
	}

	// make sure the server is listed public
	if (!public_server->intvalue) // MH: check it isn't already
		Cvar_Set ("public", "1");

	memset (&master_adr, 0, sizeof(master_adr));
#if KINGPIN
	memset (&master_gs, 0, sizeof(master_gs)); // MH: reset Gamespy status
#endif

	if (sv_global_master->intvalue)
	{
		NET_StringToAdr (GLOBAL_MASTER, &master_adr[0]);
		slot = 1;
	}
	else
		slot = 0;

	for (i=1 ; i<Cmd_Argc() ; i++)
	{
		if (slot == MAX_MASTERS)
			break;

		if (!NET_StringToAdr (Cmd_Argv(i), &master_adr[slot]))
		{
			Com_Printf ("Bad address: %s\n", LOG_GENERAL, Cmd_Argv(i));
			continue;
		}

		if (master_adr[slot].port == 0)
			master_adr[slot].port = ShortSwap (PORT_MASTER);

		// don't allow specifying global master twice.
		// MH: check IP instead of hostname
		if (sv_global_master->intvalue && !memcmp(&master_adr[0], &master_adr[slot], sizeof(master_adr[0])))
		{
			master_adr[slot].port = 0;
			continue;
		}

		Com_Printf ("Master server at %s\n", LOG_GENERAL, NET_AdrToString (&master_adr[slot]));

		if (svs.initialized)
		{
			Com_Printf ("Sending a ping.\n", LOG_GENERAL|LOG_NOTICE);

			Netchan_OutOfBandPrint (NS_SERVER, &master_adr[slot], "ping");
		}

		slot++;
	}

	svs.last_heartbeat = curtime - 9999999; // MH: using wall clock (not server time)
}

qboolean StringIsNumeric (const char *s)
{
	const char	*p;

	if (!s[0])
		return false;

	p = s;

	while (p[0])
	{
		if (!isdigit (p[0]))
			return false;
		p++;
	}

	return true;
}

static int MaskBits (uint32 mask)
{
	int		i;
	int		bits;

	bits = 0;

	for (i = 0; i < 32; i++)
	{
		if (mask & (1 << i))
			bits++;
	}

	return bits;
}

// MH: IP and mask to string
char *IPMaskToString(uint32 ip, uint32 mask)
{
	static char s[32];
	Com_sprintf(s, sizeof(s), mask == 0xffffffff ? "%s" : "%s/%d", NET_inet_ntoa(ip), MaskBits(mask));
	return s;
}

static qboolean ValidateIPMask (char *ip, netadr_t *from, int *outmask)
{
	char	*s;
	int		mask;

	s = strchr (ip, '/');
	if (s)
	{
		s[0] = 0;
		s++;
		if (!StringIsNumeric(s)) // MH: check for a number
		{
			Com_Printf ("Invalid IP mask.\n", LOG_GENERAL);
			return false;
		}
		mask = atoi (s);
		if (mask < 0 || mask > 32)
		{
			Com_Printf ("Invalid IP mask.\n", LOG_GENERAL);
			return false;
		}
	}
	else
	{
		mask = 32;
	}

	if (!(NET_StringToAdr (ip, from)))
	{
		Com_Printf ("Can't find address for '%s'\n", LOG_GENERAL, ip);
		return false;
	}

	*outmask = mask;

	// MH: apply mask
	*(uint32 *)from->ip &= NET_htonl(CalcMask(mask));

	return true;
}

static void DumpNetBlockList (netblock_t *list)
{
	while (list->next)
	{
		list = list->next;

		Com_Printf ("%s\n", LOG_GENERAL, IPMaskToString(list->ip, list->mask));
	}
}

/*
==================
SV_SetPlayer

Sets sv_client and sv_player to the player with idnum Cmd_Argv(1)
==================
*/
static qboolean SV_SetPlayer (void)
{
	client_t	*cl;
	int			i;
	int			idnum;
	char		*s;

	if (Cmd_Argc() < 2)
		return false;

	s = Cmd_Argv(1);

	// numeric values are just slot numbers
	if (StringIsNumeric (s))
	{
		idnum = atoi(s);
		if (idnum < 0 || idnum >= maxclients->intvalue)
		{
			Com_Printf ("Bad client slot: %i\n", LOG_GENERAL, idnum);
			return false;
		}

		sv_client = &svs.clients[idnum];
		sv_player = sv_client->edict;
		if (sv_client->state <= cs_zombie)
		{
			Com_Printf ("Client %i is not active\n", LOG_GENERAL, idnum);
			return false;
		}
		return true;
	}

	// check for a name match
	for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
	{
		if (cl->state <= cs_zombie)
			continue;

		if (!strcmp(cl->name, s))
		{
			sv_client = cl;
			sv_player = sv_client->edict;
			return true;
		}
	}

	// check for a subname match
	if (sv_enhanced_setplayer->intvalue)
	{
		for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
		{
			if (cl->state <= cs_zombie)
				continue;

			if (strstr(cl->name, s))
			{
				sv_client = cl;
				sv_player = sv_client->edict;
				return true;
			}
		}
	}

	Com_Printf ("Userid %s is not on the server\n", LOG_GENERAL, s);
	return false;
}


/*
===============================================================================

SAVEGAME FILES

===============================================================================
*/

/*
=====================
SV_WipeSavegame

Delete save/<XXX>/
=====================
*/
static void SV_WipeSavegame (char *savename)
{
	char	name[MAX_OSPATH];
	char	*s;

	Com_DPrintf("SV_WipeSaveGame(%s)\n", savename);

	Com_sprintf (name, sizeof(name), "%s/save/%s/server.ssv", FS_Gamedir (), savename);
	remove (name);
	Com_sprintf (name, sizeof(name), "%s/save/%s/game.ssv", FS_Gamedir (), savename);
	remove (name);

	Com_sprintf (name, sizeof(name), "%s/save/%s/*.sav", FS_Gamedir (), savename);
	s = Sys_FindFirst( name, 0, 0 );
	while (s)
	{
		remove (s);
		s = Sys_FindNext( 0, 0 );
	}
	Sys_FindClose ();
	Com_sprintf (name, sizeof(name), "%s/save/%s/*.sv2", FS_Gamedir (), savename);
	s = Sys_FindFirst(name, 0, 0 );
	while (s)
	{
		remove (s);
		s = Sys_FindNext( 0, 0 );
	}
	Sys_FindClose ();
}


/*
================
qCopyFile
================
*/
static void qCopyFile (char *src, char *dst)
{
	FILE	*f1, *f2;
	size_t	l;
	byte	buffer[65536];

	Com_DPrintf ("qCopyFile (%s, %s)\n", src, dst);

	f1 = fopen (src, "rb");
	if (!f1)
		return;
	f2 = fopen (dst, "wb");
	if (!f2)
	{
		fclose (f1);
		return;
	}

	for (;;)
	{
		l = fread (buffer, 1, sizeof(buffer), f1);
		if (!l)
		{
			if (ferror (f1))
				Com_Printf ("WARNING: qCopyFile: fread() failed.\n", LOG_GENERAL|LOG_WARNING);
			break;
		}

		fwrite (buffer, 1, l, f2);
	}

	fclose (f1);
	fclose (f2);
}


/*
================
SV_CopySaveGame
================
*/
static void SV_CopySaveGame (char *src, char *dst)
{
	char	name[MAX_OSPATH], name2[MAX_OSPATH];
	size_t	l;
	size_t	len;
	char	*found;

	Com_DPrintf("SV_CopySaveGame(%s, %s)\n", src, dst);

	SV_WipeSavegame (dst);

	// copy the savegame over
	Com_sprintf (name, sizeof(name), "%s/save/%s/server.ssv", FS_Gamedir(), src);
	Com_sprintf (name2, sizeof(name2), "%s/save/%s/server.ssv", FS_Gamedir(), dst);
	FS_CreatePath (name2);
	qCopyFile (name, name2);

	Com_sprintf (name, sizeof(name), "%s/save/%s/game.ssv", FS_Gamedir(), src);
	Com_sprintf (name2, sizeof(name2), "%s/save/%s/game.ssv", FS_Gamedir(), dst);
	qCopyFile (name, name2);

	Com_sprintf (name, sizeof(name), "%s/save/%s/", FS_Gamedir(), src);
	len = strlen(name);
	Com_sprintf (name, sizeof(name), "%s/save/%s/*.sav", FS_Gamedir(), src);
	found = Sys_FindFirst(name, 0, 0 );

	while (found)
	{
		strcpy (name+len, found+len);

		Com_sprintf (name2, sizeof(name2), "%s/save/%s/%s", FS_Gamedir(), dst, found+len);
		qCopyFile (name, name2);

		// change sav to sv2
		l = strlen(name);
		strcpy (name+l-3, "sv2");
		l = strlen(name2);
		strcpy (name2+l-3, "sv2");
		qCopyFile (name, name2);

		found = Sys_FindNext( 0, 0 );
	}
	Sys_FindClose ();
}


/*
==============
SV_WriteLevelFile

==============
*/
static void SV_WriteLevelFile (void)
{
	char	name[MAX_OSPATH];
	FILE	*f;

	Com_DPrintf("SV_WriteLevelFile()\n");

	Com_sprintf (name, sizeof(name), "%s/save/current/%s.sv2", FS_Gamedir(), sv.name);
	f = fopen(name, "wb");
	if (!f)
	{
		Com_Printf ("Failed to open %s\n", LOG_GENERAL, name);
		return;
	}
	if (sv.kpx_active)
	{
		int magic = ('S' << 24) | ('X' << 16) | ('P' << 8) | 'K'; /* "KPXS" */
		int max_cs = sv.kpx_caps.max_configstrings;
		fwrite (&magic, sizeof(magic), 1, f);
		fwrite (&sv.kpx_caps, sizeof(sv.kpx_caps), 1, f);
		fwrite (sv.configstrings, MAX_QPATH, (size_t)max_cs, f);
	}
	else
	{
		fwrite (sv.configstrings, MAX_QPATH, MAX_CONFIGSTRINGS, f);
	}
	CM_WritePortalState (f);
	fclose (f);

	Com_sprintf (name, sizeof(name), "%s/save/current/%s.sav", FS_Gamedir(), sv.name);
	ge->WriteLevel (name);
}

/*
==============
SV_ReadLevelFile

==============
*/
void SV_ReadLevelFile (void)
{
	char	name[MAX_OSPATH];
	FILE	*f;
	int		magic = 0;

	Com_DPrintf("SV_ReadLevelFile()\n");

	Com_sprintf (name, sizeof(name), "%s/save/current/%s.sv2", FS_Gamedir(), sv.name);
	f = fopen(name, "rb");
	if (!f)
	{
		Com_Printf ("Failed to open %s\n", LOG_GENERAL, name);
		return;
	}
	if (sv.kpx_active)
	{
		kpx_caps_t	saved_caps;
		int			read_cs;

		if (fread (&magic, sizeof(magic), 1, f) != 1 || magic != (('S' << 24) | ('X' << 16) | ('P' << 8) | 'K'))
		{
			fclose (f);
			Com_Error (ERR_DROP, "SV_ReadLevelFile: expected KPXS extended save header in %s", name);
		}
		if (fread (&saved_caps, sizeof(saved_caps), 1, f) != 1)
		{
			fclose (f);
			Com_Error (ERR_DROP, "SV_ReadLevelFile: truncated KPXS header in %s", name);
		}
		read_cs = saved_caps.max_configstrings;
		if (read_cs > sv.kpx_caps.max_configstrings)
		{
			fclose (f);
			Com_Error (ERR_DROP, "SV_ReadLevelFile: save configstrings %i exceed active limit %i", read_cs, sv.kpx_caps.max_configstrings);
		}
		FS_Read (sv.configstrings, (size_t)read_cs * MAX_QPATH, f);
	}
	else
	{
		FS_Read (sv.configstrings, (size_t)MAX_CONFIGSTRINGS * MAX_QPATH, f);
	}
	CM_ReadPortalState (f);
	fclose (f);

	Com_sprintf (name, sizeof(name), "%s/save/current/%s.sav", FS_Gamedir(), sv.name);
	ge->ReadLevel (name);
}

/*
==============
SV_WriteServerFile

==============
*/
static void SV_WriteServerFile (qboolean autosave)
{
	FILE	*f;
	cvar_t	*var;
	char	name[MAX_OSPATH], string[128];
	char	comment[32];
	time_t	aclock;
	struct tm	*newtime;

	Com_DPrintf("SV_WriteServerFile(%s)\n", autosave ? "true" : "false");

	Com_sprintf (name, sizeof(name), "%s/save/current/server.ssv", FS_Gamedir());
	f = fopen (name, "wb");
	if (!f)
	{
		Com_Printf ("Couldn't write %s\n", LOG_GENERAL, name);
		return;
	}
	// write the comment field
	memset (comment, 0, sizeof(comment));

	if (!autosave)
	{
		time (&aclock);
		newtime = localtime (&aclock);
		Com_sprintf (comment,sizeof(comment), "%2i:%i%i %2i/%2i  ", newtime->tm_hour
			, newtime->tm_min/10, newtime->tm_min%10,
			newtime->tm_mon+1, newtime->tm_mday);
		strncat (comment, sv.configstrings[CS_NAME], sizeof(comment)-1-strlen(comment) );
	}
	else

	{	// autosaved
		Com_sprintf (comment, sizeof(comment), "ENTERING %s", sv.configstrings[CS_NAME]);
	}

	fwrite (comment, 1, sizeof(comment), f);

	// write the mapcmd
	fwrite (svs.mapcmd, 1, sizeof(svs.mapcmd), f);

	// write all CVAR_LATCH cvars
	// these will be things like coop, skill, deathmatch, etc
	for (var = cvar_vars ; var ; var=var->next)
	{
		if (!(var->flags & CVAR_LATCH))
			continue;
		if (strlen(var->name) >= sizeof(name)-1
			|| strlen(var->string) >= sizeof(string)-1)
		{
			Com_Printf ("Cvar too long: %s = %s\n", LOG_SERVER|LOG_WARNING, var->name, var->string);
			continue;
		}
		memset (name, 0, sizeof(name));
		memset (string, 0, sizeof(string));
		strcpy (name, var->name);
		strcpy (string, var->string);
		fwrite (name, 1, sizeof(name), f);
		fwrite (string, 1, sizeof(string), f);
	}

	fclose (f);

	// write game state
	Com_sprintf (name, sizeof(name), "%s/save/current/game.ssv", FS_Gamedir());
	ge->WriteGame (name, autosave);
}

/*
==============
SV_ReadServerFile

==============
*/
static void SV_ReadServerFile (void)
{
	FILE	*f;
	char	name[MAX_OSPATH], string[128];
	char	comment[32];
	char	mapcmd[MAX_TOKEN_CHARS];

	Com_DPrintf("SV_ReadServerFile()\n");

	Com_sprintf (name, sizeof(name), "%s/save/current/server.ssv", FS_Gamedir());
	f = fopen (name, "rb");
	if (!f)
	{
		Com_Printf ("Couldn't read %s\n", LOG_GENERAL, name);
		return;
	}
	// read the comment field
	FS_Read (comment, sizeof(comment), f);

	// read the mapcmd
	FS_Read (mapcmd, sizeof(mapcmd), f);

	// read all CVAR_LATCH cvars
	// these will be things like coop, skill, deathmatch, etc
	//while (1)
	for (;;)
	{
		if (!fread (name, 1, sizeof(name), f))
			break;
		FS_Read (string, sizeof(string), f);
		Com_DPrintf ("Set %s = %s\n", name, string);
		Cvar_ForceSet (name, string);
	}

	fclose (f);

	// start a new game fresh with new cvars
	SV_InitGame ();

	strcpy (svs.mapcmd, mapcmd);

	// read game state
	Com_sprintf (name, sizeof(name), "%s/save/current/game.ssv", FS_Gamedir());
	ge->ReadGame (name);
}


//=========================================================




/*
==================
SV_DemoMap_f

Puts the server in demo mode on a specific map/cinematic
==================
*/
static void SV_DemoMap_f (void)
{
	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Purpose: View a recorded demo without loading a Game DLL.\n"
					"Syntax : demomap <filename>\n"
					"Example: demomap demo1.dm2\n", LOG_GENERAL);
		//Com_Printf ("USAGE: demomap <demoname.dm2>\n");
		return;
	}

	SV_Map (true, Cmd_Argv(1), false );
}

/*
==================
SV_GameMap_f

Saves the state of the map just being exited and goes to a new map.

If the initial character of the map string is '*', the next map is
in a new unit, so the current savegame directory is cleared of
map files.

Example:

*inter.cin+jail

Clears the archived maps, plays the inter.cin cinematic, then
goes to map jail.bsp.
==================
*/
static void SV_GameMap_f (void)
{
	char		expanded[MAX_QPATH];
	char		map[MAX_TOKEN_CHARS];
	int			i;
	client_t	*cl;

	if (Cmd_Argc() != 2)
	{
		//Com_Printf ("USAGE: gamemap <mapname>\n");
		Com_Printf ("Purpose: Change the level.\n"
					"Syntax : gamemap <mapname>\n"
#if KINGPIN
					"Example: gamemap kpdm1\n", LOG_GENERAL);
#else
					"Example: gamemap q2dm1\n", LOG_GENERAL);
#endif
		return;
	}

	Com_DPrintf("SV_GameMap(%s)\n", Cmd_Argv(1));

	//SV_Map nukes cmd_arg*
	Q_strncpy (map, Cmd_Argv(1), sizeof(map)-1);

	// MH: no need for a save directory in deathmatch
	if (!Cvar_IntValue ("deathmatch"))
		FS_CreatePath (va("%s/save/current/", FS_Gamedir()));

	// check for clearing the current savegame
	if (map[0] == '*')
	{
		// wipe all the *.sav files
		SV_WipeSavegame ("current");
	}
	else
	{	// save the map just exited
		if (!strchr (map, '.') && !strchr (map, '$'))
		{
			Com_sprintf (expanded, sizeof(expanded), "maps/%s.bsp", map);

			//r1: check it exists
            //if (FS_LoadFile (expanded, NULL) == -1)
			if (!CM_MapWillLoad (expanded))
			{
				Com_Printf ("Can't find map '%s'\n", LOG_GENERAL, map);
				return;
			}
		}		
		
		// MH: don't bother saving the game in deathmatch
		if (sv.state == ss_game && !Cvar_IntValue ("deathmatch"))
		{
			qboolean	savedInuse[MAX_CLIENTS];
			// clear all the client inuse flags before saving so that
			// when the level is re-entered, the clients will spawn
			// at spawn points instead of occupying body shells
			//savedInuse = malloc(maxclients->value * sizeof(qboolean));
			for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
			{
				savedInuse[i] = cl->edict->inuse;
				cl->edict->inuse = false;
			}

			SV_WriteLevelFile ();

			// we must restore these for clients to transfer over correctly
			for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
				cl->edict->inuse = savedInuse[i];
			//free (savedInuse);
		}
	}

	// start up the next map
	SV_Map (false, map, false );

	// archive server state
	strncpy (svs.mapcmd, map, sizeof(svs.mapcmd)-1);

	// copy off the level to the autosave slot
	if (!dedicated->intvalue && !Cvar_IntValue ("deathmatch"))
	{
		SV_WriteServerFile (true);
		SV_CopySaveGame ("current", "save0");
	}
}

/*
==================
SV_Map_f

Goes directly to a given map without any savegame archiving.
For development work
==================
*/
static void SV_Map_f (void)
{
	char	*map;
	char	expanded[MAX_QPATH];
	//extern cvar_t	*fs_gamedirvar;

	if (Cmd_Argc() != 2)
	{
		//Com_Printf ("USAGE: map <mapname>\n");
		Com_Printf ("Purpose: Reset game state and begin a level.\n"
					"Syntax : map <mapname>\n"
#if KINGPIN
					"Example: map kpdm1\n", LOG_GENERAL);
#else
					"Example: map q2dm1\n", LOG_GENERAL);
#endif
		return;
	}

	if (sv.state == ss_game && Cvar_GetNumLatchedVars() == 0)
	{
		if (sv_allow_map->intvalue == 0)
		{
			static	qboolean warned = false;

			Com_Printf ("WARNING: Using 'map' will reset the game state. Use 'gamemap' to change levels.\n", LOG_GENERAL);
			if (!warned)
			{
				Com_Printf ("(Set the cvar 'sv_allow_map 1' if you wish to disable this check)\n", LOG_GENERAL);
				warned = true;
			}
			return;
		}
		else if (sv_allow_map->intvalue == 2)
		{
			SV_GameMap_f ();
			return;
		}
	}

	// if not a pcx, demo, or cinematic, check to make sure the level exists
	map = Cmd_Argv(1);
	if (!strchr (map, '.') && !strchr (map, '$') && *map != '*')
	{
		Com_sprintf (expanded, sizeof(expanded), "maps/%s.bsp", map);

		//r1: check it exists
        //if (FS_LoadFile (expanded, NULL) == -1)
		if (!CM_MapWillLoad (expanded))
		{			
			Com_Printf ("Can't find map '%s'\n", LOG_GENERAL, map);
			return;
		}
	}

	sv.state = ss_dead;		// don't save current level when changing
	SV_WipeSavegame("current");
	SV_GameMap_f ();
}

// MH: Dumps the current map's entity string (for use in override files)
static void SV_DumpEnts_f(void)
{
	char	name[MAX_OSPATH];
	FILE	*f;
	const char *entities;

	entities = CM_EntityString();
	if (!entities[0]) {
		Com_Printf ("No map loaded\n", LOG_GENERAL);
		return;
	}

	if (Cmd_Argc() != 2) {
		Com_Printf ("Purpose: Dump the current map's entities to a file.\n"
					"Syntax : dumpents <filename>\n"
#if KINGPIN
					"Example: dumpents kpdm1.bsp.override\n", LOG_GENERAL);
#else
					"Example: dumpents q2dm1.ents\n", LOG_GENERAL);
#endif
		return;
	}

	if (!SV_IsSafeRelPath(Cmd_Argv(1), false))
	{
		Com_Printf ("Illegal filename.\n", LOG_GENERAL);
		return;
	}

	Com_sprintf (name, sizeof(name), "%s/maps/%s", FS_Gamedir(), Cmd_Argv(1));

	f = fopen(name, "wb");
	if (!f)
	{
		Com_Printf ("Failed to open %s\n", LOG_GENERAL, name);
		return;
	}
	// including map name in first line comment (expected by Kingpin override files)
	fprintf(f, "//%s\n%s", sv.name, entities);
	fclose(f);

	Com_Printf ("Dumped entities to %s\n", LOG_GENERAL, name);
}

/*
=====================================================================

  SAVEGAMES

=====================================================================
*/


/*
==============
SV_Loadgame_f

==============
*/
static void SV_Loadgame_f (void)
{
	char	name[MAX_OSPATH];
	FILE	*f;
	char	*dir;

	if (Cmd_Argc() != 2)
	{
		//Com_Printf ("USAGE: loadgame <directory>\n");
		Com_Printf ("Purpose: Load a saved game.\n"
					"Syntax : load <directory>\n"
					"Example: load base1\n", LOG_GENERAL);
		return;
	}

	dir = Cmd_Argv(1);
	if (strstr (dir, "..") || strchr (dir, '/') || strchr (dir, '\\') )
	{
		Com_Printf ("Bad savedir.\n", LOG_GENERAL);
		return;
	}

	// make sure the server.ssv file exists
	Com_sprintf (name, sizeof(name), "%s/save/%s/server.ssv", FS_Gamedir(), Cmd_Argv(1));
	f = fopen (name, "rb");
	if (!f)
	{
		Com_Printf ("No such savegame: %s\n", LOG_GENERAL, name);
		return;
	}
	fclose (f);

	Com_Printf ("Loading game...\n", LOG_GENERAL);

	SV_CopySaveGame (Cmd_Argv(1), "current");

	SV_ReadServerFile ();

	// go to the map
	sv.state = ss_dead;		// don't save current level when changing
	SV_Map (false, svs.mapcmd, true);
}



/*
==============
SV_Savegame_f

==============
*/
static void SV_Savegame_f (void)
{
	char	*dir;

	if (sv.state != ss_game)
	{
		Com_Printf ("You must be in a game to save.\n", LOG_GENERAL);
		return;
	}

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("USAGE: save <directory>\n", LOG_GENERAL);
		return;
	}

	if (Cvar_IntValue("deathmatch"))
	{
		Com_Printf ("Can't savegame in a deathmatch\n", LOG_GENERAL);
		return;
	}

	if (!strcmp (Cmd_Argv(1), "current"))
	{
		Com_Printf ("Can't save to 'current'\n", LOG_GENERAL);
		return;
	}

	dir = Cmd_Argv(1);
	if (strstr (dir, "..") || strchr (dir, '/') || strchr (dir, '\\') )
	{
		Com_Printf ("Bad savedir.\n", LOG_GENERAL);
		return;
	}

	Com_Printf ("Saving game...\n", LOG_GENERAL);

	// archive current level, including all client edicts.
	// when the level is reloaded, they will be shells awaiting
	// a connecting client
	SV_WriteLevelFile ();

	// save server state
	SV_WriteServerFile (false);

	// copy it off
	SV_CopySaveGame ("current", dir);

	Com_Printf ("Done.\n", LOG_GENERAL);
}

#if KINGPIN
void EXPORT SV_SaveNewLevel(void)
{
	SV_WriteLevelFile ();
	SV_WriteServerFile (true);
	SV_CopySaveGame ("current", "save0");
}
#endif

static void SV_CheckCvarBans_f (void)
{
	varban_t *bans = &cvarbans;

	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	if (!bans->next)
	{
		Com_Printf ("No cvar checks defined.\n", LOG_GENERAL); // MH: changed "bans" to "checks"
		return;
	}

	while (bans->next)
	{
		bans = bans->next;

		//version is not implicit here
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (va("cmd \177c %s $%s\n", bans->varname, bans->varname));
	}

	SV_Multicast (NULL, MULTICAST_ALL_R);
	Com_Printf ("cvar checks sent...\n", LOG_GENERAL);
}

static void ShowVarBans (varban_t *bans)
{
	banmatch_t	*match;
	const char	*mtype;

	while (bans->next)
	{
		bans = bans->next;
		match = &bans->match;
		while (match->next)
		{
			match = match->next;

			switch (match->blockmethod)
			{
				case CVARBAN_LOGONLY:
					mtype = "LOG";
					break;
				case CVARBAN_BLACKHOLE:
					mtype = "BLACKHOLE";
					break;
				case CVARBAN_KICK:
					mtype = "KICK";
					break;
				case CVARBAN_MESSAGE:
					mtype = "MESSAGE";
					break;
				case CVARBAN_STUFF:
					mtype = "STUFF";
					break;
				default:
					mtype = "???";
					break;
			}

			Com_Printf ("%s: %s (%s:%s)\n", LOG_GENERAL, bans->varname, match->matchvalue, mtype, match->message);
		}
	}
}

static void SV_ListCvarBans_f (void)
{
	Com_Printf ("Current cvar checks:\n", LOG_GENERAL); // MH: changed "bans" to "checks"
	ShowVarBans (&cvarbans);
}

static void SV_ListUserinfoBans_f (void)
{
	Com_Printf ("Current userinfo checks:\n", LOG_GENERAL); // MH: changed "bans" to "checks"
	ShowVarBans (&userinfobans);
}

static qboolean DeleteVarBan (varban_t *bans, char *match)
{
	varban_t	*last;

	last = bans;

	while (bans->next)
	{
		bans = bans->next;
		if (!Q_stricmp (match, bans->varname))
		{
			while (bans->match.next)
			{
				banmatch_t *old;
				old = bans->match.next;
				bans->match.next = old->next;
				Z_Free (old->matchvalue);
				Z_Free (old->message);
				Z_Free (old);
			}
		
			last->next = bans->next;
			Z_Free (bans->varname);
			Z_Free (bans);
			return true;
		}
		last = bans;
	}

	return false;
}

static void SV_DelCvarBan_f (void)
{
	char	*match;

	// MH: renamed from "delcvarban"
	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a cvar check.\n"
					"Syntax : delcvarcheck <cvarname>\n"
					"Example: delcvarcheck gl_modulate\n", LOG_GENERAL);
		return;
	}

	match = Cmd_Argv(1);

	if (DeleteVarBan (&cvarbans, match))
		Com_Printf ("cvar check '%s' removed.\n", LOG_GENERAL, match);
	else
		Com_Printf ("cvar check '%s' not found.\n", LOG_GENERAL, match);
}

static void SV_DelUserinfoBan_f (void)
{
	char	*match;

	// MH: renamed from "deluserinfoban"
	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a userinfo check.\n"
					"Syntax : deluserinfocheck <varname>\n"
					"Example: deluserinfocheck rate\n", LOG_GENERAL);
		return;
	}

	match = Cmd_Argv(1);

	if (DeleteVarBan (&userinfobans, match))
		Com_Printf ("userinfo check '%s' removed.\n", LOG_GENERAL, match);
	else
		Com_Printf ("userinfo check '%s' not found.\n", LOG_GENERAL, match);
}

static qboolean AddVarBan (varban_t *list, char *cvar, char *blocktype, char *iffound)
{
	banmatch_t	*match = NULL;
	varban_t	*bans = list;
	int			blockmethod;
	char		*bt;

	bt = blocktype;

	if (blocktype[0] == '!')
		blocktype++;

	if (blocktype[0] == '>' || blocktype[0] == '<' || blocktype[0] == '=')
	{
		if (!isdigit (blocktype[1]))
		{
			Com_Printf ("Error: digit must follow modifier '%c'\n", LOG_GENERAL, blocktype[0]);
			return false;
		}
	}
	else if (blocktype[0] == '~' || blocktype[0] == '=' || blocktype[0] == '#')
	{
		if (!blocktype[1])
		{
			Com_Printf ("Error: Missing value after '%c' modifier.\n", LOG_GENERAL, blocktype[0]);
			return false;
		}
	}
	else if (blocktype[0] == '*' && blocktype[1])
	{
		Com_Printf ("Error: No value allowed after * (* is not a wildcard match!)\n", LOG_GENERAL);
		return false;
	}

	//blocktype = Cmd_Argv(2);

	if (!Q_stricmp (iffound, "kick"))
	{
		blockmethod = CVARBAN_KICK;
	}
	else if (!Q_stricmp (iffound, "blackhole"))
	{
		blockmethod = CVARBAN_BLACKHOLE;
	}
	else if (!Q_stricmp (iffound, "log"))
	{
		blockmethod = CVARBAN_LOGONLY;
	}
	else if (!Q_stricmp (iffound, "message"))
	{
		blockmethod = CVARBAN_MESSAGE;
	}
	else if (!Q_stricmp (iffound, "stuff"))
	{
		blockmethod = CVARBAN_STUFF;
	}
	else if (!Q_stricmp (iffound, "exec"))
	{
		blockmethod = CVARBAN_EXEC;
	}
	else
	{
		Com_Printf ("Error: Unknown match action '%s'\n", LOG_GENERAL, iffound);
		return false;
	}

	while (bans->next)
	{
		bans = bans->next;
		if (!Q_stricmp (bans->varname, cvar))
		{
			match = &bans->match;
			while (match->next)
			{
				match = match->next;
				// MH: ignore duplicates
				if (match->blockmethod == blockmethod && !Q_stricmp(match->matchvalue, bt))
					return false;
			}
			break;
		}
	}

	if (!match)
	{
		bans->next = Z_TagMalloc (sizeof(varban_t), TAGMALLOC_CVARBANS);
		bans = bans->next;
		bans->next = NULL;
		bans->varname = CopyString (cvar, TAGMALLOC_CVARBANS);

		match = &bans->match;
	}

	match->next = Z_TagMalloc (sizeof(banmatch_t), TAGMALLOC_CVARBANS);
	match = match->next;

	match->next = NULL;
	match->matchvalue = CopyString (bt, TAGMALLOC_CVARBANS);
	match->message = CopyString (Cmd_Args2 (4), TAGMALLOC_CVARBANS);
	match->blockmethod = blockmethod;

	return true;
}

static void SV_AddCvarBan_f (void)
{
	char		*cvar, *blocktype, *iffound;

	// MH: renamed from "addcvarban"
	if (Cmd_Argc() < 4)
	{
		Com_Printf ("Purpose: Add a simple check for a client cvar.\n"
					"Syntax : addcvarcheck <cvarname> <[!]((=|<|>)numvalue|[~|#]string|*)> <KICK|BLACKHOLE|LOG|MESSAGE|STUFF|EXEC> message\n"
					"Example: addcvarcheck gl_modulate >2 KICK Use a lower gl_modulate\n"
					"Example: addcvarcheck frkq2_bot * BLACKHOLE\n"
					"Example: addcvarcheck vid_ref sw KICK Software mode is not allowed\n"
					"Example: addcvarcheck timescale !=1 KICK Illegal timescale value!\n"
					"Example: addcvarcheck rate <5000 STUFF set rate 5000\n"
#if !KINGPIN
					"Example: addcvarcheck version ~R1Q2 KICK R1Q2 is an evil hacked client!\n"
					"Example: addcvarcheck version \"Q2 3.20 PPC\" KICK That version is not allowed\n"
#endif
					"WARNING: If the match string requires quotes it can not be added via rcon.\n", LOG_GENERAL);
		return;
	}

	cvar = Cmd_Argv(1);
	blocktype = Cmd_Argv(2);
	iffound = Cmd_Argv(3);

	if (!AddVarBan(&cvarbans, cvar, blocktype, iffound))
		return;

	if (sv.state)
		Com_Printf ("cvar check for '%s %s' added.\n", LOG_GENERAL, cvar, blocktype);
}

static void SV_AddUserinfoBan_f (void)
{
	char		*cvar, *blocktype, *iffound;

	// MH: renamed from "adduserinfoban"
	if (Cmd_Argc() < 4)
	{
		Com_Printf ("Purpose: Add a simple check for a userinfo variable.\n"
					"Syntax : adduserinfocheck <varname> <[!]((=|<|>)numvalue|[~|#]string|*)> <KICK|BLACKHOLE|LOG|MESSAGE|STUFF|EXEC> message\n"
					"Example: adduserinfocheck rate >15000 KICK Your rate value is too high!\n"
					"Example: adduserinfocheck name ~lamer KICK Lamers aren't welcome here.\n"
					"Example: adduserinfocheck name !~[R1Q2] KICK This server is for R1Q2 clan members only!\n"
					"Example: adduserinfocheck msg !=0 KICK You must use msg 0 on this server.\n"
					"Example: adduserinfocheck fov <90 KICK No zoom aliases allowed!\n"
#if !KINGPIN
					"Example: adduserinfoban spectator =1 KICK No spectators please!\n"
#endif
					"WARNING: If the match string requires quotes it can not be added via rcon.\n", LOG_GENERAL);
		return;
	}

	cvar = Cmd_Argv(1);
	blocktype = Cmd_Argv(2);
	iffound = Cmd_Argv(3);

	if (!AddVarBan(&userinfobans, cvar, blocktype, iffound))
		return;

	if (sv.state)
		Com_Printf ("userinfo check for '%s %s' added.\n", LOG_GENERAL, cvar, blocktype);
}

//===============================================================

static void SV_ListHoles_f (void)
{
	blackhole_t *prev = &blackholes;
	blackhole_t *hole;

	Com_Printf ("Current blackholes:\n", LOG_GENERAL);

	while ((hole = prev->next) != NULL)
	{
		if (hole->is_auto && hole->expire_time && (int)(curtime - hole->expire_time) >= 0)
		{
			prev->next = hole->next;
			Z_Free (hole);
			continue;
		}
		if (hole->is_auto && hole->expire_time)
		{
			uint32 rem = (hole->expire_time - curtime + 999u) / 1000u;
			if (hole->method == BLACKHOLE_SILENT && hole->reason[0])
				Com_Printf ("%s (%s) [auto, %us left]\n", LOG_GENERAL, IPMaskToString (hole->ip, hole->mask), hole->reason, rem);
			else
				Com_Printf ("%s [auto, %us left]\n", LOG_GENERAL, IPMaskToString (hole->ip, hole->mask), rem);
		}
		else
		{
			Com_Printf (hole->method == BLACKHOLE_SILENT && hole->reason[0] ? "%s (%s)\n" : "%s\n", LOG_GENERAL,
				IPMaskToString (hole->ip, hole->mask), hole->reason);
		}
		prev = hole;
	}
}

static int ValidateAndRemoveFromNetBlockList(char *ip, netblock_t *list);
static void ClearNetBlockList(netblock_t *list);

static void SV_DelHole_f (void)
{
	int	ret;

	// MH: added option to remove all blackholes, removed index option

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a (or all) blackhole from the list.\n"
					"Syntax : delhole <ip-address/mask|all>\n"
					"Example: delhole 192.168.0.1\n", LOG_GENERAL);
		return;
	}

	if (!strcmp(Cmd_Argv(1), "all"))
	{
		ClearNetBlockList((netblock_t*)&blackholes);
		Com_Printf("All blackholes removed.\n", LOG_GENERAL);
		return;
	}

	// MH: use netblock removal function
	ret = ValidateAndRemoveFromNetBlockList(Cmd_Argv(1), (netblock_t*)&blackholes);
	if (ret >= 0 && sv.state)
		Com_Printf(ret ? "blackhole removed.\n" : "blackhole not found.\n", LOG_GENERAL);
}

static const char *cmdbanmethodnames[] =
{
	"message",
	"kick",
	"silent",
	"blackhole"
};

static void SV_AddCommandBan_f (void)
{
	int16				logmethod;
	int16				method;
	bannedcommands_t	*x;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Prevents any client from executing a given command.\n"
					"Syntax : addcommandban <commandname> [method] [logmethod]\n"
					"           method=message|kick|silent|blackhole (default message)\n"
					"           logmethod=log|silent (default log)\n"
					"Example: addcommandban god\n"
					"Example: addcommandban frkq2cmd kick silent\n"
					"Example: addcommandban invdrop silent\n"
					"Example: addcommandban invdrop silent silent\n", LOG_GENERAL);
		return;
	}

	x = &bannedcommands;

	while (x->next)
	{
		x = x->next;

		if (!strcmp (x->name, Cmd_Argv(1)))
		{
			Com_Printf ("Command '%s' is already blocked.\n", LOG_GENERAL|LOG_ERROR, x->name);
			return;
		}
	}

	if (!Q_stricmp (Cmd_Argv(2), "kick"))
		method = CMDBAN_KICK;
	else if (!Q_stricmp (Cmd_Argv(2), "silent"))
		method = CMDBAN_SILENT;
	else if (!Q_stricmp (Cmd_Argv(2), "blackhole"))
		method = CMDBAN_BLACKHOLE;
	else
		method = CMDBAN_MESSAGE;

	if (!Q_stricmp (Cmd_Argv(3), "silent"))
		logmethod = CMDBAN_LOG_SILENT;
	else
		logmethod = CMDBAN_LOG_MESSAGE;

	x->next = Z_TagMalloc (sizeof(*x), TAGMALLOC_CMDBANS);
	x = x->next;

	x->name = CopyString (Cmd_Argv(1), TAGMALLOC_CMDBANS);
	x->kickmethod = method;
	x->logmethod = logmethod;
	x->next = NULL;

	if (sv.state)
		Com_Printf ("Command '%s' is blocked from use with %s.\n", LOG_GENERAL, x->name, cmdbanmethodnames[x->kickmethod]);
}

static void SV_ListBannedCommands_f (void)
{
	bannedcommands_t *x;

	x = &bannedcommands;

	Com_Printf ("Banned commands:\n", LOG_GENERAL);
	while (x->next)
	{
		x = x->next;
		Com_Printf ("%s (%s)\n", LOG_GENERAL, x->name, cmdbanmethodnames[x->kickmethod]);
	}
}

static void SV_DelCommandBan_f (void)
{
	bannedcommands_t *last, *temp;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Allows any client to execute a previously banned command.\n"
					"Syntax : delcommandban <commandname>\n"
					"Example: delcommandban god\n", LOG_GENERAL);
		return;
	}


	last = temp = &bannedcommands;

	while (temp->next)
	{
		last = temp;
		temp = temp->next;

		if (!strcmp (temp->name, Cmd_Argv(1)))
		{
			// just copy the next over, don't care if it's null
			last->next = temp->next;

			Z_Free (temp->name);
			Z_Free (temp);

			Com_Printf ("Command '%s' is now allowed.\n", LOG_GENERAL, Cmd_Argv(1));
			return;
		}
	}

	Com_Printf ("Command '%s' is not blocked from use.\n", LOG_GENERAL, Cmd_Argv(1));
}

static void SV_AddServerAlias_f (void)
{
	linkedvaluelist_t	*alias;
	char				*text;

	if (Cmd_Argc() < 3)
	{
		Com_Printf ("Purpose: Add a server-side aliased command that stuffs clients.\n"
					"Syntax : addserveralias <name> <commandstring>\n"
					"Example: addserveralias cow \"set gender_auto 0;set skin cow/black\"\n", LOG_GENERAL);
		return;
	}

	alias = &serveraliases;

	text = StripQuotes (Cmd_Args2(2));

	while (alias->next)
	{
		alias = alias->next;
		if (!Q_stricmp (alias->name, Cmd_Argv(1)))
		{
			Z_Free (alias->value);
			goto replace;
		}
	}

	//FIXME: make better tag
	alias->next = Z_TagMalloc (sizeof(linkedvaluelist_t), TAGMALLOC_ALIAS);
	alias = alias->next;
	alias->next = NULL;
	alias->name = CopyString (Cmd_Argv(1), TAGMALLOC_ALIAS);

replace:

	alias->value = Z_TagMalloc ((int)strlen(text)+2, TAGMALLOC_ALIAS);
	strcpy (alias->value, text);
	strcat (alias->value, "\n");

	if (sv.state)
		Com_Printf ("'%s' added to server aliases.\n", LOG_GENERAL, alias->name);
}

static void SV_DelServerAlias_f (void)
{
	linkedvaluelist_t	*alias, *last;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a server alias.\n"
					"Syntax : delserveralias <name>\n"
					"Example: delserveralias cow\n", LOG_GENERAL);
		return;
	}

	last = alias = &serveraliases;

	while (alias->next)
	{
		alias = alias->next;
		if (!Q_stricmp (alias->name, Cmd_Argv(1)))
		{
			last->next = alias->next;
			Com_Printf ("Server alias '%s' removed.\n", LOG_GENERAL, alias->name);
			Z_Free (alias->value);
			Z_Free (alias->name);
			Z_Free (alias);
			return;
		}
		last = alias;
	}

	Com_Printf ("Server alias '%s' not found.\n", LOG_GENERAL, Cmd_Argv(1));
}

static void SV_ListServerAliases_f (void)
{
	linkedvaluelist_t	*alias;

	alias = &serveraliases;

	Com_Printf ("Server aliases:\n", LOG_GENERAL);
	while (alias->next)
	{
		alias = alias->next;
		Com_Printf ("%s: %s", LOG_GENERAL, alias->name, alias->value);
	}
}

static void SV_AddHole_f (void)
{
	netadr_t	adr;
	int			method;
	int			mask;

	// MH: method and message are now optional
	if (Cmd_Argc() < 2)
	{
badargc:
		Com_Printf ("Purpose: Prevents a given IP from communicating with the server.\n"
					"Syntax : addhole <ip-address/mask> [SILENT|MESSAGE] [message]\n"
					"Example: addhole 192.168.0.1 MESSAGE You are not welcome on this server.\n"
					"Example: addhole 172.16.0.0/16 SILENT The clients will never see this text.\n", LOG_GENERAL);
		return;
	}

	if (!ValidateIPMask (Cmd_Argv(1), &adr, &mask))
		return;

	if (Cmd_Argc() == 2 || !Q_stricmp (Cmd_Argv(2), "SILENT")) // MH: default to silent
		method = BLACKHOLE_SILENT;
	else if (!Q_stricmp (Cmd_Argv(2), "MESSAGE"))
	{
		if (Cmd_Argc() < 4) // MH: need a message
			goto badargc;
		method = BLACKHOLE_MESSAGE;
	}
	else
	{
		Com_Printf ("Unknown blackhole action '%s'\n", LOG_GENERAL, Cmd_Argv(2));
		return;
	}

	Blackhole (&adr, false, mask, method, "%s", Cmd_Args2(3));
}

static qboolean ValidateAndAddToNetBlockList (char *ip, netblock_t *list, int tag)
{
	int			mask;
	netadr_t	from;
	netblock_t	*n;

	if (!ValidateIPMask (ip, &from, &mask))
		return false;

	n = list;
	while (n->next)
		n = n->next;

	n->next = Z_TagMalloc (sizeof(*n), tag);
	n = n->next;

	n->ip = *(uint32 *)from.ip;
	n->mask = NET_htonl (CalcMask(mask));
	n->next = NULL;

	return true;
}

static int ValidateAndRemoveFromNetBlockList (char *ip, netblock_t *list)
{
	int			mask;
	netadr_t	from;
	netblock_t	*n;
	uint32		network_ip, network_mask;

	if (!ValidateIPMask(ip, &from, &mask))
		return -1;

	network_ip = *(uint32 *)from.ip;
	network_mask = NET_htonl(CalcMask(mask));

	while (list->next)
	{
		n = list->next;
		if (n->ip == network_ip && n->mask == network_mask)
		{
			list->next = n->next;
			Z_Free (n);
			return 1;
		}

		list = n;
	}

	return 0;
}

// MH: remove all entries from netblock list
static void ClearNetBlockList (netblock_t *list)
{
	netblock_t	*n;

	while (list->next)
	{
		n = list->next;
		list->next = n->next;
		Z_Free(n);
	}
}

static void SV_AddWhiteHole_f (void)
{
	if (Cmd_Argc() == 1)
	{
		Com_Printf ("Purpose: Allow a given IP block to bypass a blackhole filter.\n"
					"Syntax : addwhitehole <ip-address/mask>\n"
					"Example: addwhitehole 192.168.0.1\n", LOG_GENERAL);
		return;
	}

	if (ValidateAndAddToNetBlockList (Cmd_Argv(1), &blackhole_exceptions, TAGMALLOC_BLACKHOLE))
	{
		if (sv.state)
			Com_Printf ("%s added to whiteholes.\n", LOG_GENERAL, Cmd_Argv(1));
	}
}

static void SV_DelWhiteHole_f (void)
{
	int	ret;

	// MH: added option to remove all whiteholes

	if (Cmd_Argc() == 1)
	{
		Com_Printf ("Purpose: Remove a (or all) blackhole bypass entry.\n"
					"Syntax : delwhitehole <ip-address/mask|all>\n"
					"Example: delwhitehole 192.168.0.1\n", LOG_GENERAL);
		return;
	}

	if (!strcmp(Cmd_Argv(1), "all"))
	{
		ClearNetBlockList(&blackhole_exceptions);
		if (sv.state)
			Com_Printf("All whiteholes removed.\n", LOG_GENERAL);
		return;
	}

	ret = ValidateAndRemoveFromNetBlockList (Cmd_Argv(1), &blackhole_exceptions);
	if (ret >= 0 && sv.state)
		Com_Printf (ret ? "whitehole removed.\n" : "whitehole not found.\n", LOG_GENERAL);
}

static void SV_ListWhiteHoles_f (void)
{
	Com_Printf ("Current whiteholes:\n", LOG_GENERAL); // MH: header
	DumpNetBlockList (&blackhole_exceptions);
}

/*
==================
SV_Kick_f

Kick a user off of the server
==================
*/
static void SV_Kick_f (void)
{
	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Purpose: Kick a given id or player name from the server.\n"
					"Syntax : kick <userid>\n"
					"Example: kick 3\n", LOG_GENERAL);
		return;
	}

	if (!SV_SetPlayer ())
		return;

	//r1: ignore kick message on connecting players (and those with no name)
	if (sv_client->state == cs_spawned && sv_client->name[0])
	{
		sv_client->messagelevel += 100; // MH: don't send this to the target - they get their own message below
		SV_BroadcastPrintf(PRINT_HIGH, "%s was kicked\n", sv_client->name);
		sv_client->messagelevel -= 100; // MH: reset
	}
	SV_ClientPrintf (sv_client, PRINT_HIGH, "You were kicked from the game\n");
	Com_Printf ("Dropping %s, console kick issued.\n", LOG_GENERAL|LOG_DROP, sv_client->name);
	SV_DropClient (sv_client, true);
	sv_client->lastmessage = svs.realtime;	// min case there is a funny zombie
}

#if KINGPIN
static void SV_Kickban_f (void)
{
	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Purpose: Kick and ban a given id or player name from the server.\n"
					"Syntax : kickban <userid>\n"
					"Example: kick 3\n", LOG_GENERAL);
		return;
	}

	if (!SV_SetPlayer ())
		return;

	//r1: ignore kick message on connecting players (and those with no name)
	if (sv_client->state == cs_spawned && sv_client->name[0])
	{
		sv_client->messagelevel += 100; // MH: don't send this to the target - they get their own message below
		SV_BroadcastPrintf(PRINT_HIGH, "%s was kicked, and banned from returning\n", sv_client->name);
		sv_client->messagelevel -= 100; // MH: reset
	}
	SV_ClientPrintf (sv_client, PRINT_HIGH, "You were kicked from the game\n");
	Com_Printf ("Dropping %s, console kick issued.\n", LOG_GENERAL|LOG_DROP, sv_client->name);
	SV_DropClient (sv_client, true);
	Cbuf_AddText(va("sv addip %s\n", NET_BaseAdrToString (&sv_client->netchan.remote_address)));
	Cbuf_AddText("sv writeip\n");
	sv_client->lastmessage = svs.realtime;	// min case there is a funny zombie
}
#endif

static void SV_Stuff_f (void)
{
	char *s;

	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	if (Cmd_Argc() < 3)
	{
		Com_Printf ("Purpose: Stuff raw string to client.\n"
					"Syntax : stuff <userid> <cmdstring>\n"
					"Example: stuff 3 say hello\n", LOG_GENERAL);
		return;
	}

	if (!SV_SetPlayer ())
		return;

	s = strchr (Cmd_Args(), ' ');

	if (s)
	{
		s++;

		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (s);
		SV_AddMessage (sv_client, true);

		Com_Printf ("Wrote '%s' to %s.\n", LOG_GENERAL, s, sv_client->name);
	}
}

static void SV_Stuffall_f (void)
{
	client_t	*cl;
	int			i;
	char		*s;

	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	s = Cmd_Args();

	for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
	{
		if (cl->state <= cs_zombie)
			continue;

		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (s);
		SV_AddMessage (cl, true);
	}

	Com_Printf ("Wrote '%s' to all clients.\n", LOG_GENERAL, s);
}

static void SV_AddStuffCmd_f (void)
{
	char	*s;
	char	*dst;

	if (Cmd_Argc() < 3)
	{
		Com_Printf ("Purpose: Add a command sent to a client at a chosen time.\n"
					"Syntax : addstuffcmd <when> <cmdstring>\n"
					"Example: addstuffcmd connect set allow_download 1\n"
					"Example: addstuffcmd begin say I have just entered the game!!\n", LOG_GENERAL);
		return;
	}

	s = strchr (Cmd_Args(), ' ');
	if (s)
	{
		s++;

		s = StripQuotes (s);

		if (!Q_stricmp (Cmd_Argv(1), "connect"))
			dst = svConnectStuffString;
		else
			dst = svBeginStuffString;

		{ // MH: ignore duplicates
			char *p = strstr(dst, s);
			if (p && (p == dst || p[-1] == '\n') && p[strlen(s)] == '\n')
				return;
		}

		if (strlen(dst) + strlen(s) + 2 >= sizeof(svConnectStuffString))
		{
			Com_Printf ("SV_AddStuff_f: No more space available for stuffed commands.\n", LOG_GENERAL);
			return;
		}

		strcat (dst, s);
		strcat (dst, "\n");

		if (sv.state)
			Com_Printf ("'%s' added to stuffed commands list.\n", LOG_GENERAL, s);
	}
}

static void SV_ListStuffedCommands_f (void)
{
	int		i;
	char	*s, *p;
	char	buff[sizeof(svConnectStuffString)];

	i = 0;

	strcpy (buff, svConnectStuffString);
	p = s = buff;

	s = strchr (s, '\n');
	Com_Printf ("On Connect:\n", LOG_GENERAL);
	while (s)
	{
		s[0] = 0;
		Com_Printf ("%d: %s\n", LOG_GENERAL, i, p);
		i++;
		s++;
		p = s;
		s = strchr (s, '\n');
	}

	i = 0;

	strcpy (buff, svBeginStuffString);
	p = s = buff;

	s = strchr (s, '\n');
	Com_Printf ("\nOn Begin:\n", LOG_GENERAL);
	while (s)
	{
		s[0] = 0;
		Com_Printf ("%d: %s\n", LOG_GENERAL, i, p);
		i++;
		s++;
		p = s;
		s = strchr (s, '\n');
	}
}

static void SV_DelStuffCmd_f (void)
{
	int		length;
	int		i;
	int		index;
	char	*dst, *p;

	if (Cmd_Argc() < 3)
	{
		Com_Printf ("Purpose: Remove a stuffed command.\n"
					"Syntax : delstuffcmd <when> <index>\n"
					"Example: delstuffcmd connect 1\n", LOG_GENERAL);
		return;
	}

	index = atoi(Cmd_Argv(2));

	if (!Q_stricmp (Cmd_Argv(1), "connect"))
		dst = svConnectStuffString;
	else
		dst = svBeginStuffString;

	i = 0;

	p = dst;

	dst = strchr (dst, '\n');
	while (dst)
	{
		if (i == index)
		{
			dst++;

			length = (int)strlen(dst);

			memmove (p, dst, length+1);
			Com_Printf ("Stuffcmd removed.\n", LOG_GENERAL);
			return;
		}
		i++;
		dst++;
		p = dst;
		dst = strchr (dst, '\n');
	}

	Com_Printf ("Index %d not found.\n", LOG_GENERAL, index);
}

static void SV_AddNullCmd_f (void)
{
	linkednamelist_t	*ncmd;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Make an otherwise undefined user command do nothing.\n"
					"Syntax : addnullcmd <command>\n"
					"Example: addnullcmd invdrop\n", LOG_GENERAL);
		return;
	}

	ncmd = &nullcmds;

	while (ncmd->next)
		ncmd = ncmd->next;

	//FIXME: make better tag
	ncmd->next = Z_TagMalloc (sizeof(linkednamelist_t), TAGMALLOC_CMDBANS);

	ncmd = ncmd->next;
	ncmd->name = CopyString (Cmd_Argv(1), TAGMALLOC_CMDBANS);
	ncmd->next = NULL;

	if (sv.state)
		Com_Printf ("'%s' nullified.\n", LOG_GENERAL, ncmd->name);
}

static void SV_DelNullCmd_f(void)
{
	char				*match;
	linkednamelist_t	*ncmd;
	linkednamelist_t	*last;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a nullcmd.\n"
					"Syntax : delnullcmd <substring>\n"
					"Example: delnullcmd invdrop\n", LOG_GENERAL);
		return;
	}

	match = Cmd_Argv(1);

	ncmd = last = &nullcmds;

	while (ncmd->next)
	{
		ncmd = ncmd->next;
		if (!Q_stricmp (match, ncmd->name))
		{
			last->next = ncmd->next;
			Z_Free (ncmd->name);
			Z_Free (ncmd);

			Com_Printf ("nullcmd '%s' removed.\n", LOG_GENERAL, match);
			return;
		}
		last = ncmd;
	}

	Com_Printf ("%s not found.\n", LOG_GENERAL, match);
}

static void SV_AddLrconCmd_f (void)
{
	linkednamelist_t	*ncmd;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Allow a command to be used with limited rcon.\n"
					"Syntax : addlrconcmd <substring>\n"
					"Example: addlrconcmd set dmflags\n", LOG_GENERAL);
		return;
	}

	ncmd = &lrconcmds;

	while (ncmd->next)
		ncmd = ncmd->next;

	//FIXME: make better tag
	ncmd->next = Z_TagMalloc (sizeof(linkednamelist_t), TAGMALLOC_LRCON);

	ncmd = ncmd->next;
	ncmd->name = CopyString (StripQuotes(Cmd_Args()), TAGMALLOC_LRCON);
	ncmd->next = NULL;

	if (sv.state)
		Com_Printf ("'%s' added to lrcon commands.\n", LOG_GENERAL, ncmd->name);
}

static void SV_DelLrconCmd_f(void)
{
	int					mlen;
	char				*match;
	linkednamelist_t	*ncmd;
	linkednamelist_t	*last;

	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a limited rcon command.\n"
					"Syntax : dellrconcmd <substring>\n"
					"Example: dellrconcmd set dmflags\n", LOG_GENERAL);
		return;
	}

	match = StripQuotes(Cmd_Args());
	mlen = (int)strlen(match);

	ncmd = last = &lrconcmds;

	while (ncmd->next)
	{
		ncmd = ncmd->next;
		if (!Q_strncasecmp (match, ncmd->name, mlen))
		{
			last->next = ncmd->next;
			Com_Printf ("lrcon command '%s' removed.\n", LOG_GENERAL, ncmd->name);
			Z_Free (ncmd->name);
			Z_Free (ncmd);
			return;
		}
		last = ncmd;
	}

	Com_Printf ("lrcon command '%s' not found.\n", LOG_GENERAL, match);
}

static void SV_DumpLinkedList (linkednamelist_t *list)
{
	while (list->next)
	{
		list = list->next;
		Com_Printf ("%s\n", LOG_GENERAL, list->name);
	}
}

static void SV_ListLrconCmds_f (void)
{
	Com_Printf ("Allowed lrcon commands:\n", LOG_GENERAL);
	SV_DumpLinkedList (&lrconcmds);
}

static void SV_ListNullCmds_f (void)
{
	Com_Printf ("Nullcmds:\n", LOG_GENERAL);
	SV_DumpLinkedList (&nullcmds);
}

#if KINGPIN
// MH: set downloadable client files
static void SV_SetClientFiles_f (void)
{
	int					i;
	linkednamelist_t	*cf, *next;

	next = clientfiles.next;

	while (next)
	{
		cf = next;
		next = next->next;
		Z_Free (cf->name);
		Z_Free (cf);
	}

	cf = &clientfiles;
	for (i=1; i<Cmd_Argc(); i++)
	{
		//FIXME: make better tag
		cf->next = Z_TagMalloc (sizeof(linkednamelist_t), TAGMALLOC_NOT_TAGGED);
		cf = cf->next;
		cf->name = CopyString (StripQuotes(Cmd_Argv(i)), TAGMALLOC_NOT_TAGGED);
	}
	cf->next = NULL;
}
#endif

/*
================
SV_Status_f
================
*/
static void SV_Status_f (void)
{
	int			i;
	client_t	*cl;
	char		*s;
	int			ping;
	int			statusMethod;
	int			count;
	int			downloads;
	int			demos;

	if (!svs.clients)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	statusMethod = atoi(Cmd_Args());
	demos = downloads = count = 0;

loop:
#if !KINGPIN
	if (statusMethod == 1)
	{
		Com_Printf (" # name            version string                                  p35ver\n", LOG_GENERAL);
		Com_Printf ("-- --------------- ----------------------------------------------- ------\n", LOG_GENERAL);
	}
	else
#endif
	if (statusMethod == 2)
	{
		Com_Printf (" # name            download                              position done c\n", LOG_GENERAL);
		Com_Printf ("-- --------------- ------------------------------------- -------- ---- -\n", LOG_GENERAL);
	}
	// MH: more connection info
	else if (statusMethod == 3)
	{
#if KINGPIN
		Com_Printf (" # name            idle packets packetloss qual\n", LOG_GENERAL);
		Com_Printf ("-- --------------- ---- ------- ---------- ----\n", LOG_GENERAL);
#else
		Com_Printf (" # name            msglen idle packets packetloss qual\n", LOG_GENERAL);
		Com_Printf ("-- --------------- ------ ---- ------- ---------- ----\n", LOG_GENERAL);
#endif
	}
	// MH: client demo recordings
	else if (statusMethod == 4)
	{
		Com_Printf (" # name            recording                   position\n", LOG_GENERAL);
		Com_Printf ("-- --------------- --------------------------- --------\n", LOG_GENERAL);
	}
	else
	{
		Com_Printf ("map : %s\n", LOG_GENERAL, sv.name);
#if KINGPIN
		// MH: moved "name" to 2nd column to match other status methods
		Com_Printf (" # name            score ping lastmsg ip address            rate ver\n", LOG_GENERAL);
		Com_Printf ("-- --------------- ----- ---- ------- --------------------- ---- ----\n", LOG_GENERAL);
#else
		// wallfly needs original column order
		Com_Printf ("num score ping name            lastmsg ip address            rate ver\n", LOG_GENERAL);
		Com_Printf ("--- ----- ---- --------------- ------- --------------------- ---- ---\n", LOG_GENERAL);
#endif
		//ideally want to keep this < 80 chars to avoid wrapping.
/*
 # score ping name            lastmsg address               rate/pps ver
-- ----- ---- --------------- ------- --------------------- -------- ---
 0     1   58 [PD]Monk              4 210.84.229.185:50132  3.2K/ 49  34
 */
	}

	for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
	{
		if (!cl->state)
			continue;

		count++; // MH: count clients

		switch (statusMethod)
		{
#if !KINGPIN
			case 1:
				Com_Printf ("%2i %-15s %-47s %-6d\n", LOG_GENERAL, i, cl->name, cl->versionString, cl->protocol_version);
				continue;
#endif
			case 2:
				if (cl->download)
#if KINGPIN
					// Kingpin doesn't handle % well
					Com_Printf ("%2i %-15s %-37s %8d %4d %s\n", LOG_GENERAL, i, cl->name, cl->downloadFileName, cl->downloadcount, (int)(((float)cl->downloadcount / (float)cl->downloadsize)*100), cl->downloadcache && cl->downloadcache->compsize ? "x" : "");
#else
					Com_Printf ("%2i %-15s %-37s %8d %3d%% %s\n", LOG_GENERAL, i, cl->name, cl->downloadFileName, cl->downloadcount, (int)(((float)cl->downloadcount / (float)cl->downloadsize)*100), cl->downloadCompressed ? "x" : "");
#endif
				continue;
			// MH: more connection info
			case 3:
				{
					char buf[16], buf2[16];
					Com_sprintf(buf, sizeof(buf), "%d/%lu", cl->fps, cl->settings[CLSET_FPS]);
					Com_sprintf(buf2, sizeof(buf2), "%.1f/%.1f", cl->netchan.in_total ? ((float)cl->netchan.in_dropped / (float)cl->netchan.in_total) * 100 : 0.0f,
						cl->netchan.out_total ? ((float)cl->netchan.out_dropped / (float)cl->netchan.out_total) * 100 : 0.0f);
#if KINGPIN
					Com_Printf ("%2i %-15s %4d %7s %10s %4d\n", LOG_GENERAL, i, cl->name, cl->idletime / sv_fps->intvalue, buf, buf2, 100 - (int)cl->quality);
#else
					Com_Printf ("%2i %-15s %6d %4d %7s %10s %4d\n", LOG_GENERAL, i, cl->name, cl->netchan.message.buffsize, cl->idletime / sv_fps->intvalue, buf, buf2, 100 - (int)cl->quality);
#endif
				}
				continue;
			// MH: client demo recordings
			case 4:
				if (cl->demofile)
					Com_Printf ("%2i %-15s %-27s %8d\n", LOG_GENERAL, i, cl->name, cl->demoname, (int)ftell(cl->demofile));
				continue;
			default:
				break;
		}

#if KINGPIN
		Com_Printf ("%2i %-15s %5i ", LOG_GENERAL, i, cl->name, cl->edict->client->ps.stats[STAT_FRAGS]);
#else
		Com_Printf ("%3i %5i ", LOG_GENERAL, i, cl->edict->client->ps.stats[STAT_FRAGS]);
#endif

		if (cl->state == cs_connected || cl->state == cs_spawning)
		{
			if (cl->download)
			{
				Com_Printf ("DNLD ", LOG_GENERAL);
				downloads++; // MH: count downloads
			}
#if !KINGPIN
			else if (cl->downloadsize)
				Com_Printf ("HTTP ", LOG_GENERAL);
#endif
			else 
				Com_Printf ("CNCT ", LOG_GENERAL);
		} else if (cl->state == cs_zombie) {
			Com_Printf ("ZMBI ", LOG_GENERAL);
		} else {
			ping = cl->ping < 9999 ? cl->ping : 9999;
			Com_Printf ("%4i ", LOG_GENERAL, ping);
		}

		// MH: count client demo recordings
		if (cl->demofile)
			demos++;

		s = NET_AdrToString (&cl->netchan.remote_address);

#if KINGPIN
		Com_Printf ("%7i %-22s", LOG_GENERAL, svs.realtime - cl->lastmessage, s);
#else
		Com_Printf ("%-15s %7i %-22s", LOG_GENERAL, cl->name, svs.realtime - cl->lastmessage, s);
#endif
		
		//r1: qport not so useful
		{
			float rateval = (float)cl->rate/1000.0f;
			if (rateval < 10)
				Com_Printf ("%.1fK", LOG_GENERAL, rateval);
			else
				Com_Printf ("%3.0fK", LOG_GENERAL, rateval);
		}
#if KINGPIN
		Com_Printf (cl->patched ? " %.2fp%i\n" : " %.2f\n", LOG_GENERAL, cl->protocol_version / 100.0, cl->patched);
#else
		Com_Printf (" %3i\n", LOG_GENERAL, cl->protocol);
#endif
	}
	Com_Printf ("\n", LOG_GENERAL);

	// MH: allow all status modes at once
	if (count && statusMethod != 4 && !Q_stricmp(Cmd_Args(), "all"))
	{
		statusMethod++;
#if KINGPIN
		if (statusMethod == 1) statusMethod++;
#endif
		if (statusMethod == 2 && !downloads) statusMethod++;
		if (statusMethod < 4 || demos)
			goto loop;
	}

#ifndef NPROFILE
	if (statusMethod == 1)
	{
		unsigned long	total;

		Com_Printf ("Protocol 35 netcode has saved %lu bytes.\n", LOG_GENERAL, svs.proto35BytesSaved);
		Com_Printf ("Protocol 35 compression has saved %lu bytes.\n", LOG_GENERAL, svs.proto35CompressionBytes);
		Com_Printf ("Protocol 35 usercommand scaling has saved %lu bytes.\n", LOG_GENERAL, r1q2UserCmdOptimizedBytes);
		Com_Printf ("R1Q2 playerstate quantization optimization has saved %lu bytes.\n", LOG_GENERAL, svs.r1q2OptimizedBytes);
		Com_Printf ("R1Q2 entity quantization optimization has saved %lu bytes.\n", LOG_GENERAL, r1q2DeltaOptimizedBytes);
		Com_Printf ("R1Q2 custom delta management has saved %lu bytes.\n", LOG_GENERAL, svs.r1q2CustomBytes);
		Com_Printf ("R1Q2 sv_func_entities_hack has saved %lu bytes.\n", LOG_GENERAL, svs.r1q2AttnBytes);

		total = svs.proto35BytesSaved + svs.proto35CompressionBytes + svs.r1q2OptimizedBytes + svs.r1q2CustomBytes + r1q2DeltaOptimizedBytes + svs.r1q2AttnBytes + r1q2UserCmdOptimizedBytes;

		Com_Printf ("Total byte savings: %lu (%.2f MB)\n", LOG_GENERAL, total, (float)total / 1024.0 / 1024.0);
	}
#endif
}

/*
==================
SV_ConSay_f
==================
*/
static void SV_ConSay_f(void)
{
	client_t *client;
	int		j;
	char	*p;
	char	text[1024];

	if (Cmd_Argc () < 2)
		return;

	if (!svs.initialized) {
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	strcpy (text, "console: ");
	p = StripQuotes(Cmd_Args());

	//r1: safety - use strncat
	strncat(text, p, 1014);

	//r1: also echo to console
	Com_Printf ("%s\n", LOG_GENERAL|LOG_CHAT, text);


	for (j = 0, client = svs.clients; j < maxclients->intvalue; j++, client++)
	{
		if (client->state != cs_spawned)
			continue;
		SV_ClientPrintf(client, PRINT_CHAT, "%s\n", text);
	}
}

#ifdef _WIN32
#ifdef DEDICATED_ONLY
static void SV_InstallService_f (void)
{

	if (Cmd_Argc() < 3)
	{
		//Com_Printf ("Usage: installservice servername commandline\n");
		Com_Printf ("Purpose: Install a Win32 service for a server.\n"
					"Syntax : installservice <servicename> <commandline>\n"
#if KINGPIN
					"Example: installservice KPDM +set game comp +exec server.cfg\n", LOG_GENERAL);
#else
					"Example: installservice Q2DM +set maxclients 16 +map q2dm1\n", LOG_GENERAL);
#endif
		return;
	}

	Sys_InstallService (Cmd_Argv(1), Cmd_Args());
}

static void SV_DeleteService_f (void)
{
	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Remove a Win32 service for a server.\n"
					"Syntax : deleteservice <servicename>\n"
#if KINGPIN
					"Example: deleteservice KPDM\n", LOG_GENERAL);
#else
					"Example: deleteservice Q2DM\n", LOG_GENERAL);
#endif
		return;
	}

	Sys_DeleteService (Cmd_Args());
}
#endif

static void SV_Trayicon_f (void)
{
	if (Cmd_Argc() < 2)
	{
		//Com_Printf ("Usage: tray on|off\n");
		Com_Printf ("Purpose: Enable or disable minimize to notification area.\n"
					"Syntax : tray [on|off]\n"
					"Example: tray on\n", LOG_GENERAL);
		return;
	}

	if (!Q_stricmp (Cmd_Argv(1), "on"))
		Sys_EnableTray ();
	else
		Sys_DisableTray ();
}

static void SV_Minimize_f (void)
{
	Sys_Minimize();
}

// MH: set custom console window title
static void SV_Title_f (void)
{
	if (Cmd_Argc() < 2)
	{
		Com_Printf ("Purpose: Set the console window title.\n"
					"Syntax : title <text>\n"
					"Example: title \"my server's console\"\n", LOG_GENERAL);
		return;
	}

	Sys_Title (Cmd_Args());
}
#endif

static void SV_Broadcast_f(void)
{
	client_t *client;
	int		j;
	char	*p;
	char	text[1024];

	if (Cmd_Argc () < 2)
		return;

	p = StripQuotes(Cmd_Args());
	Com_sprintf (text, sizeof(text), "server: %s", p);

	for (j = 0, client = svs.clients; j < maxclients->intvalue; j++, client++)
	{
		if (client->state != cs_spawned)
			continue;
		SV_ClientPrintf(client, PRINT_CHAT, "========================\n%s\n========================\n", text);
	}
}

/*
==================
SV_Heartbeat_f
==================
*/
static void SV_Heartbeat_f (void)
{
	svs.last_heartbeat = curtime - 9999999; // MH: using wall clock (not server time)
}


/*
===========
SV_Serverinfo_f

  Examine or change the serverinfo string
===========
*/
static void SV_Serverinfo_f (void)
{
	Com_Printf ("Server info settings:\n", LOG_GENERAL);
	Info_Print (Cvar_Serverinfo());
}


/*
===========
SV_DumpUser_f

Examine all a users info strings
===========
*/
static void SV_DumpUser_f (void)
{
	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	if (Cmd_Argc() != 2)
	{
		//Com_Printf ("Usage: dumpuser <userid>\n");
		Com_Printf ("Purpose: Show a client's userinfo string and other information.\n"
					"Syntax : dumpuser <userid>\n"
					"Example: dumpuser 1\n", LOG_GENERAL);
		return;
	}

	if (!SV_SetPlayer ())
		return;

	Com_Printf ("userinfo\n", LOG_GENERAL);
	Com_Printf ("--------\n", LOG_GENERAL);
	Info_Print (sv_client->userinfo);

	Com_Printf ("\nmisc\n", LOG_GENERAL);
	Com_Printf ("----\n", LOG_GENERAL);
	Com_Printf ("version  %s\n", LOG_GENERAL, sv_client->versionString);
#if KINGPIN
	if (sv_client->patched)
		Com_Printf("patch    %d\n", LOG_GENERAL, sv_client->patched);
#endif
	Com_Printf ("protocol %d\n", LOG_GENERAL, sv_client->protocol);
	Com_Printf ("ping     %d\n", LOG_GENERAL, sv_client->ping);
	Com_Printf ("fps      %d\n", LOG_GENERAL, sv_client->fps);
#if KINGPIN
	Com_Printf("cursing  %s\n", LOG_GENERAL, sv_client->nocurse ? "off" : "on");
#endif
}


/*
==============
SV_ServerRecord_f

Begins server demo recording.  Every entity and every message will be
recorded, but no playerinfo will be stored.  Primarily for demo merging.
==============
*/
static qboolean sv_autorecord_active = false;

/*
 * Unified sv_autorecord float semantics:
 *   0        -> disabled (returns 0)
 *  -1 (<=0)  -> unlimited (returns -1)
 *   1        -> enabled, honor sv_autorecord_max (default 50)
 *  >1        -> enabled, direct max demo count cap
 */
int SV_AutoRecordEffectiveCap (float autorecord_val, int max_val)
{
	if (autorecord_val == 0.0f)
		return 0;
	if (autorecord_val < 0.0f)
		return -1;
	if ((int)autorecord_val == 1)
		return (max_val >= 1) ? max_val : 50;
	return (int)autorecord_val;
}

static void SV_PruneAutoDemos (const char *dir, const char *prefix, int max_keep)
{
	if (max_keep < 0)
		return;		/* unlimited */
	if (max_keep < 1)
		max_keep = 1;
#ifdef _WIN32
	{
		char pattern[MAX_OSPATH];
		WIN32_FIND_DATAA fd;
		HANDLE h;
		typedef struct { char name[MAX_PATH]; FILETIME ft; } auto_file_t;
		auto_file_t *list = NULL;
		int count = 0, cap = 0, i, j;

		Com_sprintf (pattern, sizeof(pattern), "%s/%s*.dm2", dir, prefix);
		h = FindFirstFileA (pattern, &fd);
		if (h == INVALID_HANDLE_VALUE)
			return;
		do
		{
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				continue;
			if (count >= cap)
			{
				int ncap = cap ? cap * 2 : 32;
				auto_file_t *nl = (auto_file_t *)realloc (list, (size_t)ncap * sizeof(auto_file_t));
				if (!nl)
					break;
				list = nl;
				cap = ncap;
			}
			strncpy (list[count].name, fd.cFileName, sizeof(list[count].name) - 1);
			list[count].name[sizeof(list[count].name) - 1] = 0;
			list[count].ft = fd.ftLastWriteTime;
			count++;
		} while (FindNextFileA (h, &fd));
		FindClose (h);

		if (count >= max_keep && list)
		{
			for (i = 0; i < count - 1; i++)
			{
				for (j = i + 1; j < count; j++)
				{
					if (CompareFileTime (&list[i].ft, &list[j].ft) > 0)
					{
						auto_file_t tmp = list[i];
						list[i] = list[j];
						list[j] = tmp;
					}
				}
			}
			for (i = 0; i <= count - max_keep; i++)
			{
				char full[MAX_OSPATH];
				Com_sprintf (full, sizeof(full), "%s/%s", dir, list[i].name);
				remove (full);
			}
		}
		free (list);
	}
#else
	/* Linux parity gap #5: POSIX opendir/readdir/stat auto-demo pruning */
	{
		DIR *dp = opendir (dir);
		struct dirent *de;
		size_t plen = strlen (prefix);
		typedef struct { char name[256]; time_t mtime; } auto_file_t;
		auto_file_t *list = NULL;
		int count = 0, cap = 0, i, j;

		if (!dp)
			return;
		while ((de = readdir (dp)) != NULL)
		{
			size_t nlen = strlen (de->d_name);
			char full[MAX_OSPATH];
			struct stat st;

			if (nlen <= plen + 4)
				continue;
			if (strncmp (de->d_name, prefix, plen) != 0)
				continue;
			if (Q_stricmp (de->d_name + nlen - 4, ".dm2") != 0)
				continue;

			Com_sprintf (full, sizeof(full), "%s/%s", dir, de->d_name);
			if (stat (full, &st) != 0 || S_ISDIR (st.st_mode))
				continue;

			if (count >= cap)
			{
				int ncap = cap ? cap * 2 : 32;
				auto_file_t *nl = (auto_file_t *)realloc (list, (size_t)ncap * sizeof(auto_file_t));
				if (!nl)
					break;
				list = nl;
				cap = ncap;
			}
			strncpy (list[count].name, de->d_name, sizeof(list[count].name) - 1);
			list[count].name[sizeof(list[count].name) - 1] = 0;
			list[count].mtime = st.st_mtime;
			count++;
		}
		closedir (dp);

		if (count >= max_keep && list)
		{
			for (i = 0; i < count - 1; i++)
			{
				for (j = i + 1; j < count; j++)
				{
					if (list[i].mtime > list[j].mtime)
					{
						auto_file_t tmp = list[i];
						list[i] = list[j];
						list[j] = tmp;
					}
				}
			}
			for (i = 0; i <= count - max_keep; i++)
			{
				char full[MAX_OSPATH];
				Com_sprintf (full, sizeof(full), "%s/%s", dir, list[i].name);
				remove (full);
			}
		}
		free (list);
	}
#endif
}

static void SV_ServerRecordStart (const char *demoname, qboolean is_auto)
{
	char	name[MAX_OSPATH];
	byte	buf_data[32768];
	sizebuf_t	buf;
	int		len;
	int		i;

	if (svs.demofile)
	{
		if (!is_auto)
			Com_Printf ("Already recording.\n", LOG_GENERAL);
		return;
	}

	if (sv.state != ss_game)
	{
		if (!is_auto)
			Com_Printf ("You must be in a level to record.\n", LOG_GENERAL);
		return;
	}

	if (!SV_IsSafeRelPath (demoname, false))
	{
		if (!is_auto)
			Com_Printf ("Illegal filename.\n", LOG_GENERAL);
		return;
	}

	if (is_auto)
	{
		char demdir[MAX_OSPATH];
		int cap = SV_AutoRecordEffectiveCap (
			sv_autorecord ? sv_autorecord->value : Cvar_VariableValue ("sv_autorecord"),
			sv_autorecord_max ? sv_autorecord_max->intvalue : (int)Cvar_VariableValue ("sv_autorecord_max"));
		Com_sprintf (demdir, sizeof(demdir), "%s/demos", FS_Gamedir());
		if (cap > 0)
			SV_PruneAutoDemos (demdir, "svauto_", cap);
	}

	//
	// open the demo file
	//
	Com_sprintf (name, sizeof(name), "%s/demos/%s.dm2", FS_Gamedir(), demoname);

	FS_CreatePath (name);
	svs.demofile = fopen (name, "wb");
	if (!svs.demofile)
	{
		if (!is_auto)
			Com_Printf ("ERROR: couldn't open.\n", LOG_GENERAL);
		return;
	}
	setvbuf (svs.demofile, NULL, _IOFBF, 65536);

	sv_autorecord_active = is_auto;
	Com_Printf ("%srecording to %s.\n", LOG_GENERAL, is_auto ? "Auto-server" : "", name);

	// setup a buffer to catch all multicasts
	SZ_Init (&svs.demo_multicast, svs.demo_multicast_buf, sizeof(svs.demo_multicast_buf));

	//
	// write a single giant fake message with all the startup info
	//
	SZ_Init (&buf, buf_data, sizeof(buf_data));

	//
	// serverdata needs to go over for all types of servers
	// to make sure the protocol is right, and to set the gamedir
	//
	// send the serverdata
	MSG_BeginWriting (svc_serverdata);
	MSG_WriteLong (sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_ORIGINAL);
	if (sv.kpx_active)
		KPX_WriteCaps (&sv.kpx_caps);
	MSG_WriteLong (svs.spawncount);
	// 2 means server demo
	MSG_WriteByte (2);	// demos are always attract loops
	MSG_WriteString (Cvar_VariableString ("gamedir"));
	MSG_WriteShort (-1);
	// send full levelname
	MSG_WriteString (sv.configstrings[CS_NAME]);
	MSG_EndWriting (&buf);

	{
		int max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
		for (i=0 ; i<max_cs ; i++)
			if (sv.configstrings[i][0])
			{
				MSG_BeginWriting (svc_configstring);
				MSG_WriteShort (i);
				MSG_WriteString (sv.configstrings[i]);
				MSG_EndWriting (&buf);
				if (buf.cursize + 67 >= buf.maxsize) {
					Com_Printf ("not enough buffer space available.\n", LOG_GENERAL);
					fclose (svs.demofile);
					svs.demofile = NULL;
					sv_autorecord_active = false;
					return;
				}
			}
	}

	// write it to the demo file
	Com_DPrintf ("signon message length: %i\n", buf.cursize);
	len = LittleLong (buf.cursize);
	fwrite (&len, 4, 1, svs.demofile);
	fwrite (buf_data, buf.cursize, 1, svs.demofile);

	// the rest of the demo file will be individual frames
}

void SV_AutoRecordCheckHumans (void)
{
	time_t now;
	struct tm *tmv;
	char mapclean[64], dname[128];
	int i, o = 0;
	int humans = SV_CountHumanPlayers ();
	int cap;

	if (svs.demofile && sv_autorecord_active && humans <= 0)
	{
		fclose (svs.demofile);
		svs.demofile = NULL;
		sv_autorecord_active = false;
		Com_Printf ("Auto-serverrecord stopped (no humans connected).\n", LOG_GENERAL);
		return;
	}
	if (humans <= 0 || sv.state != ss_game || svs.demofile)
		return;
	cap = SV_AutoRecordEffectiveCap (
		sv_autorecord ? sv_autorecord->value : Cvar_VariableValue ("sv_autorecord"),
		sv_autorecord_max ? sv_autorecord_max->intvalue : (int)Cvar_VariableValue ("sv_autorecord_max"));
	if (cap == 0)
		return;

	for (i = 0; sv.name[i] && o < (int)sizeof(mapclean) - 1; i++)
	{
		char c = sv.name[i];
		mapclean[o++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') ? c : '_';
	}
	mapclean[o] = 0;
	now = time (NULL);
	tmv = localtime (&now);
	if (tmv)
		Com_sprintf (dname, sizeof(dname), "svauto_%04d%02d%02d_%02d%02d%02d_%s",
			tmv->tm_year + 1900, tmv->tm_mon + 1, tmv->tm_mday,
			tmv->tm_hour, tmv->tm_min, tmv->tm_sec, mapclean[0] ? mapclean : "map");
	else
		Com_sprintf (dname, sizeof(dname), "svauto_%s", mapclean[0] ? mapclean : "map");
	SV_ServerRecordStart (dname, true);
}

void SV_AutoRecordOnMapStart (void)
{
	if (svs.demofile && sv_autorecord_active)
	{
		fclose (svs.demofile);
		svs.demofile = NULL;
		sv_autorecord_active = false;
	}
	SV_AutoRecordCheckHumans ();
}

static void SV_ServerRecord_f (void)
{
	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Purpose: Record a serverdemo of all activity that takes place.\n"
					"Syntax : serverrecord <demoname>\n"
					"Example: serverrecord demo1\n", LOG_GENERAL);
		return;
	}
	SV_ServerRecordStart (Cmd_Argv(1), false);
}


/*
==============
SV_ServerStop_f

Ends server demo recording
==============
*/
static void SV_ServerStop_f (void)
{
	int		len;

	if (!svs.demofile)
	{
		Com_Printf ("Not doing a serverrecord.\n", LOG_GENERAL);
		return;
	}

	len = ftell(svs.demofile);

	fclose (svs.demofile);
	svs.demofile = NULL;
	sv_autorecord_active = false;
	Com_Printf ("Recording completed, %d bytes written.\n", LOG_GENERAL, len);
}


/*
===============
SV_KillServer_f

Kick everyone off, possibly in preparation for a new game

===============
*/
static void SV_KillServer_f (void)
{
	if (!svs.initialized)
		return;

	if (Cmd_Argc() == 1)
		SV_Shutdown ("Server was killed.\n", false, false);
	else
		SV_Shutdown ("Server is restarting...\n", true, false);

	NET_Config ( NET_NONE );	// close network sockets
}

/*
===============
SV_ServerCommand_f

Let the game dll handle a command
===============
*/
static void SV_ServerCommand_f (void)
{
	if (!ge)
	{
		Com_Printf ("No game loaded.\n", LOG_GENERAL);
		return;
	}

	ge->ServerCommand();
}

#if !KINGPIN
static void SV_PassiveConnect_f (void)
{
	if (sv.state != ss_game)
	{
		Com_Printf ("No game running.\n", LOG_GENERAL);
	}
	else
	{
		if (Cmd_Argc() < 2)
		{
			//Com_Printf ("Usage: pc ip:port\n");
			Com_Printf ("Purpose: Initiate a passive connection to a listening client.\n"
						"Syntax : pc <listening-address>\n"
						"Example: pc 192.168.0.1:32000\n", LOG_GENERAL);
		}
		else
		{
			netadr_t addr;
			if (!(NET_StringToAdr (Cmd_Argv(1), &addr)))
			{
				Com_Printf ("Bad IP: %s\n", LOG_GENERAL, Cmd_Argv(1));
			}
			else
			{
				Netchan_OutOfBand (NS_SERVER, &addr, 15, (byte *)"passive_connect");
				Com_Printf ("passive_connect request sent to %s\n", LOG_GENERAL, NET_AdrToString (&addr));
			}
		}
	}
}
#endif

// MH: write message to client demo
void SV_WriteClientDemoMessage (client_t *client, int length, const byte *data)
{
	int		len, swlen;

	len = length;
	if (!client->netchan.reliable_length && client->netchan.message.cursize)
		len += client->netchan.message.cursize;

	if (!len)
		return;

	swlen = LittleLong(len);
	fwrite (&swlen, 4, 1, client->demofile);
	if (len != length)
		fwrite (client->netchan.message_buf, client->netchan.message.cursize, 1, client->demofile);
	if (length)
		fwrite (data, length, 1, client->demofile);
}

// MH: write serverdata to client demo
void SV_WriteClientDemoServerData (client_t *cl)
{
	char	buf_data[1390];
	sizebuf_t	buf;
	int		i;
	int		len;
	entity_state_t	*ent;
	entity_state_t	nullstate;

	//
	// write out messages to hold the startup information
	//
	SZ_Init (&buf, buf_data, sizeof(buf_data));

	// send the serverdata
	MSG_BeginWriting (svc_serverdata);
	MSG_WriteLong (cl->protocol);
	MSG_WriteLong (svs.spawncount);
	MSG_WriteByte (1);	// demos are always attract loops
#if KINGPIN
	// MH: send client-side "gamedir" value
	MSG_WriteString (Cvar_VariableString ("clientdir"));
#else
	MSG_WriteString (Cvar_VariableString ("gamedir"));
#endif
	MSG_WriteShort ((int)(cl - svs.clients));
	MSG_WriteString (sv.configstrings[CS_NAME]);
#if !KINGPIN
	if (cl->protocol == PROTOCOL_R1Q2)
	{
		MSG_WriteByte(0);
		MSG_WriteShort(MINOR_VERSION_R1Q2);
		MSG_WriteByte(0);
		MSG_WriteByte(sv_strafejump_hack->intvalue);
	}
#endif
	MSG_EndWriting (&buf);

#if KINGPIN
	// MH: store non-standard FPS value
	if (cl->settings[CLSET_FPS] != 10 && !ftell(cl->demofile))
	{
		MSG_BeginWriting(svc_print);
		MSG_WriteByte(0);
		MSG_WriteString(va("%lu FPS recording\n", cl->settings[CLSET_FPS]));
		MSG_EndWriting(&buf);
		MSG_BeginWriting(svc_stufftext);
		MSG_WriteString(va("\177p upd %lu 1\n", cl->settings[CLSET_FPS]));
		MSG_EndWriting(&buf);
	}
#endif

	// configstrings
	{
		int max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
		int max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
		int prev_proto;

		for (i=0 ; i<max_cs ; i++)
		{
			if (sv.configstrings[i][0])
			{
				if (buf.cursize + (int)strlen (sv.configstrings[i]) + 32 > buf.maxsize)
				{	// write it out
					len = LittleLong (buf.cursize);
					fwrite (&len, 4, 1, cl->demofile);
					fwrite (buf_data, buf.cursize, 1, cl->demofile);
					buf.cursize = 0;
				}

				MSG_BeginWriting (svc_configstring);
				MSG_WriteShort (i);
				MSG_WriteString (sv.configstrings[i]);
				MSG_EndWriting (&buf);
			}
		}

		// baselines
		prev_proto = MSG_GetWriteProtocol ();
		MSG_SetWriteProtocol (cl->protocol);
		memset (&nullstate, 0, sizeof(nullstate));
		if (cl->lastlines)
		for (i=0; i<max_edicts ; i++)
		{
			ent = &cl->lastlines[i];
			if (!ent->number)
				continue;

			if (buf.cursize + 64 > buf.maxsize)
			{	// write it out
				len = LittleLong (buf.cursize);
				fwrite (&len, 4, 1, cl->demofile);
				fwrite (buf_data, buf.cursize, 1, cl->demofile);
				buf.cursize = 0;
			}

			MSG_BeginWriting (svc_spawnbaseline);
			SV_WriteDeltaEntity (&null_entity_state, ent, true, true, false, 100);
			MSG_EndWriting (&buf);
		}
		MSG_SetWriteProtocol (prev_proto);
	}

	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString ("precache\n");
	MSG_EndWriting (&buf);

	// write it to the demo file

	len = LittleLong (buf.cursize);
	fwrite (&len, 4, 1, cl->demofile);
	fwrite (buf_data, buf.cursize, 1, cl->demofile);

	// the rest of the demo file will be individual frames
}

// MH: stop recording a client demo
void SV_ClientStop_f (void)
{
	client_t	*cl;
	int		i;
	int		len;

	if (Cmd_Argc() == 1)
	{
		len = 0;
		for (i=0,cl=svs.clients ; i<maxclients->intvalue; i++,cl++)
		{
			if (cl->demofile)
			{
				len = -1;
				fwrite (&len, 4, 1, cl->demofile);
				fclose (cl->demofile);
				cl->demofile = NULL;
				Com_Printf ("Stopped recording client %d (%s)\n", LOG_GENERAL, i, cl->name);
			}
		}
		if (!len)
			Com_Printf ("Not recording any clients\n", LOG_GENERAL);
		return;
	}

	if (!SV_SetPlayer ())
		return;

	if (!sv_client->demofile)
	{
		Com_Printf ("Not recording client %d (%s)\n", LOG_GENERAL, (int)(sv_client - svs.clients), sv_client->name);
		return;
	}

// finish up
	len = -1;
	fwrite (&len, 4, 1, sv_client->demofile);
	fclose (sv_client->demofile);
	sv_client->demofile = NULL;
	Com_Printf ("Stopped recording client %d (%s)\n", LOG_GENERAL, (int)(sv_client - svs.clients), sv_client->name);
}

// MH: begin recording a client demo
void SV_ClientRecord_f (void)
{
	char	name[MAX_QPATH];
	char	*fullname;

	if (Cmd_Argc() != 2 && Cmd_Argc() != 3)
	{
		Com_Printf ("Purpose: Record a demo from a client's point of view.\n"
					"Syntax : clientrecord <userid> [demoname]\n"
					"Example: clientrecord 1 demo1\n", LOG_GENERAL);
		return;
	}

	if (!SV_SetPlayer ())
		return;

	if (sv_client->demofile)
	{
		Com_Printf ("Already recording client %d (%s) to %s\n", LOG_GENERAL, sv_client - svs.clients, sv_client->name, sv_client->demoname);
		return;
	}

	if (Cmd_Argc() == 2)
	{
		// auto-generate filename
		int n;
		char clname[32], *p1, *p2;
		p1 = sv_client->name;
		p2 = clname;
		while (1)
		{
			int c = *p1;
			if (c != '\\' && c != '/' && c != ':' && c != '*' && c != '?' && c != '\"' && c != '<' && c != '>' && c != '|' && c != '.' && c != ' ')
				*p2++ = c;
			if (!c)
				break;
			p1++;
		}
		if (!*clname)
			strcpy(clname, "unknown");
		for (n = 1;; n++)
		{
			FILE *f;
			Com_sprintf (name, sizeof(name), n > 1 ? "demos/%s-%d.dm2" : "demos/%s.dm2", clname, n);
			fullname = va("%s/%s", FS_Gamedir(), name);
			f = fopen (fullname, "rb");
			if (!f)
				break;
			fclose(f);
		}
	}
	else
	{
		if (!SV_IsSafeRelPath(Cmd_Argv(2), false))
		{
			Com_Printf ("Illegal filename.\n", LOG_GENERAL);
			return;
		}
		Com_sprintf (name, sizeof(name), "demos/%s.dm2", Cmd_Argv(2));
		fullname = va("%s/%s", FS_Gamedir(), name);
	}

	Com_Printf ("Recording client %d (%s) to %s\n", LOG_GENERAL, sv_client - svs.clients, sv_client->name, name);
	FS_CreatePath (fullname);
	sv_client->demofile = fopen (fullname, "wb");
	if (!sv_client->demofile)
	{
		Com_Printf ("ERROR: couldn't open file.\n", LOG_GENERAL);
		return;
	}

	strcpy(sv_client->demoname, name);
	sv_client->demostart = (unsigned)-1;

	if (sv_client->state == cs_spawned)
		SV_WriteClientDemoServerData(sv_client);
}

// MH: set a game start time for server browsers
void SV_SetStartTime_f (void)
{
	extern time_t game_start_time;
	time_t current;
	struct tm *t;
	unsigned h, m;
	int d;

	if (Cmd_Argc() == 2 && (!strcmp(Cmd_Argv(1), "none") || !strcmp(Cmd_Argv(1), "-")))
	{
		game_start_time = 0;
		return;
	}

	if ((Cmd_Argc() != 2 && Cmd_Argc() != 3) || sscanf(Cmd_Argv(1), "%u:%u", &h, &m) != 2 || h > 23 || m > 59)
	{
		Com_Printf ("Purpose: Set a game start time to show in server browsers.\n"
					"Syntax : setstarttime <hour:min|none> [days]\n"
					"Example: setstarttime 21:30\n", LOG_GENERAL);
		return;
	}

	current = time(NULL);
	t = localtime(&current);
	d = (h - t->tm_hour) * 60 + m - t->tm_min;
	if (Cmd_Argc() == 3)
		d += atoi(Cmd_Argv(2)) * 24 * 60;
	if (d < 0)
		d += 24 * 60; // next day
	game_start_time = current - t->tm_sec + d * 60;

	Com_Printf ("Game starts in %s\n", LOG_GENERAL, TimeDurationString(d * 60, false));
}

// MH: show current time
void SV_LocalTime_f (void)
{
	time_t	tm;

	time(&tm);
	Com_Printf ("%s\n", LOG_GENERAL, ctime(&tm));
}

// MH: show uptime
void SV_Uptime_f (void)
{
	extern time_t server_start_time;

	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n", LOG_GENERAL);
		return;
	}

	Com_Printf ("%s\n", LOG_GENERAL, TimeDurationString(time(NULL) - server_start_time, true));
}

// MH: move all clients to another server
void SV_MoveAll_f (void)
{
	netadr_t adr;

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Purpose: Move all connected clients to another server.\n"
					"Syntax : moveall <address:port>\n", LOG_GENERAL);
		return;
	}

	if (strlen(Cmd_Args()) > 60 || !NET_StringToAdr(Cmd_Args(), &adr))
	{
		Com_Printf("Bad server address.\n", LOG_GENERAL);
		return;
	}

	Cmd_ExecuteString(va("stuffall connect %s", Cmd_Args()));
}

//===========================================================

/*
==================
SV_InitOperatorCommands
==================
*/
void SV_InitOperatorCommands (void)
{
	Cmd_AddCommand ("heartbeat", SV_Heartbeat_f);
	Cmd_AddCommand ("kick", SV_Kick_f);
#if KINGPIN
	Cmd_AddCommand ("kickban", SV_Kickban_f);
#endif
	Cmd_AddCommand ("status", SV_Status_f);
	Cmd_AddCommand ("serverinfo", SV_Serverinfo_f);
	Cmd_AddCommand ("dumpuser", SV_DumpUser_f);

	Cmd_AddCommand ("map", SV_Map_f);
	Cmd_AddCommand ("demomap", SV_DemoMap_f);
	Cmd_AddCommand ("gamemap", SV_GameMap_f);
	Cmd_AddCommand ("setmaster", SV_SetMaster_f);

	if ( dedicated->intvalue )
	{
		Cmd_AddCommand ("say", SV_ConSay_f);
		Cmd_AddCommand ("broadcast", SV_Broadcast_f);
	}

	Cmd_AddCommand ("serverrecord", SV_ServerRecord_f);
	Cmd_AddCommand ("serverstop", SV_ServerStop_f);

	Cmd_AddCommand ("save", SV_Savegame_f);
	Cmd_AddCommand ("load", SV_Loadgame_f);

	Cmd_AddCommand ("killserver", SV_KillServer_f);

	Cmd_AddCommand ("addhole", SV_AddHole_f);
	Cmd_AddCommand ("delhole", SV_DelHole_f);
	Cmd_AddCommand ("listholes", SV_ListHoles_f);

	Cmd_AddCommand ("addcommandban", SV_AddCommandBan_f);
	Cmd_AddCommand ("delcommandban", SV_DelCommandBan_f);
	Cmd_AddCommand ("listcommandbans", SV_ListBannedCommands_f); // MH: renamed from "listbannedcommands"

	Cmd_AddCommand ("addserveralias", SV_AddServerAlias_f);
	Cmd_AddCommand ("delserveralias", SV_DelServerAlias_f);
	Cmd_AddCommand ("listserveraliases", SV_ListServerAliases_f);

	Cmd_AddCommand ("addcvarcheck", SV_AddCvarBan_f); // MH: renamed from "addcvarban"
	Cmd_AddCommand ("delcvarcheck", SV_DelCvarBan_f); // MH: renamed from "delcvarban"
	Cmd_AddCommand ("listcvarchecks", SV_ListCvarBans_f); // MH: renamed from "listcvarbans"

	Cmd_AddCommand ("adduserinfocheck", SV_AddUserinfoBan_f); // MH: renamed from "adduserinfoban"
	Cmd_AddCommand ("deluserinfocheck", SV_DelUserinfoBan_f); // MH: renamed from "deluserinfoban"
	Cmd_AddCommand ("listuserinfochecks", SV_ListUserinfoBans_f); // MH: renamed from "listuserinfobans"

	Cmd_AddCommand ("checkcvars", SV_CheckCvarBans_f); // MH: renamed from "checkcvarbans"

	Cmd_AddCommand ("stuff", SV_Stuff_f);
	Cmd_AddCommand ("stuffall", SV_Stuffall_f);

	Cmd_AddCommand ("addstuffcmd", SV_AddStuffCmd_f);
	Cmd_AddCommand ("liststuffcmds", SV_ListStuffedCommands_f);
	Cmd_AddCommand ("delstuffcmd", SV_DelStuffCmd_f);

	Cmd_AddCommand ("addnullcmd", SV_AddNullCmd_f);
	Cmd_AddCommand ("listnullcmds", SV_ListNullCmds_f);
	Cmd_AddCommand ("delnullcmd", SV_DelNullCmd_f);

	Cmd_AddCommand ("addlrconcmd", SV_AddLrconCmd_f);
	Cmd_AddCommand ("listlrconcmds", SV_ListLrconCmds_f);
	Cmd_AddCommand ("dellrconcmd", SV_DelLrconCmd_f);

	Cmd_AddCommand ("addwhitehole", SV_AddWhiteHole_f);
	Cmd_AddCommand ("delwhitehole", SV_DelWhiteHole_f);
	Cmd_AddCommand ("listwhiteholes", SV_ListWhiteHoles_f);

	//r1: service support
#ifdef _WIN32
#ifdef DEDICATED_ONLY
	Cmd_AddCommand ("installservice", SV_InstallService_f);
	Cmd_AddCommand ("deleteservice", SV_DeleteService_f);
#endif

	Cmd_AddCommand ("tray", SV_Trayicon_f);
	Cmd_AddCommand ("minimize", SV_Minimize_f);

	// MH: set custom console window title
	Cmd_AddCommand ("title", SV_Title_f);
#endif

	Cmd_AddCommand ("sv", SV_ServerCommand_f);

#if !KINGPIN
	Cmd_AddCommand ("pc", SV_PassiveConnect_f);
#endif

	// MH: command to dump the current map's entity string
	Cmd_AddCommand ("dumpents", SV_DumpEnts_f);

	// MH: client demos
	Cmd_AddCommand ("clientrecord", SV_ClientRecord_f);
	Cmd_AddCommand ("clientstop", SV_ClientStop_f);

	// MH: set a game start time for server browsers
	Cmd_AddCommand ("setstarttime", SV_SetStartTime_f);

	// MH: show current time
	Cmd_AddCommand ("localtime", SV_LocalTime_f);

	// MH: show uptime
	Cmd_AddCommand ("uptime", SV_Uptime_f);

	// MH: move all clients to another server
	Cmd_AddCommand ("moveall", SV_MoveAll_f);

#if KINGPIN
	// MH: set downloadable client files
	Cmd_AddCommand ("setclientfiles", SV_SetClientFiles_f);
#endif
}
