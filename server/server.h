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
// server.h


//define	PARANOID			// speed sapping error checking

#include "../qcommon/qcommon.h"
#include "../qcommon/md4.h"
#include "../game/game.h"

//=============================================================================

#define	MAX_MASTERS	8				// max recipients for heartbeat packets

// MH: global master server
#if KINGPIN
#define GLOBAL_MASTER "master.kingpin.info:27900"
#else
#define GLOBAL_MASTER "master.q2servers.com:27900"
#endif

#define	CMDBAN_MESSAGE		0
#define	CMDBAN_KICK			1
#define	CMDBAN_SILENT		2
#define	CMDBAN_BLACKHOLE	3

#define	CMDBAN_LOG_MESSAGE	0
#define	CMDBAN_LOG_SILENT	1

typedef struct bannedcommands_s
{
	struct bannedcommands_s *next;
	char					*name;
	int16					kickmethod;
	int16					logmethod;
} bannedcommands_t;

extern bannedcommands_t bannedcommands;

typedef struct ratelimit_s
{
	int			count;
	int			period;
	uint32		time;
} ratelimit_t;

typedef struct linkednamelist_s
{
	struct linkednamelist_s	*next;
	char					*name;
} linkednamelist_t;

typedef struct linkedvaluelist_s
{
	struct linkedvaluelist_s	*next;
	char						*name;
	char						*value;
} linkedvaluelist_t;

extern linkednamelist_t		nullcmds;
extern linkednamelist_t		lrconcmds;
extern linkedvaluelist_t	serveraliases;

#if KINGPIN
// MH: downloadable client files
extern linkednamelist_t		clientfiles;
#endif

extern	char svConnectStuffString[1100];
extern	char svBeginStuffString[1100];

// some qc commands are only valid before the server has finished
// initializing (precache commands, static sounds / objects, etc)

typedef struct
{
	server_state_t	state;			// precache commands are only valid during load

	qboolean	attractloop;		// running cinematics and demos for the local system only
	qboolean	loadgame;			// client begins should reuse existing entity

	uint32		time;				// always sv.framenum * (1000 / sv_fps) msec
	int			framenum;

	char		name[MAX_QPATH];			// map name, or cinematic name
	struct cmodel_s		**models;

	char		(*configstrings)[MAX_QPATH];
#if KINGPIN
	// MH: downloadable files (kept contiguous immediately after configstrings)
	char		(*dlconfigstrings)[MAX_QPATH];

	// MH: standing in lava/slime sound index
	int			snd_fry;
#endif
	qboolean	kpx_active;
	kpx_caps_t	kpx_caps;
	char		kpx_reason[64];
	entity_state_t	*kpx_baselines;
	uint32		map_boot_time;				// curtime when current map finished spawning
	int			ibsp_lightmap_bytes;		// cached IBSP LUMP_LIGHTING size for legacy compat
	int			ibsp_num_faces;
	int			ibsp_num_verts;

	//r1: pointer now (since each client now has their own set) - this avoids
	//having a stupid 17mb [MAX_CLIENTS][MAX_EDICTS] array.
	//entity_state_t	*baselines[MAX_CLIENTS]; //[MAX_EDICTS];

	// the multicast buffer is used to send a message to a set of clients
	// it is only used to marshall data until SV_Multicast is called
	//sizebuf_t	multicast;
	//byte		multicast_buf[MAX_MSGLEN];

	// demo server information
	FILE		*demofile;
	uint32		randomframe;

	// MH: recent frame delays
	int			frame_delays[30];

	// MH: antilag last trace info
	int			antilag_lastclient;		// the attacker
	vec3_t		antilag_lastdelta;		// delta-position of hit

	/* perf fields */
#if KINGPIN
	int			snd_underwater;			// cached SV_SoundIndex("world/watr_un.wav")
#endif
	int64		tick_start_us;			// Wave 2 A1: exact Sys_Microseconds() at tick start for sub-ms antilag
} server_t;

//qboolean RateLimited (ratelimit_t *limit, int maxCount);
//void RateSample (ratelimit_t *limit);

#define EDICT_NUM(n) ((edict_t *)((byte *)ge->edicts + ge->edict_size*(n)))
#define NUM_FOR_EDICT(e) (int)(( ((byte *)(e)-(byte *)ge->edicts ) / ge->edict_size))


typedef enum
{
	cs_free,		// can be reused for a new connection
	cs_zombie,		// client has been disconnected, but don't reuse
					// connection for a couple seconds
	cs_connected,	// has been assigned to a client_t, but not in game yet
	cs_spawning,	// r1: received new, not begin yet.
	cs_spawned		// client is fully in game
} serverclient_state_t;

typedef struct
{
	int					areabytes;
	byte				areabits[MAX_MAP_AREAS/8];		// portalarea visibility bits
	player_state_t 	ps;
	int					kpx_pm_origin[3];
	int					kpx_pm_velocity[3];
	int					num_entities;
	int					first_entity;		// into the circular sv_packet_entities[]
	int					senttime;			// for ping calculations
} client_frame_t;

