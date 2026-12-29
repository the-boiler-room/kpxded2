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
#include "sv_antilag_ext.h"
#include "sv_httpdl.h"
#include "sv_kpnp_bridge.h"
#include "sv_plugin.h"
#include "sv_watchdog.h"
#include "../qcommon/pmove_rules.h"
#include "../geoip/maxminddb.h"
#include <malloc.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#define	HEARTBEAT_SECONDS	300

netadr_t	master_adr[MAX_MASTERS];	// address of group servers
#if KINGPIN
qboolean	master_gs[MAX_MASTERS];		// MH: master servers are Gamespy?
#endif

client_t	*sv_client;			// current client

cvar_t	*sv_paused;
cvar_t	*sv_timedemo;
cvar_t	*sv_maxpps;				// MH: renamed from sv_fpsflood

cvar_t	*sv_enforcetime;
static cvar_t	*sv_pmove_rules;

static void _sv_pmove_rules_changed (cvar_t *self, char *oldvalue, char *newvalue)
{
	(void)self;
	(void)oldvalue;
	PM_SetRulesMask (newvalue ? (unsigned int)strtoul (newvalue, NULL, 0) : 0u);
}

cvar_t	*timeout;				// seconds without any message
cvar_t	*zombietime;			// seconds to sink messages after disconnect

cvar_t	*rcon_password;			// password for remote server commands
cvar_t	*lrcon_password;

cvar_t	*sv_enhanced_setplayer;

cvar_t	*allow_download;
cvar_t	*allow_download_players;
cvar_t	*allow_download_models;
cvar_t	*allow_download_sounds;
cvar_t	*allow_download_maps;
cvar_t	*allow_download_pics;
#if KINGPIN
cvar_t	*allow_download_paks;
cvar_t	*sv_modstack_notice;
cvar_t	*sv_ragdoll_tuning;
cvar_t	*sv_require_kpx;
cvar_t	*sv_kpx_force;
cvar_t	*sv_kpx_advertise;
cvar_t	*sv_auto_balance;
#else
cvar_t	*allow_download_textures;
cvar_t	*allow_download_others;
#endif

#if !KINGPIN
cvar_t *sv_airaccelerate;
#endif

cvar_t	*sv_noreload;			// don't reload level state when reentering

cvar_t	*maxclients;			// FIXME: rename sv_maxclients

cvar_t	*sv_showclamp;

cvar_t	*hostname;
cvar_t	*public_server;			// should heartbeats be sent

cvar_t	*sv_locked;
cvar_t	*sv_restartmap;
cvar_t	*sv_password;

//r1: filtering of strings for non-ASCII
#if !KINGPIN
cvar_t	*sv_filter_q3names;
#endif
cvar_t	*sv_filter_userinfo;
cvar_t	*sv_filter_stringcmds;

//r1: stupid bhole code
cvar_t	*sv_blackholes;

//r1: allow server to ban people who use nodelta (uses 3-5x more bandwidth than regular client)
cvar_t	*sv_allownodelta;

#if !KINGPIN
//r1: allow server to block q2ace and associated hacks
cvar_t	*sv_deny_q2ace;
#endif

//r1: max connections from a single IP (prevent DoS)
cvar_t	*sv_iplimit;

//r1: allow server to send mini-motd
cvar_t	*sv_connectmessage;

// MH: new option combining sv_nc_visibilitycheck & sv_nc_clientsonly
cvar_t  *sv_antiwallhack;

//r1: limit amount of info from status cmd
cvar_t	*sv_hidestatus;
cvar_t	*sv_hideplayers;

//r1: randomize server framenum
cvar_t	*sv_randomframe;

#if !KINGPIN
cvar_t	*sv_nc_kick;
cvar_t	*sv_nc_announce;
cvar_t	*sv_filter_nocheat_spam ;
#endif

cvar_t	*sv_gamedebug;
cvar_t	*sv_recycle;

cvar_t	*sv_uptime;
cvar_t	*sv_autorecord;
cvar_t	*sv_autorecord_max;

/* Wave 2 individually cvar-toggleable netcode & wire contract cvars */
cvar_t	*sv_antilag_force_engine;
cvar_t	*sv_packetdup_adaptive;
cvar_t	*sv_ent_priority;
cvar_t	*sv_ratedrop_reliable;
cvar_t	*sv_updaterate_promote;
cvar_t	*sv_rate_fix_legacy;
cvar_t	*sv_enforcetime_burst;
cvar_t	*sv_cmdqueue;
cvar_t	*sv_antiwallhack_peeker;
cvar_t	*sv_nodelta_lean;
cvar_t	*sv_download_global_maxrate;
cvar_t	*sv_kpxnet;
cvar_t	*sv_clock_feedback;
cvar_t	*sv_event_redundancy;

uint32 SV_KpxNetEnabledMask (void)
{
	uint32 mask = 0;

	if (!sv_kpxnet || !sv_kpxnet->intvalue)
		return 0;

	mask = KPXNET_RING64 | KPXNET_MCMD | KPXNET_SUBTICK | KPXNET_CRDR2 | KPXNET_HITCONF | KPXNET_MOVERS;
#ifdef KPX_HAS_ZSTD
	mask |= KPXNET_ZSNAP;
#endif
	if (sv_event_redundancy && sv_event_redundancy->intvalue)
		mask |= KPXNET_EVRED;
	if (sv_clock_feedback && sv_clock_feedback->intvalue)
		mask |= KPXNET_CLKDIL;
	return mask;
}

#if !KINGPIN
cvar_t	*sv_strafejump_hack;
#endif
cvar_t	*sv_reserved_slots;
cvar_t	*sv_reserved_password;

cvar_t	*sv_allow_map;
cvar_t	*sv_allow_unconnected_cmds;

cvar_t	*sv_strict_userinfo_check;

cvar_t	*sv_calcpings_method;

cvar_t	*sv_no_game_serverinfo;

cvar_t	*sv_mapdownload_denied_message;
cvar_t	*sv_mapdownload_ok_message;
#if KINGPIN
cvar_t	*sv_pakdownload_message;
#endif

#if !KINGPIN
cvar_t	*sv_downloadserver;

cvar_t	*sv_max_traces_per_frame;
#endif

cvar_t	*sv_ratelimit_status;

#if !KINGPIN
cvar_t	*sv_new_entflags;
#endif

cvar_t	*sv_validate_playerskins;

cvar_t	*sv_idlekick;
cvar_t	*sv_entity_inuse_hack;

cvar_t	*sv_download_refuselimit;

cvar_t	*sv_download_drop_file;
cvar_t	*sv_download_drop_message;

cvar_t	*sv_blackhole_mask;
cvar_t	*sv_badcvarcheck;

cvar_t	*sv_rcon_buffsize;
cvar_t	*sv_rcon_showoutput;
cvar_t	*sv_rcon_ratelimit;

cvar_t	*sv_show_name_changes;

#if !KINGPIN
cvar_t	*sv_optimize_deltas;
#endif

cvar_t	*sv_format_string_hack;

#if !KINGPIN
cvar_t	*sv_func_plat_hack;
#endif
cvar_t	*sv_max_packetdup;

// MH: default packetdup
cvar_t	*sv_packetdup;

cvar_t	*sv_redirect_address;

cvar_t	*sv_fps;

#if !KINGPIN
cvar_t	*sv_max_player_updates;
#endif
cvar_t	*sv_minpps;
cvar_t	*sv_disconnect_hack;

#if !KINGPIN
cvar_t	*sv_interpolated_pmove;
#endif

cvar_t	*sv_global_master;

#if !KINGPIN
cvar_t	*sv_disallow_download_sprites_hack;
#endif

cvar_t	*sv_features;
cvar_t	*g_features;

// MH: handle name clashes?
cvar_t	*sv_unique_names;

// MH: broadcast connecting players?
cvar_t	*sv_show_connections;

/* security cvars */
cvar_t	*sv_ghost_name_timeout;
cvar_t	*sv_connect_timeout;
cvar_t	*sv_handshake_timeout;
cvar_t	*sv_spawn_timeout;
cvar_t	*sv_download_stall_timeout;
cvar_t	*sv_max_pending_per_ip;
cvar_t	*sv_oob_max_kbps;
cvar_t	*sv_max_connects_per_frame;
cvar_t	*sv_blackhole_ttl;
cvar_t	*sv_rcon_whitelist;

/* Cached status payload for OOB status storms (250ms TTL, invalidated on state transitions) */
static char		sv_status_cache[MAX_MSGLEN - 16];
static uint32	sv_status_cache_ms;
static int		sv_status_cache_spawncount;
static qboolean	sv_status_cache_valid;

void SV_InvalidateStatusCache (void)
{
	sv_status_cache_valid = false;
}

void SV_NotifyClientVerified (client_t *cl)
{
	int i;
	client_t *other;

	cl->verified = true;

	if (!cl->show_connect_pending)
		return;
	cl->show_connect_pending = false;

	if (sv_show_connections->intvalue && cl->name[0])
	{
		char buf[64];

		if (cl->connect_country[0])
			Com_sprintf (buf, sizeof(buf), "%s connected from %s\n", cl->name, cl->connect_country);
		else
			Com_sprintf (buf, sizeof(buf), "%s connected\n", cl->name);

		for (i = 0, other = svs.clients; i < maxclients->intvalue; i++, other++)
		{
			if (PRINT_HIGH < other->messagelevel || other->state != cs_spawned)
				continue;

			MSG_BeginWriting (svc_print);
			MSG_WriteByte (PRINT_CHAT);
#if KINGPIN
			if (cl->name[0] == ':' || cl->name[0] == '>')
				MSG_WriteByte (' '); // add a space so that it isn't confused for normal chat or yellow text
#endif
			MSG_WriteString (buf);
			SV_AddMessage (other, true);
		}
	}
}

// MH: disable fov zooming
cvar_t	*sv_no_zoom;

// MH: antilag
cvar_t	*sv_antilag;
cvar_t	*sv_antilagspec;

// MH: idle mode
cvar_t	*g_idle;
cvar_t	*sv_autoidle;

// MH: GeoIP database
cvar_t	*sv_geoipdb;
static MMDB_s mmdb;

#if KINGPIN
// MH: allow models that are not on the server
cvar_t	*sv_allow_any_model;

// MH: compression level
cvar_t	*sv_compress;

// MH: compression level for downloads
cvar_t	*sv_compress_downloads;

// MH: pre-cache downloads to the system file cache
cvar_t	*sv_download_precache;

// MH: upstream bandwidth available
cvar_t	*sv_bandwidth;

// MH: underwater sound
cvar_t	*sv_underwater_sound;

/* security cvars */
cvar_t	*sv_download_cache_maxmb;
cvar_t	*sv_download_maxrate;
#endif

//r1: not needed
//cvar_t	*sv_reconnect_limit;	// minimum seconds between connect messages

time_t	server_start_time;

// MH: game start time
time_t	game_start_time;

blackhole_t			blackholes;
varban_t			cvarbans;
varban_t			userinfobans;
bannedcommands_t	bannedcommands;
linkednamelist_t	nullcmds;
linkednamelist_t	lrconcmds;
linkedvaluelist_t	serveraliases;

#if KINGPIN
// MH: downloadable client files
linkednamelist_t	clientfiles;
#endif

//i hate you snake
netblock_t			blackhole_exceptions;

//void Master_Shutdown (void);

#if !KINGPIN
static int CharVerify (char c)
{
	if (sv_filter_q3names->intvalue == 2)
		return !(isalnum(c));
	else
		return (c == '^');
}

//============================================================================

static int NameColorFilterCheck (const char *newname)
{
	size_t	length;
	size_t	i;

	if (!sv_filter_q3names->intvalue)
		return 0;

	length = strlen (newname)-1;

	for (i = 0; i < length; i++)
	{
		if (CharVerify(*(newname+i)) && isdigit (*(newname+i+1)))	{
			return 1;
		}
	}

	return 0;
}
#endif

static int StringIsWhitespace (const char *name)
{
	const char	*p;

	p = name;

	while (p[0])
	{
		if (!isspace (p[0]))
			return 0;
		p++;
	}

	return 1;
}

/*
=====================
SV_DropClient

Called when the player is totally leaving the server, either willingly
or unwillingly.  This is NOT called if the entire server is quiting
or crashing.
=====================
*/
void SV_DropClient (client_t *drop, qboolean notify)
{
	qboolean was_human = (drop->state >= cs_connected && !SV_IsBotClientName (drop->name)) ? true : false;

	// add/force the disconnect
	if (drop->protocol == PROTOCOL_KPNP)
	{
		SV_KPNP_CloseClient (drop, kpnp_close_reason_of (KPNP_CLOSE_REMOVED), notify ? "disconnected" : NULL);
	}
	else if (notify)
	{
		MSG_BeginWriting (svc_disconnect);
		SV_AddMessage (drop, true);

		// MH: send immediately
		SV_WriteReliableMessages(drop, drop->netchan.message.buffsize);
		Netchan_Transmit(&drop->netchan, 0, NULL);
	}
	else
	{
		//they did something naughty so they won't be seeing anything else from us...
		if (drop->messageListData)
		{
			SV_ClearMessageList (drop);
			Z_Free (drop->messageListData);
		}

		drop->messageListData = drop->msgListEnd = drop->msgListStart = NULL;
	}

	if ((svs.game_features & GMF_WANT_ALL_DISCONNECTS) || drop->state == cs_spawned)
	{
		// call the prog function for removing a client
		// this will remove the body, among other things
		ge->ClientDisconnect (drop->edict);
	}

	//r1: fix for mods that don't clean score
	drop->edict->client->ps.stats[STAT_FRAGS] = 0;

	if (sv_thinking_client == drop)
		sv_thinking_client = NULL;

	drop->state = cs_zombie;
	drop->name[0] = 0;
	if (was_human && SV_CountHumanPlayers () == 0)
		svs.last_human_disconnect_time = curtime ? curtime : 1u;
	SV_Vote_ClientDrop (drop);
	SV_AutoRecordCheckHumans ();
	SV_InvalidateStatusCache ();
}

void SV_KickClient (client_t *cl, const char /*@null@*/*reason, const char /*@null@*/*cprintf)
{
	if (reason && cl->state == cs_spawned && cl->name[0])
		SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: %s\n", cl->name, reason);
	if (cprintf)
		SV_ClientPrintf (cl, PRINT_HIGH, "%s", cprintf);
	Com_Printf ("Dropping %s, %s.\n", LOG_SERVER|LOG_DROP, cl->name, reason ? reason : "SV_KickClient");
	SV_DropClient (cl, true);
}

//r1: this does the final cleaning up of a client after zombie state.
void SV_CleanClient (client_t *drop)
{
	if (drop->protocol == PROTOCOL_KPNP && drop->kpnp_slot >= 0)
		SV_KPNP_CloseClient (drop, kpnp_close_reason_of (KPNP_CLOSE_FINISHED), NULL);
	drop->kpnp_slot = -1;

	//r1: drop message list
	if (drop->messageListData)
	{
		SV_ClearMessageList (drop);
		Z_Free (drop->messageListData);
	}

	//shouldn't be necessary, but...
	drop->messageListData = drop->msgListEnd = drop->msgListStart = NULL;

	//r1: free version string
	if (drop->versionString)
	{
		Z_Free (drop->versionString);
		drop->versionString = NULL;
	}

	// MH: free download stuff
	SV_CloseDownload(drop);

	// MH: free entity states
	if (drop->entities)
	{
		Z_Free(drop->entities);
		drop->lastlines = drop->entities = NULL;
	}
	else
	{
		drop->lastlines = NULL;
	}

	if (drop->entity_state)
	{
		Z_Free(drop->entity_state);
		drop->entity_state = NULL;
		drop->entity_state_count = 0;
	}

	Netchan_FreeKPX (&drop->netchan);
	drop->netchan.dup_deferred_pending = false;
	drop->cmdqueue_count = 0;
	drop->cmdqueue_head = 0;
	drop->kpxnet_offered = 0;
	drop->kpxnet_active = 0;
	drop->kpxnet_dict_id = 0;
	drop->has_cmd_seq = false;
	drop->has_subtick_fire = false;
	drop->evred_prev_count = 0;
	drop->clk_ewma_inited = false;
	drop->clk_last_ppm = 0;

	// MH: client demo
	if (drop->demofile)
	{
		int len = -1;
		fwrite (&len, 4, 1, drop->demofile);
		fclose (drop->demofile);
		drop->demofile = NULL;
	}

	drop->state = cs_free; // MH: slot is now free
	SV_InvalidateStatusCache ();

#ifdef _WIN32
	// MH: handle auto priority
	if (!strcmp(win_priority->string, "auto"))
		win_priority->changed(win_priority, "auto", win_priority->string);
#endif
}

const banmatch_t *SV_CheckUserinfoBans (char *userinfo, char *key)
{
	qboolean			waitForKey;
	char				myKey[MAX_INFO_VALUE];
	char				value[MAX_INFO_VALUE];
	const char			*s, *p;
	const banmatch_t	*match;

	if (!userinfobans.next)
		return NULL;

	s = userinfo;

	if (key[0])
		waitForKey = true;
	else
		waitForKey = false;

	while (s && *s)
	{
		s++;

		p = strchr (s, '\\');
		if (p)
		{
			Q_strncpy (myKey, s, p-s);
		}
		else
		{
			//uh oh...
			Com_Printf ("WARNING: Malformed userinfo string in SV_CheckUserinfoBans!\n", LOG_SERVER|LOG_WARNING);
			return NULL;
		}

		p++;
		s = strchr (p, '\\');
		if (s)
		{
			Q_strncpy (value, p, s-p);
		}
		else
		{
			Q_strncpy (value, p, MAX_INFO_VALUE-1);
		}

		if (waitForKey)
		{
			if (!strcmp (myKey, key))
				waitForKey = false;

			continue;
		}

		match = VarBanMatch (&userinfobans, myKey, value);

		if (match)
		{
			strcpy (key, myKey);
			return match;
		}
	}

	return NULL;
}

/*
==============================================================================

CONNECTIONLESS COMMANDS

==============================================================================
*/

/*
===============
SV_StatusString

Builds the string that is sent as heartbeats and status replies
===============
*/

// MH: separated from SV_StatusString so that it can be used for Gamespy requests too
static char *StatusString (void)
{
	char	*serverinfo;

	serverinfo = Cvar_Serverinfo();

#if KINGPIN
	// MH: set "game" to client-side value
	Info_SetValueForKey(serverinfo, "game", Cvar_VariableString("clientdir"));
#endif

	//r1: add uptime info
	if (sv_uptime->intvalue)
		Info_SetValueForKey (serverinfo, "uptime", TimeDurationString(time(NULL) - server_start_time, false)); // MH: use new time duration string function

	//r1: hide reserved slots
	Info_SetValueForKey (serverinfo, "maxclients", va("%d", maxclients->intvalue - sv_reserved_slots->intvalue));

#if !KINGPIN
	//r1: set port to help nat traversal
	Info_SetValueForKey (serverinfo, "port", va("%d", server_port));
#endif

	// MH: let them know that the server shouldn't be listed publicly
	if (!public_server->intvalue)
		Info_SetValueForKey (serverinfo, "private", "1");

#if KINGPIN
	// MH: useful to see if the server is passworded/locked (Qtracker shows a padlock)
	if (sv_password->string[0] || sv_locked->intvalue)
		Info_SetValueForKey (serverinfo, "password", "1");
#endif

	return serverinfo;
}

// MH: get hostname string for server browsers, including game start timer if set
static char *HostnameString (void)
{
	if (game_start_time)
	{
		time_t t = time(NULL);
		if (t < game_start_time)
		{
			int d = (game_start_time - t + 59) / 60;
			return va("%s (starts in %s)", hostname->string, TimeDurationString(d * 60, false));
		}
		else
			game_start_time = 0;
	}
	return hostname->string;
}

static const char *SV_StatusString (void)
{
	char	*serverinfo;
	char	player[1024];
	static char	status[MAX_MSGLEN - 16];
	int		i;
	client_t	*cl;
	int		statusLength;
	int		playerLength;
//	player_state_t	*ps;

	serverinfo = StatusString();

	// MH: include game start timer with hostname if set
	if (game_start_time)
		Info_SetValueForKey (serverinfo, "hostname", HostnameString());

	strcpy (status, serverinfo);
	strcat (status, "\n");
	statusLength = (int)strlen(status);

	if (!sv_hideplayers->intvalue)
	{
		for (i=0 ; i<(int)maxclients->intvalue ; i++)
		{
			cl = &svs.clients[i];
			if (cl->state >= cs_connected)
			{
				Com_sprintf (player, sizeof(player), "%i %i \"%s\"\n", 
						cl->edict->client->ps.stats[STAT_FRAGS], cl->ping, cl->name);

				playerLength = (int)strlen(player);
				if (statusLength + playerLength >= sizeof(status) )
					break;		// can't hold any more
				strcpy (status + statusLength, player);
				statusLength += playerLength;
			}
		}
	}

	return status;
}

static qboolean RateLimited (ratelimit_t *limit, int maxCount)
{
	int diff;

	diff = curtime - limit->time; // MH: using wall clock (not server time)

	//a new sampling period
	if (diff > limit->period || diff < 0)
	{
		limit->time = curtime; // MH: using wall clock (not server time)
		limit->count = 0;
	}
	else
	{
		if (limit->count >= maxCount)
			return true;
	}

	return false;
}

static void RateSample (ratelimit_t *limit)
{
	int diff;

	diff = curtime - limit->time; // MH: using wall clock (not server time)

	//a new sampling period
	if (diff > limit->period || diff < 0)
	{
		limit->time = curtime; // MH: using wall clock (not server time)
		limit->count = 1;
	}
	else
	{
		limit->count++;
	}
}

// MH: check if current packet is from a master server
static int FromMaster()
{
	int i;

	for (i=0; i<MAX_MASTERS; i++)
	{
		if (master_adr[i].port && NET_CompareBaseAdr (&master_adr[i], &net_from))
			return i;
	}

	return -1;
}

/*
================
SVC_Status

Responds with all the info that qplug or qspy can see
================
*/
static const char *SV_StatusStringCached (void)
{
	if (!sv_status_cache_valid || sv_status_cache_spawncount != svs.spawncount || (curtime - sv_status_cache_ms) >= 250u)
	{
		Q_strncpy (sv_status_cache, SV_StatusString (), sizeof(sv_status_cache) - 1);
		sv_status_cache[sizeof(sv_status_cache) - 1] = 0;
		sv_status_cache_ms = curtime;
		sv_status_cache_spawncount = svs.spawncount;
		sv_status_cache_valid = true;
	}
	return sv_status_cache;
}

