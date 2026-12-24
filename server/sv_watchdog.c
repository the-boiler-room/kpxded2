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
// sv_watchdog.c -- portable watchdog supervisor loop, INI parser, state machine & worker hooks

#include "server.h"
#include "sv_watchdog.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/*
==============================================================================
PURE PORTABLE CONFIG PARSER & STATE MACHINE
==============================================================================
*/

static void WD_StrCopy (char *dst, size_t dstlen, const char *src)
{
	size_t n;

	if (!dst || dstlen == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	n = strlen (src);
	if (n >= dstlen)
		n = dstlen - 1;
	memcpy (dst, src, n);
	dst[n] = '\0';
}

static char *WD_Trim (char *s)
{
	char *end;

	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
		s++;
	if (*s == '\0')
		return s;
	end = s + strlen (s) - 1;
	while (end > s && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n'))
		*end-- = '\0';
	return s;
}

void WD_DefaultServerCfg (wd_server_cfg_t *cfg, const char *id)
{
	memset (cfg, 0, sizeof(*cfg));
	WD_StrCopy (cfg->id, sizeof(cfg->id), id ? id : "default");
	cfg->enabled = true;
	WD_StrCopy (cfg->ip, sizeof(cfg->ip), "127.0.0.1");
	WD_StrCopy (cfg->fallback_map, sizeof(cfg->fallback_map), "kpdm1");
	WD_StrCopy (cfg->crash_dir, sizeof(cfg->crash_dir), "crashes");
	cfg->hang_timeout_s = WD_DEFAULT_HANG_TIMEOUT_S;
	cfg->load_timeout_s = WD_DEFAULT_LOAD_TIMEOUT_S;
	cfg->udp_probe_s = 0;
	cfg->max_rss_mb = 0;
	cfg->soft_rss_mb = 0;
	cfg->max_crash_dumps = WD_DEFAULT_MAX_DUMPS;
	cfg->hot_reload_policy = WD_RELOAD_WHEN_EMPTY;
	cfg->cpu_affinity = 0;
	cfg->priority = 0;
	cfg->headless = true;
}

static void WD_ApplyKV (wd_server_cfg_t *cfg, const char *key, const char *val)
{
	if (!Q_stricmp (key, "enabled"))
		cfg->enabled = (atoi (val) != 0 && Q_stricmp (val, "false") != 0 && Q_stricmp (val, "no") != 0);
	else if (!Q_stricmp (key, "basedir"))
		WD_StrCopy (cfg->basedir, sizeof(cfg->basedir), val);
	else if (!Q_stricmp (key, "gamedir"))
		WD_StrCopy (cfg->gamedir, sizeof(cfg->gamedir), val);
	else if (!Q_stricmp (key, "ip"))
		WD_StrCopy (cfg->ip, sizeof(cfg->ip), val);
	else if (!Q_stricmp (key, "port"))
		cfg->port = atoi (val);
	else if (!Q_stricmp (key, "args"))
		WD_StrCopy (cfg->args, sizeof(cfg->args), val);
	else if (!Q_stricmp (key, "fallback_map"))
		WD_StrCopy (cfg->fallback_map, sizeof(cfg->fallback_map), val);
	else if (!Q_stricmp (key, "geoipdb"))
		WD_StrCopy (cfg->geoipdb, sizeof(cfg->geoipdb), val);
	else if (!Q_stricmp (key, "crash_dir"))
		WD_StrCopy (cfg->crash_dir, sizeof(cfg->crash_dir), val);
	else if (!Q_stricmp (key, "hang_timeout") || !Q_stricmp (key, "hang_timeout_s"))
		cfg->hang_timeout_s = atoi (val);
	else if (!Q_stricmp (key, "load_timeout") || !Q_stricmp (key, "load_timeout_s"))
		cfg->load_timeout_s = atoi (val);
	else if (!Q_stricmp (key, "udp_probe") || !Q_stricmp (key, "udp_probe_s"))
		cfg->udp_probe_s = atoi (val);
	else if (!Q_stricmp (key, "max_rss_mb"))
		cfg->max_rss_mb = atoi (val);
	else if (!Q_stricmp (key, "soft_rss_mb"))
		cfg->soft_rss_mb = atoi (val);
	else if (!Q_stricmp (key, "max_crash_dumps"))
		cfg->max_crash_dumps = atoi (val);
	else if (!Q_stricmp (key, "hot_reload_policy"))
		cfg->hot_reload_policy = (!Q_stricmp (val, "immediate")) ? WD_RELOAD_IMMEDIATE : WD_RELOAD_WHEN_EMPTY;
	else if (!Q_stricmp (key, "cpu_affinity"))
		cfg->cpu_affinity = (uint32)strtoul (val, NULL, 0);
	else if (!Q_stricmp (key, "priority"))
	{
		if (!Q_stricmp (val, "high"))
			cfg->priority = 1;
		else if (!Q_stricmp (val, "low"))
			cfg->priority = -1;
		else
			cfg->priority = atoi (val);
	}
}

qboolean WD_ParseFleetINIString (const char *text, wd_fleet_cfg_t *out, char *errbuf, size_t errlen)
{
	wd_server_cfg_t	defaults;
	wd_server_cfg_t	*cur = NULL;
	qboolean		in_defaults = false;
	const char		*p;
	int				lineno = 0;

	if (!text || !out)
	{
		if (errbuf && errlen)
			WD_StrCopy (errbuf, errlen, "NULL fleet INI input");
		return false;
	}

	memset (out, 0, sizeof(*out));
	WD_StrCopy (out->ctl_pipe, sizeof(out->ctl_pipe), "kpxded2_fleet");
	WD_StrCopy (out->default_crash_dir, sizeof(out->default_crash_dir), "crashes");
	WD_DefaultServerCfg (&defaults, "defaults");

	p = text;
	while (*p)
	{
		char	line[1280];
		size_t	len = 0;
		char	*s;

		lineno++;
		while (*p && *p != '\n' && *p != '\r')
		{
			if (len < sizeof(line) - 1)
				line[len++] = *p;
			p++;
		}
		line[len] = '\0';
		if (*p == '\r')
			p++;
		if (*p == '\n')
			p++;

		s = WD_Trim (line);
		if (!s[0] || s[0] == '#' || s[0] == ';')
			continue;

		if (s[0] == '[')
		{
			char *rb = strchr (s, ']');
			char *sec;
			if (!rb)
			{
				if (errbuf && errlen)
					snprintf (errbuf, errlen, "Line %d: unclosed section header", lineno);
				return false;
			}
			*rb = '\0';
			sec = WD_Trim (s + 1);
			if (!Q_stricmp (sec, "defaults") || !Q_stricmp (sec, "fleet") || !Q_stricmp (sec, "supervisor"))
			{
				in_defaults = true;
				cur = NULL;
			}
			else
			{
				const char *id = sec;
				if (!Q_strncasecmp (sec, "server:", 7))
					id = sec + 7;
				while (*id == ' ' || *id == '\t')
					id++;
				if (!id[0])
				{
					if (errbuf && errlen)
						snprintf (errbuf, errlen, "Line %d: empty server id", lineno);
					return false;
				}
				if (out->count >= WD_MAX_SERVERS)
				{
					if (errbuf && errlen)
						snprintf (errbuf, errlen, "Line %d: exceeds WD_MAX_SERVERS (%d)", lineno, WD_MAX_SERVERS);
					return false;
				}
				in_defaults = false;
				cur = &out->servers[out->count++];
				*cur = defaults;
				WD_StrCopy (cur->id, sizeof(cur->id), id);
			}
		}
		else
		{
			char *eq = strchr (s, '=');
			char *k;
			char *v;
			size_t vlen;

			if (!eq)
			{
				if (errbuf && errlen)
					snprintf (errbuf, errlen, "Line %d: expected key=value", lineno);
				return false;
			}
			*eq = '\0';
			k = WD_Trim (s);
			v = WD_Trim (eq + 1);
			vlen = strlen (v);
			if (vlen >= 2 && ((v[0] == '"' && v[vlen - 1] == '"') || (v[0] == '\'' && v[vlen - 1] == '\'')))
			{
				v[vlen - 1] = '\0';
				v++;
			}

			if (in_defaults)
			{
				if (!Q_stricmp (k, "ctl_pipe"))
					WD_StrCopy (out->ctl_pipe, sizeof(out->ctl_pipe), v);
				else
				{
					if (!Q_stricmp (k, "crash_dir"))
						WD_StrCopy (out->default_crash_dir, sizeof(out->default_crash_dir), v);
					else if (!Q_stricmp (k, "geoipdb"))
						WD_StrCopy (out->default_geoipdb, sizeof(out->default_geoipdb), v);
					WD_ApplyKV (&defaults, k, v);
				}
			}
			else if (cur)
			{
				WD_ApplyKV (cur, k, v);
			}
			else
			{
				if (errbuf && errlen)
					snprintf (errbuf, errlen, "Line %d: key '%s' outside any [section]", lineno, k);
				return false;
			}
		}
	}

	if (out->count == 0)
	{
		if (errbuf && errlen)
			WD_StrCopy (errbuf, errlen, "Fleet INI defines 0 servers");
		return false;
	}

	return true;
}

qboolean WD_ParseFleetINIFile (const char *path, wd_fleet_cfg_t *out, char *errbuf, size_t errlen)
{
	FILE	*f;
	long	sz;
	char	*buf;
	size_t	rd;
	qboolean ok;

	f = fopen (path, "rb");
	if (!f)
	{
		if (errbuf && errlen)
			snprintf (errbuf, errlen, "Failed to open '%s'", path ? path : "");
		return false;
	}

	if (fseek (f, 0, SEEK_END) != 0 || (sz = ftell (f)) < 0 || sz > 262144L)
	{
		fclose (f);
		if (errbuf && errlen)
			WD_StrCopy (errbuf, errlen, "Invalid or oversized INI file");
		return false;
	}
	fseek (f, 0, SEEK_SET);

	buf = (char *)malloc ((size_t)sz + 1);
	if (!buf)
	{
		fclose (f);
		return false;
	}
	rd = fread (buf, 1, (size_t)sz, f);
	fclose (f);
	buf[rd] = '\0';

	ok = WD_ParseFleetINIString (buf, out, errbuf, errlen);
	free (buf);
	return ok;
}

qboolean WD_ServerCfgChanged (const wd_server_cfg_t *a, const wd_server_cfg_t *b)
{
	if (!a || !b)
		return true;
	if (a->enabled != b->enabled || a->port != b->port ||
		a->hang_timeout_s != b->hang_timeout_s || a->load_timeout_s != b->load_timeout_s ||
		a->udp_probe_s != b->udp_probe_s || a->max_rss_mb != b->max_rss_mb ||
		a->soft_rss_mb != b->soft_rss_mb || a->max_crash_dumps != b->max_crash_dumps ||
		a->hot_reload_policy != b->hot_reload_policy || a->cpu_affinity != b->cpu_affinity ||
		a->priority != b->priority || a->headless != b->headless)
		return true;
	if (strcmp (a->basedir, b->basedir) || strcmp (a->gamedir, b->gamedir) ||
		strcmp (a->ip, b->ip) || strcmp (a->args, b->args) ||
		strcmp (a->fallback_map, b->fallback_map) || strcmp (a->geoipdb, b->geoipdb) ||
		strcmp (a->crash_dir, b->crash_dir))
		return true;
	return false;
}

/*
 * Backoff schedule:
 *   1st crash -> 200ms (fast <1s pristine respawn)
 *   2nd -> 1s, 3rd -> 2s, 4th -> 5s, 5th -> 15s, 6th -> 30s, 7th+ -> 60s cap
 */
uint32 WD_ComputeBackoffMs (int consecutive_crashes)
{
	static const uint32 schedule_ms[] = { 0u, 200u, 1000u, 2000u, 5000u, 15000u, 30000u, 60000u };
	if (consecutive_crashes <= 0)
		return 0u;
	if (consecutive_crashes >= (int)(sizeof(schedule_ms) / sizeof(schedule_ms[0])))
		return 60000u;
	return schedule_ms[consecutive_crashes];
}

qboolean WD_ShouldResetHealth (uint64 start_ms, uint64 now_ms)
{
	return (now_ms >= start_ms && (now_ms - start_ms) >= WD_HEALTHY_RESET_MS) ? true : false;
}

void WD_LogicOnExit (wd_instance_logic_t *logic, int exit_code, const char *current_map, uint64 now_ms)
{
	if (!logic)
		return;

	if (exit_code == WD_EXIT_CLEAN)
	{
		logic->consecutive_crashes = 0;
		logic->same_map_crashes = 0;
		logic->use_fallback_map = false;
		logic->stopped_cleanly = true;
		logic->next_restart_ms = 0;
		return;
	}

	if (exit_code == WD_EXIT_RESTART)
	{
		logic->consecutive_crashes = 0;
		logic->same_map_crashes = 0;
		logic->last_crash_map[0] = '\0';
		logic->use_fallback_map = false;
		logic->stopped_cleanly = false;
		logic->next_restart_ms = now_ms;
		return;
	}

	/* Crash or forced hang kill */
	logic->stopped_cleanly = false;
	if (WD_ShouldResetHealth (logic->start_ms, now_ms))
	{
		logic->consecutive_crashes = 0;
		logic->same_map_crashes = 0;
		logic->use_fallback_map = false;
	}

	logic->consecutive_crashes++;

	if (current_map && current_map[0])
	{
		if (!strcmp (logic->last_crash_map, current_map))
			logic->same_map_crashes++;
		else
		{
			WD_StrCopy (logic->last_crash_map, sizeof(logic->last_crash_map), current_map);
			logic->same_map_crashes = 1;
			logic->use_fallback_map = false;
		}

		if (logic->same_map_crashes >= WD_POISON_CRASH_THRESHOLD)
			logic->use_fallback_map = true;
	}

	logic->next_restart_ms = now_ms + (uint64)WD_ComputeBackoffMs (logic->consecutive_crashes);
}

/*
 * Hang detection honoring 5-minute WD_STATE_IDLE window (Carbon #19):
 *   - WD_STATE_SHUTTING_DOWN: never flag hang during graceful shutdown
 *   - WD_STATE_BOOTING / WD_STATE_LOADING: load_timeout_s (default 45s)
 *   - WD_STATE_RUNNING: hang_timeout_s (default 15s)
 *   - WD_STATE_IDLE: suppress hang checks until next_expected_wake_ms + hang_timeout_s!
 */
qboolean WD_CheckHang (const wd_heartbeat_t *hb, const wd_server_cfg_t *cfg, uint64 start_ms, uint64 now_ms)
{
	uint64	hang_ms;
	uint64	load_ms;
	uint64	beat_ms;
	int32	st;

	if (!hb || !cfg)
		return false;

	hang_ms = (cfg->hang_timeout_s > 0) ? (uint64)cfg->hang_timeout_s * 1000ULL : 0ULL;
	load_ms = (cfg->load_timeout_s > 0) ? (uint64)cfg->load_timeout_s * 1000ULL : 0ULL;

	if (hb->magic != WD_SHM_MAGIC)
	{
		/* Worker hasn't initialized SHM yet -> enforce load_timeout from spawn time */
		return (load_ms > 0 && now_ms >= start_ms && (now_ms - start_ms) >= load_ms) ? true : false;
	}

	st = hb->state;
	beat_ms = hb->monotonic_ms;
	if (beat_ms == 0)
		beat_ms = start_ms;

	if (st == WD_STATE_SHUTTING_DOWN)
		return false;

	if (st == WD_STATE_IDLE)
	{
		uint64 expected_wake = hb->next_expected_wake_ms;
		if (hang_ms == 0)
			return false;
		if (expected_wake == 0)
			expected_wake = beat_ms + WD_DEFAULT_IDLE_WAKE_MS;
		return (now_ms >= expected_wake + hang_ms) ? true : false;
	}

	if (st == WD_STATE_BOOTING || st == WD_STATE_LOADING)
		return (load_ms > 0 && now_ms >= beat_ms && (now_ms - beat_ms) >= load_ms) ? true : false;

	/* WD_STATE_RUNNING */
	return (hang_ms > 0 && now_ms >= beat_ms && (now_ms - beat_ms) >= hang_ms) ? true : false;
}

wd_rss_status_t WD_CheckRSS (uint32 rss_kb, const wd_server_cfg_t *cfg)
{
	uint32 hard_kb;
	uint32 soft_kb;

	if (!cfg || rss_kb == 0)
		return WD_RSS_OK;

	hard_kb = (cfg->max_rss_mb > 0) ? (uint32)cfg->max_rss_mb * 1024u : 0u;
	soft_kb = (cfg->soft_rss_mb > 0) ? (uint32)cfg->soft_rss_mb * 1024u : (hard_kb > 0 ? (hard_kb * 85u) / 100u : 0u);

	if (hard_kb > 0 && rss_kb >= hard_kb)
		return WD_RSS_HARD_EXCEEDED;
	if (soft_kb > 0 && rss_kb >= soft_kb)
		return WD_RSS_SOFT_EXCEEDED;
	return WD_RSS_OK;
}

qboolean WD_ShouldReloadNow (wd_reload_policy_t policy, int human_players)
{
	if (policy == WD_RELOAD_IMMEDIATE)
		return true;
	return (human_players <= 0) ? true : false;
}

/*
 * Copies base_args to out; if override_map is non-empty, replaces any existing
 * "+map <name>" or "+gamemap <name>" token pair in-place so the poison map is
 * never loaded first on fallback attempt 3 (or appends "+map <override_map>").
 */
void WD_BuildArgsWithMap (const char *base_args, const char *override_map, char *out, size_t outlen)
{
	const char	*p = base_args ? base_args : "";
	size_t		pos = 0;
	qboolean	replaced = false;

	if (!out || outlen == 0)
		return;
	out[0] = '\0';

	if (!override_map || !override_map[0])
	{
		WD_StrCopy (out, outlen, p);
		return;
	}

	while (*p)
	{
		const char	*tok_start;
		size_t		tok_len;
		qboolean	is_map_cmd = false;

		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			break;

		tok_start = p;
		if (*p == '"')
		{
			p++;
			while (*p && *p != '"')
				p++;
			if (*p == '"')
				p++;
		}
		else
		{
			while (*p && *p != ' ' && *p != '\t')
				p++;
		}
		tok_len = (size_t)(p - tok_start);

		if ((tok_len == 4 && !Q_strncasecmp (tok_start, "+map", 4)) ||
			(tok_len == 8 && !Q_strncasecmp (tok_start, "+gamemap", 8)))
		{
			is_map_cmd = true;
		}

		if (is_map_cmd)
		{
			const char *cmd_verb = (tok_len == 8) ? "+gamemap" : "+map";

			/* Skip the following map name token */
			while (*p == ' ' || *p == '\t')
				p++;
			if (*p == '"')
			{
				p++;
				while (*p && *p != '"')
					p++;
				if (*p == '"')
					p++;
			}
			else
			{
				while (*p && *p != ' ' && *p != '\t')
					p++;
			}

			if (!replaced)
			{
				int n = snprintf (out + pos, outlen - pos, "%s%s %s", pos ? " " : "", cmd_verb, override_map);
				if (n > 0)
					pos += ((size_t)n < outlen - pos) ? (size_t)n : (outlen - pos - 1);
				replaced = true;
			}
		}
		else
		{
			if (pos > 0 && pos + 1 < outlen)
				out[pos++] = ' ';
			if (tok_len >= outlen - pos)
				tok_len = (outlen - pos > 0) ? (outlen - pos - 1) : 0;
			if (tok_len > 0)
			{
				memcpy (out + pos, tok_start, tok_len);
				pos += tok_len;
			}
			out[pos] = '\0';
		}
	}

	if (!replaced)
	{
		snprintf (out + pos, outlen - pos, "%s+map %s", pos ? " " : "", override_map);
		out[outlen - 1] = '\0';
	}
}

/*
==============================================================================
CRASH DUMP RETENTION PRUNER (MAX 20 FILES PER SERVER BY DEFAULT)
==============================================================================
*/

typedef struct
{
	char	path[520];
	int64	mtime;
} wd_dump_file_t;

static int WD_CompareDumpFiles (const void *a, const void *b)
{
	const wd_dump_file_t *da = (const wd_dump_file_t *)a;
	const wd_dump_file_t *db = (const wd_dump_file_t *)b;
	if (da->mtime < db->mtime)
		return -1;
	if (da->mtime > db->mtime)
		return 1;
	return strcmp (da->path, db->path);
}

int WD_PruneCrashDumps (const char *crash_dir, const char *prefix, int max_dumps)
{
	wd_dump_file_t	files[256];
	int				count = 0;
	int				removed = 0;
	size_t			plen;
	int				i;

	if (!crash_dir || !crash_dir[0] || max_dumps <= 0)
		return 0;

	plen = prefix ? strlen (prefix) : 0;

#ifdef _WIN32
	{
		char pattern[520];
		WIN32_FIND_DATAA fd;
		HANDLE h;

		snprintf (pattern, sizeof(pattern), "%s\\*", crash_dir);
		h = FindFirstFileA (pattern, &fd);
		if (h == INVALID_HANDLE_VALUE)
			return 0;

		do
		{
			ULARGE_INTEGER uli;
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				continue;
			if (plen > 0 && strncmp (fd.cFileName, prefix, plen) != 0)
				continue;
			if (count < (int)(sizeof(files) / sizeof(files[0])))
			{
				snprintf (files[count].path, sizeof(files[count].path), "%s\\%s", crash_dir, fd.cFileName);
				uli.LowPart = fd.ftLastWriteTime.dwLowDateTime;
				uli.HighPart = fd.ftLastWriteTime.dwHighDateTime;
				files[count].mtime = (int64)uli.QuadPart;
				count++;
			}
		} while (FindNextFileA (h, &fd));

		FindClose (h);
	}
#else
	{
		DIR *d = opendir (crash_dir);
		struct dirent *de;

		if (!d)
			return 0;

		while ((de = readdir (d)) != NULL)
		{
			struct stat st;
			char full[520];
			if (de->d_name[0] == '.')
				continue;
			if (plen > 0 && strncmp (de->d_name, prefix, plen) != 0)
				continue;
			snprintf (full, sizeof(full), "%s/%s", crash_dir, de->d_name);
			if (stat (full, &st) == 0 && S_ISREG (st.st_mode))
			{
				if (count < (int)(sizeof(files) / sizeof(files[0])))
				{
					WD_StrCopy (files[count].path, sizeof(files[count].path), full);
					files[count].mtime = (int64)st.st_mtime;
					count++;
				}
			}
		}
		closedir (d);
	}
#endif

	if (count <= max_dumps)
		return 0;

	qsort (files, (size_t)count, sizeof(files[0]), WD_CompareDumpFiles);
	for (i = 0; i < count - max_dumps; i++)
	{
		if (remove (files[i].path) == 0)
			removed++;
	}

	return removed;
}

static qboolean WD_IsSetCmd (const char *tok)
{
	if (!tok)
		return false;
	return (!Q_stricmp (tok, "+set") || !Q_stricmp (tok, "+seta") ||
		!Q_stricmp (tok, "+sets") || !Q_stricmp (tok, "+setu") ||
		!Q_stricmp (tok, "set")) ? true : false;
}

static void WD_SanitizeIdToken (const char *src, char *dst, size_t dstlen, const char *fallback)
{
	size_t i = 0;

	if (!dst || dstlen == 0)
		return;
	if (src)
	{
		while (*src && i + 1 < dstlen)
		{
			unsigned char c = (unsigned char)*src++;
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
				(c >= '0' && c <= '9') || c == '_' || c == '-')
				dst[i++] = (char)c;
			else if (i > 0 && dst[i - 1] != '_')
				dst[i++] = '_';
		}
		while (i > 0 && dst[i - 1] == '_')
			i--;
	}
	dst[i] = '\0';
	if (!dst[0] && fallback)
		WD_StrCopy (dst, dstlen, fallback);
}

/*
 * Classify startup mode from CLI args.
 * Single-server watchdog is ON by default unless opted out (--nowatchdog / --no-watchdog),
 * already running as a worker (--worker-ipc / --wd-worker), running under an external
 * host/service (-HCHILD/-HPARENT/-HFILE/-service/-install/-uninstall), requesting info
 * (--help/-h/-?/--version), or attached to a debugger without --force-watchdog.
 */
wd_startup_mode_t WD_ClassifyStartupArgs (int argc, char **argv, qboolean is_debugger,
	const char **out_fleet_path, const char **out_ctl_cmd,
	const char **out_ctl_pipe, qboolean *out_force_watchdog)
{
	int			i;
	qboolean	direct_bypass = false;
	qboolean	force_watchdog = false;
	qboolean	past_dashdash = false;
	const char	*fleet_path = NULL;
	const char	*ctl_cmd = NULL;
	const char	*ctl_pipe = "kpxded2_fleet";

	for (i = 1; i < argc; i++)
	{
		const char *a = argv[i];
		if (!a)
			continue;

		if (!past_dashdash && !strcmp (a, "--"))
		{
			past_dashdash = true;
			continue;
		}

		if (!past_dashdash)
		{
			if (!strcmp (a, "--ctl") && i + 1 < argc)
			{
				ctl_cmd = argv[++i];
			}
			else if (!strcmp (a, "--pipe") && i + 1 < argc)
			{
				ctl_pipe = argv[++i];
			}
			else if (!strcmp (a, "--fleet") && i + 1 < argc)
			{
				fleet_path = argv[++i];
			}
			else if (!strcmp (a, "--force-watchdog"))
			{
				force_watchdog = true;
			}
			else if (!strcmp (a, "--watchdog"))
			{
				/* Compatible explicit alias for default-on single-server watchdog */
			}
			else if (!strcmp (a, "--nowatchdog") || !strcmp (a, "--no-watchdog") ||
				!strcmp (a, "--worker-ipc") || !strcmp (a, "--wd-worker") ||
				!Q_stricmp (a, "-HCHILD") || !Q_stricmp (a, "-HPARENT") || !Q_stricmp (a, "-HFILE") ||
				!Q_stricmp (a, "-service") || !Q_stricmp (a, "--service") ||
				!Q_stricmp (a, "-install") || !Q_stricmp (a, "--install") ||
				!Q_stricmp (a, "-uninstall") || !Q_stricmp (a, "--uninstall") ||
				!Q_stricmp (a, "--help") || !Q_stricmp (a, "-h") || !strcmp (a, "-?") ||
				!Q_stricmp (a, "--version"))
			{
				direct_bypass = true;
			}
		}
		else if (!Q_stricmp (a, "-HCHILD") || !Q_stricmp (a, "-HPARENT") || !Q_stricmp (a, "-HFILE") ||
			!Q_stricmp (a, "-service") || !Q_stricmp (a, "-install") || !Q_stricmp (a, "-uninstall"))
		{
			direct_bypass = true;
		}
	}

	if (out_fleet_path)
		*out_fleet_path = fleet_path;
	if (out_ctl_cmd)
		*out_ctl_cmd = ctl_cmd;
	if (out_ctl_pipe)
		*out_ctl_pipe = ctl_pipe;
	if (out_force_watchdog)
		*out_force_watchdog = force_watchdog;

	if (ctl_cmd)
		return WD_STARTUP_CTL;
	if (direct_bypass)
		return WD_STARTUP_DIRECT;
	if (is_debugger && !force_watchdog)
		return WD_STARTUP_DIRECT;
	if (fleet_path)
		return WD_STARTUP_FLEET;
	return WD_STARTUP_WATCHDOG;
}

/*
 * Build single-server watchdog configuration and unique default --wd-id / --pipe
 * from CLI arguments. Auto-derives wd-id from (game, port) or PID fallback so
 * multiple default-watched instances never collide on crash dumps, SHM, or pipes.
 */
void WD_BuildSingleServerCfg (int argc, char **argv, uint32 self_pid,
	wd_server_cfg_t *out_cfg, char *out_ctl_pipe, size_t pipe_len)
{
	int			i;
	qboolean	explicit_id = false;
	qboolean	explicit_pipe = false;
	qboolean	has_headless = false;
	qboolean	past_dashdash = false;
	char		parsed_game[32];

	if (!out_cfg)
		return;

	WD_DefaultServerCfg (out_cfg, "server0");
	out_cfg->ip[0] = '\0';
	out_cfg->headless = false;
	parsed_game[0] = '\0';
	if (out_ctl_pipe && pipe_len > 0)
		out_ctl_pipe[0] = '\0';

	for (i = 1; i < argc; i++)
	{
		const char *a = argv[i];
		if (!a)
			continue;

		if (!past_dashdash && !strcmp (a, "--"))
		{
			past_dashdash = true;
			continue;
		}

		if (!past_dashdash)
		{
			if (!strcmp (a, "--watchdog") || !strcmp (a, "--force-watchdog"))
				continue;
			if (!strcmp (a, "--wd-id") && i + 1 < argc)
			{
				WD_StrCopy (out_cfg->id, sizeof(out_cfg->id), argv[++i]);
				explicit_id = true;
				continue;
			}
			else if (!strcmp (a, "--wd-hang-timeout") && i + 1 < argc)
			{
				out_cfg->hang_timeout_s = atoi (argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--wd-load-timeout") && i + 1 < argc)
			{
				out_cfg->load_timeout_s = atoi (argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--wd-fallback-map") && i + 1 < argc)
			{
				WD_StrCopy (out_cfg->fallback_map, sizeof(out_cfg->fallback_map), argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--wd-crash-dir") && i + 1 < argc)
			{
				WD_StrCopy (out_cfg->crash_dir, sizeof(out_cfg->crash_dir), argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--wd-max-dumps") && i + 1 < argc)
			{
				out_cfg->max_crash_dumps = atoi (argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--wd-udp-probe") && i + 1 < argc)
			{
				out_cfg->udp_probe_s = atoi (argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--wd-max-rss-mb") && i + 1 < argc)
			{
				out_cfg->max_rss_mb = atoi (argv[++i]);
				continue;
			}
			else if (!strcmp (a, "--pipe") && i + 1 < argc)
			{
				if (out_ctl_pipe && pipe_len > 0)
					WD_StrCopy (out_ctl_pipe, pipe_len, argv[++i]);
				else
					++i;
				explicit_pipe = true;
				continue;
			}
		}

		{
			size_t curlen = strlen (out_cfg->args);
			qboolean need_quote = (a[0] == '\0' || strchr (a, ' ') != NULL || strchr (a, '\t') != NULL);

			if (!strcmp (a, "-headless"))
				has_headless = true;

			if (i > 1 && WD_IsSetCmd (argv[i - 1]) && i + 1 < argc)
			{
				if (!Q_stricmp (a, "port"))
					out_cfg->port = atoi (argv[i + 1]);
				else if (!Q_stricmp (a, "ip"))
					WD_StrCopy (out_cfg->ip, sizeof(out_cfg->ip), argv[i + 1]);
				else if (!Q_stricmp (a, "game"))
					WD_SanitizeIdToken (argv[i + 1], parsed_game, sizeof(parsed_game), "main");
			}
			else if (!strcmp (a, "port") && i + 1 < argc)
			{
				out_cfg->port = atoi (argv[i + 1]);
			}
			else if (!strcmp (a, "ip") && i + 1 < argc)
			{
				WD_StrCopy (out_cfg->ip, sizeof(out_cfg->ip), argv[i + 1]);
			}

			if (curlen > 0 && curlen + 1 < sizeof(out_cfg->args))
				strcat (out_cfg->args, " ");
			if (need_quote)
				snprintf (out_cfg->args + strlen (out_cfg->args), sizeof(out_cfg->args) - strlen (out_cfg->args), "\"%s\"", a);
			else
				snprintf (out_cfg->args + strlen (out_cfg->args), sizeof(out_cfg->args) - strlen (out_cfg->args), "%s", a);
		}
	}

	out_cfg->headless = has_headless;

	if (!explicit_id)
	{
		const char *g = parsed_game[0] ? parsed_game : "main";
		if (out_cfg->port > 0)
			snprintf (out_cfg->id, sizeof(out_cfg->id), "%s_%d", g, out_cfg->port);
		else
			snprintf (out_cfg->id, sizeof(out_cfg->id), "%s_p%u", g, (unsigned)self_pid);
	}

	if (!explicit_pipe && out_ctl_pipe && pipe_len > 0)
	{
		if (out_cfg->port > 0)
			snprintf (out_ctl_pipe, pipe_len, "kpxded2_%s_%u", out_cfg->id, (unsigned)self_pid);
		else
			snprintf (out_ctl_pipe, pipe_len, "kpxded2_%s", out_cfg->id);
	}
}

#ifndef WD_UNIT_TEST_ONLY

/*
==============================================================================
WORKER-SIDE RUNTIME (ATTACHES TO SUPERVISOR SHM, BEATS, LOG RING, TIER A/C)
==============================================================================
*/

static wd_plat_shm_t	*wd_worker_shm = NULL;
static wd_heartbeat_t	*wd_worker_hb = NULL;
static qboolean			wd_worker_active = false;
static char				wd_worker_shm_name[128];
static char				wd_worker_id[64] = "default";
static char				wd_worker_crash_dir[260] = "crashes";
static uint64			wd_last_rss_sample_ms = 0;

static cvar_t			*wd_allow_test_fault = NULL;
static int				wd_errdrop_streak = 0;
static uint64			wd_errdrop_last_ms = 0;
static char				wd_fallback_map_worker[64] = "kpdm1";

void WD_WorkerPreInit (int argc, char **argv)
{
	int i;

	WD_Plat_GetCleanArgs (&argc, &argv);

	wd_worker_shm_name[0] = '\0';
	for (i = 1; i < argc; i++)
	{
		if (!strcmp (argv[i], "--worker-ipc") && i + 1 < argc)
		{
			WD_StrCopy (wd_worker_shm_name, sizeof(wd_worker_shm_name), argv[++i]);
		}
		else if (!strcmp (argv[i], "--wd-id") && i + 1 < argc)
		{
			WD_StrCopy (wd_worker_id, sizeof(wd_worker_id), argv[++i]);
		}
		else if (!strcmp (argv[i], "--wd-crash-dir") && i + 1 < argc)
		{
			WD_StrCopy (wd_worker_crash_dir, sizeof(wd_worker_crash_dir), argv[++i]);
		}
		else if (!strcmp (argv[i], "--wd-fallback-map") && i + 1 < argc)
		{
			WD_StrCopy (wd_fallback_map_worker, sizeof(wd_fallback_map_worker), argv[++i]);
		}
	}

	if (wd_worker_shm_name[0])
	{
		WD_Plat_WorkerPrepareSilent ();
		wd_worker_shm = WD_Plat_ShmOpen (wd_worker_shm_name, &wd_worker_hb);
		if (wd_worker_shm && wd_worker_hb)
		{
			wd_worker_active = true;
			wd_worker_hb->magic = WD_SHM_MAGIC;
			wd_worker_hb->version = WD_SHM_VERSION;
			wd_worker_hb->worker_pid = WD_Plat_GetSelfPid ();
			wd_worker_hb->state = WD_STATE_BOOTING;
			wd_worker_hb->ctl_cmd = WD_CTL_NONE;
			wd_worker_hb->monotonic_ms = WD_Plat_MonotonicMs ();
			wd_worker_hb->next_expected_wake_ms = 0;
			WD_StrCopy (wd_worker_hb->server_id, sizeof(wd_worker_hb->server_id), wd_worker_id);
			WD_StrCopy (wd_worker_hb->last_stage, sizeof(wd_worker_hb->last_stage), "BOOTING");
		}
	}
}

void WD_WorkerInit (void)
{
	WD_Plat_WorkerInstallCrashHandler (wd_worker_hb, wd_worker_crash_dir, wd_worker_id);
}

void WD_WorkerShutdown (int exit_code)
{
	if (wd_worker_hb)
	{
		wd_worker_hb->exit_code_hint = exit_code;
		if (exit_code == WD_EXIT_CLEAN || exit_code == WD_EXIT_RESTART)
		{
			wd_worker_hb->state = WD_STATE_SHUTTING_DOWN;
			WD_StrCopy (wd_worker_hb->last_stage, sizeof(wd_worker_hb->last_stage), "SHUTTING_DOWN");
		}
		wd_worker_hb->monotonic_ms = WD_Plat_MonotonicMs ();
	}
	if (wd_worker_shm)
	{
		WD_Plat_ShmClose (wd_worker_shm, false);
		wd_worker_shm = NULL;
		wd_worker_hb = NULL;
	}
	wd_worker_active = false;
}

qboolean WD_WorkerIsActive (void)
{
	return wd_worker_active;
}

void WD_WorkerSetStage (const char *stage)
{
	if (!wd_worker_hb || !stage)
		return;
	WD_StrCopy (wd_worker_hb->last_stage, sizeof(wd_worker_hb->last_stage), stage);
}

void WD_LogRingAppend (const char *msg)
{
	uint32	idx;
	size_t	i;

	if (!wd_worker_hb || !msg || !msg[0])
		return;

	idx = wd_worker_hb->log_seq % WD_LOG_RING_LINES;
	for (i = 0; i < WD_LOG_RING_LINE_LEN - 1 && msg[i]; i++)
	{
		char c = msg[i];
		if (c == '\r' || c == '\n')
			c = ' ';
		wd_worker_hb->log_ring[idx][i] = c;
	}
	wd_worker_hb->log_ring[idx][i] = '\0';
	wd_worker_hb->log_seq++;
}

void WD_WorkerBeat (qboolean is_idle, int num_humans, int total_clients, int active_downloads, const char *mapname, uint32 frame_num)
{
	uint64 now_ms;

	if (!wd_worker_hb)
		return;

	now_ms = WD_Plat_MonotonicMs ();
	wd_worker_hb->monotonic_ms = now_ms;
	wd_worker_hb->frame_num = frame_num;
	wd_worker_hb->human_players = num_humans;
	wd_worker_hb->total_clients = total_clients;
	wd_worker_hb->active_downloads = active_downloads;
	if (!wd_worker_hb->listen_port || (server_port > 0 && (int)wd_worker_hb->listen_port != server_port))
	{
		int p = server_port;
		if (p <= 0)
			p = (int)Cvar_VariableValue ("port");
		if (p <= 0)
			p = PORT_SERVER;
		wd_worker_hb->listen_port = (uint16)p;
	}

	if (mapname && mapname[0])
		WD_StrCopy (wd_worker_hb->current_map, sizeof(wd_worker_hb->current_map), mapname);

	if (is_idle)
	{
		wd_worker_hb->next_expected_wake_ms = now_ms + WD_DEFAULT_IDLE_WAKE_MS;
		wd_worker_hb->state = WD_STATE_IDLE;
		wd_worker_hb->rss_kb = WD_Plat_GetSelfRssKb ();
		wd_last_rss_sample_ms = now_ms;
	}
	else
	{
		wd_worker_hb->next_expected_wake_ms = 0;
		wd_worker_hb->state = (sv.state == ss_loading) ? WD_STATE_LOADING : WD_STATE_RUNNING;
		if (!wd_last_rss_sample_ms || (now_ms - wd_last_rss_sample_ms) >= 5000ULL)
		{
			wd_worker_hb->rss_kb = WD_Plat_GetSelfRssKb ();
			wd_last_rss_sample_ms = now_ms;
		}
	}
}

wd_ctl_cmd_t WD_WorkerPollControl (void)
{
	if (!wd_worker_hb)
		return WD_CTL_NONE;
	return (wd_ctl_cmd_t)wd_worker_hb->ctl_cmd;
}

/*
 * Tier A ERR_DROP clean recovery (max 2 in-process map reloads; 3rd exits non-zero to supervisor).
 */
qboolean WD_TierA_OnErrDrop (const char *failed_map, char *out_reload_map, size_t out_len, qboolean *should_exit_to_sup)
{
	uint64 now_ms = WD_Plat_MonotonicMs ();

	if (should_exit_to_sup)
		*should_exit_to_sup = false;

	if (!wd_worker_active)
		return false;

	if (wd_errdrop_last_ms && (now_ms - wd_errdrop_last_ms) >= WD_HEALTHY_RESET_MS)
		wd_errdrop_streak = 0;

	wd_errdrop_streak++;
	wd_errdrop_last_ms = now_ms;

	if (wd_errdrop_streak >= 3)
	{
		if (should_exit_to_sup)
			*should_exit_to_sup = true;
		return false;
	}

	if (wd_errdrop_streak == 2 && wd_fallback_map_worker[0])
		WD_StrCopy (out_reload_map, out_len, wd_fallback_map_worker);
	else if (failed_map && failed_map[0])
		WD_StrCopy (out_reload_map, out_len, failed_map);
	else
		WD_StrCopy (out_reload_map, out_len, wd_fallback_map_worker);

	return (out_reload_map[0] != '\0') ? true : false;
}

void WD_TierA_NoteHealthyTick (void)
{
	if (wd_errdrop_streak > 0 && wd_errdrop_last_ms)
	{
		uint64 now_ms = WD_Plat_MonotonicMs ();
		if ((now_ms - wd_errdrop_last_ms) >= WD_HEALTHY_RESET_MS)
			wd_errdrop_streak = 0;
	}
}

/*
 * Dev/test fault injector (disabled by default: requires +set wd_allow_test_fault 1)
 */
static void WD_TestFault_f (void)
{
	const char *mode;

	if (!wd_allow_test_fault || !wd_allow_test_fault->intvalue)
	{
		Com_Printf ("wd_test_fault is disabled (set wd_allow_test_fault 1 to enable for tests).\n", LOG_SERVER);
		return;
	}

	mode = Cmd_Argv (1);
	if (!strcmp (mode, "segv"))
	{
		volatile int *bad = (volatile int *)(uintptr_t)0x10;
		Com_Printf ("wd_test_fault: triggering Tier C SEGV/AV...\n", LOG_SERVER);
		*bad = 0xDEAD;
	}
	else if (!strcmp (mode, "hang"))
	{
		Com_Printf ("wd_test_fault: triggering intentional hang loop...\n", LOG_SERVER);
		WD_WorkerSetStage ("wd_test_fault:hang");
		for (;;)
			WD_Plat_SleepMs (200);
	}
	else if (!strcmp (mode, "errdrop"))
	{
		Com_Error (ERR_DROP, "wd_test_fault intentional ERR_DROP");
	}
	else if (!strcmp (mode, "exit42"))
	{
		Com_Printf ("wd_test_fault: exiting with WD_EXIT_RESTART (42)...\n", LOG_SERVER);
		SV_Shutdown ("Server restarting...\n", true, false);
		WD_WorkerShutdown (WD_EXIT_RESTART);
		exit (WD_EXIT_RESTART);
	}
	else
	{
		Com_Printf ("Usage: wd_test_fault <segv|hang|errdrop|exit42>\n", LOG_SERVER);
	}
}

void WD_RegisterCommands (void)
{
	wd_allow_test_fault = Cvar_Get ("wd_allow_test_fault", "0", 0);
	Cmd_AddCommand ("wd_test_fault", WD_TestFault_f);
}

/*
==============================================================================
SUPERVISOR LOOP (--watchdog / --fleet)
==============================================================================
*/

typedef struct
{
	wd_server_cfg_t		cfg;
	wd_instance_logic_t	logic;
	wd_plat_shm_t		*shm;
	wd_heartbeat_t		*hb;
	wd_plat_proc_t		*proc;
	char				shm_name[128];
	qboolean			active;
	qboolean			stopping;
	uint64				stop_sent_ms;
	uint64				last_probe_ms;
	int					probe_failures;
} wd_sup_inst_t;

static void WD_SupLog (const char *fmt, ...)
{
	va_list ap;
	char msg[1024];

	va_start (ap, fmt);
	vsnprintf (msg, sizeof(msg) - 1, fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = '\0';

	fprintf (stderr, "[watchdog] %s\n", msg);
	fflush (stderr);
}

static void WD_SupStartInstance (wd_sup_inst_t *inst, const char *exe_path, int idx)
{
	const char *override_map = NULL;
	uint64 now_ms = WD_Plat_MonotonicMs ();

	if (!inst->shm)
	{
		snprintf (inst->shm_name, sizeof(inst->shm_name), "kpxded2_wd_%u_%d",
			(unsigned)WD_Plat_GetSelfPid (), idx);
		inst->shm = WD_Plat_ShmCreate (inst->shm_name, &inst->hb);
		if (!inst->shm || !inst->hb)
		{
			WD_SupLog ("[%s] failed to create heartbeat SHM '%s'", inst->cfg.id, inst->shm_name);
			return;
		}
	}

	memset (inst->hb, 0, sizeof(*inst->hb));
	inst->hb->magic = WD_SHM_MAGIC;
	inst->hb->version = WD_SHM_VERSION;
	inst->hb->state = WD_STATE_BOOTING;
	inst->hb->monotonic_ms = now_ms;
	WD_StrCopy (inst->hb->server_id, sizeof(inst->hb->server_id), inst->cfg.id);
	WD_StrCopy (inst->hb->last_stage, sizeof(inst->hb->last_stage), "SPAWNING");

	if (inst->logic.use_fallback_map && inst->cfg.fallback_map[0])
	{
		override_map = inst->cfg.fallback_map;
		WD_SupLog ("[%s] poison-map fallback active after %d crashes on '%s' -> launching +map %s",
			inst->cfg.id, inst->logic.same_map_crashes, inst->logic.last_crash_map, override_map);
	}

	WD_Plat_EnsureDir (inst->cfg.crash_dir);
	inst->proc = WD_Plat_SpawnWorker (exe_path, &inst->cfg, inst->shm_name, override_map);
	if (!inst->proc)
	{
		WD_SupLog ("[%s] failed to spawn worker process", inst->cfg.id);
		WD_LogicOnExit (&inst->logic, 1, inst->hb->current_map, now_ms);
		return;
	}

	inst->logic.start_ms = now_ms;
	inst->logic.next_restart_ms = 0;
	inst->stopping = false;
	inst->probe_failures = 0;
	inst->last_probe_ms = now_ms;
	WD_SupLog ("[%s] spawned worker pid=%u (port=%d)", inst->cfg.id, (unsigned)WD_Plat_GetWorkerPid (inst->proc), inst->cfg.port);
}

static void WD_SupRequestStop (wd_sup_inst_t *inst, wd_ctl_cmd_t cmd, uint64 now_ms)
{
	if (!inst->proc || !inst->hb)
		return;
	if (!inst->stopping)
	{
		inst->hb->ctl_cmd = (int32)cmd;
		inst->stopping = true;
		inst->stop_sent_ms = now_ms;
		WD_Plat_WakeWorker (inst->proc, &inst->cfg, inst->hb, cmd);
	}
}

static void WD_SupReconcileFleet (wd_sup_inst_t *insts, const wd_fleet_cfg_t *new_cfg, uint64 now_ms)
{
	int i, j;

	/* Mark removed/disabled servers for graceful stop; update modified servers */
	for (i = 0; i < WD_MAX_SERVERS; i++)
	{
		int match = -1;
		if (!insts[i].active)
			continue;

		for (j = 0; j < new_cfg->count; j++)
		{
			if (!strcmp (insts[i].cfg.id, new_cfg->servers[j].id))
			{
				match = j;
				break;
			}
		}

		if (match < 0 || !new_cfg->servers[match].enabled)
		{
			WD_SupLog ("[%s] hot-reload: disabled/removed -> stopping gracefully", insts[i].cfg.id);
			insts[i].logic.pending_stop = true;
			insts[i].logic.pending_reload = false;
			if (insts[i].proc)
				WD_SupRequestStop (&insts[i], WD_CTL_QUIT, now_ms);
			else
				insts[i].active = false;
		}
		else if (WD_ServerCfgChanged (&insts[i].cfg, &new_cfg->servers[match]))
		{
			int humans = insts[i].hb ? (int)insts[i].hb->human_players : 0;
			insts[i].cfg = new_cfg->servers[match];
			insts[i].logic.pending_stop = false;
			if (insts[i].proc)
			{
				if (WD_ShouldReloadNow (insts[i].cfg.hot_reload_policy, humans))
				{
					WD_SupLog ("[%s] hot-reload: config changed (humans=%d) -> recycling now", insts[i].cfg.id, humans);
					insts[i].logic.pending_reload = false;
					WD_SupRequestStop (&insts[i], WD_CTL_RELOAD_EXIT, now_ms);
				}
				else
				{
					WD_SupLog ("[%s] hot-reload: config changed (humans=%d) -> deferring until empty", insts[i].cfg.id, humans);
					insts[i].logic.pending_reload = true;
				}
			}
		}
	}

	/* Add newly enabled servers */
	for (j = 0; j < new_cfg->count; j++)
	{
		qboolean exists = false;
		if (!new_cfg->servers[j].enabled)
			continue;
		for (i = 0; i < WD_MAX_SERVERS; i++)
		{
			if (insts[i].active && !strcmp (insts[i].cfg.id, new_cfg->servers[j].id))
			{
				exists = true;
				break;
			}
		}
		if (!exists)
		{
			for (i = 0; i < WD_MAX_SERVERS; i++)
			{
				if (!insts[i].active)
				{
					memset (&insts[i], 0, sizeof(insts[i]));
					insts[i].cfg = new_cfg->servers[j];
					insts[i].active = true;
					WD_SupLog ("[%s] hot-reload: added new server instance", insts[i].cfg.id);
					break;
				}
			}
		}
	}
}

static int WD_RunSupervisorLoop (wd_fleet_cfg_t *fleet, const char *fleet_ini_path, qboolean single_mode)
{
	static wd_sup_inst_t insts[WD_MAX_SERVERS];
	char	exe_path[520];
	int64	ini_mtime = 0;
	uint64	last_ini_check_ms = 0;
	qboolean sup_stopping = false;
	uint64	sup_stop_start_ms = 0;
	int		i;

	if (!WD_Plat_GetSelfExePath (exe_path, sizeof(exe_path)))
	{
		WD_SupLog ("Failed to determine executable path");
		return 1;
	}

	WD_Plat_SupInit (fleet->ctl_pipe);
	memset (insts, 0, sizeof(insts));

	for (i = 0; i < fleet->count && i < WD_MAX_SERVERS; i++)
	{
		if (!fleet->servers[i].enabled)
			continue;
		insts[i].cfg = fleet->servers[i];
		insts[i].active = true;
		WD_SupStartInstance (&insts[i], exe_path, i);
	}

	if (fleet_ini_path && fleet_ini_path[0])
		WD_Plat_GetFileMtime (fleet_ini_path, &ini_mtime);

	WD_Plat_SupNotifyReady (single_mode ? "watchdog supervising server" : "fleet supervisor running");

	for (;;)
	{
		uint64	now_ms = WD_Plat_MonotonicMs ();
		int		alive_count = 0;
		int		active_count = 0;

		if (!sup_stopping && WD_Plat_SupPollStop ())
		{
			WD_SupLog ("Supervisor shutdown requested; stopping all workers gracefully...");
			WD_Plat_SupNotifyStopping ();
			sup_stopping = true;
			sup_stop_start_ms = now_ms;
			for (i = 0; i < WD_MAX_SERVERS; i++)
			{
				if (insts[i].active && insts[i].proc)
					WD_SupRequestStop (&insts[i], WD_CTL_QUIT, now_ms);
			}
		}

		/* Hot-reload check for --fleet servers.ini (SIGHUP / control pipe / 1s mtime poll) */
		if (!sup_stopping && fleet_ini_path && fleet_ini_path[0])
		{
			qboolean do_reload = WD_Plat_SupPollReload ();
			if (!do_reload && (now_ms - last_ini_check_ms) >= 1000ULL)
			{
				int64 cur_mtime = 0;
				last_ini_check_ms = now_ms;
				if (WD_Plat_GetFileMtime (fleet_ini_path, &cur_mtime) && cur_mtime != ini_mtime)
				{
					ini_mtime = cur_mtime;
					do_reload = true;
				}
			}

			if (do_reload)
			{
				wd_fleet_cfg_t updated;
				char err[256];
				if (WD_ParseFleetINIFile (fleet_ini_path, &updated, err, sizeof(err)))
				{
					WD_SupLog ("Reloaded fleet config '%s' (%d server entries)", fleet_ini_path, updated.count);
					WD_SupReconcileFleet (insts, &updated, now_ms);
				}
				else
				{
					WD_SupLog ("Ignoring invalid fleet config reload '%s': %s", fleet_ini_path, err);
				}
			}
		}

		for (i = 0; i < WD_MAX_SERVERS; i++)
		{
			wd_sup_inst_t *inst = &insts[i];
			if (!inst->active)
				continue;
			active_count++;

			if (inst->proc)
			{
				int exit_code = 0;

				/* Handle out-of-process crash capture triggered by worker Tier C handler */
				if (inst->hb && inst->hb->crash_pending)
				{
					char prefix[96];
					WD_SupLog ("[%s] worker crash signaled (code=0x%x stage='%s' map='%s') -> capturing out-of-process dump",
						inst->cfg.id, (unsigned)inst->hb->crash_code, inst->hb->last_stage, inst->hb->current_map);
					WD_Plat_CaptureDump (inst->proc, inst->hb, inst->cfg.crash_dir, inst->cfg.id, "crash");
					snprintf (prefix, sizeof(prefix), "kpxded2-%s-", inst->cfg.id);
					WD_PruneCrashDumps (inst->cfg.crash_dir, prefix, inst->cfg.max_crash_dumps);
					inst->hb->crash_pending = 0;
				}

				if (WD_Plat_PollWorkerExit (inst->proc, &exit_code))
				{
					char last_map[64];
					int effective_exit = exit_code;

					WD_StrCopy (last_map, sizeof(last_map), inst->hb ? inst->hb->current_map : "");
					if (inst->hb && inst->hb->exit_code_hint == WD_EXIT_RESTART && exit_code == 0)
						effective_exit = WD_EXIT_RESTART;

					WD_Plat_FreeWorker (inst->proc);
					inst->proc = NULL;
					inst->stopping = false;

					if (sup_stopping || inst->logic.pending_stop)
					{
						inst->active = false;
						continue;
					}

					if (effective_exit != WD_EXIT_CLEAN && effective_exit != WD_EXIT_RESTART &&
						inst->hb && inst->hb->state != WD_STATE_SHUTTING_DOWN)
					{
						char prefix[96];
						WD_SupLog ("[%s] worker exited unexpectedly (code=%d map='%s' stage='%s')",
							inst->cfg.id, effective_exit, last_map, inst->hb->last_stage);
						snprintf (prefix, sizeof(prefix), "kpxded2-%s-", inst->cfg.id);
						WD_PruneCrashDumps (inst->cfg.crash_dir, prefix, inst->cfg.max_crash_dumps);
					}

					WD_LogicOnExit (&inst->logic, effective_exit, last_map, now_ms);

					if (inst->logic.stopped_cleanly)
					{
						WD_SupLog ("[%s] worker exited cleanly (code 0)", inst->cfg.id);
						inst->active = false;
						continue;
					}

					if (inst->logic.next_restart_ms <= now_ms)
					{
						WD_SupStartInstance (inst, exe_path, i);
						if (inst->proc)
							alive_count++;
					}
					else
					{
						WD_SupLog ("[%s] scheduling respawn in %u ms (consecutive crashes=%d)",
							inst->cfg.id, (unsigned)(inst->logic.next_restart_ms - now_ms), inst->logic.consecutive_crashes);
					}
					continue;
				}

				alive_count++;

				/* Stopping grace timeout (10s) */
				if (inst->stopping)
				{
					if ((now_ms - inst->stop_sent_ms) >= 10000ULL)
					{
						WD_SupLog ("[%s] graceful stop timed out; force-terminating worker", inst->cfg.id);
						WD_Plat_KillWorker (inst->proc);
					}
					continue;
				}

				/* Reset backoff / poison-map state once healthy uptime >= 120s */
				if (inst->logic.consecutive_crashes > 0 && WD_ShouldResetHealth (inst->logic.start_ms, now_ms))
				{
					inst->logic.consecutive_crashes = 0;
					inst->logic.same_map_crashes = 0;
					inst->logic.use_fallback_map = false;
				}

				/* Deferred when_empty hot-reload trigger */
				if (inst->logic.pending_reload && inst->hb &&
					WD_ShouldReloadNow (inst->cfg.hot_reload_policy, (int)inst->hb->human_players))
				{
					WD_SupLog ("[%s] server empty -> applying deferred hot-reload", inst->cfg.id);
					inst->logic.pending_reload = false;
					WD_SupRequestStop (inst, WD_CTL_RELOAD_EXIT, now_ms);
					continue;
				}

				/* RSS leak guard */
				if (inst->hb && inst->cfg.max_rss_mb > 0)
				{
					wd_rss_status_t rs = WD_CheckRSS (inst->hb->rss_kb, &inst->cfg);
					if (rs == WD_RSS_HARD_EXCEEDED)
					{
						WD_SupLog ("[%s] RSS %u KB exceeded hard cap %d MB -> recycling",
							inst->cfg.id, (unsigned)inst->hb->rss_kb, inst->cfg.max_rss_mb);
						WD_SupRequestStop (inst, WD_CTL_RELOAD_EXIT, now_ms);
						continue;
					}
					else if (rs == WD_RSS_SOFT_EXCEEDED && inst->hb->human_players <= 0)
					{
						WD_SupLog ("[%s] RSS %u KB exceeded soft cap while empty -> recycling",
							inst->cfg.id, (unsigned)inst->hb->rss_kb);
						WD_SupRequestStop (inst, WD_CTL_RELOAD_EXIT, now_ms);
						continue;
					}
				}

				/* Hang check (respecting 5-minute WD_STATE_IDLE suppression!) */
				if (inst->hb && WD_CheckHang (inst->hb, &inst->cfg, inst->logic.start_ms, now_ms))
				{
					char prefix[96];
					char last_map[64];
					WD_StrCopy (last_map, sizeof(last_map), inst->hb->current_map);
					WD_SupLog ("[%s] HANG detected (state=%d stage='%s' map='%s') -> capturing out-of-process dump & restarting",
						inst->cfg.id, (int)inst->hb->state, inst->hb->last_stage, last_map);
					WD_Plat_CaptureDump (inst->proc, inst->hb, inst->cfg.crash_dir, inst->cfg.id, "hang");
					snprintf (prefix, sizeof(prefix), "kpxded2-%s-", inst->cfg.id);
					WD_PruneCrashDumps (inst->cfg.crash_dir, prefix, inst->cfg.max_crash_dumps);
					WD_Plat_KillWorker (inst->proc);
					WD_Plat_FreeWorker (inst->proc);
					inst->proc = NULL;
					WD_LogicOnExit (&inst->logic, 137, last_map, now_ms);
					if (inst->logic.next_restart_ms <= now_ms)
						WD_SupStartInstance (inst, exe_path, i);
					continue;
				}

				/* Optional UDP loopback self-probe */
				{
					int probe_port = inst->cfg.port > 0 ? inst->cfg.port : (inst->hb ? (int)inst->hb->listen_port : 0);
					if (inst->cfg.udp_probe_s > 0 && probe_port > 0 && inst->hb &&
						(inst->hb->state == WD_STATE_RUNNING || inst->hb->state == WD_STATE_IDLE) &&
						(now_ms - inst->last_probe_ms) >= (uint64)inst->cfg.udp_probe_s * 1000ULL)
					{
						inst->last_probe_ms = now_ms;
						if (WD_Plat_UdpPingProbe (inst->cfg.ip[0] ? inst->cfg.ip : "127.0.0.1", probe_port, 5000))
						{
							inst->probe_failures = 0;
						}
						else if (++inst->probe_failures >= 2)
						{
							char prefix[96];
							WD_SupLog ("[%s] UDP self-probe failed %d times on port %d -> capturing dump & restarting",
								inst->cfg.id, inst->probe_failures, probe_port);
							WD_Plat_CaptureDump (inst->proc, inst->hb, inst->cfg.crash_dir, inst->cfg.id, "udp_probe");
							snprintf (prefix, sizeof(prefix), "kpxded2-%s-", inst->cfg.id);
							WD_PruneCrashDumps (inst->cfg.crash_dir, prefix, inst->cfg.max_crash_dumps);
							WD_Plat_KillWorker (inst->proc);
							WD_Plat_FreeWorker (inst->proc);
							inst->proc = NULL;
							WD_LogicOnExit (&inst->logic, 138, inst->hb->current_map, now_ms);
						}
					}
				}
			}
			else if (!sup_stopping && !inst->logic.stopped_cleanly && !inst->logic.pending_stop)
			{
				if (now_ms >= inst->logic.next_restart_ms)
				{
					WD_SupStartInstance (inst, exe_path, i);
					if (inst->proc)
						alive_count++;
				}
			}
		}

		if (sup_stopping)
		{
			if (alive_count == 0)
				break;
			if ((now_ms - sup_stop_start_ms) >= 10000ULL)
			{
				for (i = 0; i < WD_MAX_SERVERS; i++)
				{
					if (insts[i].proc)
					{
						WD_Plat_KillWorker (insts[i].proc);
						WD_Plat_FreeWorker (insts[i].proc);
						insts[i].proc = NULL;
					}
				}
				break;
			}
		}
		else if (single_mode && active_count == 0)
		{
			break;
		}

		WD_Plat_SleepMs (100u);
	}

	for (i = 0; i < WD_MAX_SERVERS; i++)
	{
		if (insts[i].proc)
		{
			WD_Plat_KillWorker (insts[i].proc);
			WD_Plat_FreeWorker (insts[i].proc);
			insts[i].proc = NULL;
		}
		if (insts[i].shm)
		{
			WD_Plat_ShmClose (insts[i].shm, true);
			insts[i].shm = NULL;
			insts[i].hb = NULL;
		}
	}

	WD_Plat_SupShutdown ();
	return 0;
}

/*
 * Check CLI for default-on single-server watchdog, --fleet, or --ctl before starting server.
 * Returns true if supervisor/ctl mode ran (caller should return *out_exit_code).
 */
qboolean WD_MaybeRunSupervisor (int argc, char **argv, int *out_exit_code)
{
	wd_startup_mode_t mode;
	const char	*fleet_path = NULL;
	const char	*ctl_cmd = NULL;
	const char	*ctl_pipe = "kpxded2_fleet";
	qboolean	force_watchdog = false;
	wd_fleet_cfg_t fleet;
	wd_server_cfg_t single;
	char		err[256];

	if (out_exit_code)
		*out_exit_code = 0;

	WD_Plat_GetCleanArgs (&argc, &argv);

	mode = WD_ClassifyStartupArgs (argc, argv, WD_Plat_IsDebuggerAttached (),
		&fleet_path, &ctl_cmd, &ctl_pipe, &force_watchdog);
	(void)force_watchdog;

	if (mode == WD_STARTUP_DIRECT)
		return false;

	if (mode == WD_STARTUP_CTL)
	{
		qboolean ok = WD_Plat_SendControl (ctl_pipe, ctl_cmd);
		if (out_exit_code)
			*out_exit_code = ok ? 0 : 1;
		return true;
	}

	if (mode == WD_STARTUP_FLEET)
	{
		if (!WD_ParseFleetINIFile (fleet_path, &fleet, err, sizeof(err)))
		{
			WD_SupLog ("Failed to parse fleet file '%s': %s", fleet_path, err);
			if (out_exit_code)
				*out_exit_code = 1;
			return true;
		}
		if (out_exit_code)
			*out_exit_code = WD_RunSupervisorLoop (&fleet, fleet_path, false);
		return true;
	}

	/* Single-server watchdog mode (default-on unless --nowatchdog / bypass) */
	memset (&fleet, 0, sizeof(fleet));
	WD_BuildSingleServerCfg (argc, argv, WD_Plat_GetSelfPid (), &single,
		fleet.ctl_pipe, sizeof(fleet.ctl_pipe));
	if (!single.headless && WD_Plat_IsLaunchedHidden ())
		single.headless = true;

	fleet.count = 1;
	fleet.servers[0] = single;

	if (out_exit_code)
		*out_exit_code = WD_RunSupervisorLoop (&fleet, NULL, true);
	return true;
}

#endif /* !WD_UNIT_TEST_ONLY */