#define	LATENCY_COUNTS	64
#define	RATE_MESSAGES	10

//#define MAX_DELTA_SAMPLES 30

typedef struct
{
	int		msec;
	int		elapsed;
	vec3_t	origin_start;
	vec3_t	origin_end;
	vec3_t	origin_saved;
} pmovestatus_t;

// MH: antilag
typedef struct
{
	uint32	time;
	vec3_t	origin;
	vec3_t	mins;
	vec3_t	maxs;
} antilag_state_t;
#define NUM_ANTILAG_HISTORY 128

#if KINGPIN
// MH: compressed/cached download
typedef struct download_t
{
	struct download_t *next;
	char *name;
	time_t mtime;
	int size;
	int offset;
	int compsize;
	byte *compbuf;
	int compres;
	int refc;
	int fd;
	intptr_t thread;

	/* security fields */
	struct download_t *qnext;
	volatile int cancel;
	volatile int state;			/* 0=pending, 1=running, 2=done, 3=failed */
	int comp_level;
	int alloc_size;
	qboolean shrunk;
	qboolean evict_pending;
	uint32 last_used;
} download_t;
#endif

typedef struct client_s
{
	serverclient_state_t	state;

	char			userinfo[MAX_INFO_STRING];		// name, etc

	int				lastframe;			// for delta compression
	usercmd_t		lastcmd;			// for filling in big drops

	int				commandMsec;		// every seconds this is reset, if user
										// commands exhaust it, assume time cheating

	int				frame_latency[LATENCY_COUNTS];
	int				ping;

	int				message_size[RATE_MESSAGES];	// used to rate drop packets
	int				message_total;		// MH: total of message_size
	int				rate;
	int				surpressCount;		// number of messages rate supressed

	edict_t			*edict;				// EDICT_NUM(clientnum+1)
	char			name[16];			// extracted from userinfo, high bits masked
	int				messagelevel;		// for filtering printed messages

#if KINGPIN
	char			skin[MAX_QPATH];	// MH: current skin
	char			badmodel[MAX_QPATH];	// MH: bad model name
#endif

	// The datagram is written to by sound calls, prints, temp ents, etc.
	// It can be harmlessly overflowed.
	//sizebuf_t		datagram;
	//byte			datagram_buf[MAX_MSGLEN];

	client_frame_t	frames[KPX_UPDATE_BACKUP_MAX];	// updates can be delta'd from here (16 legacy / 64 Wave 2 KPX)

	int				oldframes;			// MH: sequential frames too old to be delta'd from

	FILE			*download;			// file being downloaded (MH: changed void* to FILE*)
	int				downloadstart;		// MH: file start offset (for paks)
	int				downloadsize;		// total bytes (can't use EOF because of paks)
	int		 		downloadcount;		// bytes sent
#if KINGPIN
	uint32			downloadid;			// MH: download request ID
	int		 		downloadoffset;		// MH: download request offset
	int				downloadpos;		// MH: download position
	int				downloadrate;		// MH: download rate (KB/s)
	float			downloadtokens;		// MH: download tokens (to enforce rate)
	int				downloadtoken_time;	// KPX: curtime of last millisecond download token refill
	download_t		*downloadcache;		// MH: compressed/cached file
	qboolean		downloadpak;		// MH: download is a pak
	qboolean		has_xdownload;		// MH: svc_xdownload is supported
	qboolean		has_modstack;		// Joyeuse: client supports modstack & @moddir downloads
	qboolean		has_vote_proto;		// KPX: client sent "vote=1"
	qboolean		has_vote_mapcat;	// KPX: client sent "vmapcat=1" or "\x7fp vmaps 2"
	qboolean		has_kpxopts;		// KPX: client sent "kpxopts=1" (synced server options & "\x7Fp" visuals)
	qboolean		kpx_capable;		// KPX: client offered PROTOCOL_KPX or "kpx=1" (can dynamically switch P32 <-> P33 on map change)
	qboolean		kpx_advertised;		// KPX: one-time sv_kpx_advertise notice already sent
	int				vote_map_cursor;	// KPX: incremental vote maplist streaming cursor (-1 = idle)
	unsigned int	vote_map_req_hash;	// KPX: client's cached maplist CRC32
	const struct sv_codec_s *codec;		// Protocol boundary adapter (legacy / MH / KPX1 P32 / KPX1 P33)
#else
	//r1: compress downloads?
	qboolean		downloadCompressed;
#endif

	char			*downloadFileName;

	int				lastmessage;		// svs.realtime when packet was last received

	uint32	 		challenge;			// challenge of this user, randomly generated

	netchan_t		netchan;
	
	//r1: client protocol
	uint32	 		protocol;
	uint32			protocol_version;

#if KINGPIN
	// MH: patch version (MH's Kingpin Patch)
	uint32			patched;

	// MH: compression enabled
	qboolean		compress;

	// MH: variable FPS is supported
	qboolean		has_varfps;

	// MH: PM_SnapPosition fix enabled
	qboolean		has_snapfix;

	// MH: curse sounds disabled
	uint32			nocurse;
#endif

	//r1: number of consecutive nodelta frames
	uint32			nodeltaframes;

	//r1: don't send game data to this client (bots etc)
	qboolean		nodata;

	//r1: client-specific last deltas (kind of like dynamic baselines)
	entity_state_t	*lastlines;

	//r1: misc flags
	uint32			notes;

	//r1: number of packets received over last 5 seconds
	int				packetCount;

	int				instantpackets;		// MH: instant/early packets
	int				minpacket;			// MH: shortest duration packet
	unsigned		lastfpscheck;		// MH: time of last check

	//r1: estimated FPS
	int				fps;

	//r1: number of frames since last activity
	int				idletime;

	//r1: version string
	char			*versionString;

	messagelist_t	*messageListData;
	messagelist_t	*msgListStart;
	messagelist_t	*msgListEnd;

	qboolean		moved;

	unsigned long	settings[CLSET_MAX];

	// MH: dead r1ch.net anticheat stuff removed

	int				spawncount;

#if !KINGPIN
	unsigned		last_incoming_sequence;
	unsigned		player_updates_sent;
#endif

	pmovestatus_t	current_move;

	// MH: client-private entity information (deferred heap alloc in SV_New_f)
	struct cl_entity_state_s
	{
		byte		event;				// event to be sent in next frame
		byte		muzzleflash;		// muzzleflash to be sent in next frame
		byte		hidden;				// hidden by sv_antiwallhack: 1=model removed, 2=entity removed
		vec3_t		hidden_origin;		// hidden origin
		int			hidden_framenum;	// Wave 2 A5: tick when hidden_origin was captured (expire after >2 ticks)
	} *entity_state;
	int				entity_state_count;

	// MH: entities hidden by sv_antiwallhack
#define MAX_HIDDEN_ENTITIES 32
	struct
	{
		int			entnum;
		int			framenum;
	} hidden_entities[MAX_HIDDEN_ENTITIES];

	// MH: framenum divisor
	int				framediv;

	// MH: frame entity states (replaces svs.client_entities/etc)
	uint32	 		num_entities;
	uint32 			next_entities;
	entity_state_t	*entities;
	int				invalid_entities;

	// MH: new entities (excluding players) in current frame
	int				new_entities;

	// MH: last layout message (to avoid sending duplicates)
	char			layout[KPX_MAX_LAYOUT];
	int				layout_unreliable;

	// MH: cl_maxfps cvar value
	int				cl_maxfps;

	// MH: connection quality
	float			quality;
	int				quality_acc;
	unsigned		lastcmd_time;

	// MH: recent usercmd delays
	int				cmd_delays[20];
	int				cmd_delayindex;
	int				cmd_lastinstant;

	// MH: demo recording
	char			demoname[MAX_QPATH];
	FILE			*demofile;
	unsigned		demostart;

	// MH: antilag
	int				antilag_time;
	int				antilag_head;
	antilag_state_t antilag_history[NUM_ANTILAG_HISTORY];
	antilag_state_t antilag_saved;

	/* security fields */
#if KINGPIN
	char			last_checked_skin[MAX_QPATH];
	char			last_checked_skin_result[MAX_QPATH];
#endif
	char			pending_userinfo[MAX_INFO_STRING];
	qboolean		has_pending_userinfo;
	uint32			userinfo_tokens;
	uint32			userinfo_last_ms;
	uint32			download_last_progress;
	uint32			state_time;
	int				tracked_spawncount;
	serverclient_state_t tracked_state;
	qboolean		verified;
	qboolean		nonce_verified;
	qboolean		client_connect_resent;
	qboolean		show_connect_pending;
	char			connect_country[32];
	char			handshake_nonce[16];
	uint32			unverified_pkt_tokens;
	uint32			unverified_pkt_last_ms;
	uint32			ctrl_cmd_tokens;
	uint32			ctrl_cmd_last_ms;
	uint32			str_cmd_tokens;
	uint32			str_cmd_last_ms;
	uint32			chat_tokens;
	uint32			chat_last_ms;
	uint32			chat_warn_last_ms;

	/* perf fields */
	int				vis_leafnum;
	int				vis_cluster;
	int				vis_area;
	int				vis_linkcount;
	vec3_t			vis_origin;
	byte			awh_last_corner[64];
	uint16			dirty_ents[64];
	int				num_dirty_ents;
	int				msg_ring_cursor;
	int64			rate_last_us;
	double			rate_tokens;
	int64			rate_ewma_us;
	double			rate_bps_ewma;

	/* Phase D KPNP v1 adapter slot (-1 for P32/P33 clients) */
	int				kpnp_slot;

	/* Wave 2 Netcode & Wire Contract fields */
	uint32			kpxnet_offered;		/* WC-1: negotiated mask offered in \x7Fp kpxnet */
	uint32			kpxnet_active;		/* WC-1: active mask armed ONLY after \x7Fp kpxack or clc_move_ext */
	int				kpxnet_dict_id;		/* C1a: client-acknowledged Zstd static dict id (0 or 1) */
	qboolean		has_cmd_seq;		/* WC-2: reset false in SV_New_f for clc_move_ext */
	uint32			last_executed_cmd_seq;
	int				interp_bias_ms;		/* B1: client render delay bias clamped [0..75] ms */
	qboolean		has_subtick_fire;	/* B3: exact sub-tick fire metadata for next shot */
	int				subtick_render_frame;
	int				subtick_render_offset_ms;
	float			subtick_pitch;
	float			subtick_yaw;

	int				ping_net_ms;		/* A1: trimmed-median 16-sample clean RTT (ms) */
	int				ping_samples[16];
	int				ping_sample_idx;
	int				ping_sample_count;
	int				ping_p95_ms;		/* A3.4: p95 RTT for non-KPX framediv promotion gate */
	int				jitter_p95_ms;		/* A3.4: p95 RTT delta for non-KPX framediv promotion gate */

	int				requested_fps;		/* A3.4: client-requested update rate before demotion */
	int				clean_delta_frames;	/* A3.4: consecutive clean delta frames for auto-promotion */
	int				promote_backoff_s;	/* A3.4: hysteresis backoff (10 -> 30 -> 60 s) */
	uint32			last_demote_ms;

#define SV_CMDQUEUE_MAX 32
	struct
	{
		usercmd_t	cmd;
		int			antilag_time;
		qboolean	has_subtick;
		int			subtick_render_frame;
		int			subtick_render_offset_ms;
		float		subtick_pitch;
		float		subtick_yaw;
		int64		arrival_us;
	} cmdqueue[SV_CMDQUEUE_MAX];
	int				cmdqueue_head;
	int				cmdqueue_count;
	float			cmd_headroom_ewma_ms;	/* B4 (CD-3): EWMA of post-drain commandMsec headroom */
	qboolean		clk_ewma_inited;
	int				clk_last_ppm;
	uint32			clk_last_sent_ms;		/* B4: throttle \x7Fp clk to <= 2 Hz */

#define SV_EVRED_SLOTS 8
	struct
	{
		uint16		id;
		byte		len;
		byte		data[32];
	} evred_prev[SV_EVRED_SLOTS];
	int				evred_prev_count;
	uint16			evred_next_id;
	byte			hitconf_seq;
} client_t;