static void SVC_Status (qboolean oob_checked)
{
	if (sv_hidestatus->intvalue)
		return;

	if (!oob_checked)
	{
		qboolean is_exempt = (NET_IsLocalHost (&net_from) || FromMaster () >= 0 || SV_Sec_IsWhiteholed (&net_from));
		qboolean has_spawned = SV_Sec_HasSpawnedOnIP (&net_from, NULL);
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_STATUS, 1200, is_exempt, has_spawned))
		{
			Com_DPrintf ("SVC_Status: Dropped status request from %s\n", NET_AdrToString (&net_from));
			return;
		}
	}

	Netchan_OutOfBandPrint (NS_SERVER, &net_from, "print\n%s", SV_StatusStringCached ());
}

/*
================
SVC_Ack

================
*/
static void SVC_Ack (void)
{
	//r1: could be used to flood server console - only show acks from masters.

	if (FromMaster() >= 0)
		Com_Printf ("Ping acknowledge from %s\n", LOG_SERVER|LOG_NOTICE, NET_AdrToString(&net_from));
}

/*
================
SVC_Info

Responds with short info for broadcast scans
The second parameter should be the current protocol version number.
================
*/
qboolean SV_IsBotClientName (const char *name)
{
	unsigned char c;
	if (!name || !name[0])
		return false;
	c = (unsigned char)name[0];
	return (c == '+' || c == 0xAB) ? true : false;
}

int SV_CountHumanPlayers (void)
{
	int i, count = 0;
	if (!svs.initialized || !svs.clients || !maxclients)
		return 0;
	for (i = 0; i < maxclients->intvalue; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		if (SV_IsBotClientName (cl->name))
			continue;
		count++;
	}
	return count;
}

int SV_CountInDllBots (void)
{
	int i, bots = 0;
	int cs_ps;
	if (!svs.initialized || !ge || !ge->edicts || !maxclients)
		return 0;
	cs_ps = sv.kpx_active ? (int)sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
	for (i = 0; i < maxclients->intvalue && (i + 1) < ge->num_edicts; i++)
	{
		if (svs.clients && svs.clients[i].state >= cs_connected)
			continue;
		if (!EDICT_NUM (i + 1)->inuse)
			continue;
		if (sv.configstrings && SV_IsBotClientName (sv.configstrings[cs_ps + i]))
			bots++;
	}
	return bots;
}

void SV_EnterIdle (void)
{
	int i;

	if (svs.idle_active)
		return;
	svs.idle_active = true;

	/* Expire zombie slots immediately without disturbing active bot slots */
	if (svs.clients && maxclients)
	{
		for (i = 0; i < maxclients->intvalue; i++)
		{
			if (svs.clients[i].state == cs_zombie)
				svs.clients[i].lastmessage = 0;
		}
	}

	/* Purge transient caches and buffers for near-zero 12-server fleet RSS */
	ClearCachedDownloads ();
	CM_PurgeVisCache ();
	SV_Ents_PurgeTransient ();
	SV_Send_PurgeTransient ();
	SV_World_PurgeTransient ();
	SV_Vote_PurgeTransient ();
	AntiLagExt_PurgeTransient ();
	SV_KPNP_OnIdle ();

#ifdef _WIN32
	_heapmin ();
#elif defined(__GLIBC__)
	malloc_trim (0);
#endif

	/* Release OS high-res timer (timeEndPeriod(1) on Win32 / PR_SET_TIMERSLACK 50ms on Linux) */
	Sys_SetIdleTimerMode (true);

	Com_Printf ("Entering idle mode (caches purged, timer relaxed)\n", LOG_SERVER | LOG_NOTICE);
	fflush (stdout);
	if (svs.demofile)
		fflush (svs.demofile);
}

void SV_ExitIdle (void)
{
	int i;

	Sys_SetIdleTimerMode (false);

	if (svs.idle_active)
	{
		svs.idle_active = false;
		if (svs.clients && maxclients)
		{
			for (i = 0; i < maxclients->intvalue; i++)
			{
				if (svs.clients[i].state >= cs_connected)
					svs.clients[i].lastmessage = svs.realtime;
			}
		}
		Com_Printf ("Leaving idle mode\n", LOG_SERVER | LOG_NOTICE);
	}

	if (g_idle && g_idle->intvalue)
		Cvar_ForceSet ("g_idle", "0");
}

static void SVC_Info (qboolean oob_checked)
{
	char	string[80]; // MH: client supports 80
	int		i, count;
	int		version;

	if (maxclients->intvalue == 1)
		return;		// ignore in single player

	if (sv_hidestatus->intvalue)
		return;

	if (!oob_checked)
	{
		qboolean is_exempt = (NET_IsLocalHost (&net_from) || FromMaster () >= 0 || SV_Sec_IsWhiteholed (&net_from));
		qboolean has_spawned = SV_Sec_HasSpawnedOnIP (&net_from, NULL);
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_INFO, 96, is_exempt, has_spawned))
			return;
	}

	version = atoi (Cmd_Argv(1));

	if (version != PROTOCOL_ORIGINAL && version != PROTOCOL_KPX)
	{
		//r1: return instead of sending another packet. prevents spoofed udp packet
		//    causing server <-> server info loops.
		return;
	}
	else
	{
		count = 0;
		for (i=0 ; i<maxclients->intvalue ; i++)
			if (svs.clients[i].state >= cs_spawning && !SV_IsBotClientName (svs.clients[i].name))
				count++;

		// MH: crop hostname if required to make string fit buffer, and don't bother with padding
		Com_sprintf (string, sizeof(string), "%.*s %s %2i/%2i\n",
			(int)(sizeof(string) - strlen(sv.name) - 9), HostnameString(), sv.name, count, maxclients->intvalue - sv_reserved_slots->intvalue);
	}

	Netchan_OutOfBandPrint (NS_SERVER, &net_from, "info\n%s", string);
}

/*
================
SVC_Ping

Just responds with an acknowledgement
================
*/
static void SVC_Ping (qboolean oob_checked)
{
	if (!oob_checked)
	{
		qboolean is_exempt = (NET_IsLocalHost (&net_from) || FromMaster () >= 0 || SV_Sec_IsWhiteholed (&net_from));
		qboolean has_spawned = SV_Sec_HasSpawnedOnIP (&net_from, NULL);
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_INFO, 16, is_exempt, has_spawned))
			return;
	}

	Netchan_OutOfBandPrint (NS_SERVER, &net_from, "ack");
}


/*
=================
SVC_GetChallenge

Returns a stateless rotating SipHash-2-4 challenge cookie bound to the client's
address. Allocates 0 bytes and cannot be evicted by getchallenge floods.
=================
*/
static void SVC_GetChallenge (qboolean oob_checked)
{
	uint32 challenge;

	if (!oob_checked)
	{
		qboolean is_exempt = (NET_IsLocalHost (&net_from) || FromMaster () >= 0 || SV_Sec_IsWhiteholed (&net_from));
		qboolean has_spawned = SV_Sec_HasSpawnedOnIP (&net_from, NULL);
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_CHALLENGE, 32, is_exempt, has_spawned))
			return;
	}

	challenge = SV_Sec_MakeChallenge (&net_from);

	// send it back
#if KINGPIN
	Netchan_OutOfBandPrint (NS_SERVER, &net_from, "challenge %u", challenge);
#else
	Netchan_OutOfBandPrint (NS_SERVER, &net_from, "challenge %u p=34,35", challenge);
#endif
}

#if 0
static qboolean CheckUserInfoFields (char *userinfo)
{
	if (!Info_KeyExists (userinfo, "name")) /* || !Info_KeyExists (userinfo, "rate") 
		|| !Info_KeyExists (userinfo, "msg") || !Info_KeyExists (userinfo, "hand")
		|| !Info_KeyExists (userinfo, "skin"))*/
		return false;

	return true;
}
#endif

qboolean SV_UserinfoValidate (const char *userinfo)
{
	const char		*s;
	const char		*p;

	s = userinfo;

	while (s && s[0])
	{
		//missing key separator
		if (s[0] != '\\')
			return false;

		s++;

		p = strchr (s, '\\');
		if (p)
		{
			//oversized key
			if (p-s >= MAX_INFO_KEY)
				return false;
		}
		else
		{
			//missing value separator
			return false;
		}

		p++;

		//missing value
		if (!p[0])
			return false;

		s = strchr (p, '\\');
		if (s)
		{
			//oversized value
			if (s-p >= MAX_INFO_VALUE)
				return false;
		}
		else
		{
			//oversized value at end of string
			if (strlen (p) >= MAX_INFO_VALUE)
				return false;
		}
	}

	return true;
}

// MH: handle name clashes
static void SV_NameClash (client_t *cl, char *userinfo)
{
	char	*val;
	int		i;

	if (!sv_unique_names->intvalue)
		return;

	val = Info_ValueForKey (userinfo, "name");

	if (val[0])
	{
		//truncate
#if KINGPIN
		val[13] = 0;
#else
		val[15] = 0;
#endif

		for (i=0; i<maxclients->intvalue; i++)
		{
			client_t *cl2 = &svs.clients[i];

			if (cl2 == cl || cl2->state <= cs_zombie)
				continue;

			if (!strcmp(cl2->name, val))
			{
				if (cl->name[0])
					strcpy(val, cl->name); // keep the existing name
				else
				{ // append number to name
					int n, len;
#if KINGPIN
					val[11] = 0;
#else
					val[13] = 0;
#endif
					len = strlen(val);
					for (n = 2; ; n++)
					{
						sprintf(val + len, "%2d", n);
						for (i=0 ; i<maxclients->intvalue ; i++)
						{
							cl2 = &svs.clients[i];
							if (cl2 == cl || cl2->state <= cs_zombie)
								continue;
							if (!strcmp(cl2->name, val))
								break;
						}
						if (i == maxclients->intvalue)
							break;
					}
					cl->notes |= NOTE_NAMECLASH;
				}
				Info_SetValueForKey (userinfo, "name", val);
				break;
			}
		}
	}
}

#if KINGPIN
static qboolean SV_IsValidSkinPart (const char *p)
{
	int k;

	for (k = 0; k < 3; k++)
	{
		unsigned char c = (unsigned char)p[k];
		if (!(isalnum(c) || c == '_' || c == '-'))
			return false;
	}
	return true;
}
#endif

void SV_UpdateUserinfo (client_t *cl, qboolean notifyGame)
{
	char	*val;
	int		i;

#if KINGPIN
	// MH: only allow models that the server has (let game dll handle teamplay)
	cl->badmodel[0] = 0;
	if (!sv_allow_any_model->intvalue && !Cvar_IntValue("teamplay"))
	{
		char rawskin[MAX_QPATH];
		char skinbuf[MAX_QPATH];
		char *s;

		val = Info_ValueForKey(cl->userinfo, "skin");
		Q_strncpy(rawskin, val, sizeof(rawskin) - 1);
		rawskin[sizeof(rawskin) - 1] = 0;

		if (rawskin[0] && cl->last_checked_skin[0] && !strcmp(rawskin, cl->last_checked_skin))
		{
			if (cl->last_checked_skin_result[0] && strcmp(rawskin, cl->last_checked_skin_result))
				Info_SetValueForKey(cl->userinfo, "skin", cl->last_checked_skin_result);
		}
		else
		{
			Q_strncpy(skinbuf, rawskin, sizeof(skinbuf) - 1);
			skinbuf[sizeof(skinbuf) - 1] = 0;
			s = strchr(skinbuf, '/');
			if (s)
			{
				*s = 0;
				Q_strlwr(skinbuf);
				if (strcmp(skinbuf, "female_chick") && strcmp(skinbuf, "male_thug") && strcmp(skinbuf, "male_runt"))
				{
					if (!SV_IsSafeRelPath(skinbuf, false) || FS_LoadFile(va("players/%s/head.mdx", skinbuf), NULL) <= 0)
					{
						Q_strncpy(cl->badmodel, skinbuf, sizeof(cl->badmodel) - 1);
						cl->badmodel[sizeof(cl->badmodel) - 1] = 0;
						if (cl->skin[0])
							Info_SetValueForKey(cl->userinfo, "skin", cl->skin);
						else if (strstr(skinbuf, "female"))
							Info_SetValueForKey(cl->userinfo, "skin", va("female_chick/%03d %03d %03d", 1 + (rand() % 22), 12 + (rand() % 10), 1 + (rand() % 6)));
						else
							Info_SetValueForKey(cl->userinfo, "skin", va("male_thug/%03d %03d %03d", 8 + (rand() % 24), 1 + (rand() % 36), 1 + (rand() % 17)));
					}
					else
					{
						// check the skins safely (require valid 3-char parts and never write past NUL)
						const char *parts = s + 1;
						size_t plen = strlen(parts);
						char head[4], body[4], legs[4];
						qboolean replaced = false;

						if (plen >= 3 && SV_IsValidSkinPart(parts))
						{
							memcpy(head, parts, 3);
							head[3] = 0;
						}
						else
						{
							strcpy(head, "001");
							replaced = true;
						}

						if (plen >= 7 && parts[3] == ' ' && SV_IsValidSkinPart(parts + 4))
						{
							memcpy(body, parts + 4, 3);
							body[3] = 0;
						}
						else
						{
							strcpy(body, "001");
							replaced = true;
						}

						if (plen >= 11 && parts[7] == ' ' && SV_IsValidSkinPart(parts + 8))
						{
							memcpy(legs, parts + 8, 3);
							legs[3] = 0;
						}
						else
						{
							strcpy(legs, "001");
							replaced = true;
						}

						if (FS_LoadFile(va("players/%s/head_%s.tga", skinbuf, head), NULL) <= 0
							&& FS_LoadFile(va("players/%s/head_001.tga", skinbuf), NULL) > 0)
						{
							strcpy(head, "001");
							replaced = true;
						}
						if (FS_LoadFile(va("players/%s/body_%s.tga", skinbuf, body), NULL) <= 0
							&& FS_LoadFile(va("players/%s/body_001.tga", skinbuf), NULL) > 0)
						{
							strcpy(body, "001");
							replaced = true;
						}
						if (FS_LoadFile(va("players/%s/legs_%s.tga", skinbuf, legs), NULL) <= 0
							&& FS_LoadFile(va("players/%s/legs_001.tga", skinbuf), NULL) > 0)
						{
							strcpy(legs, "001");
							replaced = true;
						}
						if (replaced)
						{
							char fixed[MAX_QPATH];
							Com_sprintf(fixed, sizeof(fixed), "%s/%s %s %s", skinbuf, head, body, legs);
							Q_strncpy(cl->badmodel, rawskin, sizeof(cl->badmodel) - 1);
							cl->badmodel[sizeof(cl->badmodel) - 1] = 0;
							Info_SetValueForKey(cl->userinfo, "skin", fixed);
						}
					}
				}
			}

			Q_strncpy(cl->last_checked_skin, rawskin, sizeof(cl->last_checked_skin) - 1);
			cl->last_checked_skin[sizeof(cl->last_checked_skin) - 1] = 0;
			Q_strncpy(cl->last_checked_skin_result, Info_ValueForKey(cl->userinfo, "skin"), sizeof(cl->last_checked_skin_result) - 1);
			cl->last_checked_skin_result[sizeof(cl->last_checked_skin_result) - 1] = 0;
		}
	}
#endif

	// MH: disable fov zooming
	if (sv_no_zoom->intvalue)
	{
		int fov = atoi(Info_ValueForKey(cl->userinfo, "fov"));
		if (fov < 90)
		{
			if (cl->state >= cs_connected)
				SV_ClientPrintf (cl, PRINT_HIGH, "FOV zooming is not allowed\n");
			Info_SetValueForKey(cl->userinfo, "fov", "90");
		}
	}

	// MH: handle name clashes
	SV_NameClash(cl, cl->userinfo);

	// call prog code to allow overrides
	if (notifyGame)
		ge->ClientUserinfoChanged (cl->edict, cl->userinfo);

	val = Info_ValueForKey (cl->userinfo, "name");

	if (val[0])
	{
		//truncate
		val[15] = 0;

		//r1: notify console
		if (cl->name[0] && val[0] && strcmp (cl->name, val))
		{
			Com_Printf ("%s[%s] changed name to %s.\n", LOG_SERVER|LOG_NAME, cl->name, NET_AdrToString (&cl->netchan.remote_address), val);
			if (sv_show_name_changes->intvalue)
				SV_BroadcastPrintf (PRINT_HIGH, "%s changed name to %s.\n", cl->name, val);
		}
		
		// name for C code
		strcpy (cl->name, val);

		// mask off high bit
		for (i=0 ; i<sizeof(cl->name)-1; i++)
			cl->name[i] &= 127;
	}
	else
	{
		cl->name[0] = 0;
	}

	// rate command
	val = Info_ValueForKey (cl->userinfo, "rate");
	if (val[0])
	{
		i = atoi(val);
		cl->rate = i;
		// MH: minumum raised from 100 to 1000, and maximum from 15000 to 99000
		if (cl->rate < 1000)
			cl->rate = 1000;
		if (cl->rate > 99000)
			cl->rate = 99000;
	}
	else
		cl->rate = 15000; // MH: default to 15000

	// MH: limit them to 10 fps with low a rate
	if (cl->rate < 15000 && cl->settings[CLSET_FPS] > 10)
		SetClientUpdateRate(cl, 10);

	// msg command
	val = Info_ValueForKey (cl->userinfo, "msg");
	if (val[0])
	{
		cl->messagelevel = atoi(val);

		//safety check for integer overflow...
		if (cl->messagelevel < 0)
			cl->messagelevel = 0;
	}

#if KINGPIN
	// MH: retain current skin
	val = Info_ValueForKey (cl->userinfo, "skin");
	if (val[0])
		strncpy(cl->skin, val, sizeof(cl->skin) - 1);
#endif
}

/*
==================
SVC_DirectConnect

A connection request that did not come from the master
==================
*/
static void SVC_DirectConnect (void)
{
	netadr_t	*adr;

	client_t	*cl, *newcl;

	edict_t		*ent;

	//const banmatch_t	*match;

	int			i;
	unsigned	edictnum;
	unsigned	protocol;
	unsigned	version;
	int			challenge;
	int			previousclients;
	int			offered_proto;
	qboolean	opt_kpx_capable = false;
	qboolean	kpx_requested = false;
	qboolean	kpnp_requested = false;
	qboolean	opt_modstack = false;
	qboolean	opt_vote = false;
	qboolean	opt_vmapcat = false;
	qboolean	opt_kpxopts = false;
	qboolean	opt_varfps = false;
	qboolean	opt_snapfix = false;
	qboolean	opt_xdl = false;
	int			opt_compress = 0;
	uint32		opt_patched = 0;
	uint32		opt_kpxnet = 0;

	qboolean	allowed;

	char		*pass;

	char		userinfo[MAX_INFO_STRING];
	//char		key[MAX_INFO_KEY];

	int			reserved;
	unsigned	msglen;

	uint16		qport;

	adr = &net_from;

	Com_DPrintf ("SVC_DirectConnect (%s)\n", NET_AdrToString (adr));

	for (i = 5; i < Cmd_Argc(); i++)
	{
		char *p = Cmd_Argv(i);
		if (!strcmp(p, "kpx=1"))
			kpx_requested = true;
		else if (!strcmp(p, "fps"))
			opt_varfps = true;
		else if (!strcmp(p, "snp"))
			opt_snapfix = true;
		else if (!strncmp(p, "cmp=", 4))
		{
			opt_compress = atoi(p + 4);
			opt_xdl = true;
		}
		else if (!strcmp(p, "modstack=1"))
			opt_modstack = true;
		else if (!strcmp(p, "vote=1"))
			opt_vote = true;
		else if (!strcmp(p, "vmapcat=1"))
			opt_vmapcat = true;
		else if (!strcmp(p, "kpxopts=1"))
			opt_kpxopts = true;
		else if (!strncmp(p, "kpxnet=", 7))
			opt_kpxnet = (uint32)strtoul(p + 7, NULL, 16);
	}

	//r1: check version first of all
	offered_proto = atoi(Cmd_Argv(1));
	protocol = offered_proto;
	kpnp_requested = (sv_kpnp && sv_kpnp->intvalue
		&& SV_KPNP_RequestMentionsKPNP (net_message_buffer, net_message.cursize)) ? true : false;
	if (offered_proto == PROTOCOL_KPNP && kpnp_requested)
	{
		protocol = PROTOCOL_ORIGINAL;
	}
	opt_kpx_capable = (offered_proto == PROTOCOL_KPX || kpx_requested
		|| (offered_proto == PROTOCOL_KPNP && kpnp_requested)) ? true : false;
	if (sv.kpx_active)
	{
		if (protocol != PROTOCOL_ORIGINAL && protocol != PROTOCOL_KPX)
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nYou need Kingpin KPX to play on this server. Download free at %s\n", KPX_UPDATE_SITE_URL);
			Com_DPrintf ("    rejected connect from protocol %i\n", protocol);
			return;
		}
		if (!opt_kpx_capable)
		{
			char reject_msg[256];
			const sv_codec_t *leg = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
			leg->check_map_compat (NULL, true, sv.kpx_reason, sv.name, sv.ibsp_lightmap_bytes, sv.ibsp_num_faces, sv.ibsp_num_verts, reject_msg, sizeof(reject_msg));
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\n%s", reject_msg);
			Com_DPrintf ("    rejected non-KPX client on P33 map\n");
			return;
		}
		protocol = PROTOCOL_KPX;
	}
	else if (sv_require_kpx && sv_require_kpx->value != 0.0f)
	{
		if (protocol != PROTOCOL_ORIGINAL && protocol != PROTOCOL_KPX)
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nYou need Kingpin to play on this server.\n");
			Com_DPrintf ("    rejected connect from protocol %i\n", protocol);
			return;
		}
		if (!opt_kpx_capable)
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr,
				"print\nThis server requires Full KPX to play.\nGet KPX at %s (or select the Full KPX preset in the KPX launcher).\n",
				KPX_UPDATE_SITE_URL);
			Com_DPrintf ("    rejected non-Full-KPX client (sv_require_kpx)\n");
			return;
		}
		protocol = PROTOCOL_ORIGINAL;
	}
	else if (protocol != PROTOCOL_ORIGINAL && protocol != PROTOCOL_KPX)
	{
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nYou need Kingpin to play on this server.\n");
		Com_DPrintf ("    rejected connect from protocol %i\n", protocol);
		return;
	}
	else if (protocol == PROTOCOL_KPX)
	{
		// P32 map: negotiate clean Protocol 32 even if KPX client offered 33
		protocol = PROTOCOL_ORIGINAL;
	}

	qport = atoi(Cmd_Argv(2));

#if !KINGPIN
	if (protocol == PROTOCOL_R1Q2)
	{
		//work around older protocol 35 clients
		if (qport > 0xFF)
			qport = 0;

		//max message length
		if (Cmd_Argv(5)[0])
		{
			msglen = strtoul (Cmd_Argv(5), NULL, 10);

			//512 is arbitrary, any messages larger will overflow the client anyway
			//so choosing low values is fairly silly anyway. this simply prevents someone
			//using msglength 30 and spamming the messagelist queue.

			if (msglen == 0)
			{
				msglen = MAX_USABLEMSG;
			}
			else if (msglen > MAX_USABLEMSG || msglen < 512)
			{
				Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nInvalid maximum message length.\n");
				Com_DPrintf ("    rejected msglen %u\n", msglen);
				return;
			}

			i = Cvar_IntValue ("net_maxmsglen");

			if (i && msglen > i)
				msglen = i;
		}
		else
		{
			msglen = 1390;
		}

		//protocol 5 subversion
		if (Cmd_Argv(6)[0])
		{
			version = strtoul (Cmd_Argv(6), NULL, 10);
		}
		else
		{
			//1903 is assumed by older clients that don't transmit.
			version = 1903;
		}
	}
	else
