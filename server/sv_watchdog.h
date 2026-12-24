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
// sv_watchdog.h -- single-binary self-supervising watchdog (--watchdog / --fleet)

#ifndef SV_WATCHDOG_H
#define SV_WATCHDOG_H

#include "../game/q_shared.h"

#define WD_SHM_MAGIC				0x4B505744u	/* 'KPWD' */
#define WD_SHM_VERSION				1u

#define WD_EXIT_CLEAN				0
#define WD_EXIT_RESTART				42

#define WD_MAX_SERVERS				32
#define WD_LOG_RING_LINES			64
#define WD_LOG_RING_LINE_LEN		160

#define WD_DEFAULT_HANG_TIMEOUT_S	15
#define WD_DEFAULT_LOAD_TIMEOUT_S	45
#define WD_DEFAULT_IDLE_WAKE_MS		300000ULL	/* 5-min Master heartbeat idle window */
#define WD_DEFAULT_MAX_DUMPS		20
#define WD_HEALTHY_RESET_MS			120000ULL	/* reset backoff/poison after 120s healthy */
#define WD_POISON_CRASH_THRESHOLD	2			/* 2x consecutive same-map -> fallback */

typedef enum
{
	WD_STATE_BOOTING = 0,
	WD_STATE_LOADING = 1,
	WD_STATE_RUNNING = 2,
	WD_STATE_IDLE = 3,
	WD_STATE_SHUTTING_DOWN = 4
} wd_state_t;

typedef enum
{
	WD_CTL_NONE = 0,
	WD_CTL_QUIT = 1,			/* graceful clean quit (exit 0) */
	WD_CTL_RELOAD_EXIT = 2		/* graceful svc_reconnect + exit 42 (0s respawn) */
} wd_ctl_cmd_t;

typedef enum
{
	WD_RELOAD_WHEN_EMPTY = 0,
	WD_RELOAD_IMMEDIATE = 1
} wd_reload_policy_t;

typedef enum
{
	WD_RSS_OK = 0,
	WD_RSS_SOFT_EXCEEDED = 1,
	WD_RSS_HARD_EXCEEDED = 2
} wd_rss_status_t;

typedef enum
{
	WD_STARTUP_DIRECT = 0,		/* run server directly without supervisor */
	WD_STARTUP_WATCHDOG = 1,	/* single-server self-supervising watchdog (default) */
	WD_STARTUP_FLEET = 2,		/* --fleet <ini> multi-server supervisor */
	WD_STARTUP_CTL = 3			/* --ctl <cmd> control client */
} wd_startup_mode_t;

/*
 * Shared-memory heartbeat & crash breadcrumb block (1 per supervised worker).
 * Worker writes heartbeat/log fields; supervisor reads them and writes ctl_cmd.
 */
typedef struct wd_heartbeat_s
{
	uint32			magic;
	uint32			version;
	uint32			worker_pid;
	volatile int32	state;					/* wd_state_t */
	volatile int32	ctl_cmd;				/* wd_ctl_cmd_t written by supervisor */
	volatile int32	exit_code_hint;			/* set on clean/intentional worker exit */

	volatile uint64	monotonic_ms;			/* last beat timestamp (ms) */
	volatile uint64	next_expected_wake_ms;	/* non-zero in WD_STATE_IDLE (now + 300000) */
	volatile uint32	frame_num;

	volatile int32	human_players;			/* excludes in-DLL/socket bots */
	volatile int32	total_clients;
	volatile int32	active_downloads;
	volatile uint32	rss_kb;
	volatile uint16	listen_port;			/* actual bound UDP port */
	uint16			reserved_pad;

	/* Tier C crash handoff fields (filled by worker exception/signal handler) */
	volatile int32	crash_pending;
	volatile uint32	crash_code;
	volatile uint32	crash_thread_id;
	volatile uint64	crash_ep_addr;			/* Win32 EXCEPTION_POINTERS* in worker VA */

	char			server_id[64];
	char			current_map[64];
	char			last_stage[64];

	/* Circular log ring for post-mortem reports */
	volatile uint32	log_seq;
	char			log_ring[WD_LOG_RING_LINES][WD_LOG_RING_LINE_LEN];
} wd_heartbeat_t;