Q_INLINE unsigned int SV_ClientUpdateBackup (const client_t *cl)
{
	return (cl && (cl->kpxnet_active & KPXNET_RING64)) ? KPX_UPDATE_BACKUP_MAX : UPDATE_BACKUP;
}

Q_INLINE unsigned int SV_ClientUpdateMask (const client_t *cl)
{
	return SV_ClientUpdateBackup (cl) - 1u;
}

// a client can leave the server in one of four ways:
// dropping properly by quiting or disconnecting
// timing out if no valid messages are received for timeout.value seconds
// getting kicked off by the server operator
// a program error, like an overflowed reliable buffer

//=============================================================================

// MAX_CHALLENGES is made large to prevent a denial
// of service attack that could cycle all of them
// out before legitimate users connected
#define	MAX_CHALLENGES	1024

typedef struct
{
	netadr_t	adr;
	int32		challenge;
	uint32	 	time;
} challenge_t;

#if !KINGPIN
//extra struct for server-private entity information
typedef struct
{
	int32	solid2;
} sventity_t;
#endif

typedef struct
{
	qboolean	initialized;				// sv_init has completed
	int			realtime;					// always increasing, no clamping, etc

	char		mapcmd[MAX_TOKEN_CHARS];	// ie: *intro.cin+base 

	int			spawncount;					// incremented each server start
											// used to check late spawns

	client_t	*clients;					// [maxclients->value];

	int			last_heartbeat;

	challenge_t	challenges[MAX_CHALLENGES];	// to prevent invalid IPs from connecting

	// serverrecord values
	FILE		*demofile;
	sizebuf_t	demo_multicast;
	byte		demo_multicast_buf[MAX_MSGLEN];

	// rate limit status requests
	ratelimit_t	ratelimit_status;
	ratelimit_t	ratelimit_badrcon;

	//crazy stats :)
#ifndef NPROFILE
	unsigned long		proto35BytesSaved;
	unsigned long		proto35CompressionBytes;
	unsigned long		r1q2OptimizedBytes;
	unsigned long		r1q2CustomBytes;
	unsigned long		r1q2AttnBytes;
#endif

#if !KINGPIN
	sventity_t			entities[MAX_EDICTS];
#endif

	int					game_features;
	qboolean			kpx_game_ex;
	int					kpx_client_pmove_ex_offset;
	void				(EXPORT *kpx_set_level_mode) (qboolean kpx_active, const kpx_game_limits_t *limits);
	kpx_game_limits_t	kpx_ext_limits;
	kpx_game_limits_t	kpx_stock_limits;
	kpx_caps_t			kpx_caps;
	uint32				last_human_disconnect_time;
	qboolean			idle_active;
} server_static_t;

