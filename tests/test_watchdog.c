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
/*
 * tests/test_watchdog.c -- standalone C unit tests for server/sv_watchdog.c
 *
 * Build (Win32 MSVC x86):
 *   cl /nologo /W3 /WX /O2 /I. /Izlib /DKINGPIN /DDEDICATED_ONLY /DWIN32 /DNDEBUG \
 *      /DWD_UNIT_TEST_ONLY /D_CRT_SECURE_NO_WARNINGS \
 *      tests/test_watchdog.c server/sv_watchdog.c /Fe:test_watchdog.exe
 *
 * Build (Linux GCC -m32):
 *   gcc -m32 -std=gnu99 -O2 -Wall -Wextra -Werror -I. -DKINGPIN -DDEDICATED_ONLY \
 *      -DLINUX -DNDEBUG -DWD_UNIT_TEST_ONLY \
 *      tests/test_watchdog.c server/sv_watchdog.c -o test_watchdog
 */

#include "../server/sv_watchdog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <sys/utime.h>
#include <process.h>
#define WD_MKDIR(p) _mkdir(p)
#define WD_RMDIR(p) _rmdir(p)
#define WD_UTIME(p, t) _utime((p), (t))
#define WD_UTIMBUF struct _utimbuf
#define WD_GETPID() ((unsigned)_getpid())
#else
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#define WD_MKDIR(p) mkdir((p), 0755)
#define WD_RMDIR(p) rmdir(p)
#define WD_UTIME(p, t) utime((p), (t))
#define WD_UTIMBUF struct utimbuf
#define WD_GETPID() ((unsigned)getpid())
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) \
	do { \
		if (cond) { \
			g_pass++; \
		} else { \
			g_fail++; \
			fprintf (stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		} \
	} while (0)

static void test_backoff_and_health (void)
{
	wd_instance_logic_t logic;

	CHECK (WD_ComputeBackoffMs (0) == 0u, "backoff(0) == 0");
	CHECK (WD_ComputeBackoffMs (1) == 200u, "backoff(1) == 200ms");
	CHECK (WD_ComputeBackoffMs (2) == 1000u, "backoff(2) == 1s");
	CHECK (WD_ComputeBackoffMs (3) == 2000u, "backoff(3) == 2s");
	CHECK (WD_ComputeBackoffMs (4) == 5000u, "backoff(4) == 5s");
	CHECK (WD_ComputeBackoffMs (5) == 15000u, "backoff(5) == 15s");
	CHECK (WD_ComputeBackoffMs (6) == 30000u, "backoff(6) == 30s");
	CHECK (WD_ComputeBackoffMs (7) == 60000u, "backoff(7) == 60s cap");
	CHECK (WD_ComputeBackoffMs (20) == 60000u, "backoff(20) == 60s cap");

	CHECK (!WD_ShouldResetHealth (1000ULL, 120999ULL), "health reset false < 120s");
	CHECK (WD_ShouldResetHealth (1000ULL, 121000ULL), "health reset true == 120s");
	CHECK (WD_ShouldResetHealth (1000ULL, 500000ULL), "health reset true > 120s");
	CHECK (!WD_ShouldResetHealth (5000ULL, 4000ULL), "health reset false on wrap/backwards");

	/* Clean exit 0 stops supervising cleanly */
	memset (&logic, 0, sizeof(logic));
	WD_LogicOnExit (&logic, WD_EXIT_CLEAN, "kpdm1", 10000ULL);
	CHECK (logic.stopped_cleanly, "exit 0 sets stopped_cleanly");
	CHECK (logic.consecutive_crashes == 0, "exit 0 keeps consecutive_crashes == 0");

	/* Intentional reload exit 42 -> 0ms instant respawn, resets streaks */
	memset (&logic, 0, sizeof(logic));
	logic.consecutive_crashes = 4;
	logic.same_map_crashes = 2;
	logic.use_fallback_map = true;
	WD_LogicOnExit (&logic, WD_EXIT_RESTART, "kpdm2", 20000ULL);
	CHECK (!logic.stopped_cleanly, "exit 42 does not stop");
	CHECK (logic.consecutive_crashes == 0, "exit 42 resets consecutive_crashes");
	CHECK (logic.same_map_crashes == 0, "exit 42 resets same_map_crashes");
	CHECK (!logic.use_fallback_map, "exit 42 clears use_fallback_map");
	CHECK (logic.next_restart_ms == 20000ULL, "exit 42 schedules immediate 0ms respawn");
}

static void test_poison_map_and_args (void)
{
	wd_instance_logic_t logic;
	char out[512];

	memset (&logic, 0, sizeof(logic));

	/* 1st crash on kpdm2 -> keep map, 200ms backoff */
	WD_LogicOnExit (&logic, 139, "kpdm2", 10000ULL);
	CHECK (logic.consecutive_crashes == 1, "1st crash consecutive_crashes == 1");
	CHECK (logic.same_map_crashes == 1, "1st crash same_map_crashes == 1");
	CHECK (!logic.use_fallback_map, "1st crash does not engage fallback map yet");
	CHECK (logic.next_restart_ms == 10200ULL, "1st crash schedules +200ms");

	/* 2nd consecutive crash on kpdm2 -> poison map triggered! */
	WD_LogicOnExit (&logic, 139, "kpdm2", 15000ULL);
	CHECK (logic.consecutive_crashes == 2, "2nd crash consecutive_crashes == 2");
	CHECK (logic.same_map_crashes == 2, "2nd crash same_map_crashes == 2");
	CHECK (logic.use_fallback_map, "2nd consecutive same-map crash engages fallback map");
	CHECK (logic.next_restart_ms == 16000ULL, "2nd crash schedules +1000ms");

	/* Crash on a different map resets same-map streak */
	WD_LogicOnExit (&logic, 139, "kpdm3", 20000ULL);
	CHECK (logic.consecutive_crashes == 3, "3rd crash consecutive_crashes == 3");
	CHECK (logic.same_map_crashes == 1, "new map resets same_map_crashes to 1");
	CHECK (!logic.use_fallback_map, "new map clears use_fallback_map");
	CHECK (logic.next_restart_ms == 22000ULL, "3rd crash schedules +2000ms");

	/* WD_BuildArgsWithMap tests */
	WD_BuildArgsWithMap ("+set port 31510 +map kpdm2 +set fraglimit 30", "kpdm1", out, sizeof(out));
	CHECK (strcmp (out, "+set port 31510 +map kpdm1 +set fraglimit 30") == 0,
		"replaces +map in place preserving trailing args");

	WD_BuildArgsWithMap ("+set port 31510 +gamemap dm_broken", "kpdm1", out, sizeof(out));
	CHECK (strcmp (out, "+set port 31510 +gamemap kpdm1") == 0,
		"replaces +gamemap in place");

	WD_BuildArgsWithMap ("+set port 31510 +exec server.cfg", "kpdm1", out, sizeof(out));
	CHECK (strcmp (out, "+set port 31510 +exec server.cfg +map kpdm1") == 0,
		"appends +map when absent");

	WD_BuildArgsWithMap ("", "kpdm1", out, sizeof(out));
	CHECK (strcmp (out, "+map kpdm1") == 0,
		"handles empty base args");

	WD_BuildArgsWithMap ("+set port 31510 +map kpdm2", NULL, out, sizeof(out));
	CHECK (strcmp (out, "+set port 31510 +map kpdm2") == 0,
		"NULL override preserves base args verbatim");

	WD_BuildArgsWithMap ("+set hostname \"My Server\" +map kpdm2", "kpdm1", out, sizeof(out));
	CHECK (strcmp (out, "+set hostname \"My Server\" +map kpdm1") == 0,
		"preserves quoted args while replacing +map");
}

static void test_hang_and_idle_window (void)
{
	wd_server_cfg_t cfg;
	wd_heartbeat_t hb;

	WD_DefaultServerCfg (&cfg, "srv0");
	memset (&hb, 0, sizeof(hb));
	hb.magic = WD_SHM_MAGIC;
	hb.version = WD_SHM_VERSION;

	/* BOOTING / LOADING uses load_timeout_s (45s default) */
	hb.state = WD_STATE_BOOTING;
	hb.monotonic_ms = 10000ULL;
	CHECK (!WD_CheckHang (&hb, &cfg, 10000ULL, 54999ULL), "BOOTING ok at 44.999s");
	CHECK (WD_CheckHang (&hb, &cfg, 10000ULL, 55000ULL), "BOOTING hangs at 45.0s");

	hb.state = WD_STATE_LOADING;
	hb.monotonic_ms = 20000ULL;
	CHECK (!WD_CheckHang (&hb, &cfg, 10000ULL, 64999ULL), "LOADING ok at 44.999s");
	CHECK (WD_CheckHang (&hb, &cfg, 10000ULL, 65000ULL), "LOADING hangs at 45.0s");

	/* RUNNING uses hang_timeout_s (15s default) */
	hb.state = WD_STATE_RUNNING;
	hb.monotonic_ms = 100000ULL;
	CHECK (!WD_CheckHang (&hb, &cfg, 10000ULL, 114999ULL), "RUNNING ok at 14.999s");
	CHECK (WD_CheckHang (&hb, &cfg, 10000ULL, 115000ULL), "RUNNING hangs at 15.0s");

	/* WD_STATE_IDLE suppresses hang checks for full 5-min next_expected_wake_ms + hang_timeout_s */
	hb.state = WD_STATE_IDLE;
	hb.monotonic_ms = 100000ULL;
	hb.next_expected_wake_ms = 100000ULL + WD_DEFAULT_IDLE_WAKE_MS; /* 400000 */
	CHECK (!WD_CheckHang (&hb, &cfg, 10000ULL, 120000ULL), "IDLE suppressed at +20s (> hang_timeout)");
	CHECK (!WD_CheckHang (&hb, &cfg, 10000ULL, 399999ULL), "IDLE suppressed at +299.999s");
	CHECK (!WD_CheckHang (&hb, &cfg, 10000ULL, 414999ULL), "IDLE suppressed at wake + 14.999s");
	CHECK (WD_CheckHang (&hb, &cfg, 10000ULL, 415000ULL), "IDLE hangs at wake + 15.0s");

	/* SHUTTING_DOWN never triggers hang */
	hb.state = WD_STATE_SHUTTING_DOWN;
	hb.monotonic_ms = 1000ULL;
	CHECK (!WD_CheckHang (&hb, &cfg, 1000ULL, 999999ULL), "SHUTTING_DOWN never hangs");

	/* hang_timeout_s == 0 disables hang detection */
	cfg.hang_timeout_s = 0;
	hb.state = WD_STATE_RUNNING;
	hb.monotonic_ms = 1000ULL;
	CHECK (!WD_CheckHang (&hb, &cfg, 1000ULL, 999999ULL), "hang_timeout_s=0 disables check");
}

static void test_fleet_ini_parser (void)
{
	static const char *fleet_ini =
		"# 12-server VPS fleet config\n"
		"[supervisor]\n"
		"ctl_pipe = vps_fleet_01\n"
		"\n"
		"[defaults]\n"
		"basedir = /srv/kingpin\n"
		"crash_dir = /var/log/kpxded2/crashes\n"
		"geoipdb = /srv/kingpin/GeoLite2-Country.mmdb\n"
		"fallback_map = kpdm1\n"
		"hang_timeout_s = 15\n"
		"load_timeout_s = 45\n"
		"udp_probe_s = 60\n"
		"max_rss_mb = 512\n"
		"soft_rss_mb = 384\n"
		"max_crash_dumps = 20\n"
		"hot_reload_policy = when_empty\n"
		"\n"
		"[server:bm1]\n"
		"port = 31510\n"
		"ip = 127.0.0.1\n"
		"gamedir = bagman\n"
		"args = +set dmflags 788 +map kpdm1\n"
		"cpu_affinity = 0x3\n"
		"priority = high\n"
		"\n"
		"[server:bm2]\n"
		"port = 31511\n"
		"hot_reload_policy = immediate\n"
		"args = +map kpdm2\n"
		"\n"
		"[server:dm1]\n"
		"port = 31512\n"
		"enabled = false\n"
		"args = +map kpdm3\n"
		"\n"
		"[server:dm2]\nport = 31513\nargs = +map kpdm4\n"
		"[server:dm3]\nport = 31514\nargs = +map kpdm5\n"
		"[server:dm4]\nport = 31515\nargs = +map kpdm1\n"
		"[server:dm5]\nport = 31516\nargs = +map kpdm2\n"
		"[server:dm6]\nport = 31517\nargs = +map kpdm3\n"
		"[server:dm7]\nport = 31518\nargs = +map kpdm4\n"
		"[server:dm8]\nport = 31519\nargs = +map kpdm5\n"
		"[server:dm9]\nport = 31520\nargs = +map kpdm1\n"
		"[server:dm10]\nport = 31521\nargs = +map kpdm2\n";

	wd_fleet_cfg_t fleet;
	wd_server_cfg_t copy;
	char err[256];

	CHECK (WD_ParseFleetINIString (fleet_ini, &fleet, err, sizeof(err)), "valid 12-server fleet INI parses");
	CHECK (strcmp (fleet.ctl_pipe, "vps_fleet_01") == 0, "ctl_pipe parsed");
	CHECK (fleet.count == 12, "all 12 servers parsed");
	CHECK (strcmp (fleet.servers[0].id, "bm1") == 0, "server 0 id == bm1");
	CHECK (fleet.servers[0].port == 31510, "bm1 port == 31510");
	CHECK (strcmp (fleet.servers[0].ip, "127.0.0.1") == 0, "bm1 ip == 127.0.0.1");
	CHECK (strcmp (fleet.servers[0].gamedir, "bagman") == 0, "bm1 gamedir == bagman");
	CHECK (strcmp (fleet.servers[0].geoipdb, "/srv/kingpin/GeoLite2-Country.mmdb") == 0, "bm1 inherits geoipdb");
	CHECK (strcmp (fleet.servers[0].crash_dir, "/var/log/kpxded2/crashes") == 0, "bm1 inherits crash_dir");
	CHECK (fleet.servers[0].hot_reload_policy == WD_RELOAD_WHEN_EMPTY, "bm1 inherits when_empty");
	CHECK (fleet.servers[0].cpu_affinity == 3u, "bm1 hex cpu_affinity == 0x3");
	CHECK (fleet.servers[0].priority == 1, "bm1 priority == high (1)");
	CHECK (fleet.servers[0].max_crash_dumps == 20, "bm1 max_crash_dumps == 20");
	CHECK (fleet.servers[1].hot_reload_policy == WD_RELOAD_IMMEDIATE, "bm2 overrides immediate");
	CHECK (fleet.servers[2].enabled == false, "dm1 enabled == false");
	CHECK (fleet.servers[11].port == 31521, "12th server dm10 port == 31521");

	/* Config diff detection */
	copy = fleet.servers[0];
	CHECK (!WD_ServerCfgChanged (&fleet.servers[0], &copy), "identical server cfg not changed");
	copy.port = 31599;
	CHECK (WD_ServerCfgChanged (&fleet.servers[0], &copy), "port change detected");
	copy = fleet.servers[0];
	strcpy (copy.args, "+map kpdm5");
	CHECK (WD_ServerCfgChanged (&fleet.servers[0], &copy), "args change detected");

	/* Error cases */
	CHECK (!WD_ParseFleetINIString ("[server:bad\nport=1\n", &fleet, err, sizeof(err)), "unterminated section rejected");
	CHECK (!WD_ParseFleetINIString ("port=31510\n", &fleet, err, sizeof(err)), "key outside section rejected");
	CHECK (!WD_ParseFleetINIString ("[server:]\nport=31510\n", &fleet, err, sizeof(err)), "empty server id rejected");
	CHECK (!WD_ParseFleetINIString ("[defaults]\nhang_timeout_s=15\n", &fleet, err, sizeof(err)), "INI with 0 servers rejected");
}

static void test_rss_and_reload_policy (void)
{
	wd_server_cfg_t cfg;

	WD_DefaultServerCfg (&cfg, "rss0");
	cfg.max_rss_mb = 512;
	cfg.soft_rss_mb = 384;

	CHECK (WD_CheckRSS (100u * 1024u, &cfg) == WD_RSS_OK, "100 MB -> OK");
	CHECK (WD_CheckRSS (383u * 1024u, &cfg) == WD_RSS_OK, "383 MB -> OK");
	CHECK (WD_CheckRSS (384u * 1024u, &cfg) == WD_RSS_SOFT_EXCEEDED, "384 MB -> SOFT_EXCEEDED");
	CHECK (WD_CheckRSS (511u * 1024u, &cfg) == WD_RSS_SOFT_EXCEEDED, "511 MB -> SOFT_EXCEEDED");
	CHECK (WD_CheckRSS (512u * 1024u, &cfg) == WD_RSS_HARD_EXCEEDED, "512 MB -> HARD_EXCEEDED");

	cfg.max_rss_mb = 0;
	cfg.soft_rss_mb = 0;
	CHECK (WD_CheckRSS (999u * 1024u, &cfg) == WD_RSS_OK, "disabled RSS cap -> OK");

	CHECK (WD_ShouldReloadNow (WD_RELOAD_WHEN_EMPTY, 0), "when_empty allows reload at 0 humans");
	CHECK (!WD_ShouldReloadNow (WD_RELOAD_WHEN_EMPTY, 1), "when_empty defers reload at 1 human");
	CHECK (WD_ShouldReloadNow (WD_RELOAD_IMMEDIATE, 16), "immediate allows reload with 16 humans");
}

static void test_dump_retention_cap (void)
{
	char		dir[256];
	char		path[320];
	int			i;
	int			removed;
	int			remaining_match = 0;
	int			remaining_other = 0;
	time_t		base_t = 1700000000;

#ifdef _WIN32
	snprintf (dir, sizeof(dir), "%s\\kpxded2_wd_test_%u", getenv ("TEMP") ? getenv ("TEMP") : ".", WD_GETPID ());
#else
	snprintf (dir, sizeof(dir), "/tmp/kpxded2_wd_test_%u", WD_GETPID ());
#endif

	WD_MKDIR (dir);

	/* Create 25 matching dump files with monotonically increasing mtime + 2 unrelated files */
	for (i = 0; i < 25; i++)
	{
		FILE *f;
		WD_UTIMBUF ut;

		snprintf (path, sizeof(path), "%s/kpxded2-srv1-dump%02d.txt", dir, i);
		f = fopen (path, "wb");
		if (f)
		{
			fprintf (f, "dump %d\n", i);
			fclose (f);
			ut.actime = base_t + i * 10;
			ut.modtime = base_t + i * 10;
			WD_UTIME (path, &ut);
		}
	}
	for (i = 0; i < 2; i++)
	{
		FILE *f;
		snprintf (path, sizeof(path), "%s/unrelated-%d.txt", dir, i);
		f = fopen (path, "wb");
		if (f)
		{
			fprintf (f, "keep\n");
			fclose (f);
		}
	}

	removed = WD_PruneCrashDumps (dir, "kpxded2-srv1-", WD_DEFAULT_MAX_DUMPS);
	CHECK (removed == 5, "pruned exactly 5 oldest files out of 25 (cap 20)");

	for (i = 0; i < 25; i++)
	{
		FILE *f;
		snprintf (path, sizeof(path), "%s/kpxded2-srv1-dump%02d.txt", dir, i);
		f = fopen (path, "rb");
		if (f)
		{
			fclose (f);
			remaining_match++;
			CHECK (i >= 5, "surviving dump is one of the newest 20");
			remove (path);
		}
		else
		{
			CHECK (i < 5, "removed dump was one of the oldest 5");
		}
	}
	CHECK (remaining_match == 20, "exactly 20 matching dumps survived");

	for (i = 0; i < 2; i++)
	{
		FILE *f;
		snprintf (path, sizeof(path), "%s/unrelated-%d.txt", dir, i);
		f = fopen (path, "rb");
		if (f)
		{
			fclose (f);
			remaining_other++;
			remove (path);
		}
	}
	CHECK (remaining_other == 2, "unrelated files in crash_dir untouched");
	WD_RMDIR (dir);
}

static void test_default_watchdog_dispatch_and_ids (void)
{
	const char *fleet_path = NULL;
	const char *ctl_cmd = NULL;
	const char *ctl_pipe = NULL;
	qboolean force_wd = false;
	wd_server_cfg_t cfg1, cfg2;
	char pipe1[128], pipe2[128];

	/* Default-on watchdog with no explicit --watchdog flag */
	{
		char *argv[] = { "kpxded2", "-headless", "+set", "port", "31520", "+map", "kpdm1" };
		CHECK (WD_ClassifyStartupArgs (7, argv, false, &fleet_path, &ctl_cmd, &ctl_pipe, &force_wd) == WD_STARTUP_WATCHDOG,
			"default launch (no --watchdog) selects WD_STARTUP_WATCHDOG");
	}
	/* Explicit --watchdog remains compatible alias */
	{
		char *argv[] = { "kpxded2", "--watchdog", "+set", "port", "31520" };
		CHECK (WD_ClassifyStartupArgs (5, argv, false, &fleet_path, &ctl_cmd, &ctl_pipe, &force_wd) == WD_STARTUP_WATCHDOG,
			"explicit --watchdog alias selects WD_STARTUP_WATCHDOG");
	}
	/* --nowatchdog and --no-watchdog opt-outs */
	{
		char *argv1[] = { "kpxded2", "--nowatchdog", "+set", "port", "31520" };
		char *argv2[] = { "kpxded2", "--no-watchdog", "--watchdog", "+set", "port", "31520" };
		CHECK (WD_ClassifyStartupArgs (5, argv1, false, &fleet_path, &ctl_cmd, &ctl_pipe, &force_wd) == WD_STARTUP_DIRECT,
			"--nowatchdog bypasses supervisor");
		CHECK (WD_ClassifyStartupArgs (6, argv2, false, &fleet_path, &ctl_cmd, &ctl_pipe, &force_wd) == WD_STARTUP_DIRECT,
			"--no-watchdog overrides --watchdog alias");
	}
	/* Worker / GameHost / Service / Info bypasses */
	{
		char *a_ipc[] = { "kpxded2", "--worker-ipc", "kpxded2_wd_1_0" };
		char *a_wkr[] = { "kpxded2", "--wd-worker", "+map", "kpdm1" };
		char *a_hc[]  = { "kpxded2", "-HCHILD", "1234" };
		char *a_hp[]  = { "kpxded2", "-hparent", "1234" };
		char *a_hf[]  = { "kpxded2", "-HFILE", "5678" };
		char *a_svc[] = { "kpxded2", "-service", "srv1" };
		char *a_ins[] = { "kpxded2", "-install", "srv1" };
		char *a_uni[] = { "kpxded2", "-uninstall", "srv1" };
		char *a_hlp[] = { "kpxded2", "--help" };
		char *a_h[]   = { "kpxded2", "-h" };
		char *a_ver[] = { "kpxded2", "--version" };
		CHECK (WD_ClassifyStartupArgs (3, a_ipc, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "--worker-ipc -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (4, a_wkr, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "--wd-worker -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (3, a_hc,  false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-HCHILD -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (3, a_hp,  false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-hparent -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (3, a_hf,  false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-HFILE -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (3, a_svc, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-service -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (3, a_ins, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-install -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (3, a_uni, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-uninstall -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (2, a_hlp, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "--help -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (2, a_h,   false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "-h -> DIRECT");
		CHECK (WD_ClassifyStartupArgs (2, a_ver, false, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT, "--version -> DIRECT");
	}
	/* Debugger suppression & --force-watchdog override */
	{
		char *a_plain[] = { "kpxded2", "+set", "port", "31520" };
		char *a_force[] = { "kpxded2", "--force-watchdog", "+set", "port", "31520" };
		CHECK (WD_ClassifyStartupArgs (4, a_plain, true, NULL, NULL, NULL, NULL) == WD_STARTUP_DIRECT,
			"debugger attached bypasses default watchdog");
		CHECK (WD_ClassifyStartupArgs (5, a_force, true, NULL, NULL, NULL, &force_wd) == WD_STARTUP_WATCHDOG && force_wd,
			"--force-watchdog overrides debugger check");
	}
	/* --fleet and --ctl dispatch */
	{
		char *a_fleet[] = { "kpxded2", "--fleet", "fleet.ini" };
		char *a_ctl[]   = { "kpxded2", "--ctl", "reload", "--pipe", "myfleet" };
		CHECK (WD_ClassifyStartupArgs (3, a_fleet, false, &fleet_path, &ctl_cmd, &ctl_pipe, NULL) == WD_STARTUP_FLEET
			&& fleet_path && strcmp (fleet_path, "fleet.ini") == 0, "--fleet selects WD_STARTUP_FLEET");
		CHECK (WD_ClassifyStartupArgs (5, a_ctl, false, &fleet_path, &ctl_cmd, &ctl_pipe, NULL) == WD_STARTUP_CTL
			&& ctl_cmd && strcmp (ctl_cmd, "reload") == 0 && ctl_pipe && strcmp (ctl_pipe, "myfleet") == 0,
			"--ctl selects WD_STARTUP_CTL with custom pipe");
	}
	/* Unique auto-derived wd-id and ctl_pipe across ports, games, and PIDs + interactive vs headless */
	{
		char *a1[] = { "kpxded2", "+set", "game", "kpxtest", "+set", "port", "31520", "+map", "kpdm1" };
		char *a2[] = { "kpxded2", "-headless", "+set", "game", "kpxtest", "+set", "port", "31522", "+map", "kpdm1" };
		char *a3[] = { "kpxded2", "+set", "game", "../bad/mod", "+exec", "server.cfg" };
		char *a4[] = { "kpxded2", "--wd-id", "custom_id", "--pipe", "custom_pipe", "+set", "port", "31530" };

		WD_BuildSingleServerCfg (9, a1, 4001u, &cfg1, pipe1, sizeof(pipe1));
		WD_BuildSingleServerCfg (10, a2, 4002u, &cfg2, pipe2, sizeof(pipe2));
		CHECK (strcmp (cfg1.id, "kpxtest_31520") == 0, "auto wd-id derives game_port (31520)");
		CHECK (strcmp (cfg2.id, "kpxtest_31522") == 0, "auto wd-id derives game_port (31522)");
		CHECK (strcmp (cfg1.id, cfg2.id) != 0 && strcmp (pipe1, pipe2) != 0,
			"different ports produce distinct auto wd-id and ctl_pipe");
		CHECK (!cfg1.headless, "interactive launch without -headless keeps cfg.headless == false");
		CHECK (cfg2.headless, "launch with -headless sets cfg.headless == true");
		CHECK (cfg1.port == 31520 && cfg2.port == 31522, "ports parsed cleanly");

		/* Sanitized game + PID fallback when no CLI port */
		WD_BuildSingleServerCfg (6, a3, 5001u, &cfg1, pipe1, sizeof(pipe1));
		WD_BuildSingleServerCfg (6, a3, 5002u, &cfg2, pipe2, sizeof(pipe2));
		CHECK (strcmp (cfg1.id, "bad_mod_p5001") == 0, "sanitized game + PID fallback id (5001)");
		CHECK (strcmp (cfg2.id, "bad_mod_p5002") == 0, "sanitized game + PID fallback id (5002)");
		CHECK (strcmp (pipe1, pipe2) != 0, "PID fallback yields unique ctl_pipe");

		/* Explicit --wd-id and --pipe preserved */
		WD_BuildSingleServerCfg (8, a4, 6001u, &cfg1, pipe1, sizeof(pipe1));
		CHECK (strcmp (cfg1.id, "custom_id") == 0 && strcmp (pipe1, "custom_pipe") == 0,
			"explicit --wd-id and --pipe override auto defaults");
	}
	/* Carbon #115 regressions: quoted multi-word values, empty "" args, and -- separator stripping */
	{
		char *a_q[] = {
			"kpxded2", "--wd-id", "kpxtest", "--",
			"-headless", "+set", "hostname", "KPXDED2 test server",
			"+set", "sv_rcon_whitelist", "", "+set", "port", "31520", "+map", "kpdm1"
		};
		char *a_after_dd[] = { "kpxded2", "--", "--version", "+set", "port", "31521" };

		CHECK (WD_ClassifyStartupArgs (16, a_q, false, NULL, NULL, NULL, NULL) == WD_STARTUP_WATCHDOG,
			"-- separator stays in WD_STARTUP_WATCHDOG");
		CHECK (WD_ClassifyStartupArgs (6, a_after_dd, false, NULL, NULL, NULL, NULL) == WD_STARTUP_WATCHDOG,
			"-- stops --version from triggering supervisor bypass");

		WD_BuildSingleServerCfg (16, a_q, 7001u, &cfg1, pipe1, sizeof(pipe1));
		CHECK (strcmp (cfg1.id, "kpxtest") == 0, "--wd-id before -- parsed");
		CHECK (cfg1.headless, "-headless after -- detected");
		CHECK (cfg1.port == 31520, "port after -- parsed");
		CHECK (strstr (cfg1.args, " -- ") == NULL && strncmp (cfg1.args, "-- ", 3) != 0,
			"-- separator stripped from forwarded worker args");
		CHECK (strstr (cfg1.args, "\"KPXDED2 test server\"") != NULL,
			"multi-word hostname quoted in forwarded worker args");
		CHECK (strstr (cfg1.args, "+set sv_rcon_whitelist \"\" +set port 31520") != NULL,
			"empty \"\" argument preserved as quoted token in forwarded worker args");
	}
}

int main (void)
{
	test_backoff_and_health ();
	test_poison_map_and_args ();
	test_hang_and_idle_window ();
	test_fleet_ini_parser ();
	test_rss_and_reload_policy ();
	test_dump_retention_cap ();
	test_default_watchdog_dispatch_and_ids ();

	printf ("test_watchdog: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