#endif
	{
		msglen = 0;
		version = 0;
	}

	challenge = atoi(Cmd_Argv(3));

	// Verify stateless rotating SipHash-2-4 challenge cookie (60-120s validity window)
	if (!NET_IsLocalHost (adr))
	{
		if (challenge <= 0 || !SV_Sec_VerifyChallenge (adr, (uint32)challenge))
		{
			Com_DPrintf ("    bad challenge %i\n", challenge);
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nBad challenge.\n");
			return;
		}
	}

	//r1: deny if server is locked
	if (sv_locked->intvalue)
	{
		Com_DPrintf ("    server locked\n");
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nServer is locked.\n");
		return;
	}

	Q_strncpy (userinfo, Cmd_Argv(4), sizeof(userinfo)-1);

	//r1: check it is not overflowed, save enough bytes for /ip/111.222.333.444:55555
	if (strlen(userinfo) + 25 >= sizeof(userinfo)-1)
	{
		Com_DPrintf ("    userinfo length exceeded\n");
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nUserinfo string length exceeded.\n");
		return;
	}
	else if (!userinfo[0])
	{
		Com_DPrintf ("    empty userinfo string\n");
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nBad userinfo string.\n");
		return;
	}
	else if (!Info_Validate (userinfo))
	{
		Com_DPrintf ("    invalid userinfo string\n");
		Com_Printf ("WARNING: Info_Validate failed for %s (%s)\n", LOG_SERVER|LOG_WARNING, NET_AdrToString (adr), MakePrintable (userinfo, 0));
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nInvalid userinfo string.\n");
		return;
	}

	if (!SV_UserinfoValidate (userinfo))
	{
		//Com_Printf ("WARNING: SV_UserinfoValidate failed for %s (%s)\n", LOG_SERVER|LOG_WARNING, NET_AdrToString (adr), MakePrintable (userinfo));
		Com_Printf ("EXPLOIT: Client %s supplied an illegal userinfo string: %s\n", LOG_EXPLOIT|LOG_SERVER, NET_AdrToString(adr), MakePrintable (userinfo, 0));
		Blackhole (adr, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "illegal userinfo string");
		return;
	}

	//r1ch: reject userinfo containing 0xFF without auto-blackholing shared NAT IPs
	if (strchr(userinfo, '\xFF'))
	{
		char		*ptr;
		const char	*p;
		ptr = strchr (userinfo, '\xFF');
		ptr -= 8;
		if (ptr < userinfo)
			ptr = userinfo;
		p = MakePrintable (ptr, 0);
		Com_Printf ("EXPLOIT: Client %s supplied userinfo string containing 0xFF: %s\n", LOG_EXPLOIT|LOG_SERVER, NET_AdrToString(adr), p);
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nConnection refused.\n");
		return;
	}

	if (sv_strict_userinfo_check->intvalue)
	{
		if (!Info_CheckBytes (userinfo))
		{
			Com_Printf ("WARNING: Info_CheckBytes failed for %s (%s)\n", LOG_SERVER|LOG_WARNING, NET_AdrToString (adr), MakePrintable (userinfo, 0));
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nUserinfo contains illegal bytes.\n");
			return;
		}
	}

	//r1ch: allow filtering of stupid "fun" names etc.
	if (sv_filter_userinfo->intvalue)
		StripHighBits(userinfo, (int)sv_filter_userinfo->intvalue == 2);

	//r1ch: simple userinfo validation
	/*if (!CheckUserInfoFields(userinfo)) {
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nMalformed userinfo string.\n");
		Com_DPrintf ("illegal userinfo from %s\n", NET_AdrToString (adr));
		return;
	}*/

	/*key[0] = 0;
	while ((match = SV_CheckUserinfoBans (userinfo, key)))
	{
		if (match->message[0])
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\n%s\n", match->message);

		if (match->blockmethod == CVARBAN_LOGONLY)
		{
			Com_Printf ("LOG: %s[%s] matched userinfoban: %s == %s\n", LOG_SERVER, Info_ValueForKey (userinfo, "name"), NET_AdrToString(adr), key, Info_ValueForKey (userinfo, key));
		}
		else
		{
			if (match->blockmethod == CVARBAN_BLACKHOLE)
				Blackhole (adr, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "userinfovarban: %s == %s", key, Info_ValueForKey (userinfo, key));

			Com_DPrintf ("    userinfo ban %s matched\n", key);
			return;
		}
	}*/

	// MH: at least v1.20 is needed for download support
	pass = Info_ValueForKey(userinfo, "ver");
	version = atoi(pass);
	if (version < 120)
	{
		Com_DPrintf ("    old version\n");
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nYou need an updated version of Kingpin to connect to this server. Please install the v1.21 patch or KPX from %s\n", KPX_UPDATE_SITE_URL);
		return;
	}
	if (!strncmp(pass, "121p", 4))
	{
		opt_patched = (uint32)atoi(pass + 4);
		if (opt_patched >= 4)
			opt_xdl = true;
		if (opt_patched >= 10)
			opt_snapfix = true;
		if (opt_patched >= 11)
			opt_varfps = true;
	}

	// Pre-connect map compatibility check (rejects stock 1.21 on >2MB lightmap IBSP; allows MH Patch / SilentDuck / KPX)
	{
		client_t probe;
		const sv_codec_t *probe_codec;
		char reject_msg[256];
		memset (&probe, 0, sizeof(probe));
		probe.protocol = protocol;
		probe.patched = opt_patched;
		probe.has_xdownload = opt_xdl;
		probe.has_kpxopts = opt_kpxopts;
		probe.has_vote_proto = opt_vote;
		probe.has_modstack = opt_modstack;
		probe_codec = SV_Codec_SelectForClient (&probe);
		if (probe_codec->check_map_compat && !probe_codec->check_map_compat (&probe, sv.kpx_active, sv.kpx_reason, sv.name,
			sv.ibsp_lightmap_bytes, sv.ibsp_num_faces, sv.ibsp_num_verts, reject_msg, sizeof(reject_msg)))
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\n%s", reject_msg);
			Com_DPrintf ("    rejected client (%s) by map compatibility check\n", probe_codec->name);
			return;
		}
	}

	pass = Info_ValueForKey (userinfo, "name");

	if (!pass[0] || StringIsWhitespace (pass))
	{
		Com_DPrintf ("    missing name\n");
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nPlease set your name before connecting.\n");
		return;
	}
#if !KINGPIN
	else if (NameColorFilterCheck (pass))
	{
		Com_DPrintf ("    color name filter check failed\n");
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nQuake 3 style colored names are not permitted on this server.\n");
		return;
	}
#endif
	else if (Info_KeyExists (userinfo, "ip"))
	{
		char	*p;
		p = Info_ValueForKey(userinfo, "ip");
		Com_Printf ("EXPLOIT: Client %s[%s] attempted to spoof IP address: %s\n", LOG_EXPLOIT|LOG_SERVER, Info_ValueForKey (userinfo, "name"), NET_AdrToString(adr), p);
		Blackhole (adr, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "attempted to spoof ip '%s'", p);
		return;
	}

	pass = Info_ValueForKey (userinfo, "password");

#if KINGPIN
	if (sv_password->string[0])
#else
	if (sv_password->string[0] && strcmp(sv_password->string, "none"))
#endif
	{
		if (!pass[0])
		{
			Com_DPrintf ("    empty password\n");
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nPassword required.\n");
			return;
		}
		else if (strcmp (pass, sv_password->string))
		{
			Com_DPrintf ("    bad password\n");
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nInvalid password.\n");
			return;
		}
	}

	// force the IP key/value pair so the game can filter based on ip
	Info_SetValueForKey (userinfo, "ip", NET_AdrToString(adr));

	// attractloop servers are ONLY for local clients
	// r1: demo serving anyone?
	/*if (sv.attractloop)
	{
		if (!NET_IsLocalAddress (adr))
		{
			Com_Printf ("Remote connect in attract loop.  Ignored.\n");
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nConnection refused.\n");
			return;
		}
	}*/

	if (sv_reserved_password->string[0] && !strcmp (pass, sv_reserved_password->string))
	{
		reserved = 0;

		//r1: this prevents mod/admin dll from also checking password as some mods incorrectly
		//refuse if password cvar exists and no password is set on the server. by definition a
		//server with reserved slots should be public anyway.
		Info_RemoveKey (userinfo, "password");
	}
	else
	{
		reserved = sv_reserved_slots->intvalue;
	}

	//newcl = &temp;
//	memset (newcl, 0, sizeof(client_t));

	// if there is already a slot for this ip, reuse it
	for (i=0,cl=svs.clients ; i < maxclients->intvalue; i++,cl++)
	{
		if (cl->state == cs_free)
			continue;

		if (NET_CompareAdr (adr, &cl->netchan.remote_address))
		{
			/* RFC 0003 REQ-XLOSS-001: pending KPNP connect retry reuses existing slot */
			if (SV_KPNP_RetryPendingConnect (cl, adr, net_message_buffer, net_message.cursize))
				return;

			//r1: !! fix nasty bug where non-disconnected clients (from dropped disconnect
			//packets) could be overwritten!
			if (cl->state != cs_zombie)
			{
				Com_DPrintf ("    client already found\n");

				//if we legitly get here, spoofed udp isn't possible (passed challenge) and client addr/port combo is exactly
				//the same, so we can assume its really a dropped/crashed client. i hope...

				//Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nPlayer '%s' is already connected from your address.\n", cl->name);
				//SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: ghost client", cl->name);
				Com_Printf ("Dropping %s, ghost reconnect\n", LOG_SERVER|LOG_DROP, cl->name);
#if KINGPIN
				// MH: indicate to the game that the player is reconnecting
				cl->edict->client->ping = -1;
#endif
				SV_DropClient (cl, false);
				//return;
			}

			//r1: not needed
			/*if (!NET_IsLocalAddress (adr) && (svs.realtime - cl->lastconnect) < ((int)sv_reconnect_limit->value * 1000))
			{
				Com_DPrintf ("%s:reconnect rejected : too soon\n", NET_AdrToString (adr));
				return;
			}*/
			Com_DPrintf ("%s:reconnect\n", NET_AdrToString (adr));

			//r1: clean up last client data
			SV_CleanClient (cl);

			newcl = cl;
			goto gotnewcl;
		}
	}

	// Ghost name-match reconnect:
	// Same IP: allow replacing an inactive ghost on a different port (>2s silent, not downloading)
	//          so active NAT roommates sharing a default name are never kicked.
	// Cross-IP: disabled by default (sv_ghost_name_timeout 0); when explicitly enabled,
	//           requires >=25s silence, cs_spawned, and not downloading.
	pass = Info_ValueForKey (userinfo, "name");
	for (i=0,cl=svs.clients ; i < maxclients->intvalue; i++,cl++)
	{
		qboolean same_ip;
		uint32 silent_ms;

		if (cl->state <= cs_zombie)
			continue;

		if (strcmp(pass, cl->name))
			continue;

		if (cl->download)
			continue;

		same_ip = NET_CompareBaseAdr (adr, &cl->netchan.remote_address);
		silent_ms = curtime - cl->netchan.last_received;

		if (same_ip)
		{
			if (silent_ms < 2000)
				continue;
		}
		else
		{
			int cross_timeout = sv_ghost_name_timeout->intvalue;
			if (cross_timeout <= 0 || cl->state != cs_spawned)
				continue;
			if (cross_timeout < 25)
				cross_timeout = 25;
			if (silent_ms <= (uint32)(cross_timeout * 1000))
				continue;
		}

		Com_DPrintf ("    client already found with same name\n");
		Com_Printf ("Dropping %s, ghost reconnect (name match%s)\n", LOG_SERVER|LOG_DROP, cl->name, same_ip ? "" : ", cross-IP");
#if KINGPIN
		// MH: indicate to the game that the player is reconnecting
		cl->edict->client->ping = -1;
#endif
		SV_DropClient (cl, false);

		Com_DPrintf ("%s:reconnect\n", pass);

		SV_CleanClient (cl);

		newcl = cl;
		goto gotnewcl;
	}

	// Enforce per-IP total and unverified pending limits BEFORE allocating or evicting a slot.
	{
		int pending = 0;
		int max_pending = SV_Sec_EffectiveMaxPendingPerIP ();

		previousclients = 0;
		for (i = 0, cl = svs.clients; i < maxclients->intvalue; i++, cl++)
		{
			if (cl->state == cs_free)
				continue;
			if (NET_CompareBaseAdr (adr, &cl->netchan.remote_address))
			{
				if (cl->state == cs_zombie)
					previousclients++;
				else
				{
					previousclients += 2;
					if ((cl->state == cs_connected && !cl->verified) ||
						(cl->state == cs_spawning && !cl->verified && !cl->download))
						pending++;
				}
			}
		}

		if (sv_iplimit->intvalue > 0 && previousclients >= sv_iplimit->intvalue * 2)
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nToo many connections from your host.\n");
			Com_DPrintf ("    too many connections\n");
			return;
		}

		if (max_pending > 0 && pending >= max_pending &&
			!NET_IsLocalHost (adr) && !SV_Sec_IsWhiteholed (adr))
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nToo many pending connections from your host.\n");
			Com_DPrintf ("    too many pending connections (%d/%d)\n", pending, max_pending);
			return;
		}
	}

	// find a client slot
	newcl = NULL;
	for (i=0,cl=svs.clients ; i<(maxclients->intvalue - reserved); i++,cl++)
	{
		if (cl->state == cs_free)
		{
			newcl = cl;
			break;
		}
	}

	// Priority eviction ONLY when server is full:
	// 1) oldest cs_zombie
	// 2) oldest unverified cs_connected (>= 3s)
	// 3) oldest unverified cs_spawning (>= 5s, no download, no versionString)
	// NEVER touches cs_spawned, verified, or downloading clients.
	if (!newcl)
	{
		client_t	*victim = NULL;
		int			best_tier = 99;
		uint32		best_age = 0;
		int			limit = maxclients->intvalue - reserved;

		for (i = 0, cl = svs.clients; i < limit; i++, cl++)
		{
			int		tier = 99;
			uint32	age = 0;

			if (cl->state == cs_zombie)
			{
				tier = 1;
				age = (uint32)(svs.realtime - cl->lastmessage);
			}
			else if (cl->state == cs_connected && !cl->verified && !cl->nodata &&
				!NET_IsLocalHost (&cl->netchan.remote_address) &&
				(curtime - cl->state_time) >= 3000u)
			{
				tier = 2;
				age = curtime - cl->state_time;
			}
			else if (cl->state == cs_spawning && !cl->verified && !cl->download &&
				!cl->versionString && !cl->nodata &&
				!NET_IsLocalHost (&cl->netchan.remote_address) &&
				(curtime - cl->state_time) >= 5000u)
			{
				tier = 3;
				age = curtime - cl->state_time;
			}

			if (tier < best_tier || (tier == best_tier && age > best_age))
			{
				best_tier = tier;
				best_age = age;
				victim = cl;
			}
		}

		if (victim)
		{
			Com_DPrintf ("    evicting tier-%d unverified/zombie slot %d for %s\n",
				best_tier, (int)(victim - svs.clients), NET_AdrToString (adr));
			if (victim->state > cs_zombie)
				SV_DropClient (victim, false);
			SV_CleanClient (victim);
			newcl = victim;
		}
	}

	if (!newcl)
	{
		if (sv_reserved_slots->intvalue && !reserved)
		{
			Com_DPrintf ("    reserved slots full\n");
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nServer and reserved slots are full.\n");
		}
		else
		{
			Com_DPrintf ("    server full\n");
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nServer is full.\n");
		
			//aiee... just look away now and pretend you never saw this code
			if (sv_redirect_address->string[0])
			{
				netchan_t	chan;
				byte		data[1024];
				byte		string[256];
				int			len, datalen;

				data[0] = svc_print;
				data[1] = PRINT_CHAT;

				datalen = 2;

				len = Com_sprintf ((char *)string, sizeof(string), "This server is full, redirecting you to %s\n", sv_redirect_address->string);
				memcpy (data + datalen, string, len + 1);
				datalen += len + 1;

				data[datalen++] = svc_stufftext;

				len = Com_sprintf ((char *)string, sizeof(string), "connect %s\n", sv_redirect_address->string);
				memcpy (data + datalen, string, len + 1);
				datalen += len + 1;

				Netchan_Setup (NS_SERVER, &chan, &net_from, protocol, qport, msglen);
				Netchan_OutOfBandPrint (NS_SERVER, adr, "client_connect");
				Netchan_Transmit (&chan, datalen, data);
			}
		}

		return;
	}

gotnewcl:

	// Re-check sv_iplimit for slot-reuse paths (same-addr / ghost-name reconnect)
	if (sv_iplimit->intvalue > 0)
	{
		previousclients = 0;
		for (i = 0, cl = svs.clients; i < maxclients->intvalue; i++, cl++)
		{
			if (cl->state == cs_free)
				continue;
			if (NET_CompareBaseAdr (adr, &cl->netchan.remote_address))
			{
				if (cl->state == cs_zombie)
					previousclients++;
				else
					previousclients += 2;
			}
		}

		if (previousclients >= sv_iplimit->intvalue * 2)
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nToo many connections from your host.\n");
			Com_DPrintf ("    too many connections\n");
			return;
		}
	}

	// build a new connection
	// accept the new client
	// this is the only place a client_t is ever initialized
	
	sv_client = newcl;

	if (newcl->messageListData || newcl->versionString || newcl->downloadFileName || newcl->download || newcl->lastlines || newcl->entity_state)
	{
		Com_Printf ("WARNING: Client %d never got cleaned up, possible memory leak.\n", LOG_SERVER|LOG_WARNING, (int)(newcl - svs.clients));
		SV_CleanClient (newcl);
	}

	memset (newcl, 0, sizeof(*newcl));
	newcl->kpnp_slot = -1;

	edictnum = (int)(newcl-svs.clients)+1;
	ent = EDICT_NUM(edictnum);
	newcl->edict = ent;
	newcl->challenge = challenge; // save challenge for checksumming

	newcl->patched = opt_patched;
	newcl->has_xdownload = opt_xdl;
	newcl->has_snapfix = opt_snapfix;
	newcl->has_varfps = opt_varfps;
	newcl->compress = opt_compress;
	newcl->has_modstack = opt_modstack;
	newcl->has_vote_proto = opt_vote;
	newcl->has_vote_mapcat = opt_vmapcat;
	newcl->has_kpxopts = opt_kpxopts;
	newcl->kpx_capable = opt_kpx_capable;
	newcl->kpxnet_offered = opt_kpxnet & SV_KpxNetEnabledMask ();
	newcl->kpxnet_active = 0;
	newcl->kpxnet_dict_id = 0;
	newcl->has_cmd_seq = false;
	newcl->promote_backoff_s = 10;
	newcl->vote_map_cursor = -1;
	newcl->protocol = protocol;
	newcl->codec = SV_Codec_SelectForClient (newcl);

	{
		// MH: log userinfo (maybe useful for debugging or stats)
		Com_Printf ("ConnectInfo: %s\n", LOG_SERVER|LOG_CONNECT, userinfo);

		// MH: handle name clashes
		SV_NameClash(newcl, userinfo);

		// MH: lookup country in GeoIP database
		Info_RemoveKey(userinfo, "country");
		if (mmdb.filename)
		{
			static const char *dbpath[] = { "country", "names", "en", NULL };
			int mmdb_error;
			MMDB_entry_data_s entry_data;
			struct sockaddr sa = { AF_INET, {0, 0, adr->ip[0], adr->ip[1], adr->ip[2], adr->ip[3]} };
			MMDB_lookup_result_s result = MMDB_lookup_sockaddr(&mmdb, &sa, &mmdb_error);
			if (result.found_entry && !MMDB_aget_value(&result.entry, &entry_data, dbpath) && entry_data.type == MMDB_DATA_TYPE_UTF8_STRING)
			{
				char country[32];
				if (entry_data.data_size > sizeof(country) - 1)
					entry_data.data_size = sizeof(country) - 1;
				memcpy(country, entry_data.utf8_string, entry_data.data_size);
				country[entry_data.data_size] = 0;
				Info_SetValueForKey(userinfo, "country", country);
			}
		}

		//if (!ge->edicts[0].client)
		//	Com_Error (ERR_DROP, "Missed a call to InitGame");
		// get the game a chance to reject this connection or modify the userinfo
		allowed = ge->ClientConnect (ent, userinfo);

		if (userinfo[MAX_INFO_STRING-1])
		{
			//probably already crashed by now but worth a try
			Com_Error (ERR_FATAL, "Game DLL overflowed userinfo string after ClientConnect");
		}

		if (!allowed)
		{
			if (Info_ValueForKey (userinfo, "rejmsg")[0]) 
				Netchan_OutOfBandPrint (NS_SERVER, adr, "print\n%s\nConnection refused.\n",  
					Info_ValueForKey (userinfo, "rejmsg"));
			else
				Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nConnection refused.\n" );
			Com_DPrintf ("    game rejected the connection.\n");
			return;
		}

		//did the game ruin our userinfo string?
		if (!userinfo[0])
		{
			Com_Printf ("GAME ERROR: Userinfo string corrupted after ClientConnect\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG); 
			if (sv_gamedebug->intvalue > 1)
				Sys_DebugBreak ();
		}

		// Defer sv_show_connections broadcast until handshake verification completes
		// so half-open fillserver zombies cannot spam "<FakeBot> connected" in chat.
		if (sv_show_connections->intvalue)
		{
			const char *country = mmdb.filename ? Info_ValueForKey(userinfo, "country") : "";
			newcl->show_connect_pending = true;
			Q_strncpy (newcl->connect_country, country, sizeof(newcl->connect_country) - 1);
			newcl->connect_country[sizeof(newcl->connect_country) - 1] = 0;
		}
	}

	newcl->protocol_version = version;

	/* Phase D KPNP v1 coexistence handshake — strictly AFTER SV_Sec_VerifyChallenge,
	 * IP/userinfo bans, sv_iplimit, slot allocation, and ge->ClientConnect! */
	if (sv_kpnp && sv_kpnp->intvalue)
	{
		sv_kpnp_connect_res_t kres = SV_KPNP_TryAcceptConnect (newcl, adr,
			net_message_buffer, net_message.cursize, edictnum);
		if (kres == SV_KPNP_CONNECT_ACCEPTED)
		{
			strcpy (newcl->userinfo, userinfo);
			SV_UpdateUserinfo (newcl, true);
			SV_InvalidateStatusCache ();
			if (!SV_IsBotClientName (newcl->name))
				svs.last_human_disconnect_time = 0;
			SV_ExitIdle ();
			return;
		}
		if (kres == SV_KPNP_CONNECT_REJECTED)
		{
			if ((svs.game_features & GMF_WANT_ALL_DISCONNECTS) && ge && ge->ClientDisconnect && newcl->edict)
				ge->ClientDisconnect (newcl->edict);
			newcl->state = cs_free;
			newcl->kpnp_slot = -1;
			return;
		}
	}

	//moved netchan to here so userinfo changes can see remote address
	Netchan_Setup (NS_SERVER, &newcl->netchan, adr, protocol, qport, msglen);
	newcl->netchan.s2c_tick_ms = 100;
	if (protocol == PROTOCOL_KPX)
	{
		if (!Netchan_EnableKPX (&newcl->netchan, (int)sv.kpx_caps.max_msglen))
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nServer out of memory.\n");
			return;
		}
	}

	// parse some info from the info strings
	strcpy (newcl->userinfo, userinfo);

	//r1: this fills in the fields of userinfo.
	SV_UpdateUserinfo (newcl, true);

	//r1: netchan init was here

	// send the connect packet to the client