extern	cvar_t	*sv_ratelimit_status;

//=============================================================================

extern	netadr_t	net_from;
extern	sizebuf_t	net_message;

extern	netadr_t	master_adr[MAX_MASTERS];	// address of the master server

extern	server_static_t	svs;				// persistant server info
extern	server_t		sv;					// local server

extern	cvar_t		*sv_paused;
extern	cvar_t		*maxclients;
extern	cvar_t		*sv_noreload;			// don't reload level state when reentering
#if !KINGPIN
extern	cvar_t		*sv_airaccelerate;		// don't reload level state when reentering
#endif
											// development tool
extern	cvar_t		*sv_max_download_size;
#if !KINGPIN
extern	cvar_t		*sv_downloadserver;
#endif

// MH: new option combining sv_nc_visibilitycheck & sv_nc_clientsonly
extern	cvar_t		*sv_antiwallhack;

extern	cvar_t		*sv_enforcetime;

extern	cvar_t		*sv_randomframe;

#if !KINGPIN
extern	cvar_t		*sv_nc_kick;
extern	cvar_t		*sv_nc_announce;
extern	cvar_t		*sv_filter_nocheat_spam;
#endif

extern	cvar_t		*sv_recycle;
#if !KINGPIN
extern	cvar_t		*sv_strafejump_hack;
#endif

