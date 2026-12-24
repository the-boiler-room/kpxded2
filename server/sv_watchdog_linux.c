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
// sv_watchdog_linux.c -- Linux x86 watchdog backend (PR_SET_PDEATHSIG, systemd Type=notify, sigaltstack)

#ifndef _WIN32

#define _GNU_SOURCE
#include "sv_watchdog.h"

#include <arpa/inet.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

struct wd_plat_shm_s
{
	int				fd;
	char			path[192];
	wd_heartbeat_t	*view;
};

struct wd_plat_proc_s
{
	pid_t	pid;
};

static volatile sig_atomic_t wd_stop_flag = 0;
static volatile sig_atomic_t wd_reload_flag = 0;
static int					 wd_ctl_sock = -1;
static char					 wd_ctl_sock_path[128];

/* Worker Tier C async-signal-safe crash handler state */
static byte					 wd_sigstack_mem[65536];
static wd_heartbeat_t		*wd_crash_hb = NULL;
static char					 wd_crash_dir_local[260] = "crashes";
static char					 wd_crash_id_local[64] = "default";

uint64 WD_Plat_MonotonicMs (void)
{
	struct timespec ts;
	clock_gettime (CLOCK_MONOTONIC, &ts);
	return (uint64)ts.tv_sec * 1000ULL + (uint64)(ts.tv_nsec / 1000000L);
}

void WD_Plat_SleepMs (uint32 ms)
{
	struct timespec req;
	req.tv_sec = (time_t)(ms / 1000u);
	req.tv_nsec = (long)(ms % 1000u) * 1000000L;
	nanosleep (&req, NULL);
}

uint32 WD_Plat_GetSelfPid (void)
{
	return (uint32)getpid ();
}