#if !KINGPIN
	// r1: note we could ideally send this twice but it prints unsightly message on original client.
	if (sv_downloadserver->string[0])
		Netchan_OutOfBandPrint (NS_SERVER, adr, "client_connect dlserver=%s", sv_downloadserver->string);
	else
#endif
		Netchan_OutOfBandPrint (NS_SERVER, adr, "client_connect");

	if (sv_connectmessage->modified)
	{
		ExpandNewLines (sv_connectmessage->string);
		if (strlen(sv_connectmessage->string) >= MAX_USABLEMSG-16)
		{
			Com_Printf ("WARNING: sv_connectmessage string is too long!\n", LOG_SERVER|LOG_WARNING);
			Cvar_Set ("sv_connectmessage", "");
		}
		sv_connectmessage->modified = false;
	}

	if (sv_connectmessage->string[0])
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\n%s\n", sv_connectmessage->string);

	newcl->protocol = protocol;
	newcl->state = cs_connected;
	newcl->tracked_state = cs_connected;
	newcl->tracked_spawncount = svs.spawncount;
	newcl->state_time = curtime;
	newcl->client_connect_resent = false;

	// Defer messageListData, entities/lastlines, and entity_state heap allocations until SV_New_f
	// so half-open cs_connected zombie slots allocate 0 heap bytes.
	newcl->messageListData = newcl->msgListEnd = newcl->msgListStart = NULL;
	newcl->entities = newcl->lastlines = NULL;
	newcl->entity_state = NULL;

	if (NET_IsLocalHost (adr))
	{
		newcl->nonce_verified = true;
		SV_NotifyClientVerified (newcl);
	}

	//r1ch: give them 5 secs to respond to the client_connect (wall-clock deadline also enforced in SV_CheckTimeouts)
	newcl->lastmessage = svs.realtime - ((timeout->intvalue - 5) * 1000);

	// MH: set default packetdup
	newcl->netchan.packetdup = sv_packetdup->intvalue;
	if (newcl->netchan.packetdup > sv_max_packetdup->intvalue)
		newcl->netchan.packetdup = sv_max_packetdup->intvalue;

	SV_InvalidateStatusCache ();

	// MH: disable idle mode (challenge-verified connect wakes server in <0.1 ms)
	if (!SV_IsBotClientName (newcl->name))
		svs.last_human_disconnect_time = 0;
	SV_ExitIdle ();

#ifdef _WIN32
	// MH: handle auto priority
	if (!strcmp(win_priority->string, "auto") && !win_priority->intvalue)
		win_priority->changed(win_priority, "auto", win_priority->string);
#endif
}

static int Rcon_Validate (void)
{
	if (rcon_password->string[0] && SV_ConstTimeStrEqual (Cmd_Argv(1), rcon_password->string))
		return 1;
	else if (lrcon_password->string[0] && SV_ConstTimeStrEqual (Cmd_Argv(1), lrcon_password->string))
		return 2;

	return 0;
}

uint32 CalcMask (int32 bits)
{
	return bits ? 0xFFFFFFFF << (32 - bits) : 0; // MH: can't shift 32 bits
}

void Blackhole (netadr_t *from, qboolean isAutomatic, int mask, int method, const char *fmt, ...)
{
	blackhole_t	*entry;
	qboolean	skipped_nat = false;
	qboolean	updated_existing = false;
	char		reason[128];
	va_list		argptr;

	if (isAutomatic && !sv_blackholes->intvalue)
		return;

	va_start (argptr, fmt);
	vsnprintf (reason, sizeof(reason) - 1, fmt, argptr);
	va_end (argptr);
	reason[sizeof(reason) - 1] = 0;

	entry = SV_Sec_BlackholeAdd (&blackholes, from, isAutomatic, mask, method, reason, &skipped_nat, &updated_existing);

	if (skipped_nat)
	{
		Com_Printf ("Skipped auto-blackhole for %s (another spawned player shares this IP).\n",
			LOG_SERVER|LOG_WARNING, NET_AdrToString (from));
		return;
	}

	if (entry && !updated_existing && sv.state)
		Com_Printf (method == BLACKHOLE_SILENT && entry->reason[0] ? "%s added to blackholes for %s.\n" : "%s added to blackholes.\n", // MH: reason is now optional
			LOG_SERVER|LOG_EXPLOIT, IPMaskToString (entry->ip, entry->mask), entry->reason);
}

static const char *FindPlayer (netadr_t *from)
{
	int			i;
	client_t	*cl;

	// MH: fix for killserver via rcon
	if (!svs.initialized)
		return "";

	for (i=0, cl=svs.clients ; i<maxclients->intvalue ; i++,cl++)
	{
		//FIXME: do we want packets from zombies still?
		if (cl->state == cs_free)
			continue;

		if (!NET_CompareAdr (from, &cl->netchan.remote_address)) // MH: include port in check, for multiple clients with same IP
			continue;

		return cl->name;
	}

	return "";
}

/*
===============
SVC_RemoteCommand

A client issued an rcon command.
Shift down the remaining args
Redirect all printfs
===============
*/
static void SVC_RemoteCommand (void)
{
	int		auth, j, k;
	char	remaining[2048];

	if (!SV_Sec_RconIsWhitelisted (&net_from))
	{
		Com_DPrintf ("SVC_RemoteCommand: Ignored non-whitelisted rcon from %s\n", NET_AdrToString (&net_from));
		return;
	}

	// Validate auth BEFORE failure throttling so bad-RCON floods can never lock out a real admin.
	auth = Rcon_Validate ();

	if (!auth)
	{
		qboolean just_blocked = false;
		sv_rcon_fail_action_t action = SV_Sec_RconNoteFailure (&net_from, &just_blocked);

		if (action == SV_RCON_FAIL_BLOCKED)
		{
			if (just_blocked)
				Com_Printf ("Rcon temporarily blocked for %s (too many bad attempts)\n", LOG_SERVER|LOG_WARNING, NET_AdrToString (&net_from));
			return;
		}

		if (action == SV_RCON_FAIL_QUIET)
		{
			// Suppress reply packet after 2nd failure (zero reflection amplification)
			Com_Printf ("Bad rcon from %s[%s]\n", LOG_SERVER|LOG_ERROR, NET_AdrToString (&net_from), FindPlayer(&net_from));
			return;
		}
	}
	else
	{
		SV_Sec_RconNoteSuccess (&net_from);
	}

	// MH: if they're a connected client then send the reply via their reliable channel
	for (j = 0; j < maxclients->intvalue; j++)
		if (svs.clients[j].state == cs_spawned && NET_CompareAdr(&net_from, &svs.clients[j].netchan.remote_address))
			break;
	Com_BeginRedirect(j < maxclients->intvalue ? RD_CLIENTNUM | j : RD_PACKET, sv_outputbuf, sv_rcon_buffsize->intvalue, SV_FlushRedirect);

	if (!auth)
	{
		Com_Printf ("Bad rcon_password.\n", LOG_GENERAL);
		Com_EndRedirect (true);
		// MH: don't log password or command
		Com_Printf ("Bad rcon from %s[%s]\n", LOG_SERVER|LOG_ERROR, NET_AdrToString (&net_from), FindPlayer(&net_from));
	}
	else
	{
		qboolean	allowed;
		qboolean	truncated = false;

		remaining[0] = 0;

		//hack to allow clients to send rcon set commands properly
		if (!Q_stricmp (Cmd_Argv(2), "set"))
		{
			char		setvar[2048];
			qboolean	serverinfo = false;
			int			params;
			int			pos = 0;

			setvar[0] = 0;
			params = Cmd_Argc();

			if (params > 4 && !Q_stricmp (Cmd_Argv(params-1), "s"))
			{
				serverinfo = true;
				params--;
			}

			for (k = 4; k < params; k++)
			{
				pos += Com_sprintf (setvar + pos, sizeof(setvar) - pos, "%s%s", Cmd_Argv(k), (k + 1 != params) ? " " : "");
				if (pos >= (int)sizeof(setvar) - 1)
				{
					truncated = true;
					break;
				}
			}

			if (!truncated)
			{
				if (Com_sprintf (remaining, sizeof(remaining), "set %s \"%s\"%s", Cmd_Argv(3), setvar, serverinfo ? " s" : "") >= (int)sizeof(remaining) - 1)
					truncated = true;
			}
		}
		else
		{
			// MH: preserve quotes in command (separate loop index k from auth!)
			int p = 0;
			for (k = 2; k < Cmd_Argc(); k++)
			{
				if (strchr(Cmd_Argv(k), ' '))
					p += Com_sprintf(remaining + p, sizeof(remaining) - p, "\"%s\" ", Cmd_Argv(k));
				else
					p += Com_sprintf(remaining + p, sizeof(remaining) - p, "%s ", Cmd_Argv(k));
				if (p >= (int)sizeof(remaining) - 1)
				{
					truncated = true;
					break;
				}
			}
			// strip trailing space for clean boundary matching
			if (p > 0 && remaining[p - 1] == ' ')
				remaining[p - 1] = 0;
		}

		if (truncated || strlen(remaining) >= sizeof(remaining) - 1)
		{
			Com_Printf ("Rcon string length exceeded, discarded.\n", LOG_SERVER|LOG_WARNING);
			remaining[0] = 0;
		}

		allowed = (auth == 1) ? true : false;

		//r1: limited rcon support
		if (auth == 2)
		{
			linkednamelist_t	*lrcon;
			size_t				clen;

			if (!remaining[0])
			{
				allowed = false;
			}
			else if (strchr (remaining, ';') || strchr (remaining, '\n') || strchr (remaining, '\r'))
			{
				Com_Printf ("You may not use multiple commands in a single rcon command.\n", LOG_SERVER);
			}
			else if (strchr (remaining, '$'))
			{
				Com_Printf ("Variable expansion is not allowed via lrcon.\n", LOG_SERVER);
			}
			else
			{
				for (lrcon = lrconcmds.next; lrcon; lrcon = lrcon->next)
				{
					clen = strlen (lrcon->name);

					if (clen > 0 && !Q_strncasecmp (remaining, lrcon->name, clen) &&
						(remaining[clen] == '\0' || remaining[clen] == ' ' || remaining[clen] == '\t'))
					{
						allowed = true;
						break;
					}
				}

				if (!allowed)
					Com_Printf ("Rcon command '%s' is not allowed.\n", LOG_SERVER, remaining);
			}
		}

		if (allowed)
		{
			SV_ExitIdle ();
			Cmd_ExecuteString (remaining);
			Com_EndRedirect (true);
			Com_Printf ("Rcon from %s[%s]: %s\n", LOG_SERVER, NET_AdrToString (&net_from), FindPlayer(&net_from), remaining);
		}
		else
		{
			Com_EndRedirect (true);
			Com_Printf ("Bad limited rcon from %s[%s]: %s\n", LOG_SERVER, NET_AdrToString (&net_from), FindPlayer(&net_from), remaining);
		}
	}

	//check for remote kill
	if (!svs.initialized)
		Com_Error (ERR_HARD, "server killed via rcon");
}

/*
=================
SV_ConnectionlessPacket

A connectionless packet has four leading 0xff
characters to distinguish it from a game channel.
Clients that are in the game can still send
connectionless packets.
=================
*/
// MH: separated from SV_ConnectionlessPacket so that it can be used on Gamespy packets too
static qboolean CheckBlackholes (qboolean reply)
{
	blackhole_t *blackhole = SV_Sec_BlackholeMatch (&blackholes, &net_from);

	if (!blackhole)
		return false;

	//do rate limiting in case there is some long-ish reason (MH: don't send any in reply to GS packets)
	if (blackhole->method == BLACKHOLE_MESSAGE && reply)
	{
		RateSample (&blackhole->ratelimit);
		if (!RateLimited (&blackhole->ratelimit, 2))
			Netchan_OutOfBandPrint (NS_SERVER, &net_from, "print\n%s\n", blackhole->reason);
	}

	return true;
}

static qboolean SV_OOBMatchesCmd (const char *raw, int rawlen, const char *cmd, int cmdlen)
{
	if (rawlen < cmdlen || memcmp (raw, cmd, (size_t)cmdlen) != 0)
		return false;
	if (rawlen == cmdlen)
		return true;
	return (raw[cmdlen] == ' ' || raw[cmdlen] == '\n' || raw[cmdlen] == '\r' || raw[cmdlen] == '\t' || raw[cmdlen] == '\0') ? true : false;
}

static void SV_ConnectionlessPacket (int *connects_this_frame)
{
	char		*s;
	char		*c;
	const char	*raw;
	int			rawlen;
	qboolean	is_exempt;
	qboolean	has_spawned;
	qboolean	oob_checked = false;

	if (CheckBlackholes(true))
		return;

	//r1: should never happen, don't even bother trying to parse it
	if (net_message.cursize > 544 || net_message.cursize < 5)
	{
		Com_DPrintf ("dropped %d byte connectionless packet from %s\n", net_message.cursize, NET_AdrToString (&net_from));
		return;
	}

	//r1: make sure we never talk to ourselves
	if (NET_IsLocalAddress (&net_from) && !NET_IsLocalHost(&net_from) && ShortSwap(net_from.port) == server_port)
	{
		Com_DPrintf ("dropped %d byte connectionless packet from self! (spoofing attack?)\n", net_message.cursize);
		return;
	}

	// Fast O(1) pre-tokenize drop for rate-limited OOB packets so SV_ReadPackets drains
	// the socket completely without CPU spikes or kernel bufferbloat for real players.
	raw = (const char *)(net_message_buffer + 4);
	rawlen = net_message.cursize - 4;
	is_exempt = (NET_IsLocalHost (&net_from) || FromMaster () >= 0 || SV_Sec_IsWhiteholed (&net_from));
	has_spawned = is_exempt ? false : SV_Sec_HasSpawnedOnIP (&net_from, NULL);

	if (SV_OOBMatchesCmd (raw, rawlen, "getchallenge", 12))
	{
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_CHALLENGE, 32, is_exempt, has_spawned))
			return;
		oob_checked = true;
	}
	else if (SV_OOBMatchesCmd (raw, rawlen, "status", 6))
	{
		if (sv_hidestatus->intvalue)
			return;
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_STATUS, 1200, is_exempt, has_spawned))
			return;
		oob_checked = true;
	}
	else if (SV_OOBMatchesCmd (raw, rawlen, "info", 4))
	{
		if (sv_hidestatus->intvalue)
			return;
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_INFO, 96, is_exempt, has_spawned))
			return;
		oob_checked = true;
	}
	else if (SV_OOBMatchesCmd (raw, rawlen, "ping", 4))
	{
		if (!SV_Sec_AllowOOB (&net_from, SV_OOB_INFO, 16, is_exempt, has_spawned))
			return;
		oob_checked = true;
	}
	else if (SV_OOBMatchesCmd (raw, rawlen, "connect", 7))
	{
		if (!is_exempt && sv_max_connects_per_frame->intvalue > 0 && *connects_this_frame >= sv_max_connects_per_frame->intvalue)
			return;
		(*connects_this_frame)++;
	}

	MSG_BeginReading (&net_message);
	MSG_ReadLong (&net_message);		// skip the -1 marker

	s = MSG_ReadStringLine (&net_message);

	if (sv_format_string_hack->intvalue == 2)
	{
		char	*p = s;
		while ((p = strchr (p, '%')))
			p[0] = ' ';
	}

	Cmd_TokenizeString (s, false);

	c = Cmd_Argv(0);
	Com_DPrintf ("Packet %s : %s\n", NET_AdrToString(&net_from), c);

	if (!strcmp(c, "ping"))
		SVC_Ping (oob_checked);
	else if (!strcmp(c,"status"))
		SVC_Status (oob_checked);
	else if (!strcmp(c,"info"))
		SVC_Info (oob_checked);
	else if (!strcmp(c,"getchallenge"))
		SVC_GetChallenge (oob_checked);
	else if (!strcmp(c,"connect"))
		SVC_DirectConnect ();
	else if (!strcmp(c, "rcon"))
		SVC_RemoteCommand ();
	else if (!strcmp(c, "ack"))
		SVC_Ack ();
	else
		Com_DPrintf ("bad connectionless packet from %s:\n%s\n"
		, NET_AdrToString (&net_from), s);
}


//============================================================================

/*
===================
SV_CalcPings

Updates the cl->ping variables
===================
*/
static void SV_CalcPings(void)
{
	int			i;
	client_t	*cl;

	for (i = 0; i < maxclients->intvalue; i++)
	{
		cl = &svs.clients[i];
		if (cl->state != cs_spawned)
			continue;

		// MH: just copy the already calculated ping
		cl->edict->client->ping = cl->ping;
	}
}

/*
===================
SV_GiveMsec

Every few frames, gives all clients an allotment of milliseconds
for their command moves.  If they exceed it, assume cheating.
===================
*/
static void SV_GiveMsec (void)
{
	int			i;
	client_t	*cl;

	// MH: time is now given with every packet in SV_ExecuteClientMessage, just finetuning for clock speed differences here

	if (sv.framenum % (sv_fps->intvalue / 10))
		return;

	for (i=0 ; i<maxclients->intvalue ; i++)
	{
		cl = &svs.clients[i];

		if (cl->commandMsec < 0)
			cl->commandMsec++;
		else if (cl->commandMsec > 0)
			cl->commandMsec--;
	}
}


#if KINGPIN
// MH: Gamespy "secure" coding, taken from GSMSALG 0.3.3 by Luigi Auriemma
byte gsvalfunc(int reg)
{
	if (reg < 26) return(reg + 'A');
	if (reg < 52) return(reg + 'G');
	if (reg < 62) return(reg - 4);
	if (reg == 62) return('+');
	if (reg == 63) return('/');
	return(0);
}

byte *gsseckey(byte *dst, byte *src, byte *key)
{
	int    i, size, keysz;
	byte   enctmp[256], tmp[66], x, y, z, a, b, *p;

	size = strlen(src);
	if ((size < 1) || (size > 65)) {
		dst[0] = 0;
		return(dst);
	}
	keysz = strlen(key);

	for (i = 0; i < 256; i++) {
		enctmp[i] = i;
	}

	a = 0;
	for (i = 0; i < 256; i++) {
		a += enctmp[i] + key[i % keysz];
		x = enctmp[a];
		enctmp[a] = enctmp[i];
		enctmp[i] = x;
	}

	a = 0;
	b = 0;
	for (i = 0; src[i]; i++) {
		a += src[i] + 1;
		x = enctmp[a];
		b += x;
		y = enctmp[b];
		enctmp[b] = x;
		enctmp[a] = y;
		tmp[i] = src[i] ^ enctmp[(x + y) & 0xff];
	}
	for (size = i; size % 3; size++) {
		tmp[size] = 0;
	}

	p = dst;
	for (i = 0; i < size; i += 3) {
		x = tmp[i];
		y = tmp[i + 1];
		z = tmp[i + 2];
		*p++ = gsvalfunc(x >> 2);
		*p++ = gsvalfunc(((x & 3) << 4) | (y >> 4));
		*p++ = gsvalfunc(((y & 15) << 2) | (z >> 6));
		*p++ = gsvalfunc(z & 63);
	}
	*p = 0;

	return(dst);
}

// MH: process a Gamespy packet
static void SV_GamespyPacket(void)
{
	// Cap single Gamespy reply <= 4096B to bound amplification while keeping full player/rules info
	static int	qid;
	char		*s, buf[4096];
	int			i, count, len, master;
	qboolean	status, is_exempt, has_spawned;
	sv_oob_type_t oob_type;
	int			est_bytes;

	if (sv_hidestatus->intvalue)
		return;

	if (CheckBlackholes(false))
		return;

	if (net_message.cursize > 40)
	{
		Com_DPrintf("Dropped %d byte GS packet from %s\n", net_message.cursize, NET_AdrToString(&net_from));
		return;
	}

	MSG_BeginReading(&net_message);
	s = MSG_ReadStringLine(&net_message);

	Com_DPrintf("GS Packet %s : %s\n", NET_AdrToString(&net_from), s);

	if (s[0] != '\\')
		return;

	master = FromMaster();
	status = !!strstr(s, "\\status\\");
	is_exempt = (master >= 0 || NET_IsLocalHost (&net_from) || SV_Sec_IsWhiteholed (&net_from));
	has_spawned = is_exempt ? false : SV_Sec_HasSpawnedOnIP (&net_from, NULL);

	if (status || strstr(s, "\\rules\\") || strstr(s, "\\players\\"))
	{
		oob_type = SV_OOB_STATUS;
		est_bytes = 1400;
	}
	else
	{
		oob_type = SV_OOB_INFO;
		est_bytes = 320;
	}

	if (!SV_Sec_AllowOOB (&net_from, oob_type, est_bytes, is_exempt, has_spawned))
	{
		Com_DPrintf("Dropped GS request from %s\n", NET_AdrToString(&net_from));
		return;
	}

	len = 0;

	if (status || strstr(s, "\\basic\\"))
		len += Com_sprintf(buf + len, sizeof(buf) - len, "\\gamename\\kingpin\\gamever\\kpded " VERSION "\\location\\%s", Cvar_Get("location", "0", 0)->string);

	if (status || strstr(s, "\\info\\"))
	{
		int bots = SV_CountInDllBots ();
		for (count = i = 0; i < maxclients->intvalue; i++)
		{
			if (svs.clients[i].state >= cs_spawning)
			{
				if (SV_IsBotClientName (svs.clients[i].name))
					bots++;
				else
					count++;
			}
		}

		len += Com_sprintf(buf + len, sizeof(buf) - len, "\\hostname\\%s\\hostport\\%d\\mapname\\%s\\gametype\\%s\\numplayers\\%d\\numhumans\\%d\\numbots\\%d\\maxplayers\\%d\\gamemode\\openplaying",
			HostnameString(), server_port, sv.name, Cvar_VariableString("gamename"), count, count, bots, maxclients->intvalue - sv_reserved_slots->intvalue);
	}

	if (status || strstr(s, "\\rules\\"))
	{
		char *rules = StatusString();

		// exclude conflicting and duplicate info
		Info_RemoveKey(rules, "gamename");
		Info_RemoveKey(rules, "hostname");
		Info_RemoveKey(rules, "mapname");

		len += Com_sprintf(buf + len, sizeof(buf) - len, "%s", rules);
	}

	if (!sv_hideplayers->intvalue && (status || strstr(s, "\\players\\")))
	{
		for (count = i = 0; i < maxclients->intvalue; i++)
			if (svs.clients[i].state >= cs_spawning)
			{
				len += Com_sprintf(buf + len, sizeof(buf) - len, "\\player_%d\\%s\\frags_%d\\%d\\ping_%d\\%d\\deaths_%d\\%d",
					count, svs.clients[i].name, count, svs.clients[i].edict->client->ps.stats[STAT_FRAGS], count, svs.clients[i].ping, count, svs.clients[i].edict->client->ps.stats[STAT_DEPOSITED]);
				if (svs.game_features & GMF_CLIENTTEAM)
					len += Com_sprintf(buf + len, sizeof(buf) - len, "\\team_%d\\%d", count, svs.clients[i].edict->client->team);
				count++;
				if (len > sizeof(buf) - 140)
					break;
			}
	}

	s = strstr(s, "\\secure\\");
	if (s)
	{
		char auth[89];
		char *e = strchr(s + 8, '\\');
		if (e)
			*e = 0;
		gsseckey(auth, s + 8, "QFWxY2"); // "QFWxY2" = Kingpin's key
		len += Com_sprintf(buf + len, sizeof(buf) - len, "\\validate\\%s", auth);
	}

	if (len)
	{
		len += Com_sprintf(buf + len, sizeof(buf) - len, "\\final\\\\queryid\\%u.1", ++qid);
		NET_SendPacket(NS_SERVER_GS, len, buf, &net_from);

		if (master >= 0 && !master_gs[master])
		{
			// mark the master server as Gamespy
			master_gs[master] = true;
			if (public_server->intvalue == 1)
				Com_DPrintf("Master %s is Gamespy compatible, not sending Quake2 heartbeats\n", NET_AdrToString(&master_adr[master]));
		}
	}
}
#endif