extern	cvar_t		*sv_allow_map;
extern	cvar_t		*sv_allow_unconnected_cmds;

extern	cvar_t		*sv_mapdownload_denied_message;
extern	cvar_t		*sv_mapdownload_ok_message;
#if KINGPIN
extern	cvar_t		*sv_pakdownload_message;
#endif

#if !KINGPIN
extern	cvar_t		*sv_new_entflags;
#endif

extern	cvar_t		*sv_validate_playerskins;

extern	cvar_t		*sv_idlekick;

extern	cvar_t		*sv_entity_inuse_hack;

extern	cvar_t		*timeout;
extern	cvar_t		*sv_download_refuselimit;

extern	cvar_t		*sv_download_drop_file;
extern	cvar_t		*sv_download_drop_message;

extern	cvar_t		*sv_msecs;

extern	cvar_t		*sv_blackhole_mask;
extern	cvar_t		*sv_badcvarcheck;

extern	cvar_t		*sv_rcon_showoutput;

extern	client_t	*sv_client;
extern	client_t	*sv_thinking_client;
extern	edict_t		*sv_player;

extern	cvar_t		*sv_enhanced_setplayer;

extern	cvar_t		*sv_format_string_hack;

extern	cvar_t		*sv_lag_stats;
#if !KINGPIN
extern	cvar_t		*sv_func_plat_hack;
#endif
extern	cvar_t		*sv_max_packetdup;

#if !KINGPIN
extern	cvar_t		*sv_max_player_updates;
#endif

extern	cvar_t		*sv_disconnect_hack;

#if !KINGPIN
extern	cvar_t		*sv_interpolated_pmove;
#endif

extern	cvar_t		*sv_global_master;

extern	cvar_t	*allow_download;
extern	cvar_t	*allow_download_players;
extern	cvar_t	*allow_download_models;
extern	cvar_t	*allow_download_sounds;
extern	cvar_t	*allow_download_maps;
extern	cvar_t	*allow_download_pics;
#if KINGPIN
extern	cvar_t	*allow_download_paks;
#else
extern	cvar_t	*allow_download_textures;
extern	cvar_t	*allow_download_others;
#endif

// MH: for cl_maxfps checks
extern cvar_t	*sv_maxpps;
extern cvar_t	*sv_minpps;

// MH: disable fov zooming
extern cvar_t	*sv_no_zoom;

// MH: antilag
extern cvar_t	*sv_antilag;
extern cvar_t	*sv_antilagspec;

// MH: GeoIP database
extern cvar_t	*sv_geoipdb;

#if KINGPIN
// MH: compression level
extern cvar_t	*sv_compress;

// MH: compression level for downloads
extern cvar_t	*sv_compress_downloads;

// MH: pre-cache downloads to the system file cache
extern cvar_t	*sv_download_precache;

// MH: upstream bandwidth available
extern cvar_t	*sv_bandwidth;

// MH: underwater sound
extern cvar_t	*sv_underwater_sound;

/* security cvars */
extern cvar_t	*sv_download_cache_maxmb;
extern cvar_t	*sv_download_maxrate;
#endif

//===========================================================

//client->notes

#define NOTE_CLIENT_NOCHEAT 0x1
#define	NOTE_OVERFLOWED		0x2
#define	NOTE_OVERFLOW_DONE	0x4
#define	NOTE_DROPME			0x8
#define	NOTE_NAMECLASH		0x10 // MH: name was changed due to a clash

//
// sv_main.c
//
//void SV_FinalMessage (const char *message, qboolean reconnect);
void SV_DropClient (client_t *drop, qboolean notify);
void SV_KickClient (client_t *cl, const char /*@null@*/*reason, const char /*@null@*/*cprintf);

int EXPORT SV_ModelIndex (const char *name);
int EXPORT SV_SoundIndex (const char *name);
int EXPORT SV_ImageIndex (const char *name);

#if KINGPIN
int EXPORT SV_SkinIndex (int modelindex, const char *name);
#endif

void SV_WriteClientdataToMessage (client_t *client, sizebuf_t *msg);