/*
 * Per-server configuration parsed from --watchdog args or --fleet servers.ini
 */
typedef struct wd_server_cfg_s
{
	char				id[64];
	qboolean			enabled;
	char				basedir[260];
	char				gamedir[64];
	char				ip[64];
	int					port;
	char				args[1024];
	char				fallback_map[64];
	char				geoipdb[260];
	char				crash_dir[260];
	int					hang_timeout_s;
	int					load_timeout_s;
	int					udp_probe_s;
	int					max_rss_mb;
	int					soft_rss_mb;
	int					max_crash_dumps;
	wd_reload_policy_t	hot_reload_policy;
	uint32				cpu_affinity;
	int					priority;			/* -1 low, 0 normal, 1 high */
	qboolean			headless;			/* true: -headless / CREATE_NO_WINDOW / nostdin */
} wd_server_cfg_t;

typedef struct wd_fleet_cfg_s
{
	int					count;
	char				ctl_pipe[128];
	char				default_crash_dir[260];
	char				default_geoipdb[260];
	wd_server_cfg_t		servers[WD_MAX_SERVERS];
} wd_fleet_cfg_t;

/*
 * Pure state-machine tracking per supervised server instance
 */
typedef struct wd_instance_logic_s
{
	int					consecutive_crashes;
	int					same_map_crashes;
	char				last_crash_map[64];
	qboolean			use_fallback_map;
	uint64				start_ms;
	uint64				next_restart_ms;
	qboolean			pending_reload;
	qboolean			pending_stop;
	qboolean			stopped_cleanly;
} wd_instance_logic_t;

/*
 * Pure portable helpers (directly unit-testable in tests/test_watchdog.c)
 */
void			WD_DefaultServerCfg (wd_server_cfg_t *cfg, const char *id);
qboolean		WD_ParseFleetINIString (const char *text, wd_fleet_cfg_t *out, char *errbuf, size_t errlen);
qboolean		WD_ParseFleetINIFile (const char *path, wd_fleet_cfg_t *out, char *errbuf, size_t errlen);
qboolean		WD_ServerCfgChanged (const wd_server_cfg_t *a, const wd_server_cfg_t *b);

uint32			WD_ComputeBackoffMs (int consecutive_crashes);
qboolean		WD_ShouldResetHealth (uint64 start_ms, uint64 now_ms);
void			WD_LogicOnExit (wd_instance_logic_t *logic, int exit_code, const char *current_map, uint64 now_ms);
qboolean		WD_CheckHang (const wd_heartbeat_t *hb, const wd_server_cfg_t *cfg, uint64 start_ms, uint64 now_ms);
wd_rss_status_t	WD_CheckRSS (uint32 rss_kb, const wd_server_cfg_t *cfg);
qboolean		WD_ShouldReloadNow (wd_reload_policy_t policy, int human_players);
void				WD_BuildArgsWithMap (const char *base_args, const char *override_map, char *out, size_t outlen);
wd_startup_mode_t	WD_ClassifyStartupArgs (int argc, char **argv, qboolean is_debugger,
						const char **out_fleet_path, const char **out_ctl_cmd,
						const char **out_ctl_pipe, qboolean *out_force_watchdog);
void				WD_BuildSingleServerCfg (int argc, char **argv, uint32 self_pid,
						wd_server_cfg_t *out_cfg, char *out_ctl_pipe, size_t pipe_len);

/* Crash dump retention (prunes oldest matching files beyond max_dumps) */
int				WD_PruneCrashDumps (const char *crash_dir, const char *prefix, int max_dumps);

/*
 * Entrypoints hooked from win32/sys_win.c, linux/sys_linux.c, server/sv_main.c, qcommon/common.c
 */