/*
=================
SV_ReadPackets
=================
*/
static void SV_ReadPackets (void)
{
	int			i, j;
	int			connects_this_frame = 0;
	client_t	*cl;
	uint16		qport;

	// Always drain the UDP socket completely so floods never cause bufferbloat for real players.
	for (;;)
	{
		net_message.data = net_message_buffer;
		net_message.buffsize = sizeof(net_message_buffer);
		net_message.maxsize = sizeof(net_message_buffer);
		j = NET_GetPacket (NS_SERVER, &net_from, &net_message);

		if (!j)
			break;

		if (j == -2)
			continue;

		if (j == -1)
		{
			// check for packets from connected clients
			for (i=0, cl=svs.clients ; i<maxclients->intvalue ; i++,cl++)
			{
				if (cl->state == cs_free)
					continue;

				// r1: workaround for broken linux kernel
				if (net_from.port == 0)
				{
					if (!NET_CompareBaseAdr (&net_from, &cl->netchan.remote_address))
						continue;
				}
				else
				{
					if (!NET_CompareAdr (&net_from, &cl->netchan.remote_address))
						continue;
				}

				// r1: only drop if we haven't seen a packet for a bit to prevent spoofed ICMPs from kicking people
				if (cl->state == cs_spawned)
				{
					if (cl->lastmessage > svs.realtime - 1500)
						continue;
				}
				else if (cl->state > cs_zombie)
				{
					// r1: longer delay if they are still loading
					if (cl->lastmessage > svs.realtime - 10000)
						continue;
				}

				if (cl->state > cs_zombie)
					SV_KickClient (cl, "connection reset by peer", NULL);

				SV_CleanClient (cl);
				cl->state = cs_free;	// don't bother with zombie state
				break;
			}
			continue;
		}

		// check for connectionless packet (0xffffffff) first
		if (net_message.cursize >= 4 && *(int *)net_message_buffer == -1)
		{
			SV_ConnectionlessPacket (&connects_this_frame);
			continue;
		}

		// Phase D same-UDP-port KPNP v1 demux (strict 1-branch no-op when 0 KPNP peers)
		if (SV_KPNP_HasLivePeers ())
		{
			sv_kpnp_demux_t dres = SV_KPNP_RouteDatagram (&net_from, net_message_buffer, net_message.cursize);
			if (dres == SV_KPNP_DEMUX_CONSUMED || dres == SV_KPNP_DEMUX_DISCARDED)
				continue;
		}

		// read the qport out of the message so we can fix up
		// stupid address translating routers
		//MSG_BeginReading (&net_message);
		//MSG_ReadLong (&net_message);		// sequence number
		//MSG_ReadLong (&net_message);		// sequence number
		
		//MSG_ReadShort (&net_message);

		// MH: make sure it's big enough before reading header/qport
#if KINGPIN
		if (net_message.cursize < 10)
			continue;
#else
		if (net_message.cursize < 8)
			continue;
#endif

		qport = (net_message.cursize >= 10) ? *(uint16 *)(net_message_buffer + 8) : (net_message.cursize >= 9 ? net_message_buffer[8] : 0);

		// check for packets from connected clients
		for (i=0, cl=svs.clients ; i<maxclients->intvalue ; i++,cl++)
		{
			//FIXME: do we want packets from zombies still?
			if (cl->state == cs_free)
				continue;

			if (!NET_CompareBaseAdr (&net_from, &cl->netchan.remote_address))
				continue;

			//qport shit
#if KINGPIN
			if (true)
#else
			if (cl->protocol == PROTOCOL_ORIGINAL)
#endif
			{
				//compare short from original q2
				if (cl->netchan.qport != qport)
					continue;
			}
			else
			{
				//compare byte in newer r1q2, older r1q2 clients get qport zeroed on svc_directconnect
				if (cl->netchan.qport)
				{
					if (cl->netchan.qport != (qport & 0xFF))
						continue;
				}
				else if (cl->netchan.remote_address.port != net_from.port)
					continue;
			}

			if (cl->netchan.remote_address.port != net_from.port)
			{
				qboolean	fixedup;
				client_t	*test;

				fixedup = false;

				//verify user isn't misusing qport
				for (test = svs.clients; test < svs.clients + maxclients->intvalue; test++)
				{
					if (test->state <= cs_zombie)
						continue;

					if (test != cl && NET_CompareAdr (&test->netchan.remote_address, &net_from))
					{
						fixedup = true;
						Com_Printf ("SV_ReadPackets: bad qport for client %d (%s[%s]), matched %s (%s)\n", LOG_SERVER|LOG_NOTICE, i, test->name, NET_AdrToString (&test->netchan.remote_address), NET_AdrToString (&cl->netchan.remote_address), cl->name);
						SV_ClientPrintf (test, PRINT_HIGH, "Warning, server found another client (%s) from your IP, please check your qport is set properly.\n", NET_AdrToString (&cl->netchan.remote_address));
						cl = test;
						break;
					}
				}

				if (!fixedup)
				{
					if (cl->state == cs_zombie)
					{
						Com_Printf ("SV_ReadPackets: Got a translated port for client %d (zombie) [%d->%d], freeing client (broken NAT router reconnect?)\n", LOG_SERVER|LOG_NOTICE, i, (uint16)(ShortSwap(cl->netchan.remote_address.port)), (uint16)(ShortSwap(net_from.port)));
						SV_CleanClient (cl);
						cl->state = cs_free;
						continue;
					}
					else
					{
						Com_Printf ("SV_ReadPackets: fixing up a translated port for client %d (%s) [%d->%d]\n", LOG_SERVER|LOG_NOTICE, i, cl->name, (uint16)(ShortSwap(cl->netchan.remote_address.port)), (uint16)(ShortSwap(net_from.port)));
						cl->netchan.remote_address.port = net_from.port;
					}
				}
			}

			//they overflowed, but maybe not disconnected yet. ignore
			//any further commands.
			if (cl->notes & NOTE_OVERFLOWED)
				continue;

			// Reject massive sequence jumps (> 100000) safely before Netchan_Process
			// to prevent signed overflow / COM_BlockSequenceCheckByte wrap.
			if (cl->state != cs_zombie)
			{
				uint32 raw_seq = (uint32)LittleLong(*(int32 *)net_message_buffer) & 0x7FFFFFFFu;
				uint32 cur_seq = (uint32)cl->netchan.incoming_sequence;
				if (raw_seq > cur_seq && (raw_seq - cur_seq) > 100000u)
				{
					Com_DPrintf ("SV_ReadPackets: Rejected excessive sequence jump (%u -> %u) from %s\n",
						cur_seq, raw_seq, NET_AdrToString (&net_from));
					break;
				}

				// Cap unverified cs_connected clients to 30 pps (exempt active downloaders, loopback, bots).
				if (cl->state == cs_connected && !cl->verified && !cl->download &&
					!cl->nodata && !NET_IsLocalHost (&cl->netchan.remote_address))
				{
					if (!SV_Sec_TokenConsume (&cl->unverified_pkt_tokens, &cl->unverified_pkt_last_ms, 30000u, 30000u, 1000u))
						break;
				}
			}

			if (Netchan_Process(&cl->netchan, &net_message))
			{	// this is a valid, sequenced packet, so process it
				if (cl->state != cs_zombie)
				{
					cl->lastmessage = svs.realtime;	// don't timeout

					if (!(sv.demofile && sv.state == ss_demo))
						SV_ExecuteClientMessage (cl);
					cl->packetCount++;

					// MH: check if unreliable layout message was received or lost
					if (cl->layout_unreliable && cl->netchan.incoming_acknowledged >= cl->layout_unreliable)
					{
						if (cl->netchan.incoming_acknowledged > cl->layout_unreliable)
							cl->layout[0] = 0; // lost so clear stored layout
						cl->layout_unreliable = 0;
					}

					//r1: send a reply immediately if the client is connecting
					if ((cl->state == cs_connected || cl->state == cs_spawning) && cl->msgListStart && cl->msgListStart->next)
					{
						SV_WriteReliableMessages (cl, cl->netchan.message.buffsize);
						Netchan_Transmit (&cl->netchan, 0, NULL);
					}
				}
			}
			break;
		}
		
		
		/* r1: a little pointless?
		if (i != game.maxclients)
			continue;
		*/
	}

#if KINGPIN
	// MH: process Gamespy packets
	for (;;)
	{
		net_message.data = net_message_buffer;
		net_message.buffsize = sizeof(net_message_buffer);
		net_message.maxsize = sizeof(net_message_buffer);
		j = NET_GetPacket(NS_SERVER_GS, &net_from, &net_message);

		if (!j)
			break;

		if (j == 1)
			SV_GamespyPacket();
	}
#endif
}

/*
==================
SV_CheckTimeouts

If a packet has not been received from a client for timeout->value
seconds, drop the conneciton.  Server frames are used instead of
realtime to avoid dropping the local client while debugging.

When a client is normally dropped, the client_t goes into a zombie state
for a few seconds to make sure any final reliable message gets resent
if necessary
==================
*/
static void SV_CheckTimeouts (void)
{
	int		i;
	client_t	*cl;
	int			droppoint;
	int			zombiepoint;

	droppoint = svs.realtime - 1000*timeout->intvalue;
	zombiepoint = svs.realtime - 1000*zombietime->intvalue;

	for (i=0,cl=svs.clients ; i<maxclients->intvalue ; i++,cl++)
	{
		// message times may be wrong across a changelevel
		if (cl->lastmessage > svs.realtime)
			cl->lastmessage = svs.realtime;

		if (cl->state == cs_zombie && cl->lastmessage < zombiepoint)
		{
			Com_DPrintf ("Going from cs_zombie to cs_free for client %d\n", i);
			SV_CleanClient (cl);
			cl->state = cs_free;	// can now be reused
			continue;
		}

		if (cl->state >= cs_connected)
		{
			// MH: don't start counting FPS until they are in the game (skip P32 PPS/cl_maxfps checks on KPNP)
			if (cl->protocol == PROTOCOL_KPNP)
			{
				cl->lastfpscheck = curtime;
			}
			else if (!cl->lastfpscheck || cl->state != cs_spawned)
			{
				cl->minpacket = cl->instantpackets = cl->packetCount = 0;
				cl->lastfpscheck = curtime;
			}
			else if ((curtime - cl->lastfpscheck) >= 5000)
			{
				// MH: using the wall clock (instead of server time) for more accurate FPS measurement
				cl->fps = (int)((float)cl->packetCount * 1000 / (int)(curtime - cl->lastfpscheck));

				//r1ch: fps spam protection
				if (sv_maxpps->intvalue && cl->fps - cl->instantpackets / 5 > sv_maxpps->intvalue) // MH: allow for instant packets
				{
					// MH: check/correct cl_maxfps before kicking if that fails to fix the problem
					if (!cl->cl_maxfps || cl->cl_maxfps > sv_maxpps->intvalue)
						goto requestfps;
					SV_KickClient(cl, va("too many packets/sec (%d)", cl->fps), va("You were kicked from the game for sending more than %d packets per second.\n", sv_maxpps->intvalue));
				}
				// MH: enforce minimum FPS using shortest duration packet to avoid getting triggered by inconsistent client timing
				else if (sv_minpps->intvalue && cl->minpacket > 1000 / sv_minpps->intvalue)
				{
					if (!cl->cl_maxfps)
						goto requestfps;
					SV_KickClient(cl, va("too few packets/sec (%d)", cl->fps), va("You were kicked from the game for sending fewer than %d packets per second.\n", sv_minpps->intvalue));
				}
				// MH: require clients to at least match the server's FPS to avoid very stuttery movement
				else if (cl->minpacket > 1000 / sv_fps->intvalue)
				{
requestfps:
					MSG_BeginWriting(svc_stufftext);
					MSG_WriteString("cmd \177c \177fps $cl_maxfps\n");
					SV_AddMessage(cl, true);
					cl->cl_maxfps = -1;
				}
				else
					cl->cl_maxfps = 0;

				cl->minpacket = cl->instantpackets = cl->packetCount = 0;
				cl->lastfpscheck = curtime;
			}

			if (cl->notes & NOTE_DROPME)
			{
				SV_DropClient (cl, true);
				return;
			}

			// Track state/map transitions (including SV_SpawnServer resetting cs_spawned -> cs_connected)
			if (cl->tracked_state != cl->state || cl->tracked_spawncount != svs.spawncount)
			{
				cl->tracked_state = cl->state;
				cl->tracked_spawncount = svs.spawncount;
				cl->state_time = curtime;
				cl->client_connect_resent = false;
			}

			// State-specific wall-clock handshake deadlines (NOT reset by clc_nop,
			// 100% paused/exempt while downloading, exempt for NA_LOOPBACK / bots / demo playback).
			if ((cl->state == cs_connected || cl->state == cs_spawning) &&
				sv.state != ss_demo && !cl->nodata &&
				!NET_IsLocalHost (&cl->netchan.remote_address))
			{
				if (cl->download)
				{
					uint32 stall_ms = (sv_download_stall_timeout->intvalue > 0 ? (uint32)sv_download_stall_timeout->intvalue : 45u) * 1000u;
					if ((curtime - cl->download_last_progress) < stall_ms)
					{
						// 100% exempt while download is progressing; give fresh spawn deadline after completion
						cl->state_time = curtime;
					}
					else
					{
						Com_Printf ("Dropping %s, download stalled.\n", LOG_SERVER|LOG_DROP, cl->name);
						SV_DropClient (cl, true);
						continue;
					}
				}
				else if (cl->state == cs_connected)
				{
					uint32 elapsed = curtime - cl->state_time;
					int limit_sec = cl->verified ? sv_spawn_timeout->intvalue : sv_connect_timeout->intvalue;

					// Resend client_connect OOB once at +2s for lossy links
					if (!cl->verified && !cl->client_connect_resent && elapsed >= 2000u)
					{
						cl->client_connect_resent = true;
#if !KINGPIN
						if (sv_downloadserver->string[0])
							Netchan_OutOfBandPrint (NS_SERVER, &cl->netchan.remote_address, "client_connect dlserver=%s", sv_downloadserver->string);
						else
#endif
							Netchan_OutOfBandPrint (NS_SERVER, &cl->netchan.remote_address, "client_connect");
					}

					if (limit_sec > 0 && elapsed >= (uint32)limit_sec * 1000u)
					{
						Com_Printf ("Dropping %s, connect timeout.\n", LOG_SERVER|LOG_DROP, cl->name);
						SV_DropClient (cl, cl->verified);
						continue;
					}
				}
				else if (cl->state == cs_spawning)
				{
					uint32 elapsed = curtime - cl->state_time;
					int limit_sec = cl->verified ? sv_spawn_timeout->intvalue : sv_handshake_timeout->intvalue;

					if (limit_sec > 0 && elapsed >= (uint32)limit_sec * 1000u)
					{
						Com_Printf ("Dropping %s, %s timeout.\n", LOG_SERVER|LOG_DROP, cl->name, cl->verified ? "spawn" : "handshake");
						SV_DropClient (cl, cl->verified);
						continue;
					}
				}
			}

			// Flush coalesced clc_userinfo once token bucket refills (~500ms)
			if (cl->has_pending_userinfo)
			{
				if (SV_Sec_TokenConsume (&cl->userinfo_tokens, &cl->userinfo_last_ms, 8000u, 2000u, 1000u))
				{
					cl->has_pending_userinfo = false;
					Q_strncpy (cl->userinfo, cl->pending_userinfo, sizeof(cl->userinfo) - 1);
					cl->userinfo[sizeof(cl->userinfo) - 1] = 0;
					sv_client = cl;
					sv_player = cl->edict;
					SV_UserinfoChanged (cl);
					if (cl->state <= cs_zombie)
						continue;
				}
			}

			if (cl->state == cs_spawned)
			{
				cl->idletime++;

				// MH: sv_predict_on_lag removed

				if (sv_idlekick->intvalue && cl->idletime >= sv_idlekick->intvalue * sv_fps->intvalue) // MH: fixed to consider variable FPS
				{
					SV_KickClient (cl, "idling", "You have been disconnected due to inactivity.\n");
					continue;
				}

				// MH: send name clash message
				if ((cl->notes & NOTE_NAMECLASH) && cl->moved)
				{
					SV_ClientPrintf (cl, PRINT_HIGH, "Another player on the server is already using your name\nYou are now: %s\n", cl->name);
					cl->notes &= ~NOTE_NAMECLASH;
				}

#if KINGPIN
				// MH: send pending bad model message
				if (cl->badmodel[0] && cl->moved)
				{
					if (strchr(cl->badmodel, '/'))
						SV_ClientPrintf(cl, PRINT_HIGH, "This server does not have the \"%s\" skins, replaced with \"%s\"\n", cl->badmodel, cl->skin);
					else
						SV_ClientPrintf(cl, PRINT_HIGH, "This server does not have the %s model\n", cl->badmodel);
					cl->badmodel[0] = 0;
				}
#endif
			}

			if (cl->lastmessage < droppoint)
			{
				//r1: only message if they spawned (less spam plz)
				if (cl->state == cs_spawned && cl->name[0])
					SV_BroadcastPrintf (PRINT_HIGH, "%s timed out\n", cl->name);
				Com_Printf ("Dropping %s, timed out.\n", LOG_SERVER|LOG_DROP, cl->name);
				SV_DropClient (cl, true);
				//r1: do use zombie state. it's possible client is broken on send
				//but can receive, send a disconnect so they know they disconnected.
				//SV_CleanClient (cl);
				//cl->state = cs_free;	// don't bother with zombie state
			}

#if KINGPIN
			// MH + KPX: update download speed if bandwidth or maxrate is limited
			if (cl->download && (sv_bandwidth->intvalue > 0 || sv_download_maxrate->intvalue > 0
				|| (sv_download_global_maxrate && sv_download_global_maxrate->intvalue > 0)))
			{
				int rate = SV_GetDownloadRateForClient (cl);
				int dt;
				float cap;

				if (cl->downloadrate != rate && (cl->patched || cl->has_xdownload || (cl->cl_maxfps && cl->cl_maxfps != -1)))
				{
					cl->downloadrate = rate;
					MSG_BeginWriting (svc_stufftext);
					MSG_WriteString (va(cl->patched || cl->has_xdownload ? "\177p dlr %d 1\n" : "set cl_maxfps %d\n", rate));
					SV_AddMessage (cl, true);
				}
				// refill download tokens smoothly by elapsed ms (keeps sync with SV_NextPushDownload_f)
				dt = curtime - cl->downloadtoken_time;
				if (dt > 0)
				{
					cl->downloadtokens += (float)rate * (dt / 1000.0f);
					cl->downloadtoken_time = curtime;
				}
				else if (dt < 0)
				{
					cl->downloadtoken_time = curtime;
				}
				cap = rate * 0.25f;
				if (cap < 32.0f)
					cap = 32.0f;
				if (cl->downloadtokens > cap)
					cl->downloadtokens = cap;
			}
#endif
		}
	}

#if KINGPIN
	// Asynchronously reap finished/cancelled download compression jobs and enforce LRU cap
	SV_ReapDownloadCache ();
#endif

	// Periodically expire TTL auto-blackholes (~1Hz)
	{
		static uint32 last_bh_sweep;
		if ((curtime - last_bh_sweep) >= 1000u)
		{
			SV_Sec_ExpireAutoBlackholes (&blackholes);
			last_bh_sweep = curtime;
		}
	}
}

/*
================
SV_PrepWorldFrame

This has to be done before the world logic, because
player processing happens outside RunWorldFrame
================
*/
static void SV_PrepWorldFrame (void)
{
	edict_t	*ent;
	int		i;

	for (i=0 ; i<ge->num_edicts ; i++)
	{
		ent = EDICT_NUM(i);

		// events only last for a single message
		ent->s.event = 0;
	}
}