void SV_ExecuteUserCommand (char *s);
void SV_ClientThink (client_t *cl, usercmd_t *cmd);
void SV_UpdateUserinfo (client_t *cl, qboolean notifyGame);
qboolean SV_UserinfoValidate (const char *userinfo);
void SV_InitOperatorCommands (void);
void SV_AutoRecordOnMapStart (void);
void SV_AutoRecordCheckHumans (void);
int SV_CountHumanPlayers (void);
int SV_CountInDllBots (void);
void SV_EnterIdle (void);
void SV_ExitIdle (void);
qboolean SV_IsBotClientName (const char *name);

void SV_SendServerinfo (client_t *client);
void SV_UserinfoChanged (client_t *cl);

void SV_CleanClient (client_t *drop);

//void SV_UpdateUserinfo (client_t *cl, qboolean notifyGame);

extern cvar_t	*sv_filter_q3names;
extern cvar_t	*sv_filter_userinfo;
extern cvar_t	*sv_filter_stringcmds;

extern cvar_t	*sv_allownodelta;
extern cvar_t	*sv_deny_q2ace;

extern cvar_t	*sv_gamedebug;

extern cvar_t	*sv_calcpings_method;
#if !KINGPIN
extern cvar_t	*sv_optimize_deltas;

extern cvar_t	*sv_disallow_download_sprites_hack;
#endif

extern cvar_t	*sv_fps;

/* Wave 2 individually cvar-toggleable netcode & wire contract cvars */
extern cvar_t	*sv_antilag_force_engine;
extern cvar_t	*sv_packetdup_adaptive;
extern cvar_t	*sv_ent_priority;
extern cvar_t	*sv_ratedrop_reliable;
extern cvar_t	*sv_updaterate_promote;
extern cvar_t	*sv_rate_fix_legacy;
extern cvar_t	*sv_enforcetime_burst;
extern cvar_t	*sv_cmdqueue;
extern cvar_t	*sv_antiwallhack_peeker;
extern cvar_t	*sv_nodelta_lean;
extern cvar_t	*sv_download_global_maxrate;
extern cvar_t	*sv_kpxnet;
extern cvar_t	*sv_clock_feedback;
extern cvar_t	*sv_event_redundancy;

uint32	SV_KpxNetEnabledMask (void);
int64	SV_PumpDeferredDups (int64 now_us);
void	SV_DrainCommandQueues (int64 tick_deadline_us);
void	SV_SendHitConfirm (client_t *cl, byte flags, uint16 dmg, byte weapon_id);
void	SV_SendBinaryCradar (client_t *cl, int16 yaw_q4, uint16 range_u, uint32 rflags, int blip_count, const byte *blips_7b);
void	SV_UpdateMoverTrack (void);
void	SV_ResetMoverTrack (void);
void	SV_WriteMoversForClient (client_t *client, sizebuf_t *msg);

//void Master_Heartbeat (void);
//void Master_Packet (void);

//
// sv_init.c
//
void SV_InitGame (void);
void SV_Map (qboolean attractloop, const char *levelstring, qboolean loadgame);

//qboolean CheckUserInfoFields (char *userinfo);

extern cvar_t *hostname;
extern int server_port;

#ifdef _WIN32
void Sys_UpdateConsoleBuffer (void);
#ifdef DEDICATED_ONLY
void Sys_InstallService(char *servername, char *cmdline);
void Sys_DeleteService (char *servername);
#endif
void Sys_EnableTray (void);
void Sys_DisableTray (void);
void Sys_Minimize (void);
void Sys_Title (char *title);

void Sys_AcquireConsoleMutex (void);
void Sys_ReleaseConsoleMutex (void);

extern cvar_t	*win_priority;
#endif

void Blackhole (netadr_t *from, qboolean isAutomatic, int mask, int method, const char *fmt, ...) __attribute__ ((format (printf, 5, 6)));

//
// sv_phys.c
//
//void SV_PrepWorldFrame (void);

//
// sv_send.c
//
typedef enum {RD_NONE, RD_CLIENT, RD_PACKET, RD_CLIENTNUM = 0x100} redirect_t; // MH: RD_CLIENTNUM = client number base

//r1: since this is only used for rcon now, why not throw the data into one
//    huge damn packet (avoids reassembly issues on client putting the data
//    in the wrong order (smaller packets arrive faster etc))
#define	SV_OUTPUTBUF_LENGTH	(MAX_MSGLEN - 16)

extern	char	sv_outputbuf[SV_OUTPUTBUF_LENGTH];

void SV_FlushRedirect (int sv_redirected, char *outputbuf);

//void SV_DemoCompleted (void);
void SV_SendClientMessages (void);