qboolean		WD_MaybeRunSupervisor (int argc, char **argv, int *out_exit_code);
void			WD_WorkerPreInit (int argc, char **argv);
void			WD_WorkerInit (void);
void			WD_WorkerShutdown (int exit_code);
qboolean		WD_WorkerIsActive (void);
void			WD_WorkerSetStage (const char *stage);
void			WD_WorkerBeat (qboolean is_idle, int num_humans, int total_clients, int active_downloads, const char *mapname, uint32 frame_num);
wd_ctl_cmd_t	WD_WorkerPollControl (void);
void			WD_LogRingAppend (const char *msg);
void			WD_RegisterCommands (void);

/* Tier A ERR_DROP recovery helper (called from qcommon/common.c) */
qboolean		WD_TierA_OnErrDrop (const char *failed_map, char *out_reload_map, size_t out_len, qboolean *should_exit_to_sup);
void			WD_TierA_NoteHealthyTick (void);

/*
 * Platform abstraction (implemented in sv_watchdog_win.c / sv_watchdog_linux.c)
 */
typedef struct wd_plat_proc_s wd_plat_proc_t;
typedef struct wd_plat_shm_s wd_plat_shm_t;

uint64			WD_Plat_MonotonicMs (void);
void			WD_Plat_SleepMs (uint32 ms);
uint32			WD_Plat_GetSelfPid (void);
uint32			WD_Plat_GetSelfRssKb (void);
qboolean		WD_Plat_GetSelfExePath (char *out, size_t outlen);
qboolean		WD_Plat_GetFileMtime (const char *path, int64 *out_mtime);
void			WD_Plat_EnsureDir (const char *path);
qboolean		WD_Plat_IsDebuggerAttached (void);
qboolean		WD_Plat_IsLaunchedHidden (void);

wd_plat_shm_t	*WD_Plat_ShmCreate (const char *name, wd_heartbeat_t **out_ptr);
wd_plat_shm_t	*WD_Plat_ShmOpen (const char *name, wd_heartbeat_t **out_ptr);
void			WD_Plat_ShmClose (wd_plat_shm_t *shm, qboolean unlink_backing);

qboolean		WD_Plat_SupInit (const char *ctl_pipe_name);
void			WD_Plat_SupShutdown (void);
qboolean		WD_Plat_SupPollReload (void);
qboolean		WD_Plat_SupPollStop (void);
void			WD_Plat_SupNotifyReady (const char *status_msg);
void			WD_Plat_SupNotifyStatus (const char *status_msg);
void			WD_Plat_SupNotifyStopping (void);
qboolean		WD_Plat_SendControl (const char *ctl_pipe_name, const char *cmd);

wd_plat_proc_t	*WD_Plat_SpawnWorker (const char *exe_path, const wd_server_cfg_t *cfg, const char *shm_name, const char *override_map);
qboolean		WD_Plat_PollWorkerExit (wd_plat_proc_t *proc, int *out_exit_code);
void			WD_Plat_WakeWorker (wd_plat_proc_t *proc, const wd_server_cfg_t *cfg, const wd_heartbeat_t *hb, wd_ctl_cmd_t cmd);
void			WD_Plat_KillWorker (wd_plat_proc_t *proc);
void			WD_Plat_FreeWorker (wd_plat_proc_t *proc);
uint32			WD_Plat_GetWorkerPid (wd_plat_proc_t *proc);
qboolean		WD_Plat_CaptureDump (wd_plat_proc_t *proc, const wd_heartbeat_t *hb, const char *crash_dir, const char *server_id, const char *reason);

qboolean		WD_Plat_UdpPingProbe (const char *ip, int port, int timeout_ms);
void			WD_Plat_WorkerInstallCrashHandler (wd_heartbeat_t *hb, const char *crash_dir, const char *server_id);
void			WD_Plat_WorkerPrepareSilent (void);
void			WD_Plat_GetCleanArgs (int *argc, char ***argv);

#endif /* SV_WATCHDOG_H */