/*
=================
SV_RunGameFrame
=================
*/
static void SV_RunGameFrame (void)
{
#ifndef DEDICATED_ONLY
	if (host_speeds->intvalue)
		time_before_game = Sys_Milliseconds ();
#endif

	// we always need to bump framenum, even if we
	// don't run the world, otherwise the delta
	// compression can get confused when a client
	// has the "current" frame
	sv.framenum++;
	sv.time = sv.framenum * (1000 / sv_fps->intvalue);

#if !KINGPIN
	sv_tracecount = 0;
#endif

	// don't run if paused
	if (!sv_paused->intvalue || maxclients->intvalue > 1)
	{
		ge->RunFrame ();
		if (AntiLagExt_InFireScope ())
			AntiLagExt_EndFireScope ();
		sv.antilag_lastclient = 0;
		VectorClear (sv.antilag_lastdelta);

		if (MSG_GetLength())
		{
			Com_Printf ("GAME ERROR: The Game DLL wrote data to the message buffer, but did not call gi.unicast or gi.multicast before finishing this frame.\nData: %s\n", LOG_ERROR|LOG_GAMEDEBUG|LOG_SERVER, MakePrintable (MSG_GetData(), MSG_GetLength()));
			if (sv_gamedebug->intvalue > 1)
				Sys_DebugBreak ();
			MSG_Clear ();
		}

		SV_ItemTimers_RunFrame ();
		SV_UpdateMoverTrack ();

		// never get more than one tic behind
		if (sv.time < svs.realtime)
		{
			if (sv_showclamp->intvalue)
				Com_Printf ("sv highclamp: %u < %d = %d\n", LOG_SERVER, sv.time, svs.realtime, svs.realtime - sv.time);
			svs.realtime = sv.time;
		}
	}

	// MH: update antilag state
	if (sv_antilag->intvalue)
		AntiLag_Update();

	/* Wave 2 A1: stamp exact tick completion time matching sv.time / AntiLag_Update history head */
	sv.tick_start_us = Sys_Microseconds ();

#ifndef DEDICATED_ONLY
	if (host_speeds->intvalue)
		time_after_game = Sys_Milliseconds ();
#endif
}

/*
================
Master_Heartbeat

Send a message to the master every few minutes to
let it know we are alive, and log information
================
*/

static void Master_Heartbeat (void)
{
	const char	*string;
	int			i;

	if (!dedicated->intvalue)
		return;		// only dedicated servers send heartbeats

	if (!public_server->intvalue)
		return;		// a private dedicated game

	if (curtime - svs.last_heartbeat < HEARTBEAT_SECONDS*1000) // MH: using wall clock (not server time)
		return;		// not time to send yet

	svs.last_heartbeat = curtime; // MH: using wall clock (not server time)

	// MH: refresh global master server IP if there are no connected clients
	if (sv_global_master->intvalue && SV_CountPlayers() == 0)
		NET_StringToAdr (GLOBAL_MASTER, &master_adr[0]);

	// MH: don't generate status string until needed below
	string = NULL;

	// send to group master
	for (i=0 ; i<MAX_MASTERS ; i++)
	{
		if (master_adr[i].port)
		{
			Com_Printf ("Sending heartbeat to %s\n", LOG_SERVER|LOG_NOTICE, NET_AdrToString (&master_adr[i]));
#if KINGPIN
			// MH: send a Gamespy heartbeat
			if (public_server->intvalue < 3)
			{
				char buf[64];
				Com_sprintf(buf, sizeof(buf), "\\heartbeat\\%d\\gamename\\kingpin", server_port - 10);
				NET_SendPacket (NS_SERVER_GS, strlen(buf), buf, &master_adr[i]);
				if (master_gs[i] || public_server->intvalue == 2)
					continue;
			}
#endif
			// send the same string that we would give for a status OOB command
			if (!string)
				string = SV_StatusString();
			Netchan_OutOfBandPrint (NS_SERVER, &master_adr[i], "heartbeat\n%s", string);
		}
	}
}

static void SV_RunPmoves (int msec)
{
	client_t	*cl;

	if (!msec)
		return;
	
	for (cl = svs.clients; cl < svs.clients + maxclients->intvalue; cl++)
	{
		if (cl->state < cs_spawned || !cl->moved)
			continue;

		if (msec == -1 && cl->current_move.elapsed < cl->current_move.msec)
		{
			cl->current_move.elapsed = cl->current_move.msec;
			FastVectorCopy (cl->current_move.origin_end, cl->edict->s.origin);
			SV_LinkEdict (cl->edict);
			continue;
		}

		if (cl->current_move.elapsed < cl->current_move.msec)
		{
			float	scale;
			vec3_t	move;

			cl->current_move.elapsed += msec;

			if (cl->current_move.elapsed > cl->current_move.msec)
				cl->current_move.elapsed = cl->current_move.msec;

			scale = (float)cl->current_move.elapsed / (float)cl->current_move.msec;

			VectorSubtract (cl->current_move.origin_end, cl->current_move.origin_start, move);

			VectorScale (move, scale, move);

			VectorAdd (cl->current_move.origin_start, move, cl->edict->s.origin);
			SV_LinkEdict (cl->edict);
		}
	}
}

// MH + KPX: activate near-free auto-idle mode after 10s post-boot and 65s post-human-disconnect grace
static void SV_CheckAutoIdle (void)
{
	if (!SV_ShouldEnterAutoIdle (
			(sv_autoidle && sv_autoidle->intvalue != 0) ? true : false,
			(g_idle && g_idle->intvalue != 0) ? true : false,
			SV_Vote_PendingEmptyReset (),
			SV_CountHumanPlayers (),
			curtime,
			sv.map_boot_time,
			svs.last_human_disconnect_time))
		return;

	Cvar_ForceSet ("g_idle", "1");
}

static qboolean SV_WatchdogPollControlOnly (void)
{
	wd_ctl_cmd_t ctl;

	if (!WD_WorkerIsActive ())
		return false;

	ctl = WD_WorkerPollControl ();
	if (ctl == WD_CTL_QUIT)
	{
		Cbuf_AddText ("quit\n");
		return true;
	}
	if (ctl == WD_CTL_RELOAD_EXIT)
	{
		SV_Shutdown ("Server restarting...\n", true, false);
		WD_WorkerShutdown (WD_EXIT_RESTART);
		exit (WD_EXIT_RESTART);
	}
	return false;
}

static void SV_WatchdogPollAndBeat (void)
{
	int	i;
	int	humans = 0;
	int	total = 0;
	int	dls = 0;

	if (!WD_WorkerIsActive ())
		return;

	if (SV_WatchdogPollControlOnly ())
		return;

	if (svs.initialized && svs.clients && maxclients)
	{
		for (i = 0; i < maxclients->intvalue; i++)
		{
			client_t *cl = &svs.clients[i];
			if (cl->state < cs_connected)
				continue;
			total++;
			if (cl->download)
				dls++;
			if (!cl->nodata && !SV_IsBotClientName (cl->name))
				humans++;
		}
	}

	WD_WorkerBeat (g_idle && g_idle->intvalue != 0, humans, total, dls,
		svs.initialized ? sv.name : "", svs.initialized ? (uint32)sv.framenum : 0u);
}

/*
==================
SV_Frame

==================
*/
void SV_Frame (int msec)
{
	static int was_idle; // MH: ignore msec when coming out of idle mode
	static sv_tick_clock_t sv_tick_clock;
	static int sv_tick_spawncount = -1;
	int prev_was_idle;
	int sfps;
	int64 now_us;
	int64 rem_us;
	int64 next_dup_us = 0;

#ifndef DEDICATED_ONLY
	time_before_game = time_after_game = 0;
#endif

	// if server is not active, do nothing
	if (!svs.initialized)
	{
		sv_tick_spawncount = -1;
		/* Poll supervisor QUIT/RELOAD control WITHOUT refreshing heartbeat so a permanently uninitialized worker triggers load_timeout_s */
		SV_WatchdogPollControlOnly ();
		//DERP DERP only do this when not running a god damn client!!
		if (dedicated->intvalue)
		{
#ifdef _WIN32
			// MH: release mutex before sleeping
			Sys_ReleaseConsoleMutex();
#endif
			Sys_Sleep (100); // MH: raised from 1ms
#ifdef _WIN32
			// MH: retake mutex
			Sys_AcquireConsoleMutex();
#endif
		}
		return;
	}

	sfps = sv_fps->intvalue > 0 ? sv_fps->intvalue : 10;

	// MH: ignore msec when coming out of idle mode
	prev_was_idle = was_idle;
	if (prev_was_idle)
		msec = 0;

	// MH: time stops in idle mode
	if (g_idle->intvalue)
		svs.realtime = sv.time - 1;
	else
		svs.realtime += msec;

	// keep the random time dependent
	//rand ();

#if !KINGPIN
	if (sv_interpolated_pmove->intvalue)
		SV_RunPmoves (msec);
#endif

	// get packets from clients
	WD_WorkerSetStage ("SV_ReadPackets");
	SV_ReadPackets ();
	if (!svs.initialized)
		return;

	// KPX (#186 early-wake opt): O(1) guard skips client loops on ~1,250 early wakes/sec when idle/clean
	if (sv_active_dlcache_clients > 0)
		SV_PumpReadyDownloads ();

	// Wave 2 A2: fire due temporally spaced deferred duplicates and track next wakeup
	if (netchan_has_deferred_dup)
		next_dup_us = SV_PumpDeferredDups (Sys_Microseconds ());

	// Re-sync idle state AFTER SV_ReadPackets() so mid-frame g_idle 1->0 wakeups
	// reset sv_tick_clock once without a 2-tick double-reset penalty.
	if (was_idle && !g_idle->intvalue)
		prev_was_idle = 1;
	was_idle = g_idle->intvalue;

	// Update shared-memory heartbeat & honor supervisor quit/reload control (throttled on early wakes)
	if (WD_WorkerIsActive ())
	{
		static uint32 s_wd_last_early_ms = 0;
		if ((curtime - s_wd_last_early_ms) >= 100u)
		{
			SV_WatchdogPollAndBeat ();
			s_wd_last_early_ms = curtime;
		}
	}

	// Rational microsecond tick pacer with non-blocking PID phase staggering
	now_us = Sys_Microseconds ();
	if (!g_idle->intvalue && !sv_timedemo->intvalue)
	{
		if (sv_tick_clock.fps != sfps || sv_tick_spawncount != svs.spawncount || prev_was_idle)
		{
			uint32 pid =
#ifdef _WIN32
				(uint32)_getpid ();
#else
				(uint32)getpid ();
#endif
			// Preserve PID phase stagger on boot, map change, sv_fps change, and idle wakeup
			SV_TickClock_Reset (&sv_tick_clock, now_us, sfps, pid);
			sv_tick_spawncount = svs.spawncount;
		}
		rem_us = SV_TickClock_RemainingUs (&sv_tick_clock, now_us);
	}
	else
	{
		rem_us = 0;
	}

	// move autonomous things around if enough time has passed
	if (g_idle->intvalue || (!sv_timedemo->intvalue && rem_us > 0))
	{
		if (!g_idle->intvalue)
		{
			int tick_ms = 1000 / sfps;
			int rem_ms = (int)((rem_us + 500LL) / 1000LL);
			if (rem_ms > tick_ms)
				rem_ms = tick_ms;
			if (rem_ms < 1)
				rem_ms = 1;
			svs.realtime = sv.time - rem_ms;
		}

#if !KINGPIN
		//r1: send extra packets now for player position updates
		SV_SendPlayerUpdates (sv.time - svs.realtime);
#endif

		//r1: execute commands now
		if (dedicated->intvalue)
		{
			Cbuf_Execute();
			if (!svs.initialized)
				return;
		}

		// MH: do heartbeats now in idle mode because they won't be done below
		if (g_idle->intvalue)
		{
			Master_Heartbeat ();
			if (SV_Vote_PendingEmptyReset ())
				SV_Vote_Frame ();
			SV_WatchdogPollAndBeat ();
			if (WD_WorkerPollControl () == WD_CTL_QUIT)
			{
				Cbuf_Execute ();
				if (!svs.initialized)
					return;
			}
		}

#ifdef _WIN32
		// MH: release mutex before sleeping
		Sys_ReleaseConsoleMutex();
#endif

		// MH: sleep until next heartbeat in idle mode (5-min max when supervised), or exact sub-ms deadline when active
		if (g_idle->intvalue)
		{
			int sleep_ms;
			WD_WorkerSetStage ("IDLE");
			if (public_server->intvalue)
				sleep_ms = (int)(svs.last_heartbeat + HEARTBEAT_SECONDS * 1000 - curtime);
			else
				sleep_ms = WD_WorkerIsActive () ? (int)WD_DEFAULT_IDLE_WAKE_MS : 0x7fffffff;
			if (SV_Vote_PendingEmptyReset () && sleep_ms > 1000)
				sleep_ms = 1000;
			if (sleep_ms < 100)
				sleep_ms = 100;
			NET_Sleep (sleep_ms);
		}
		else
		{
			int64 sleep_us = rem_us;
			if (next_dup_us > 0 && next_dup_us < sleep_us)
				sleep_us = next_dup_us;
			NET_SleepUs (sleep_us);
		}

#ifdef _WIN32
		// MH: retake mutex
		Sys_AcquireConsoleMutex();
#endif

		return;
	}

	{
		// MH: measure frame delay from exact rational microsecond deadline
		int d = 0;
		int i = (sv.framenum / sfps) % 30;
		if (!sv_timedemo->intvalue)
		{
			int64 late_us = now_us - SV_TickClock_DeadlineUs (&sv_tick_clock);
			if (late_us > 0)
				d = (int)(late_us / 1000LL);
			SV_TickClock_Advance (&sv_tick_clock, now_us);
		}
		svs.realtime = sv.time + d;
		if (!(sv.framenum % sfps))
			sv.frame_delays[i] = 0;
		if (sv.frame_delays[i] < d)
			sv.frame_delays[i] = d;
	}

#if !KINGPIN
	//force all moves to be current so that clients don't interpolate behind time
	if (sv_interpolated_pmove->intvalue)
		SV_RunPmoves (-1);
#endif

	//Com_Printf ("** game tick (%d drift)**\n", LOG_GENERAL, sv.time - svs.realtime);

	//r1: execute commands now
	Cbuf_Execute();

	//may have executed some kind of quit
	if (!svs.initialized)
		return;

	// update ping based on the last known frame from all clients
	SV_CalcPings();

	// give the clients some timeslices
	SV_GiveMsec ();

	// Wave 2 A4 Tier 1 + B4: drain all deferred usercmds right before game tick (100% P32 cl_showmiss==0 safe)
	SV_DrainCommandQueues (now_us);

	// let everything in the world think and move
	WD_WorkerSetStage ("SV_RunGameFrame");
	SV_RunGameFrame ();

	SV_CheckKPXOptionsSync ();
	SV_Vote_Frame ();

	// check timeouts
	WD_WorkerSetStage ("SV_CheckTimeouts");
	SV_CheckTimeouts ();

	// send messages back to the clients that had packets read this frame
	WD_WorkerSetStage ("SV_SendClientMessages");
	SV_SendClientMessages ();

	// save the entire world state if recording a serverdemo
	SV_RecordDemoMessage ();

	// send a heartbeat to the master if needed
	Master_Heartbeat ();

	// clear teleport flags, etc for next frame
	SV_PrepWorldFrame ();

	// MH: check auto-idle mode
	SV_CheckAutoIdle ();

	WD_TierA_NoteHealthyTick ();
	SV_WatchdogPollAndBeat ();

	//have to check this here for possible listen servers loading DLLs and stuff
	//during server execution
#ifndef DEDICATED_ONLY
	//check the server is running proper Q2 physics model
	//if (!Sys_CheckFPUStatus ())
	//	Com_Error (ERR_FATAL, "FPU control word is not set as expected, Quake II physics model will break.");
#endif
}

//============================================================================

/*
=================
Master_Shutdown

Informs all masters that this server is going down
=================
*/
static void Master_Shutdown (void)
{
	int			i;

	//r1: server died before cvars had a chance to init!
	if (!dedicated)
		return;

	if (!dedicated->intvalue)
		return;		// only dedicated servers send heartbeats

	if (public_server && !public_server->intvalue)
		return;		// a private dedicated game

	// send to group master
	for (i=0 ; i<MAX_MASTERS ; i++)
		if (master_adr[i].port)
		{
			Com_Printf ("Sending shutdown to %s\n", LOG_SERVER|LOG_NOTICE, NET_AdrToString (&master_adr[i]));
			Netchan_OutOfBandPrint (NS_SERVER, &master_adr[i], "shutdown");
		}
}

//============================================================================




void UserinfoBanDrop (const char *key, const banmatch_t *ban, const char *result)
{
	if (ban->message[0])
		SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", ban->message);

	if (ban->blockmethod == CVARBAN_BLACKHOLE)
		Blackhole (&sv_client->netchan.remote_address, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "userinfo: %s = %s", key, result);

	Com_Printf ("Dropped client %s, banned userinfo: %s = %s\n", LOG_SERVER|LOG_DROP, sv_client->name, key, result);

	SV_DropClient (sv_client, (ban->blockmethod != CVARBAN_BLACKHOLE));
}

qboolean SV_UserInfoBanned (client_t *cl)
{
	char				key[MAX_INFO_KEY];
	const banmatch_t	*match;

	key[0] = 0;
	while ((match = SV_CheckUserinfoBans (cl->userinfo, key)))
	{
		switch (match->blockmethod)
		{
			case CVARBAN_MESSAGE:
				SV_ClientPrintf (cl, PRINT_HIGH, "%s\n", match->message);
				break;
			case CVARBAN_STUFF:
				MSG_BeginWriting (svc_stufftext);
				MSG_WriteString (va ("%s\n",match->message));
				SV_AddMessage (cl, true);
				break;
			case CVARBAN_LOGONLY:
				Com_Printf ("LOG: %s[%s] userinfo check: %s = %s\n", LOG_SERVER, cl->name, NET_AdrToString (&cl->netchan.remote_address), key, Info_ValueForKey (cl->userinfo, key));
				break;
			case CVARBAN_EXEC:
				Cbuf_AddText (match->message);
				Cbuf_AddText ("\n");
				break;
			default:
				UserinfoBanDrop (key, match, Info_ValueForKey (cl->userinfo, key));
				return true;
		}
	}

	return false;
}

/*
=================
SV_UserinfoChanged

Pull specific info from a newly changed userinfo string
into a more C freindly form.
=================
*/
void SV_UserinfoChanged (client_t *cl)
{
	char				*val;

	if (cl->state < cs_connected)
		Com_Printf ("WARNING: SV_UserinfoChanged for unconnected client %s[%s]!!\n", LOG_SERVER|LOG_WARNING, cl->name, NET_AdrToString (&cl->netchan.remote_address));

	if (!cl->userinfo[0])
		Com_Printf ("WARNING: SV_UserinfoChanged for %s[%s] with empty userinfo!\n", LOG_SERVER|LOG_WARNING, cl->name, NET_AdrToString (&cl->netchan.remote_address));

	//r1ch: reject userinfo containing 0xFF without auto-blackholing shared NAT IPs
	if (strchr (cl->userinfo, '\xFF'))
	{
		char		*ptr;
		const char	*p;
		ptr = strchr (cl->userinfo, '\xFF');
		ptr -= 8;
		if (ptr < cl->userinfo)
			ptr = cl->userinfo;
		p = MakePrintable (ptr, 0);
		Com_Printf ("EXPLOIT: Client %s[%s] supplied userinfo string containing 0xFF: %s\n", LOG_EXPLOIT|LOG_SERVER, cl->name, NET_AdrToString (&cl->netchan.remote_address), p);
		SV_KickClient (cl, "illegal userinfo", NULL);
		return;
	}

	if (!SV_UserinfoValidate (cl->userinfo))
	{
		//Com_Printf ("WARNING: SV_UserinfoValidate failed for %s[%s] (%s)\n", LOG_SERVER|LOG_WARNING, cl->name, NET_AdrToString (&cl->netchan.remote_address), MakePrintable (cl->userinfo));
		Com_Printf ("EXPLOIT: Client %s[%s] supplied an illegal userinfo string: %s\n", LOG_EXPLOIT|LOG_SERVER, cl->name, NET_AdrToString (&cl->netchan.remote_address), MakePrintable (cl->userinfo, 0));
		Blackhole (&cl->netchan.remote_address, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "illegal userinfo string");
		SV_KickClient (cl, "illegal userinfo", NULL);
		return;
	}

	if (sv_strict_userinfo_check->intvalue)
	{
		if (!Info_CheckBytes (cl->userinfo))
		{
			Com_Printf ("WARNING: Illegal userinfo bytes from %s.\n", LOG_SERVER|LOG_WARNING, cl->name);
			SV_KickClient (cl, "illegal userinfo string", "Userinfo contains illegal bytes. Please disable any color-names and similar features.\n");
			return;
		}
	}

	if (sv_format_string_hack->intvalue == 3)
	{
		SV_SanitizeFormatString (cl->userinfo);
	}
	else if (sv_format_string_hack->intvalue)
	{
		char	*p = cl->userinfo;
		while ((p = strchr (p, '%')))
			p[0] = ' ';
	}

	//r1ch: allow filtering of stupid "fun" names etc.
	if (sv_filter_userinfo->intvalue)
		StripHighBits(cl->userinfo, (int)sv_filter_userinfo->intvalue == 2);

	val = Info_ValueForKey (cl->userinfo, "name");

	//they tried to set name to something bad
#if KINGPIN
	if (!val[0] || StringIsWhitespace(val))
#else
	if (!val[0] || NameColorFilterCheck (val) || StringIsWhitespace(val))
#endif
	{
		Com_Printf ("WARNING: Invalid name change to '%s' from %s[%s].\n", LOG_SERVER|LOG_WARNING, MakePrintable(val, 0), cl->name, NET_AdrToString(&cl->netchan.remote_address)); 
		SV_ClientPrintf (cl, PRINT_HIGH, "Invalid name '%s'\n", val);
		if (cl->name[0])
		{
			//force them back to old name
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (va("set name \"%s\"\n", cl->name));
			SV_AddMessage (cl, true);
			Info_SetValueForKey (cl->userinfo, "name", cl->name);
		}
		else
		{
			//no old name, bye
			Com_DPrintf ("dropping %s for malformed userinfo (%s)\n", cl->name, cl->userinfo);
			SV_KickClient (cl, "bad userinfo", NULL);
			return;
		}
	}

	if (Info_KeyExists (cl->userinfo, "ip"))
	{
		Com_Printf ("Dropping %s for attempted IP spoof (%s)\n", LOG_SERVER|LOG_DROP, cl->name, cl->userinfo);
		SV_KickClient (cl, "bad userinfo", NULL);
		return;
	}

	if (SV_UserInfoBanned (cl))
		return;

	//this actually fills in the client fields
	SV_UpdateUserinfo (cl, true);
}

static void SV_UpdateWindowTitle (cvar_t *cvar, char *old, char *newvalue)
{
	if (dedicated->intvalue)
	{
		char buff[512];
#if KINGPIN
		Com_sprintf (buff, sizeof(buff), "%s - kpded " VERSION " (port %d)", newvalue, server_port);
#else
		Com_sprintf (buff, sizeof(buff), "%s - R1Q2/kpded " VERSION " (port %d)", newvalue, server_port);
#endif

		//for win32 this will set window titlebar text
		//for linux this currently does nothing
		Sys_SetWindowText (buff);
	}
}

static void _password_changed (cvar_t *var, char *oldvalue, char *newvalue)
{
	if (!newvalue[0] || !strcmp (newvalue, "none"))
		Cvar_FullSet ("needpass", "0", CVAR_SERVERINFO);
	else
		Cvar_FullSet ("needpass", "1", CVAR_SERVERINFO);
}