void EXPORT SV_Multicast (vec3_t /*@null@*/origin, multicast_t to);
#if KINGPIN
qboolean SV_IsKPXPatchMsg (const byte *data, int len);
qboolean SV_ClientAcceptsKPXPatch (const client_t *cl);
void SV_SendKPXOptionsToClient (client_t *cl);
void SV_CheckKPXOptionsSync (void);
void SV_ItemTimers_Reset (void);
void SV_ItemTimers_Purge (void);
void SV_ItemTimers_RunFrame (void);
void SV_ItemTimers_SyncClient (client_t *cl);
void SV_Send_PurgeTransient (void);
void SV_Vote_Init (void);
void SV_Vote_Reset (void);
void SV_Vote_OnMapLoaded (void);
void SV_Vote_PurgeTransient (void);
void SV_Vote_Frame (void);
void SV_Vote_ClientBegin (client_t *cl);
void SV_Vote_ClientDrop (client_t *cl);
qboolean SV_Vote_HandlePatchCmd (client_t *cl);
qboolean SV_Vote_HandleClientCmd (client_t *cl);
qboolean SV_Vote_TextMenuActive (const client_t *cl);
qboolean SV_Vote_PendingEmptyReset (void);
#endif
void EXPORT SV_StartSound (vec3_t origin, edict_t *entity, int channel,
					int soundindex, float volume,
					float attenuation, float timeofs);

void SV_ClientPrintf (client_t *cl, int level, const char *fmt, ...) __attribute__ ((format (printf, 3, 4)));
void SV_BroadcastPrintf (int level, const char *fmt, ...) __attribute__ ((format (printf, 2, 3)));
void SV_BroadcastCommand (const char *fmt, ...) __attribute__ ((format (printf, 1, 2)));

//sizebuf_t *MSGQueueAlloc (client_t *cl, int size, byte type);
//void SV_AddMessageQueue (client_t *client, int extrabytes);
void SV_AddMessage (client_t *cl, qboolean reliable);
//void SV_AddMessageSingle (client_t *cl, qboolean reliable);

void SV_WriteReliableMessages (client_t *client, int buffSize);

void SV_ClearMessageList (client_t *client);

//
// sv_user.c
//
void SV_Nextserver (void);
void SV_ExecuteClientMessage (client_t *cl);

// MH: set client's update rate
void SetClientUpdateRate(client_t *cl, int fps);

// MH: close a download
void SV_CloseDownload(client_t *cl);

#if KINGPIN
qboolean CheckCachedDownload(download_t *download);
void ClearCachedDownloads(void);
void SV_ReapDownloadCache(void);
void SV_ShutdownDownloadCache(void);
void PushDownload (client_t *cl, qboolean start);
int GetDownloadRate(void);
int SV_GetDownloadRateForClient (const client_t *cl);
qboolean SV_DownloadShouldCompress (const char *name, int remaining_bytes);
void SV_PumpReadyDownloads (void);
extern int sv_active_dlcache_clients;
#endif

//
// sv_ccmds.c
//
void SV_ReadLevelFile (void);

// MH: client demo
void SV_WriteClientDemoServerData (client_t *client);
void SV_WriteClientDemoMessage (client_t *client, int length, const byte *data);

//
// sv_ents.c
//
void SV_WriteFrameToClient (client_t *client, sizebuf_t *msg);
void SV_RecordDemoMessage (void);
void SV_BuildClientFrame (client_t *client);
void SV_Ents_PurgeTransient (void);
void SV_World_PurgeTransient (void);


void SV_Error (const char *error, ...) __attribute__ ((format (printf, 1, 2)));

//
// sv_game.c
//
extern	game_export_t	*ge;

qboolean EXPORT PF_inPVS (vec3_t p1, vec3_t p2);
qboolean EXPORT PF_inPHS (vec3_t p1, vec3_t p2);

void SV_InitGameProgs (void);
void SV_ShutdownGameProgs (void);
void SV_InitEdict (edict_t *e);
void SV_FreeLevelBuffers (void);
void SV_AllocLevelBuffers (qboolean kpx_active);
qboolean SV_MapRequiresKPX (server_state_t serverstate, const char **out_reason);
void SV_GetClientPmoveEx (const edict_t *ent, int out_origin[3], int out_velocity[3]);
qboolean SV_IsBlockedDownloadExt (const char *name);
qboolean SV_ParseModStackPath (const char *path, char *moddir, int moddir_size, const char **relpath_out);

//
// sv_antilag.c
//
void AntiLag_Update();
void AntiLag_Start(edict_t *ent, qboolean useping);
void AntiLag_Finish(trace_t *tr);

//============================================================

//
// high level object sorting to reduce interaction tests
//

void SV_ClearWorld (void);
// called after the world model has been loaded, before linking any entities

void EXPORT SV_UnlinkEdict (edict_t *ent);
// call before removing an entity, and before trying to move one,
// so it doesn't clip against itself

void EXPORT SV_LinkEdict (edict_t *ent);
// Needs to be called any time an entity changes origin, mins, maxs,
// or solid.  Automatically unlinks if needed.
// sets ent->v.absmin and ent->v.absmax
// sets ent->leafnums[] for pvs determination even if the entity
// is not solid

int EXPORT SV_AreaEdicts (vec3_t mins, vec3_t maxs, edict_t **list, int maxcount, int areatype);
// fills in a table of edict pointers with edicts that have bounding boxes
// that intersect the given area.  It is possible for a non-axial bmodel
// to be returned that doesn't actually intersect the area on an exact
// test.
// returns the number of pointers filled in
// ??? does this always return the world?