uint32 WD_Plat_GetSelfRssKb (void)
{
	int		fd;
	char	buf[128];
	ssize_t	n;
	unsigned long size_pages = 0, rss_pages = 0;
	long	page_sz;

	fd = open ("/proc/self/statm", O_RDONLY);
	if (fd < 0)
		return 0;
	n = read (fd, buf, sizeof(buf) - 1);
	close (fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';

	if (sscanf (buf, "%lu %lu", &size_pages, &rss_pages) < 2)
		return 0;

	page_sz = sysconf (_SC_PAGESIZE);
	if (page_sz <= 0)
		page_sz = 4096;
	return (uint32)((rss_pages * (unsigned long)page_sz) / 1024UL);
}

qboolean WD_Plat_GetSelfExePath (char *out, size_t outlen)
{
	ssize_t n;
	if (!out || outlen == 0)
		return false;
	n = readlink ("/proc/self/exe", out, outlen - 1);
	if (n <= 0 || (size_t)n >= outlen)
		return false;
	out[n] = '\0';
	return true;
}

qboolean WD_Plat_GetFileMtime (const char *path, int64 *out_mtime)
{
	struct stat st;
	if (!path || !out_mtime)
		return false;
	if (stat (path, &st) != 0)
		return false;
	*out_mtime = (int64)st.st_mtime * 1000000000LL + (int64)st.st_mtim.tv_nsec;
	return true;
}

void WD_Plat_EnsureDir (const char *path)
{
	char	buf[300];
	char	*p;

	if (!path || !path[0])
		return;
	snprintf (buf, sizeof(buf), "%s", path);

	for (p = buf + 1; *p; p++)
	{
		if (*p == '/')
		{
			*p = '\0';
			mkdir (buf, 0755);
			*p = '/';
		}
	}
	mkdir (buf, 0755);
}

qboolean WD_Plat_IsDebuggerAttached (void)
{
	FILE	*f = fopen ("/proc/self/status", "r");
	char	line[256];
	qboolean traced = false;

	if (!f)
		return false;
	while (fgets (line, sizeof(line), f))
	{
		if (!strncmp (line, "TracerPid:", 10))
		{
			if (atoi (line + 10) != 0)
				traced = true;
			break;
		}
	}
	fclose (f);
	return traced;
}

wd_plat_shm_t *WD_Plat_ShmCreate (const char *name, wd_heartbeat_t **out_ptr)
{
	wd_plat_shm_t *shm;

	if (!name || !out_ptr)
		return NULL;
	*out_ptr = NULL;

	shm = (wd_plat_shm_t *)calloc (1, sizeof(*shm));
	if (!shm)
		return NULL;

	snprintf (shm->path, sizeof(shm->path), "/tmp/%s.shm", name);
	unlink (shm->path);
	shm->fd = open (shm->path, O_CREAT | O_EXCL | O_NOFOLLOW | O_RDWR | O_CLOEXEC, 0600);
	if (shm->fd < 0)
	{
		free (shm);
		return NULL;
	}
	if (ftruncate (shm->fd, (off_t)sizeof(wd_heartbeat_t)) != 0)
	{
		close (shm->fd);
		unlink (shm->path);
		free (shm);
		return NULL;
	}

	shm->view = (wd_heartbeat_t *)mmap (NULL, sizeof(wd_heartbeat_t), PROT_READ | PROT_WRITE, MAP_SHARED, shm->fd, 0);
	if (shm->view == MAP_FAILED)
	{
		close (shm->fd);
		unlink (shm->path);
		free (shm);
		return NULL;
	}

	*out_ptr = shm->view;
	return shm;
}

wd_plat_shm_t *WD_Plat_ShmOpen (const char *name, wd_heartbeat_t **out_ptr)
{
	wd_plat_shm_t *shm;

	if (!name || !out_ptr)
		return NULL;
	*out_ptr = NULL;

	shm = (wd_plat_shm_t *)calloc (1, sizeof(*shm));
	if (!shm)
		return NULL;

	snprintf (shm->path, sizeof(shm->path), "/tmp/%s.shm", name);
	shm->fd = open (shm->path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (shm->fd < 0)
	{
		free (shm);
		return NULL;
	}

	shm->view = (wd_heartbeat_t *)mmap (NULL, sizeof(wd_heartbeat_t), PROT_READ | PROT_WRITE, MAP_SHARED, shm->fd, 0);
	if (shm->view == MAP_FAILED)
	{
		close (shm->fd);
		free (shm);
		return NULL;
	}

	*out_ptr = shm->view;
	return shm;
}

void WD_Plat_ShmClose (wd_plat_shm_t *shm, qboolean unlink_backing)
{
	if (!shm)
		return;
	if (shm->view && shm->view != MAP_FAILED)
		munmap (shm->view, sizeof(wd_heartbeat_t));
	if (shm->fd >= 0)
		close (shm->fd);
	if (unlink_backing && shm->path[0])
		unlink (shm->path);
	free (shm);
}

static void WD_SupSignalHandler (int sig)
{
	if (sig == SIGHUP)
		wd_reload_flag = 1;
	else
		wd_stop_flag = 1;
}

/* Pure POSIX sd_notify() over NOTIFY_SOCKET (zero libsystemd dependency) */
static void WD_SdNotify (const char *state)
{
	const char			*sock_path;
	int					fd;
	struct sockaddr_un	addr;
	socklen_t			addrlen;

	if (!state || !state[0])
		return;
	sock_path = getenv ("NOTIFY_SOCKET");
	if (!sock_path || !sock_path[0])
		return;
	if (sock_path[0] != '/' && sock_path[0] != '@')
		return;

	fd = socket (AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return;

	memset (&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf (addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
	if (addr.sun_path[0] == '@')
		addr.sun_path[0] = '\0';
	addrlen = (socklen_t)(offsetof (struct sockaddr_un, sun_path) + strlen (sock_path));
	sendto (fd, state, strlen (state), MSG_NOSIGNAL, (struct sockaddr *)&addr, addrlen);
	close (fd);
}

static void WD_PollCtlSocket (void)
{
	char	buf[128];
	ssize_t	n;

	if (wd_ctl_sock < 0)
		return;
	n = recv (wd_ctl_sock, buf, sizeof(buf) - 1, MSG_DONTWAIT);
	if (n > 0)
	{
		buf[n] = '\0';
		if (!strncmp (buf, "reload", 6))
			wd_reload_flag = 1;
		else if (!strncmp (buf, "stop", 4) || !strncmp (buf, "quit", 4))
			wd_stop_flag = 1;
	}
}

qboolean WD_Plat_SupInit (const char *ctl_pipe_name)
{
	struct sigaction sa;

	wd_stop_flag = 0;
	wd_reload_flag = 0;

	memset (&sa, 0, sizeof(sa));
	sa.sa_handler = WD_SupSignalHandler;
	sigemptyset (&sa.sa_mask);
	sigaction (SIGTERM, &sa, NULL);
	sigaction (SIGINT, &sa, NULL);
	sigaction (SIGHUP, &sa, NULL);
	signal (SIGPIPE, SIG_IGN);

	wd_ctl_sock = -1;
	wd_ctl_sock_path[0] = '\0';
	if (ctl_pipe_name && ctl_pipe_name[0])
	{
		struct sockaddr_un addr;
		snprintf (wd_ctl_sock_path, sizeof(wd_ctl_sock_path), "/tmp/kpxded2_sup_%s.sock", ctl_pipe_name);
		unlink (wd_ctl_sock_path);
		wd_ctl_sock = socket (AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		if (wd_ctl_sock >= 0)
		{
			mode_t old_umask;
			int bind_rc;

			memset (&addr, 0, sizeof(addr));
			addr.sun_family = AF_UNIX;
			snprintf (addr.sun_path, sizeof(addr.sun_path), "%s", wd_ctl_sock_path);
			old_umask = umask (0077);
			bind_rc = bind (wd_ctl_sock, (struct sockaddr *)&addr, sizeof(addr));
			umask (old_umask);
			if (bind_rc != 0)
			{
				close (wd_ctl_sock);
				wd_ctl_sock = -1;
			}
			else
			{
				chmod (wd_ctl_sock_path, 0600);
			}
		}
	}

	return true;
}

void WD_Plat_SupShutdown (void)
{
	if (wd_ctl_sock >= 0)
	{
		close (wd_ctl_sock);
		wd_ctl_sock = -1;
	}
	if (wd_ctl_sock_path[0])
	{
		unlink (wd_ctl_sock_path);
		wd_ctl_sock_path[0] = '\0';
	}
	if (isatty (STDIN_FILENO))
	{
		int fl = fcntl (STDIN_FILENO, F_GETFL, 0);
		if (fl >= 0 && (fl & O_NONBLOCK))
			fcntl (STDIN_FILENO, F_SETFL, fl & ~O_NONBLOCK);
	}
}

qboolean WD_Plat_SupPollReload (void)
{
	WD_PollCtlSocket ();
	if (wd_reload_flag)
	{
		wd_reload_flag = 0;
		return true;
	}
	return false;
}

qboolean WD_Plat_SupPollStop (void)
{
	WD_PollCtlSocket ();
	return wd_stop_flag ? true : false;
}

void WD_Plat_SupNotifyReady (const char *status_msg)
{
	char msg[256];
	snprintf (msg, sizeof(msg), "READY=1\nSTATUS=%s", status_msg ? status_msg : "running");
	WD_SdNotify (msg);
}

void WD_Plat_SupNotifyStatus (const char *status_msg)
{
	char msg[256];
	snprintf (msg, sizeof(msg), "STATUS=%s\nWATCHDOG=1", status_msg ? status_msg : "running");
	WD_SdNotify (msg);
}

void WD_Plat_SupNotifyStopping (void)
{
	WD_SdNotify ("STOPPING=1");
}

qboolean WD_Plat_SendControl (const char *ctl_pipe_name, const char *cmd)
{
	int					fd;
	struct sockaddr_un	addr;
	ssize_t				n;

	if (!ctl_pipe_name || !cmd)
		return false;

	fd = socket (AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;

	memset (&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf (addr.sun_path, sizeof(addr.sun_path), "/tmp/kpxded2_sup_%s.sock", ctl_pipe_name);
	n = sendto (fd, cmd, strlen (cmd), 0, (struct sockaddr *)&addr, sizeof(addr));
	close (fd);
	return (n > 0) ? true : false;
}

static int WD_TokenizeArgs (char *buf, char **argv, int max_argv)
{
	int		argc = 0;
	char	*p = buf;

	while (*p && argc < max_argv - 1)
	{
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			break;

		if (*p == '"')
		{
			p++;
			argv[argc++] = p;
			while (*p && *p != '"')
				p++;
			if (*p == '"')
				*p++ = '\0';
		}
		else
		{
			argv[argc++] = p;
			while (*p && *p != ' ' && *p != '\t')
				p++;
			if (*p)
				*p++ = '\0';
		}
	}
	argv[argc] = NULL;
	return argc;
}

wd_plat_proc_t *WD_Plat_SpawnWorker (const char *exe_path, const wd_server_cfg_t *cfg, const char *shm_name, const char *override_map)
{
	pid_t			parent_pid;
	pid_t			pid;
	wd_plat_proc_t	*proc;
	char			args_buf[1280];
	char			port_str[16];
	char			*argv[128];
	int				argc = 0;

	if (!exe_path || !cfg || !shm_name)
		return NULL;

	WD_BuildArgsWithMap (cfg->args, override_map, args_buf, sizeof(args_buf));
	snprintf (port_str, sizeof(port_str), "%d", cfg->port);

	parent_pid = getpid ();
	pid = fork ();
	if (pid < 0)
		return NULL;

	if (pid == 0)
	{
		int devnull;

		/* Prevent orphans if supervisor dies unexpectedly */
		prctl (PR_SET_PDEATHSIG, SIGTERM);
		if (getppid () != parent_pid)
			_exit (1);

		if (cfg->basedir[0])
		{
			if (chdir (cfg->basedir) != 0)
				_exit (126);
		}

		if (cfg->cpu_affinity)
		{
			cpu_set_t set;
			int bit;
			CPU_ZERO (&set);
			for (bit = 0; bit < 32; bit++)
			{
				if (cfg->cpu_affinity & (1u << bit))
					CPU_SET (bit, &set);
			}
			sched_setaffinity (0, sizeof(set), &set);
		}

		if (cfg->priority > 0)
			setpriority (PRIO_PROCESS, 0, -5);
		else if (cfg->priority < 0)
			setpriority (PRIO_PROCESS, 0, 5);

		if (cfg->headless || !isatty (STDIN_FILENO))
		{
			devnull = open ("/dev/null", O_RDONLY);
			if (devnull >= 0)
			{
				dup2 (devnull, STDIN_FILENO);
				close (devnull);
			}
		}

		argv[argc++] = (char *)exe_path;
		argv[argc++] = "--worker-ipc";
		argv[argc++] = (char *)shm_name;
		argv[argc++] = "--wd-id";
		argv[argc++] = (char *)cfg->id;
		argv[argc++] = "--wd-crash-dir";
		argv[argc++] = (char *)cfg->crash_dir;
		argv[argc++] = "--wd-fallback-map";
		argv[argc++] = (char *)cfg->fallback_map;
		if (cfg->headless || !isatty (STDIN_FILENO))
		{
			argv[argc++] = "+set";
			argv[argc++] = "nostdin";
			argv[argc++] = "1";
		}

		if (cfg->gamedir[0] && argc + 3 < 120)
		{
			argv[argc++] = "+set";
			argv[argc++] = "game";
			argv[argc++] = (char *)cfg->gamedir;
		}
		if (cfg->ip[0] && !strstr (args_buf, "+set ip ") && argc + 3 < 120)
		{
			argv[argc++] = "+set";
			argv[argc++] = "ip";
			argv[argc++] = (char *)cfg->ip;
		}
		if (cfg->port > 0 && !strstr (args_buf, "+set port ") && argc + 3 < 120)
		{
			argv[argc++] = "+set";
			argv[argc++] = "port";
			argv[argc++] = port_str;
		}
		if (cfg->geoipdb[0] && argc + 3 < 120)
		{
			argv[argc++] = "+set";
			argv[argc++] = "sv_geoipdb";
			argv[argc++] = (char *)cfg->geoipdb;
		}

		argc += WD_TokenizeArgs (args_buf, &argv[argc], 128 - argc);
		argv[argc] = NULL;

		execv (exe_path, argv);
		_exit (127);
	}

	proc = (wd_plat_proc_t *)calloc (1, sizeof(*proc));
	if (!proc)
	{
		kill (pid, SIGKILL);
		waitpid (pid, NULL, 0);
		return NULL;
	}
	proc->pid = pid;
	return proc;
}

qboolean WD_Plat_PollWorkerExit (wd_plat_proc_t *proc, int *out_exit_code)
{
	int		status = 0;
	pid_t	r;

	if (!proc || proc->pid <= 0)
		return true;

	r = waitpid (proc->pid, &status, WNOHANG);
	if (r == 0)
		return false;
	if (r < 0 && errno == EINTR)
		return false;

	if (out_exit_code)
	{
		if (WIFEXITED (status))
			*out_exit_code = WEXITSTATUS (status);
		else if (WIFSIGNALED (status))
			*out_exit_code = 128 + WTERMSIG (status);
		else
			*out_exit_code = 1;
	}
	proc->pid = 0;
	return true;
}

void WD_Plat_WakeWorker (wd_plat_proc_t *proc, const wd_server_cfg_t *cfg, const wd_heartbeat_t *hb, wd_ctl_cmd_t cmd)
{
	(void)cfg;
	(void)hb;
	(void)cmd;
	if (!proc || proc->pid <= 0)
		return;
	/* SIGTERM wakes ppoll immediately via Sys_KillServer self-pipe */
	kill (proc->pid, SIGTERM);
}

void WD_Plat_KillWorker (wd_plat_proc_t *proc)
{
	if (!proc || proc->pid <= 0)
		return;
	kill (proc->pid, SIGKILL);
	waitpid (proc->pid, NULL, 0);
	proc->pid = 0;
}

void WD_Plat_FreeWorker (wd_plat_proc_t *proc)
{
	if (proc)
		free (proc);
}

uint32 WD_Plat_GetWorkerPid (wd_plat_proc_t *proc)
{
	return proc ? (uint32)proc->pid : 0u;
}

static void WD_CopyProcFile (FILE *out, const char *proc_path, const char *header)
{
	FILE	*in;
	char	buf[512];
	size_t	n;

	in = fopen (proc_path, "rb");
	if (!in)
		return;
	fprintf (out, "--- %s ---\n", header);
	while ((n = fread (buf, 1, sizeof(buf), in)) > 0)
		fwrite (buf, 1, n, out);
	fprintf (out, "\n");
	fclose (in);
}

qboolean WD_Plat_CaptureDump (wd_plat_proc_t *proc, const wd_heartbeat_t *hb, const char *crash_dir, const char *server_id, const char *reason)
{
	time_t		now;
	struct tm	tmv;
	char		txt_path[512];
	char		proc_path[128];
	FILE		*f;
	uint32		seq, count, start, i;

	if (!proc || proc->pid <= 0 || !crash_dir || !server_id)
		return false;

	WD_Plat_EnsureDir (crash_dir);
	now = time (NULL);
	localtime_r (&now, &tmv);
	snprintf (txt_path, sizeof(txt_path), "%s/kpxded2-%s-%04d%02d%02d-%02d%02d%02d-%s.txt",
		crash_dir, server_id,
		tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
		tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
		reason ? reason : "hang");

	f = fopen (txt_path, "wb");
	if (!f)
		return false;

	fprintf (f, "kpxded2 watchdog Linux report\n");
	fprintf (f, "server_id      : %s\n", server_id);
	fprintf (f, "reason         : %s\n", reason ? reason : "unknown");
	fprintf (f, "worker_pid     : %u\n", (unsigned)proc->pid);
	if (hb)
	{
		fprintf (f, "state          : %d\n", (int)hb->state);
		fprintf (f, "current_map    : %s\n", hb->current_map);
		fprintf (f, "last_stage     : %s\n", hb->last_stage);
		fprintf (f, "frame_num      : %u\n", (unsigned)hb->frame_num);
		fprintf (f, "human_players  : %d\n", (int)hb->human_players);
		fprintf (f, "total_clients  : %d\n", (int)hb->total_clients);
		fprintf (f, "rss_kb         : %u\n", (unsigned)hb->rss_kb);
		fprintf (f, "--- log ring (oldest first) ---\n");
		seq = hb->log_seq;
		count = seq < WD_LOG_RING_LINES ? seq : WD_LOG_RING_LINES;
		start = seq - count;
		for (i = 0; i < count; i++)
			fprintf (f, "%s\n", hb->log_ring[(start + i) % WD_LOG_RING_LINES]);
	}

	snprintf (proc_path, sizeof(proc_path), "/proc/%d/wchan", (int)proc->pid);
	WD_CopyProcFile (f, proc_path, "wchan");
	snprintf (proc_path, sizeof(proc_path), "/proc/%d/status", (int)proc->pid);
	WD_CopyProcFile (f, proc_path, "status");
	snprintf (proc_path, sizeof(proc_path), "/proc/%d/maps", (int)proc->pid);
	WD_CopyProcFile (f, proc_path, "maps");

	fclose (f);
	return true;
}

qboolean WD_Plat_UdpPingProbe (const char *ip, int port, int timeout_ms)
{
	int					s;
	struct sockaddr_in	dst;
	const char			req[] = "\xff\xff\xff\xff" "ping\n";
	char				buf[128];
	struct pollfd		pfd;
	int					n;

	if (port <= 0)
		return false;

	s = socket (AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
	if (s < 0)
		return false;

	memset (&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = htons ((uint16_t)port);
	if (!ip || !ip[0] || inet_pton (AF_INET, ip, &dst.sin_addr) != 1)
		dst.sin_addr.s_addr = htonl (INADDR_LOOPBACK);

	sendto (s, req, sizeof(req) - 1, 0, (struct sockaddr *)&dst, sizeof(dst));

	pfd.fd = s;
	pfd.events = POLLIN;
	pfd.revents = 0;
	n = poll (&pfd, 1, timeout_ms);
	if (n > 0 && (pfd.revents & POLLIN))
	{
		ssize_t r = recv (s, buf, sizeof(buf) - 1, 0);
		close (s);
		if (r >= 7 && memcmp (buf, "\xff\xff\xff\xff" "ack", 7) == 0)
			return true;
		return false;
	}

	close (s);
	return false;
}

/*
==============================================================================
STRICTLY ASYNC-SIGNAL-SAFE LINUX TIER C CRASH HANDLER (sigaltstack)
==============================================================================
*/

static void WD_AsyncWriteStr (int fd, const char *s)
{
	size_t len = 0;
	if (fd < 0 || !s)
		return;
	while (s[len])
		len++;
	if (len > 0)
	{
		ssize_t r = write (fd, s, len);
		(void)r;
	}
}

static void WD_AsyncWriteHex (int fd, unsigned long val)
{
	static const char hex[] = "0123456789abcdef";
	char buf[18];
	int i;

	buf[0] = '0';
	buf[1] = 'x';
	for (i = 0; i < 8; i++)
		buf[2 + i] = hex[(val >> ((7 - i) * 4)) & 0xFUL];
	buf[10] = '\0';
	WD_AsyncWriteStr (fd, buf);
}

static void WD_AsyncWriteDec (int fd, unsigned long val)
{
	char buf[24];
	int pos = (int)sizeof(buf) - 1;

	buf[pos] = '\0';
	if (val == 0)
		buf[--pos] = '0';
	else
	{
		while (val > 0 && pos > 0)
		{
			buf[--pos] = (char)('0' + (val % 10UL));
			val /= 10UL;
		}
	}
	WD_AsyncWriteStr (fd, buf + pos);
}

static void WD_LinuxCrashHandler (int sig, siginfo_t *si, void *uctx)
{
	void		*bt[32];
	int			bt_n;
	int			fd;
	int			maps_fd;
	char		path[512];
	size_t		pos = 0;
	unsigned long pid_num = (unsigned long)getpid ();
	const char	*p;

	/* Build crash file path strictly without snprintf/malloc */
	for (p = wd_crash_dir_local; *p && pos + 64 < sizeof(path); p++)
		path[pos++] = *p;
	if (pos > 0 && path[pos - 1] != '/')
		path[pos++] = '/';
	for (p = "kpxded2-"; *p && pos + 32 < sizeof(path); p++)
		path[pos++] = *p;
	for (p = wd_crash_id_local; *p && pos + 32 < sizeof(path); p++)
		path[pos++] = *p;
	for (p = "-sig"; *p && pos + 20 < sizeof(path); p++)
		path[pos++] = *p;
	{
		char num[16];
		int np = 15;
		unsigned long v = (unsigned long)(sig & 0x7f);
		num[np] = '\0';
		if (v == 0)
			num[--np] = '0';
		while (v > 0 && np > 0)
		{
			num[--np] = (char)('0' + (v % 10UL));
			v /= 10UL;
		}
		for (p = num + np; *p && pos + 16 < sizeof(path); p++)
			path[pos++] = *p;
		path[pos++] = '-';
		np = 15;
		v = pid_num;
		num[np] = '\0';
		if (v == 0)
			num[--np] = '0';
		while (v > 0 && np > 0)
		{
			num[--np] = (char)('0' + (v % 10UL));
			v /= 10UL;
		}
		for (p = num + np; *p && pos + 8 < sizeof(path); p++)
			path[pos++] = *p;
	}
	for (p = ".txt"; *p && pos + 1 < sizeof(path); p++)
		path[pos++] = *p;
	path[pos] = '\0';

	mkdir (wd_crash_dir_local, 0755);
	fd = open (path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	if (fd < 0)
		fd = STDERR_FILENO;

	WD_AsyncWriteStr (fd, "kpxded2 Linux Tier-C crash report\nsignal=");
	WD_AsyncWriteDec (fd, (unsigned long)(sig & 0x7f));
	WD_AsyncWriteStr (fd, " pid=");
	WD_AsyncWriteDec (fd, pid_num);
	if (si)
	{
		WD_AsyncWriteStr (fd, " fault_addr=");
		WD_AsyncWriteHex (fd, (unsigned long)(uintptr_t)si->si_addr);
	}
	WD_AsyncWriteStr (fd, "\n");

#if defined(__i386__) && defined(REG_EIP)
	if (uctx)
	{
		ucontext_t *uc = (ucontext_t *)uctx;
		WD_AsyncWriteStr (fd, "EIP=");
		WD_AsyncWriteHex (fd, (unsigned long)uc->uc_mcontext.gregs[REG_EIP]);
		WD_AsyncWriteStr (fd, " ESP=");
		WD_AsyncWriteHex (fd, (unsigned long)uc->uc_mcontext.gregs[REG_ESP]);
		WD_AsyncWriteStr (fd, " EBP=");
		WD_AsyncWriteHex (fd, (unsigned long)uc->uc_mcontext.gregs[REG_EBP]);
		WD_AsyncWriteStr (fd, "\n");
	}
#else
	(void)uctx;
#endif

	if (wd_crash_hb)
	{
		uint32 seq = wd_crash_hb->log_seq;
		uint32 count = seq < WD_LOG_RING_LINES ? seq : WD_LOG_RING_LINES;
		uint32 start = seq - count;
		uint32 i;

		WD_AsyncWriteStr (fd, "current_map=");
		WD_AsyncWriteStr (fd, wd_crash_hb->current_map);
		WD_AsyncWriteStr (fd, "\nlast_stage=");
		WD_AsyncWriteStr (fd, wd_crash_hb->last_stage);
		WD_AsyncWriteStr (fd, "\n--- log ring ---\n");
		for (i = 0; i < count; i++)
		{
			WD_AsyncWriteStr (fd, wd_crash_hb->log_ring[(start + i) % WD_LOG_RING_LINES]);
			WD_AsyncWriteStr (fd, "\n");
		}
	}

	WD_AsyncWriteStr (fd, "--- backtrace ---\n");
	bt_n = backtrace (bt, 32);
	if (bt_n > 0)
		backtrace_symbols_fd (bt, bt_n, fd);

	maps_fd = open ("/proc/self/maps", O_RDONLY);
	if (maps_fd >= 0)
	{
		char mbuf[512];
		ssize_t r;
		WD_AsyncWriteStr (fd, "--- /proc/self/maps ---\n");
		while ((r = read (maps_fd, mbuf, sizeof(mbuf))) > 0)
		{
			ssize_t w = write (fd, mbuf, (size_t)r);
			(void)w;
		}
		close (maps_fd);
	}

	if (fd != STDERR_FILENO)
		close (fd);

	/* Tier C: exit immediately -> supervisor respawns pristine process */
	_exit (128 + (sig & 0x7f));
}

qboolean WD_Plat_IsLaunchedHidden (void)
{
	return !isatty (STDIN_FILENO) ? true : false;
}

void WD_Plat_WorkerPrepareSilent (void)
{
}

void WD_Plat_GetCleanArgs (int *argc, char ***argv)
{
	(void)argc;
	(void)argv;
}

void WD_Plat_WorkerInstallCrashHandler (wd_heartbeat_t *hb, const char *crash_dir, const char *server_id)
{
	stack_t				ss;
	struct sigaction	sa;

	wd_crash_hb = hb;
	if (crash_dir && crash_dir[0])
		snprintf (wd_crash_dir_local, sizeof(wd_crash_dir_local), "%s", crash_dir);
	if (server_id && server_id[0])
		snprintf (wd_crash_id_local, sizeof(wd_crash_id_local), "%s", server_id);

	/* Pre-load libgcc_s.so.1 outside signal context so backtrace() never calls dlopen()/malloc() during a heap-corrupted crash */
	{
		void *warm[2];
		(void)backtrace (warm, 2);
	}

	ss.ss_sp = wd_sigstack_mem;
	ss.ss_size = sizeof(wd_sigstack_mem);
	ss.ss_flags = 0;
	sigaltstack (&ss, NULL);

	memset (&sa, 0, sizeof(sa));
	sa.sa_sigaction = WD_LinuxCrashHandler;
	sigemptyset (&sa.sa_mask);
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;

	sigaction (SIGSEGV, &sa, NULL);
	sigaction (SIGBUS, &sa, NULL);
	sigaction (SIGFPE, &sa, NULL);
	sigaction (SIGILL, &sa, NULL);
	sigaction (SIGABRT, &sa, NULL);
}

#endif /* !_WIN32 */