static void _rcon_buffsize_changed (cvar_t *var, char *oldvalue, char *newvalue)
{
	if (var->intvalue > SV_OUTPUTBUF_LENGTH)
	{
		Cvar_SetValue (var->name, SV_OUTPUTBUF_LENGTH);
	}
	else if (var->intvalue < 256)
	{
		Cvar_Set (var->name, "256");
	}
}

// MH + KPX: check that idle mode can be enabled (only humans block idle; bots do not)
static void _g_idle_changed (cvar_t *var, char *oldvalue, char *newvalue)
{
	(void)oldvalue;
	(void)newvalue;
	if (var->intvalue)
	{
		if (SV_CountHumanPlayers ())
		{
			if (sv_gamedebug->intvalue)
			{
				Com_Printf("GAME WARNING: Attempt to activate g_idle while humans are connected.\n", LOG_SERVER | LOG_WARNING | LOG_GAMEDEBUG);
				if (sv_gamedebug->intvalue > 1)
					Sys_DebugBreak();
			}

			Cvar_ForceSet (var->name, "0");
		}
		else
		{
			SV_EnterIdle ();
		}
	}
	else if (svs.idle_active)
	{
		SV_ExitIdle ();
	}
}

// MH: open GeoIP database
static void _geoipdb_changed (cvar_t *var, char *oldvalue, char *newvalue)
{
	if (mmdb.filename)
		MMDB_close(&mmdb);
	if (newvalue[0] && ((svs.game_features & GMF_WANT_COUNTRY) || sv_show_connections->intvalue))
	{
		int status = MMDB_open(newvalue, MMDB_MODE_MMAP, &mmdb);
		if (!status)
		{
			// get the entire database into memory to avoid lookup delays
			volatile int c;
			int a;
			for (c = a = 0; a < mmdb.file_size; a += 4096)
				c += mmdb.file_content[a];
			(void)c;
			Com_Printf("GeoIP database loaded\n", LOG_SERVER|LOG_NOTICE);
		}
		else
			Com_Printf("GeoIP database failed to load (%d)\n", LOG_SERVER|LOG_WARNING, status);
	}
}

/*
===============
SV_Init

Only called at quake2.exe startup, not for each game
===============
*/

void SV_Init (void)
{
	SV_InitOperatorCommands	();

	rcon_password = Cvar_Get ("rcon_password", "", 0);
	lrcon_password = Cvar_Get ("lrcon_password", "", 0);
	lrcon_password->help = "Limited rcon password for use with lrcon commands. Default empty.\n";

	Cvar_Get ("skill", "1", 0);

	//r1: default 1
	Cvar_Get ("deathmatch", "1", CVAR_LATCH);
	Cvar_Get ("coop", "0", CVAR_LATCH);
#if KINGPIN
	Cvar_Get ("dmflags", "784", CVAR_SERVERINFO | CVAR_ARCHIVE);
#else
	Cvar_Get ("dmflags", va("%i", DF_INSTANT_ITEMS), CVAR_SERVERINFO);
#endif
	Cvar_Get ("fraglimit", "0", CVAR_SERVERINFO);
	Cvar_Get ("timelimit", "0", CVAR_SERVERINFO);
#if KINGPIN
//	Cvar_Get ("cashlimit", "0", CVAR_SERVERINFO);
#endif
	Cvar_Get ("cheats", "0", CVAR_SERVERINFO|CVAR_LATCH);
#if KINGPIN
	Cvar_Get ("protocol", va("%i", PROTOCOL_ORIGINAL), CVAR_SERVERINFO | CVAR_NOSET);
#else
	Cvar_Get ("protocol", va("%i", PROTOCOL_R1Q2), CVAR_NOSET);
#endif

	//r1: default 8
	maxclients = Cvar_Get ("maxclients", "8", CVAR_SERVERINFO | CVAR_LATCH);

#if KINGPIN
	hostname = Cvar_Get ("hostname", "noname", CVAR_SERVERINFO | CVAR_ARCHIVE);
#else
	hostname = Cvar_Get ("hostname", "Unnamed R1Q2 Server", CVAR_SERVERINFO | CVAR_ARCHIVE);
#endif

	//r1: update window title on the fly
	hostname->changed = SV_UpdateWindowTitle;
	hostname->changed (hostname, hostname->string, hostname->string);

	//r1: dropped to 90 from 125
	timeout = Cvar_Get ("timeout", "90", 0);
	timeout->help = "Number of seconds after which a client is dropped if they have not sent any data. Default 90.\n";

	//r1: bumped to 3 from 2
	zombietime = Cvar_Get ("zombietime", "3", 0);
	zombietime->help = "Number of seconds during which packets from a recently disconnected client are ignored. Default 3.\n";

	sv_showclamp = Cvar_Get ("showclamp", "0", 0);

	sv_paused = Cvar_Get ("paused", "0", 0);
	sv_timedemo = Cvar_Get ("timedemo", "0", 0);

	//r1: default 1
	sv_enforcetime = Cvar_Get ("sv_enforcetime", "1", 0);
	sv_enforcetime->help = "Enforce time movements to prevent speed hacking. Default 1.\n0: Disabled\n1: Enabled, prevent excess movement\n";

#ifndef NO_SERVER
#if KINGPIN
	allow_download = Cvar_Get ("allow_download", "1", CVAR_ARCHIVE);
#else
	allow_download = Cvar_Get ("allow_download", "0", CVAR_ARCHIVE);
#endif
	allow_download_players  = Cvar_Get ("allow_download_players", "1", CVAR_ARCHIVE);
	allow_download_models = Cvar_Get ("allow_download_models", "1", CVAR_ARCHIVE);
	allow_download_sounds = Cvar_Get ("allow_download_sounds", "1", CVAR_ARCHIVE);
	allow_download_maps	  = Cvar_Get ("allow_download_maps", "1", CVAR_ARCHIVE);
	allow_download_pics	  = Cvar_Get ("allow_download_pics", "1", CVAR_ARCHIVE);
#if KINGPIN
	allow_download_paks = Cvar_Get ("allow_download_paks", "1", 0);
	allow_download_paks->help = "Allow downloading of PAK files in the game directory (not main). Default 1.\n";
#else
	allow_download_textures = Cvar_Get ("allow_download_textures", "1", 0);
	allow_download_others = Cvar_Get ("allow_download_others", "0", 0);
#endif
#endif

	sv_noreload = Cvar_Get ("sv_noreload", "0", 0);

#if !KINGPIN
	sv_airaccelerate = Cvar_Get("sv_airaccelerate", "0", CVAR_LATCH);
#endif

	public_server = Cvar_Get ("public", "1", 0);
#if KINGPIN
	public_server->help = "Send information about this server to master servers, which will cause the server to be shown in server browsers. See also 'setmaster' command. Default 1.\n0: Disabled\n1: Auto-enable both heartbeats\n2: Enable Gamespy heartbeats\n3: Enable Quake2 heartbeats\n";
#else
	public_server->help = "If set, sends information about this server to master servers which will cause the server to be shown in server browsers. See also 'setmaster' command. Default 1.\n";
#endif

	//r1: not needed
	//sv_reconnect_limit = Cvar_Get ("sv_reconnect_limit", "3", CVAR_ARCHIVE);

	SZ_Init (&net_message, net_message_buffer, sizeof(net_message_buffer));

	//r1: lock server (prevent new connections)
	sv_locked = Cvar_Get ("sv_locked", "0", 0);
	sv_locked->help = "Prevent new players from connecting. Default 0.\n";

	//r1: restart server on this map if the _GAME_ dll dies
	//    (only via a ERR_GAME drop of course)
	sv_restartmap = Cvar_Get ("sv_restartmap", "", 0);
	sv_restartmap->help = "If set, restart the server by changing to this map if the server crashes from a non-fatal error. Default empty.\n";

	//r1: server-side password protection (why id put this into the game dll
	//    i will never figure out)
#if KINGPIN
	// MH: using the traditional "password" setting (no point having 2 password settings)
	sv_password = Cvar_Get ("password", "", 0);
#else
	sv_password = Cvar_Get ("sv_password", "", 0);
	sv_password->changed = _password_changed;
#endif
	sv_password->help = "Password required to connect to the server. Default empty.\n";

#if !KINGPIN
	//r1: text filtering: 1 = strip low bits, 2 = low+hi
	sv_filter_q3names = Cvar_Get ("sv_filter_q3names", "0", 0);
	sv_filter_q3names->help = "Disallow names that use Quake III style coloring. Default 0.\n";
#endif

	sv_filter_userinfo = Cvar_Get ("sv_filter_userinfo", "0", 0);
	sv_filter_userinfo->help = "Filter client userinfo. Default 0.\n0: No filtering\n1: Strip low ASCII values.\n2: Strip low+high ASCII values.\n";

	sv_filter_stringcmds = Cvar_Get ("sv_filter_stringcmds", "0", 0);
	sv_filter_stringcmds->help = "Filter client commands. Default 0.\n0: No filtering\n1: Strip low ASCII values.\n2: Strip low+high ASCII values.\n";

	//r1: enable blocking of clients that attempt to attack server/clients
	sv_blackholes = Cvar_Get ("sv_blackholes", "1", 0);
	sv_blackholes->help = "Allow automatic blackholing (IP blocking) by various features. Default 1.\n";

	//r1: allow clients to use cl_nodelta (increases server bw usage)
#if KINGPIN
	sv_allownodelta = Cvar_Get ("sv_allownodelta", "0", 0);
	sv_allownodelta->help = "Allow clients to use cl_nodelta (disables delta state). Not using delta state results in much greater bandwidth usage. Default 0.\n";
#else
	sv_allownodelta = Cvar_Get ("sv_allownodelta", "1", 0);
	sv_allownodelta->help = "Allow clients to use cl_nodelta (disables delta state). Not using delta state results in much greater bandwidth usage. Default 1.\n";
#endif

#if !KINGPIN
	//r1: option to block q2ace due to hacked versions
	sv_deny_q2ace = Cvar_Get ("sv_deny_q2ace", "0", 0);
	if (sv_deny_q2ace->intvalue)
		Com_Printf ("WARNING: sv_deny_q2ace is deprecated and will be removed in a future build.\n", LOG_SERVER|LOG_WARNING);
#endif

	//r1: limit connections per ip address (NAT-safe default 16; 0 = unlimited)
	sv_iplimit = Cvar_Get ("sv_iplimit", "16", 0);
	sv_iplimit->help = "Maximum number of connections allowed from a single IP (0 = unlimited). Default 16.\n";

	//r1: message to send to connecting clients via CONNECTIONLESS print immediately
	//    after client connects. \n is expanded to new line.
	sv_connectmessage = Cvar_Get ("sv_connectmessage", "", 0);
	sv_connectmessage->help = "Message to show to clients after they connect (prior to auto downloading and entering the game). Default empty.\n";

	// MH: new option combining sv_nc_visibilitycheck & sv_nc_clientsonly
	sv_antiwallhack = Cvar_Get ("sv_antiwallhack", "1", CVAR_SERVERINFO);
	sv_antiwallhack->help = "Don't send entities that aren't visible to thwart wallhacks and other cheats. Default 1.\n0: Disabled\n1: Enabled on players\n2: Enabled on all but bmodels\n";

#if !KINGPIN
	//r1: http dl server
	sv_downloadserver = Cvar_Get ("sv_downloadserver", "", 0);
	sv_downloadserver->help = "URL to a location where clients can download game content over HTTP. Default empty.\n";
#endif

	//r1: max allowed file size for autodownloading (bytes)
#if KINGPIN
	sv_max_download_size = Cvar_Get ("sv_max_download_size", "0", 0);
	sv_max_download_size->help = "Maximum file size in bytes that a client may attempt to auto download. Default 0 (no limit).\n";
#else
	sv_max_download_size = Cvar_Get ("sv_max_download_size", "8388608", 0);
	sv_max_download_size->help = "Maximum file size in bytes that a client may attempt to auto download. Default 8388608 (8MB).\n";
#endif

	//r1: don't respond to status requests
	sv_hidestatus = Cvar_Get ("sv_hidestatus", "0", 0);
	sv_hidestatus->help = "Don't respond at all to requests for information from server browsers. Default 0.\n";

	//r1: hide player info from status requests
	sv_hideplayers = Cvar_Get ("sv_hideplayers", "0", 0);
	sv_hideplayers->help = "Hide information about who is playing from server browsers. Default 0.\n";

	//r1: kick high fps users flooding packets
	sv_maxpps = Cvar_Get ("sv_maxpps", "0", 0); // MH: renamed from "sv_fpsflood"
	sv_maxpps->help = "Limit users to sending this many packets/sec (tied to the client's cl_maxfps cvar) and kick if they persistently exceed it. 0 means no limit. Default 0.\n";

	//r1: randomize starting framenum to thwart map timers
	sv_randomframe = Cvar_Get ("sv_randomframe", "0", 0);
	sv_randomframe->help = "Randomize the server framenumber on starting to prevent clients from being able to tell how long the map has been running. Default 0.\n";

#if !KINGPIN
	//r1: nocheat parser shit
	sv_nc_kick = Cvar_Get ("sv_nc_kick", "0", 0);
	if (sv_nc_kick->intvalue)
		Com_Printf ("WARNING: sv_nc_kick is deprecated and will be removed in a future build.\n", LOG_SERVER|LOG_WARNING);

	sv_nc_announce = Cvar_Get ("sv_nc_announce", "0", 0);
	if (sv_nc_announce->intvalue)
		Com_Printf ("WARNING: sv_nc_announce is deprecated and will be removed in a future build.\n", LOG_SERVER|LOG_WARNING);

	sv_filter_nocheat_spam = Cvar_Get ("sv_filter_nocheat_spam", "0", 0);
	if (sv_filter_nocheat_spam->intvalue)
		Com_Printf ("WARNING: sv_filter_nocheat_spam is deprecated and will be removed in a future build.\n", LOG_SERVER|LOG_WARNING);
#endif

	//r1: crash on game errors with int3
	sv_gamedebug = Cvar_Get ("sv_gamedebug", "0", 0);
	sv_gamedebug->help = "Show warnings and optionally cause breakpoints if the Game DLL does something in an incorrect or dangerous way. Useful for mod developers. Default 0.\n1: Show warnings only.\n2: Show warnings and break on severe errors.\n3: Show warnings and break on severe and normal errors.\n4+: Show warnings and break on all errors.\n";

	//r1: reload game dll on next map change (resets to 0 after)
	sv_recycle = Cvar_Get ("sv_recycle", "0", 0);
	sv_recycle->help = "Reload the Game DLL on the next map load. Default 0.\n"; // MH: removed "For mod developers only"

	//r1: track server uptime in serverinfo?
	sv_uptime = Cvar_Get ("sv_uptime", "1", 0); // MH: changed default from 0 to 1
	sv_uptime->help = "Display the server uptime statistics in the info response shown to server browsers. Default 1.\n";

	sv_autorecord = Cvar_Get ("sv_autorecord", "0", CVAR_ARCHIVE);
	sv_autorecord->help = "Auto-record server demos when humans play. 0=off (default), 1=use sv_autorecord_max (50), >1=direct max cap, -1=unlimited.\n";

	sv_autorecord_max = Cvar_Get ("sv_autorecord_max", "50", CVAR_ARCHIVE);
	sv_autorecord_max->help = "Maximum number of auto-recorded svauto_*.dm2 server demos to keep when sv_autorecord is 1. Default 50.\n";

#if !KINGPIN
	//r1: allow strafe jumping at high fps values (Requires hacked client (!!!))
	sv_strafejump_hack = Cvar_Get ("sv_strafejump_hack", "1", CVAR_LATCH);
	sv_strafejump_hack->help = "Allow strafe jumping at any FPS value. Default 0.\n0: Standard Q2 strafe jumping allowed\n1: Allow compatible clients to strafe jump at any FPS\n2: Allow all clients to strafe jump at any FPS (causes prediction errors on non-compatible clients)\n";
#endif

	//r1: reserved slots (set 'rp' userinfo)
	sv_reserved_password = Cvar_Get ("sv_reserved_password", "", 0);
	sv_reserved_password->help = "Password required to access a reserved player slot. Clients should set their 'password' cvar to this. Default empty.\n";

	sv_reserved_slots = Cvar_Get ("sv_reserved_slots", "0", CVAR_LATCH);
	sv_reserved_slots->help = "Number of reserved player slots. Default 0.\n";

	//r1: allow use of 'map' command after game dll is loaded?
#if KINGPIN
	sv_allow_map = Cvar_Get ("sv_allow_map", "1", 0);
	sv_allow_map->help = "Allow use of the 'map' command to change levels. The 'gamemap' command should be used to change levels as 'map' will force the Game DLL to unload and reload, losing any internal state. Default 1.\n";
#else
	sv_allow_map = Cvar_Get ("sv_allow_map", "0", 0);
	sv_allow_map->help = "Allow use of the 'map' command to change levels. The 'gamemap' command should be used to change levels as 'map' will force the Game DLL to unload and reload, losing any internal state. Default 0.\n";
#endif

	//r1: allow unconnected clients to execute game commands (default enabled in id!)
	sv_allow_unconnected_cmds = Cvar_Get ("sv_allow_unconnected_cmds", "0", 0);
	sv_allow_unconnected_cmds->help = "Allow players who aren't in game to send commands (eg players who are map downloading). Since the Game DLL has no knowledge of the player until they are in-game, this can be dangerous if enabled. Default 0.\n";

	//r1: validate userinfo strings explicitly according to info key rules?
	sv_strict_userinfo_check = Cvar_Get ("sv_strict_userinfo_check", "1", 0);
	sv_strict_userinfo_check->help = "Force client userinfo to conform to the userinfo specifications. This will prevent colored names amongst other things. Default 1.\n";

	//r1: method to calculate pings. 0 = disable entirely, 1 = average, 2 = min
	sv_calcpings_method = Cvar_Get ("sv_calcpings_method", "1", 0);
	sv_calcpings_method->help = "Method used to calculate displayed pings. Default 1.\n0: Disable ping calculations completely\n1: Average of packets (default Q2 method)\n2: Best of packets (increased accuracy under normal network conditions)\n";

	//r1: disallow mod to set serverinfo via Cvar_Get?
	sv_no_game_serverinfo = Cvar_Get ("sv_no_game_serverinfo", "0", 0);
	sv_no_game_serverinfo->help = "Disallow the Game DLL to set serverinfo cvars (serverinfo shows up on server browsers). Some mods set too much serverinfo, causing info string exceeded errors. Must be set before the mod loads to be of any effect. Default 0.\n";

	//r1: send message on download failure/success
	sv_mapdownload_denied_message = Cvar_Get ("sv_mapdownload_denied_message", "", 0);
	sv_mapdownload_denied_message->help = "Message to sent to clients when they are refused a map download. Default empty.\n";

	sv_mapdownload_ok_message = Cvar_Get ("sv_mapdownload_ok_message", "", 0);
	sv_mapdownload_ok_message->help = "Message to send to clients when they commence a map download. Default empty.\n";

#if KINGPIN
	// MH:
	sv_pakdownload_message = Cvar_Get ("sv_pakdownload_message", "", 0);
	sv_pakdownload_message->help = "Message to send to clients when they commence a PAK download. Default empty.\n";
#endif

#if !KINGPIN
	//r1: failsafe against buggy traces
	sv_max_traces_per_frame = Cvar_Get ("sv_max_traces_per_frame", "10000", 0);
	sv_max_traces_per_frame->help = "Maximum amount of path traces permitted by the Game DLL per frame (100ms). Some mods get into infinite trace loops so this counter is a protection against that. Default 10000.\n";
#endif

	//r1: rate limiting for status requests to prevent udp spoof DoS
	sv_ratelimit_status = Cvar_Get ("sv_ratelimit_status", "15", 0);
	sv_ratelimit_status->help = "Maximum number of status requests to reply to per second.\n";

#if !KINGPIN
	//r1: allow new SVF_ ent flags? some mods mistakenly extend SVF_ for their own purposes.
	sv_new_entflags = Cvar_Get ("sv_new_entflags", "0", 0);
	sv_new_entflags->help = "Allow use of new R1Q2-specific server entity flags. Only enable this if instructed to do so by the mod you are running. Default 0.\n";
#endif

	//r1: validate playerskins passed to us by the mod? if not, we could end up sending
	//illegal names (eg "name\hack/$$") which the client would issue as "download hack/$$"
	//resulting in a command expansion attack.
	sv_validate_playerskins = Cvar_Get ("sv_validate_playerskins", "1", 0);
#if KINGPIN
	sv_validate_playerskins->help = "Perform strict checks on playerskins passed to the engine by the mod. When enabled, this ensures all skins are in the form model/skin. Default 1.\n";
#else
	sv_validate_playerskins->help = "Perform strict checks on playerskins passed to the engine by the mod. Some (almost all) mods do not validate skin names from the client and malformed skins can cause problems if broadcast to other clients. When enabled, this ensures all skins are in the form model/skin. Default 1.\n";
#endif

	//r1: seconds before idle kick
	sv_idlekick = Cvar_Get ("sv_idlekick", "0", 0);
	sv_idlekick->help = "Seconds before kicking idle players. 0 means no limit.\n";

	//r1: don't send ents that are marked !inuse?
	sv_entity_inuse_hack = Cvar_Get ("sv_entity_inuse_hack", "0", 0);
	sv_entity_inuse_hack->help = "Save network bandwidth by not sending entities that are marked as no longer in use. This only applies to buggy mods that do not mark entities as unused when they are no longer in use. Note that some mods may have problems with this if set to 1. Default 0.\n";

	//r1: refuse downloads if this many players connected
	sv_download_refuselimit = Cvar_Get ("sv_download_refuselimit", "0", 0);
	sv_download_refuselimit->help = "Refuse auto downloading if the number of players on the server is equal or higher than this value. 0 means no limit. Default 0.\n";

	sv_download_drop_file = Cvar_Get ("sv_download_drop_file", "", 0);
	sv_download_drop_file->help = "If a player attempts to download this file, they are kicked from the server. Used to prevent players from trying to auto download huge mods. Default empty.\n";

	sv_download_drop_message = Cvar_Get ("sv_download_drop_message", "This mod requires client-side files, please visit the mod homepage to download them.", 0);
	sv_download_drop_message->help = "Message to show to users who are kicked for trying to download the file specified by sv_download_drop_file.\n";

	//r1: default blackhole mask
	sv_blackhole_mask = Cvar_Get ("sv_blackhole_mask", "32", 0);
	sv_blackhole_mask->help = "Network mask to use for automatically added blackholes. Common values: 24 means 1.2.3.*, 16 means 1.2.*.*, etc. Default 32.\n";

	//r1: what to do on unrequested cvars
	sv_badcvarcheck = Cvar_Get ("sv_badcvarcheck", "1", 0);
	sv_badcvarcheck->help = "Action to take on receiving an illegal cvarcheck response (illegal meaning 'completely invalid', not 'fails the check condition').\n0: Console warning only\n1: Kick player\n2: Kick and blackhole player.\n";

	//r1: control rcon buffer size
	sv_rcon_buffsize = Cvar_Get ("sv_rcon_buffsize", "1384", 0);
	sv_rcon_buffsize->changed = _rcon_buffsize_changed;
	sv_rcon_buffsize->help = "Amount of bytes the rcon buffer holds before flushing. You should not change this unless you know what you are doing. Default 1384.\n";

	//r1: show output of rcon in console?
	sv_rcon_showoutput = Cvar_Get ("sv_rcon_showoutput", "0", 0);
	sv_rcon_showoutput->help = "Display output of rcon commands in the server console. Default 0.\n";

	sv_rcon_ratelimit = Cvar_Get ("sv_rcon_ratelimit", "2", 0);
	sv_rcon_ratelimit->help = "Number of rcon attempts to accept per second. 0 to disable rate limiting. Default 2.\n";

	//r1: broadcast name changes?
	sv_show_name_changes = Cvar_Get ("sv_show_name_changes", "0", 0);
	sv_show_name_changes->help = "Broadcast player name changes to all players on the server. Default 0.\n";

	// MH: handle name clashes?
	sv_unique_names = Cvar_Get ("sv_unique_names", "1", 0);
	sv_unique_names->help = "Modify the name (append a number) of a player that tries to use the same name as another player on the server. Default 1.\n";

	// MH: broadcast connecting players?
	sv_show_connections = Cvar_Get ("sv_show_connections", "0", 0);
	sv_show_connections->help = "Broadcast connecting players to all players on the server. Default 0.\n";

	/* security cvars */
	sv_ghost_name_timeout = Cvar_Get ("sv_ghost_name_timeout", "0", 0);
	sv_ghost_name_timeout->help = "Seconds of inactivity before a connecting player from a different IP with the same name can replace an active player's slot. 0 = same-IP only. Minimum 25 when enabled. Default 0.\n";

	sv_connect_timeout = Cvar_Get ("sv_connect_timeout", "10", 0);
	sv_connect_timeout->help = "Wall-clock seconds allowed in cs_connected awaiting 'new' (not reset by clc_nop). 0 disables. Default 10.\n";

	sv_handshake_timeout = Cvar_Get ("sv_handshake_timeout", "15", 0);
	sv_handshake_timeout->help = "Wall-clock seconds allowed in cs_spawning for unverified handshake proof (paused while downloading). 0 disables. Default 15.\n";

	sv_spawn_timeout = Cvar_Get ("sv_spawn_timeout", "90", 0);
	sv_spawn_timeout->help = "Wall-clock seconds allowed after verification to finish map load and send 'begin' (paused while downloading). 0 disables. Default 90.\n";

	sv_download_stall_timeout = Cvar_Get ("sv_download_stall_timeout", "45", 0);
	sv_download_stall_timeout->help = "Seconds without download progress before an active download is considered stalled. Default 45.\n";

	sv_max_pending_per_ip = Cvar_Get ("sv_max_pending_per_ip", "8", 0);
	sv_max_pending_per_ip->help = "Maximum simultaneous unverified pending connections per IP (auto-bumped to 16 for 30s post-boot; 0 = unlimited). Default 8.\n";

	sv_oob_max_kbps = Cvar_Get ("sv_oob_max_kbps", "256", 0);
	sv_oob_max_kbps->help = "Global non-whitelisted OOB query egress safety cap in KB/s (masters and whiteholes exempt; 0 = unlimited). Default 256.\n";

	sv_max_connects_per_frame = Cvar_Get ("sv_max_connects_per_frame", "32", 0);
	sv_max_connects_per_frame->help = "Maximum non-whitelisted connect packets processed per server tick while draining socket (0 = unlimited). Default 32.\n";

	sv_blackhole_ttl = Cvar_Get ("sv_blackhole_ttl", "300", 0);
	sv_blackhole_ttl->help = "Expiration time in seconds for automatic blackholes (manual addhole entries remain permanent; 0 = permanent). Default 300.\n";

	sv_rcon_whitelist = Cvar_Get ("sv_rcon_whitelist", "", 0);
	sv_rcon_whitelist->help = "Optional space/comma-separated list of IPv4/CIDR addresses permitted to issue rcon commands. Default empty (any IP).\n";

	SV_Sec_Init ();
	WD_RegisterCommands ();

#if !KINGPIN
	//r1: delta optimz (small non-r1q2 client breakage on 2)
	sv_optimize_deltas = Cvar_Get ("sv_optimize_deltas", "1", 0);
	sv_optimize_deltas->help = "Optimize network bandwidth by not sending the view angles back to the client.\n0: Disabled\n1: Enabled for protocol 35 clients\n2: Enabled for all clients\n";
#endif

	//r1: enhanced setplayer code?
	sv_enhanced_setplayer = Cvar_Get ("sv_enhanced_setplayer", "0", 0);
	sv_enhanced_setplayer->help = "Allow use of partial names in the kick, dumpuser, etc commands. Default 0.\n";

	sv_format_string_hack = Cvar_Get ("sv_format_string_hack", "0", 0);
	sv_format_string_hack->help = "Remove %% from user-supplied strings to mitigate format string vulnerabilities in the Game DLL. Default 0.\n";

#if !KINGPIN
	sv_func_plat_hack = Cvar_Get ("sv_func_entities_hack", "0", 0);
	sv_func_plat_hack->help = "Use an ugly hack to change global sounds from moving func_plat (lifts) and func_door (doors) into local sounds for those near the entity only. Will also move func_plat sounds to the top of the platform. Default 0.\n";
#endif

	sv_max_packetdup = Cvar_Get ("sv_max_packetdup", "1", 0); // MH: changed default from 0 to 1
	sv_max_packetdup->help = "Maximum number of duplicate packets a client can request for when they have packet loss. Each duplicate causes the client to consume more bandwidth. Default 1.\n";

	// MH: default packetdup
	sv_packetdup = Cvar_Get ("sv_packetdup", "0", 0);
	sv_packetdup->help = "Default number of duplicate packets sent to a client suffering packet loss, if they have rate set to at least 15000. Default 0.\n";

	sv_redirect_address = Cvar_Get ("sv_redirect_address", "", 0);
	sv_redirect_address->help = "Address to redirect clients to if the server is full. Can be a hostname or IP. Default empty.\n";

	sv_fps = Cvar_Get ("sv_fps", "10", CVAR_LATCH);
	sv_fps->help = "FPS to run server at. Requires support in the Game DLL. Default 10.\n";

#if !KINGPIN
	sv_max_player_updates = Cvar_Get ("sv_max_player_updates", "2", 0);
	sv_max_player_updates->help = "Maximum number of extra player updates to send in between game frames. Default 2.\n";
#endif

	sv_minpps = Cvar_Get ("sv_minpps", "0", 0);
	sv_minpps->help = "Minimum number of packets/sec a client is required to send before they are kicked. Default 0.\n";

	sv_disconnect_hack = Cvar_Get ("sv_disconnect_hack", "1", 0);
	sv_disconnect_hack->help = "Turn svc_disconnect and stuffcmd disconnect into a proper disconnect for buggy mods. Default 1.\n";

#if !KINGPIN
	sv_interpolated_pmove = Cvar_Get ("sv_interpolated_pmove", "0", 0);
	sv_interpolated_pmove->help = "Interpolate player movements server-side that have a duration of this value or higher to help compensate for low packet rates. Be sure you fully understand how it works before enabling; see the R1Q2 readme. Default 0.\n";
#endif

	sv_global_master = Cvar_Get ("sv_global_master", "1", 0);
#if KINGPIN
	sv_global_master->help = "Report to the master server at kingpin.info. Default 1.\n";
#else
	sv_global_master->help = "Report to the global Q2 master at q2servers.com. Default 1.\n";
#endif

#if !KINGPIN
	sv_disallow_download_sprites_hack = Cvar_Get ("sv_disallow_download_sprites_hack", "1", 0);
	sv_disallow_download_sprites_hack->help = "Disallow downloads of sprites (.sp2) to protocol 34 clients. 3.20 and other clients do not fetch linked skins on sprites, which may cause a crash when trying to render them with missing skins. Default 1.\n";
#endif

#if KINGPIN
	sv_features = Cvar_Get ("sv_features", va("%d", GMF_CLIENTPOV | GMF_WANT_ALL_DISCONNECTS | GMF_CLIENTTEAM | GMF_CLIENTNOENTS | GMF_WANT_COUNTRY | GMF_VARIABLE_FPS | GMF_KPX_ANTILAG_SCOPE), CVAR_NOSET);
#else
	sv_features = Cvar_Get ("sv_features", va("%d", GMF_CLIENTNUM | GMF_WANT_ALL_DISCONNECTS | GMF_PROPERINUSE | GMF_WANT_COUNTRY | GMF_VARIABLE_FPS | GMF_KPX_ANTILAG_SCOPE), CVAR_NOSET);
#endif
	sv_features->help = "Read-only bitmask of extended server features for the Game DLL. Do not modify.\n";

	g_features = Cvar_Get ("g_features", "0", CVAR_NOSET);
	g_features->help = "Read-only bitmask of extended game features for the server. Do not modify.\n";

	// MH: disable fov zooming
	sv_no_zoom = Cvar_Get ("sv_no_zoom", "0", 0);
	sv_no_zoom->help = "Disable zooming-in by setting fov below 90. Default 0.\n";

	// MH: antilag
#if KINGPIN
	sv_antilag = Cvar_Get("sv_antilag", "1", CVAR_SERVERINFO);
	sv_antilag->help = "Anti-lag processing for instant hit weapons. Default 1.\n0: Disabled\n1: Enabled with 500ms limit\n2+: Enabled with specified limit\n";
#else
	sv_antilag = Cvar_Get("sv_antilag", "0", CVAR_SERVERINFO);
	sv_antilag->help = "Anti-lag processing for instant hit weapons. Default 0.\n0: Disabled\n1: Enabled with 500ms limit\n2+: Enabled with specified limit\n";
#endif
	sv_antilagspec = Cvar_Get("sv_antilagspec", "0", 0);
	sv_antilagspec->help = "Enable anti-lag processing for eyecam spectators. Default 0.\n";

	AntiLagExt_Init ();
	SV_HttpDL_Init ();

	sv_pmove_rules = Cvar_Get ("sv_pmove_rules", "15", 0);
	sv_pmove_rules->changed = _sv_pmove_rules_changed;
	sv_pmove_rules->help = "Bitmask of deterministic pmove physics fixes (PMR_WATERLEVEL_FIX|PMR_DEADHEIGHT_FIX|PMR_SNAP_ORDER_FIX|PMR_FLYVIEW_36 = 15, +16=PMR_ROUND_VELOCITY). Default 15.\n";
	PM_SetRulesMask ((unsigned int)strtoul (sv_pmove_rules->string, NULL, 0));

	// MH: idle mode that suspends the game when a server is empty for minimal CPU usage
	g_idle = Cvar_Get ("g_idle", "0", CVAR_NOSET);
	g_idle->changed = _g_idle_changed;

	// MH + KPX: automatically enable near-free idle mode when empty (default 1 in kpxded2)
	sv_autoidle = Cvar_Get ("sv_autoidle", "1", 0);
	sv_autoidle->help = "Suspend the game and purge caches when no humans are connected (10s post-boot, 65s post-disconnect grace). Default 1.\n";

	// MH: GeoIP database
	sv_geoipdb = Cvar_Get ("sv_geoipdb", Sys_FileLength("GeoLite2-Country.mmdb") > 0 ? "GeoLite2-Country.mmdb" : "", 0);
	sv_geoipdb->changed = _geoipdb_changed;
	sv_geoipdb->help = "The MaxMind GeoIP2 database to use for player country lookups. The database can be downloaded from http://dev.maxmind.com/geoip/geoip2/geolite2/. Default \"GeoLite2-Country.mmdb\" if it exists, otherwise empty (disabled).\n";

#if KINGPIN
	// MH: allow models that are not on the server
	sv_allow_any_model = Cvar_Get ("sv_allow_any_model", "0", 0);
	sv_allow_any_model->help = "Allow players to use models that the server does not have. Default 0.\n";

	// MH: compression level
	sv_compress = Cvar_Get ("sv_compress", "1", 0);
	sv_compress->help = "Compression level to use when sending compressed game state data to patched clients. Default 1.\n0: Disabled\n1-9: Lowest/fastest to Highest/slowest\n";

	// MH: compression level for downloads
	sv_compress_downloads = Cvar_Get ("sv_compress_downloads", "1", 0);
	sv_compress_downloads->help = "Compression level to use when sending compressed files to patched clients. Default 1.\n0: Disabled\n1-9: Lowest/fastest to Highest/slowest\n";

	// MH: pre-cache downloads to the system file cache
	sv_download_precache = Cvar_Get ("sv_download_precache", "0", 0);
	sv_download_precache->help = "Pre-cache downloads to the system file cache before sending them to avoid I/O delays. Default 0.\n";

	// MH: upstream bandwidth available
	sv_bandwidth = Cvar_Get ("sv_bandwidth", "0", 0);
	sv_bandwidth->help = "The upstream bandwidth available in KB/s. This determines how fast downloads can be. Default 0 (no limit).\n";

	// MH: underwater sound
	sv_underwater_sound = Cvar_Get ("sv_underwater_sound", "0", 0);
	sv_underwater_sound->help = "Play an underwater sound to players that are under water. Default 0.\n";

	/* security cvars */
	sv_download_cache_maxmb = Cvar_Get ("sv_download_cache_maxmb", "24", 0);
	sv_download_cache_maxmb->help = "Maximum megabytes of RAM used for compressed download cache (LRU). 0 disables caching. Default 24.\n";

	sv_download_maxrate = Cvar_Get ("sv_download_maxrate", "4000", 0);
	sv_download_maxrate->help = "Maximum per-client download rate in KB/s for KPX clients (60-20000, default 4000). Legacy MH clients stay capped at 1000 KB/s.\n";

	sv_modstack_notice = Cvar_Get ("sv_modstack_notice", "1", 0);
	sv_modstack_notice->help = "Notify legacy clients when a server is using a Joyeuse modstack. Default 1.\n";

	sv_ragdoll_tuning = Cvar_Get ("sv_ragdoll_tuning", "", CVAR_SERVERINFO);
	sv_ragdoll_tuning->help = "Optional ragdoll tuning preset path (.rgt) advertised to Joyeuse clients. Default empty.\n";

	sv_require_kpx = Cvar_Get ("sv_require_kpx", "0", CVAR_ARCHIVE);
	sv_require_kpx->help = "Require connecting clients to run Full KPX without forcing Protocol 33. Default 0.\n";

	sv_kpx_force = Cvar_Get ("sv_kpx_force", "0", 0);
	sv_kpx_force->help = "Force Protocol 33 on every map when a KPX v4 Game DLL is loaded. Default 0 (auto per-map).\n";

	sv_kpx_advertise = Cvar_Get ("sv_kpx_advertise", "1", 0);
	sv_kpx_advertise->help = "Show a one-time chat tip about KPX to non-KPX clients on spawn. Default 1.\n";

	sv_auto_balance = Cvar_Get ("sv_auto_balance", "0", 0);
	sv_auto_balance->help = "Team auto-balance mode (0=off, 1=per map, 2=per round). Default 0.\n";

	Cvar_Get ("kpx", "0", CVAR_SERVERINFO | CVAR_NOSET);

	{
		cvar_t *sv_easy_ladders = Cvar_Get ("sv_easy_ladders", "1", 0);
		sv_easy_ladders->help = "Allow players to smoothly detach from ladders without flypaper sticking. Default 1.\n";
	}

	/* Wave 2 individually cvar-toggleable netcode & wire contract cvars */
	sv_antilag_force_engine = Cvar_Get ("sv_antilag_force_engine", "0", 0);
	sv_antilag_force_engine->help = "Opt-in override: when 1 and sv_antilag != 0, disable Game DLL antilag so kpxded2 engine antilag runs instead. Default 0.\n";

	sv_packetdup_adaptive = Cvar_Get ("sv_packetdup_adaptive", "1", 0);
	sv_packetdup_adaptive->help = "Use 64-packet Nyquist sliding S2C loss estimator and temporally spaced deferred duplicates. Default 1.\n";

	sv_ent_priority = Cvar_Get ("sv_ent_priority", "1", 0);
	sv_ent_priority->help = "Prioritize players, rockets/grenades, movers, events, and attacker TE_BLOOD under entity cap and MTU overflow. Default 1.\n";

	sv_ratedrop_reliable = Cvar_Get ("sv_ratedrop_reliable", "1", 0);
	sv_ratedrop_reliable->help = "When SV_RateDrop suppresses an unreliable snapshot, purge stale unreliable events and still flush pending reliable messages. Default 1.\n";

	sv_updaterate_promote = Cvar_Get ("sv_updaterate_promote", "1", 0);
	sv_updaterate_promote->help = "Auto-promote demoted cl_updaterate back toward requested rate with RTT+jitter safety gate and hysteresis backoff. Default 1.\n";

	sv_rate_fix_legacy = Cvar_Get ("sv_rate_fix_legacy", "1", 0);
	sv_rate_fix_legacy->help = "Auto-upgrade stock 1999 modem/ISDN rate presets (<15000) to 25000 without overriding custom 15000-25000 settings. Default 1.\n";

	sv_enforcetime_burst = Cvar_Get ("sv_enforcetime_burst", "220", 0);
	sv_enforcetime_burst->help = "Short-burst commandMsec allowance in ms (100=legacy, 220=recommended; 1.000x wall-clock refill prevents sustained speedhacks). Default 220.\n";

	sv_cmdqueue = Cvar_Get ("sv_cmdqueue", "1", 0);
	sv_cmdqueue->help = "Defer mid-sleep usercmds and drain 100% right before SV_RunGameFrame for uniform per-tick simulation (P32 cl_showmiss==0 safe). Default 1.\n";

	sv_antiwallhack_peeker = Cvar_Get ("sv_antiwallhack_peeker", "100", 0);
	sv_antiwallhack_peeker->help = "Target-velocity wall-clipped peeker lead-time in ms for sv_antiwallhack (0=disabled, max 150). Default 100.\n";

	sv_nodelta_lean = Cvar_Get ("sv_nodelta_lean", "1", 0);
	sv_nodelta_lean->help = "Send a compact prioritized ~450-600B recovery anchor when a mid-game non-KPX client falls off delta history. Default 1.\n";

	sv_download_global_maxrate = Cvar_Get ("sv_download_global_maxrate", "1200", 0);
	sv_download_global_maxrate->help = "Aggregate download bandwidth ceiling in KB/s shared across concurrent downloaders when sv_bandwidth is 0 (0=uncapped). Default 1200.\n";

	sv_kpxnet = Cvar_Get ("sv_kpxnet", "1", 0);
	sv_kpxnet->help = "Enable opt-in Wave 2 KPX wire extensions negotiated via kpxnet=<hex> and two-phase \\x7Fp kpxack. Default 1.\n";

	sv_clock_feedback = Cvar_Get ("sv_clock_feedback", "0", 0);
	sv_clock_feedback->help = "Enable server-driven +/-2000ppm crystal-drift clock feedback (\\x7Fp clk) from commandMsec headroom for negotiated Wave 2 KPX clients. Default 0.\n";

	sv_event_redundancy = Cvar_Get ("sv_event_redundancy", "1", 0);
	sv_event_redundancy->help = "Enable <=64B svc_evred selective unreliable-event redundancy under >=2% live S2C loss for negotiated Wave 2 KPX clients. Default 1.\n";

	SV_Vote_Init ();
	SV_PluginInitCvars ();
	SV_KPNP_Init ();
#endif
}