//===================================================================

//
// functions that interact with everything apropriate
//
int EXPORT SV_PointContents (vec3_t p);
// returns the CONTENTS_* value from the world at the given point.
// Quake 2 extends this to also check entities, to allow moving liquids


trace_t EXPORT SV_Trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, edict_t *passedict, int contentmask);
// mins and maxs are relative

// if the entire move stays in a solid volume, trace.allsolid will be set,
// trace.startsolid will be set, and trace.fraction will be 0

// if the starting point is in a solid, it will be allowed to move out
// to an open area

// passedict is explicitly excluded from clipping checks (normally NULL)

void Sys_InitDlMutex (void);
void Sys_FreeDlMutex (void);
void Sys_AcquireDlMutex (void);
void Sys_ReleaseDlMutex (void);

//r1: blackholes
typedef struct blackhole_s blackhole_t;

struct blackhole_s
{
	blackhole_t		*next;
	uint32			ip;
	uint32			mask;
	// MH: the above must match netblock_s
	int				method;
	char			reason[128];
	ratelimit_t		ratelimit;

	/* security fields */
	qboolean		is_auto;
	uint32			expire_time;
	uint32			last_hit;
};

typedef struct netblock_s netblock_t;

struct netblock_s
{
	netblock_t		*next;
	uint32			ip;
	uint32			mask;
};

#define	BLACKHOLE_SILENT	0
#define	BLACKHOLE_MESSAGE	1

#define CVARBAN_KICK		1
#define CVARBAN_BLACKHOLE	2
#define	CVARBAN_LOGONLY		3
#define	CVARBAN_MESSAGE		4
#define	CVARBAN_STUFF		5
#define	CVARBAN_EXEC		6

extern blackhole_t blackholes;

typedef struct banmatch_s banmatch_t;

struct banmatch_s
{
	banmatch_t	*next;
	char		*matchvalue;
	char		*message;
	int			blockmethod;
};

typedef struct varban_s varban_t;

struct varban_s
{
	varban_t	*next;
	char		*varname;
	banmatch_t	match;
};

extern	varban_t	cvarbans;
extern	varban_t	userinfobans;

qboolean SV_UserInfoBanned (client_t *cl);
void UserinfoBanDrop (const char *key, const banmatch_t *ban, const char *result);
const banmatch_t *SV_CheckUserinfoBans (char *userinfo, char *key);
const banmatch_t *VarBanMatch (varban_t *bans, const char *var, const char *result);

extern	cvar_t	*sv_max_traces_per_frame;
extern	unsigned int		sv_tracecount;

qboolean StringIsNumeric (const char *s);
uint32 CalcMask (int32 bits);

// MH: IP and mask to string
char *IPMaskToString(uint32 ip, uint32 mask);

extern netblock_t	blackhole_exceptions;

// MH: dead r1ch.net anticheat stuff removed

void SV_ClientBegin (client_t *cl);
void SV_SendPlayerUpdates (int msec_to_next_frame);

extern cvar_t	*g_features;
#if KINGPIN
extern cvar_t	*sv_modstack_notice;
extern cvar_t	*sv_ragdoll_tuning;
extern cvar_t	*sv_require_kpx;
extern cvar_t	*sv_kpx_force;
extern cvar_t	*sv_kpx_advertise;
extern cvar_t	*sv_auto_balance;
extern cvar_t	*sv_autorecord;
extern cvar_t	*sv_autorecord_max;
extern cvar_t	*g_idle;
extern cvar_t	*sv_autoidle;
#endif

// server is able to read clientNum field from gclient_s struct and hide appropriate entity from client
// game DLL fills clientNum with useful information (current POV index)
#define GMF_CLIENTNUM   1

// game DLL always sets 'inuse' flag properly allowing the server to reject entities quickly
#define GMF_PROPERINUSE 2

// server will set '\mvdspec\<version>' key/value pair in userinfo string if (and only if) client is dummy MVD client (this client represents all MVD spectators and is needed for scoreboard support, etc)
#define GMF_MVDSPEC     4

// inform game DLL of disconnects between level changes
#define GMF_WANT_ALL_DISCONNECTS 8

#if KINGPIN
#define GMF_CLIENTPOV		GMF_CLIENTNUM

// server is able to read team field from gclient_s struct to include in Gamespy status request replies
#define GMF_CLIENTTEAM		0x100

// server is able to read noents field from gclient_s struct to send no entities to client
#define GMF_CLIENTNOENTS	0x200
#endif

// MH: inform game DLL of client's country in ClientConnect userinfo
#if KINGPIN
#define GMF_WANT_COUNTRY	0x400
#else
#define GMF_WANT_COUNTRY	0x200 // 0x400 conflicts with q2pro's GMF_ENHANCED_SAVEGAMES
#endif

// MH: game supports variable server FPS (sv_fps) and wants framerate gclient_s field
#define GMF_VARIABLE_FPS	0x800

#include "sv_security.h"
#include "sv_perf.h"
#include "sv_codec.h"