/*
==================
SV_FinalMessage

Used by SV_Shutdown to send a final message to all
connected clients before the server goes down.  The messages are sent immediately,
not just stuck on the outgoing message list, because the server is going
to totally exit after returning from this function.
==================
*/
static void SV_FinalMessage (const char *message, qboolean reconnect)
{
	int			i;
	client_t	*cl;

	// #14: always re-bind net_message to net_message_buffer in case last packet was a fragmented KPX buffer
	SZ_Init (&net_message, net_message_buffer, sizeof(net_message_buffer));
	MSG_Clear();
	MSG_BeginWriting (svc_print);
	MSG_WriteByte (PRINT_HIGH);
	MSG_WriteString (message);
	MSG_EndWriting (&net_message);

	if (reconnect)
		SZ_WriteByte (&net_message, svc_reconnect);
	else
		SZ_WriteByte (&net_message, svc_disconnect);

	// send it twice
	// stagger the packets to crutch operating system limited buffers

	for (i=0, cl = svs.clients ; i<maxclients->intvalue ; i++, cl++)
		if (cl->state >= cs_connected)
		{
			if (cl->protocol == PROTOCOL_KPNP)
				SV_KPNP_CloseClient (cl, kpnp_close_reason_of (reconnect ? KPNP_CLOSE_RESTART : KPNP_CLOSE_FINISHED), message);
			else
				Netchan_Transmit (&cl->netchan, net_message.cursize, net_message_buffer);
		}

	for (i=0, cl = svs.clients ; i<maxclients->intvalue ; i++, cl++)
		if (cl->state >= cs_connected && cl->protocol != PROTOCOL_KPNP)
		{
			Netchan_Transmit (&cl->netchan, net_message.cursize
			, net_message_buffer);
		}
}



/*
================
SV_Shutdown

Called when each game quits,
before Sys_Quit or Sys_Error
================
*/
void SV_Shutdown (char *finalmsg, qboolean reconnect, qboolean crashing)
{
	if (AntiLagExt_InFireScope ())
		AntiLagExt_EndFireScope ();
	sv_thinking_client = NULL;
	SV_InvalidateStatusCache ();

	if (svs.clients)
		SV_FinalMessage (finalmsg, reconnect);

	Master_Shutdown ();

	if (!crashing || dbg_unload->intvalue)
		SV_ShutdownGameProgs ();

	// free current level
	if (sv.demofile)
		fclose (sv.demofile);
	SV_Vote_Reset ();
	SV_Vote_PurgeTransient ();
	SV_FreeLevelBuffers ();
	SV_Send_PurgeTransient ();
	SV_Ents_PurgeTransient ();
	SV_World_PurgeTransient ();
	AntiLagExt_PurgeTransient ();
	memset (&sv, 0, sizeof(sv));
	Com_SetServerState (sv.state);

	// free server static data
	if (svs.clients)
	{
		// MH: free additional client data
		int i;
		for (i=0; i<maxclients->intvalue; i++)
		{
			if (svs.clients[i].state)
				SV_CleanClient(svs.clients + i);
		}

		Z_Free (svs.clients);
	}

#if KINGPIN
	SV_ShutdownDownloadCache ();
#endif
	SV_KPNP_Shutdown ();

	if (svs.demofile)
		fclose (svs.demofile);

	if (q2_initialized)
	{
		Cvar_ForceSet ("$mapname", "");
		Cvar_ForceSet ("$game", "");
	}

	memset (&svs, 0, sizeof(svs));

	MSG_Clear();

	// MH: close GeoIP database
	if (mmdb.filename)
		MMDB_close(&mmdb);
}
