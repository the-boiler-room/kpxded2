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
// sv_watchdog_win.c -- Win32 x86 watchdog backend (Job Object, out-of-process MiniDump, named pipe)

#ifdef _WIN32

#include "sv_watchdog.h"

#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dbghelp.h>
#include <direct.h>
#include <stdlib.h>

struct wd_plat_shm_s
{
	HANDLE			mapping;
	wd_heartbeat_t	*view;
};

struct wd_plat_proc_s
{
	HANDLE	process;
	HANDLE	thread;
	DWORD	pid;
};

static HANDLE			wd_job_object = NULL;
static HANDLE			wd_ctl_pipe = INVALID_HANDLE_VALUE;
static char				wd_ctl_pipe_path[256];
static volatile LONG	wd_stop_requested = 0;
static volatile LONG	wd_reload_requested = 0;
static qboolean			wd_wsa_started = false;

/* Worker Tier C crash handler state */
static wd_heartbeat_t	*wd_crash_hb = NULL;
static char				wd_crash_dir_local[260] = "crashes";
static char				wd_crash_id_local[64] = "default";
static volatile LONG	wd_crash_in_progress = 0;

uint64 WD_Plat_MonotonicMs (void)
{
	static LARGE_INTEGER	freq;
	static qboolean			inited = false;
	LARGE_INTEGER			now;

	if (!inited)
	{
		QueryPerformanceFrequency (&freq);
		inited = true;
	}
	QueryPerformanceCounter (&now);
	if (freq.QuadPart > 0)
		return (uint64)((now.QuadPart * 1000LL) / freq.QuadPart);
	return (uint64)GetTickCount ();
}

void WD_Plat_SleepMs (uint32 ms)
{
	Sleep ((DWORD)ms);
}

uint32 WD_Plat_GetSelfPid (void)
{
	return (uint32)GetCurrentProcessId ();
}

typedef struct
{
	DWORD	cb;
	DWORD	PageFaultCount;
	SIZE_T	PeakWorkingSetSize;
	SIZE_T	WorkingSetSize;
	SIZE_T	QuotaPeakPagedPoolUsage;
	SIZE_T	QuotaPagedPoolUsage;
	SIZE_T	QuotaPeakNonPagedPoolUsage;
	SIZE_T	QuotaNonPagedPoolUsage;
	SIZE_T	PagefileUsage;
	SIZE_T	PeakPagefileUsage;
} wd_pmc_t;

uint32 WD_Plat_GetSelfRssKb (void)
{
	typedef BOOL (WINAPI *get_pmi_fn)(HANDLE, wd_pmc_t *, DWORD);
	static int inited = 0;
	static get_pmi_fn pGetPMI = NULL;
	wd_pmc_t pmc;

	if (!inited)
	{
		HMODULE hMod = GetModuleHandleA ("kernel32.dll");
		FARPROC fp = hMod ? GetProcAddress (hMod, "K32GetProcessMemoryInfo") : NULL;
		if (!fp)
		{
			hMod = LoadLibraryA ("psapi.dll");
			if (hMod)
				fp = GetProcAddress (hMod, "GetProcessMemoryInfo");
		}
		if (fp)
			memcpy (&pGetPMI, &fp, sizeof(pGetPMI));
		inited = 1;
	}

	if (!pGetPMI)
		return 0;

	memset (&pmc, 0, sizeof(pmc));
	pmc.cb = sizeof(pmc);
	if (pGetPMI (GetCurrentProcess (), &pmc, sizeof(pmc)))
		return (uint32)(pmc.WorkingSetSize / 1024u);
	return 0;
}

qboolean WD_Plat_GetSelfExePath (char *out, size_t outlen)
{
	DWORD n;
	if (!out || outlen == 0)
		return false;
	n = GetModuleFileNameA (NULL, out, (DWORD)(outlen - 1));
	if (n == 0 || n >= outlen - 1)
		return false;
	out[n] = '\0';
	return true;
}

qboolean WD_Plat_GetFileMtime (const char *path, int64 *out_mtime)
{
	WIN32_FILE_ATTRIBUTE_DATA fad;
	ULARGE_INTEGER uli;

	if (!path || !out_mtime)
		return false;
	if (!GetFileAttributesExA (path, GetFileExInfoStandard, &fad))
		return false;
	uli.LowPart = fad.ftLastWriteTime.dwLowDateTime;
	uli.HighPart = fad.ftLastWriteTime.dwHighDateTime;
	*out_mtime = (int64)uli.QuadPart;
	return true;
}

void WD_Plat_EnsureDir (const char *path)
{
	char	buf[300];
	char	*p;

	if (!path || !path[0])
		return;
	strncpy (buf, path, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';

	for (p = buf; *p; p++)
	{
		if (*p == '/' || *p == '\\')
		{
			char saved = *p;
			if (p > buf && p[-1] != ':')
			{
				*p = '\0';
				CreateDirectoryA (buf, NULL);
				*p = saved;
			}
		}
	}
	CreateDirectoryA (buf, NULL);
}

qboolean WD_Plat_IsDebuggerAttached (void)
{
	return IsDebuggerPresent () ? true : false;
}

wd_plat_shm_t *WD_Plat_ShmCreate (const char *name, wd_heartbeat_t **out_ptr)
{
	char			full[160];
	wd_plat_shm_t	*shm;

	if (!name || !out_ptr)
		return NULL;
	*out_ptr = NULL;

	snprintf (full, sizeof(full), "Local\\%s", name);
	shm = (wd_plat_shm_t *)calloc (1, sizeof(*shm));
	if (!shm)
		return NULL;

	shm->mapping = CreateFileMappingA (INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
		(DWORD)sizeof(wd_heartbeat_t), full);
	if (!shm->mapping)
	{
		free (shm);
		return NULL;
	}

	shm->view = (wd_heartbeat_t *)MapViewOfFile (shm->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(wd_heartbeat_t));
	if (!shm->view)
	{
		CloseHandle (shm->mapping);
		free (shm);
		return NULL;
	}

	*out_ptr = shm->view;
	return shm;
}

wd_plat_shm_t *WD_Plat_ShmOpen (const char *name, wd_heartbeat_t **out_ptr)
{
	char			full[160];
	wd_plat_shm_t	*shm;

	if (!name || !out_ptr)
		return NULL;
	*out_ptr = NULL;

	snprintf (full, sizeof(full), "Local\\%s", name);
	shm = (wd_plat_shm_t *)calloc (1, sizeof(*shm));
	if (!shm)
		return NULL;

	shm->mapping = OpenFileMappingA (FILE_MAP_ALL_ACCESS, FALSE, full);
	if (!shm->mapping)
	{
		free (shm);
		return NULL;
	}

	shm->view = (wd_heartbeat_t *)MapViewOfFile (shm->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(wd_heartbeat_t));
	if (!shm->view)
	{
		CloseHandle (shm->mapping);
		free (shm);
		return NULL;
	}

	*out_ptr = shm->view;
	return shm;
}

void WD_Plat_ShmClose (wd_plat_shm_t *shm, qboolean unlink_backing)
{
	(void)unlink_backing;
	if (!shm)
		return;
	if (shm->view)
		UnmapViewOfFile (shm->view);
	if (shm->mapping)
		CloseHandle (shm->mapping);
	free (shm);
}

static BOOL WINAPI WD_ConsoleCtrlHandler (DWORD ctrl_type)
{
	switch (ctrl_type)
	{
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
	case CTRL_CLOSE_EVENT:
	case CTRL_SHUTDOWN_EVENT:
		InterlockedExchange (&wd_stop_requested, 1);
		return TRUE;
	default:
		return FALSE;
	}
}

static void WD_CreateControlPipe (void)
{
	if (!wd_ctl_pipe_path[0])
		return;
	wd_ctl_pipe = CreateNamedPipeA (
		wd_ctl_pipe_path,
		PIPE_ACCESS_INBOUND,
		PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT,
		1,
		512,
		512,
		0,
		NULL);
}

static void WD_PollControlPipe (void)
{
	DWORD avail = 0;

	if (wd_ctl_pipe == INVALID_HANDLE_VALUE)
		return;

	ConnectNamedPipe (wd_ctl_pipe, NULL);
	if (PeekNamedPipe (wd_ctl_pipe, NULL, 0, NULL, &avail, NULL))
	{
		if (avail > 0)
		{
			char buf[128];
			DWORD got = 0;
			if (ReadFile (wd_ctl_pipe, buf, sizeof(buf) - 1, &got, NULL) && got > 0)
			{
				buf[got] = '\0';
				if (!strncmp (buf, "reload", 6))
					InterlockedExchange (&wd_reload_requested, 1);
				else if (!strncmp (buf, "stop", 4) || !strncmp (buf, "quit", 4))
					InterlockedExchange (&wd_stop_requested, 1);
			}
			DisconnectNamedPipe (wd_ctl_pipe);
		}
	}
	else
	{
		DWORD err = GetLastError ();
		if (err == ERROR_BROKEN_PIPE || err == ERROR_NO_DATA)
			DisconnectNamedPipe (wd_ctl_pipe);
	}
}

qboolean WD_Plat_SupInit (const char *ctl_pipe_name)
{
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
	WSADATA ws;

	SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

	if (WSAStartup (MAKEWORD (2, 2), &ws) == 0)
		wd_wsa_started = true;

	wd_stop_requested = 0;
	wd_reload_requested = 0;
	SetConsoleCtrlHandler (WD_ConsoleCtrlHandler, TRUE);

	/* Win32 Job Object guarantees 0 orphan child workers if supervisor exits or is killed */
	wd_job_object = CreateJobObjectA (NULL, NULL);
	if (wd_job_object)
	{
		memset (&jeli, 0, sizeof(jeli));
		jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject (wd_job_object, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
	}

	if (ctl_pipe_name && ctl_pipe_name[0])
	{
		snprintf (wd_ctl_pipe_path, sizeof(wd_ctl_pipe_path), "\\\\.\\pipe\\kpxded2_sup_%s", ctl_pipe_name);
		WD_CreateControlPipe ();
	}
	else
	{
		wd_ctl_pipe_path[0] = '\0';
	}

	return true;
}

void WD_Plat_SupShutdown (void)
{
	if (wd_ctl_pipe != INVALID_HANDLE_VALUE)
	{
		CloseHandle (wd_ctl_pipe);
		wd_ctl_pipe = INVALID_HANDLE_VALUE;
	}
	if (wd_job_object)
	{
		CloseHandle (wd_job_object);
		wd_job_object = NULL;
	}
	if (wd_wsa_started)
	{
		WSACleanup ();
		wd_wsa_started = false;
	}
}

qboolean WD_Plat_SupPollReload (void)
{
	WD_PollControlPipe ();
	return (InterlockedExchange (&wd_reload_requested, 0) != 0) ? true : false;
}

qboolean WD_Plat_SupPollStop (void)
{
	WD_PollControlPipe ();
	return (InterlockedCompareExchange (&wd_stop_requested, 0, 0) != 0) ? true : false;
}

void WD_Plat_SupNotifyReady (const char *status_msg) { (void)status_msg; }
void WD_Plat_SupNotifyStatus (const char *status_msg) { (void)status_msg; }
void WD_Plat_SupNotifyStopping (void) {}

qboolean WD_Plat_SendControl (const char *ctl_pipe_name, const char *cmd)
{
	char	path[256];
	HANDLE	h;
	DWORD	written = 0;

	if (!ctl_pipe_name || !cmd)
		return false;

	snprintf (path, sizeof(path), "\\\\.\\pipe\\kpxded2_sup_%s", ctl_pipe_name);
	h = CreateFileA (path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return false;

	WriteFile (h, cmd, (DWORD)strlen (cmd), &written, NULL);
	FlushFileBuffers (h);
	CloseHandle (h);
	return (written > 0) ? true : false;
}

wd_plat_proc_t *WD_Plat_SpawnWorker (const char *exe_path, const wd_server_cfg_t *cfg, const char *shm_name, const char *override_map)
{
	char				cmdline[4096];
	char				args_buf[1280];
	size_t				pos = 0;
	STARTUPINFOA		si;
	PROCESS_INFORMATION	pi;
	wd_plat_proc_t		*proc;
	DWORD				flags;

	if (!exe_path || !cfg || !shm_name)
		return NULL;

	WD_BuildArgsWithMap (cfg->args, override_map, args_buf, sizeof(args_buf));

	pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos,
		"\"%s\" -nocwdcheck%s --worker-ipc %s --wd-id \"%s\" --wd-crash-dir \"%s\" --wd-fallback-map \"%s\" +set win_disableexceptionhandler 2 +set win_silentexceptionhandler 1",
		exe_path,
		(cfg->headless && !strstr (args_buf, "-headless")) ? " -headless" : "",
		shm_name, cfg->id, cfg->crash_dir, cfg->fallback_map);

	if (cfg->gamedir[0] && pos + 32 < sizeof(cmdline))
	{
		if (strchr (cfg->gamedir, ' '))
			pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos, " +set game \"%s\"", cfg->gamedir);
		else
			pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos, " +set game %s", cfg->gamedir);
	}
	if (cfg->ip[0] && !strstr (args_buf, "+set ip ") && pos + 32 < sizeof(cmdline))
		pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos, " +set ip %s", cfg->ip);
	if (cfg->port > 0 && !strstr (args_buf, "+set port ") && pos + 32 < sizeof(cmdline))
		pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos, " +set port %d", cfg->port);
	if (cfg->geoipdb[0] && pos + 32 < sizeof(cmdline))
	{
		if (strchr (cfg->geoipdb, ' '))
			pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos, " +set sv_geoipdb \"%s\"", cfg->geoipdb);
		else
			pos += (size_t)snprintf (cmdline + pos, sizeof(cmdline) - pos, " +set sv_geoipdb %s", cfg->geoipdb);
	}
	if (args_buf[0] && pos + 4 < sizeof(cmdline))
		snprintf (cmdline + pos, sizeof(cmdline) - pos, " %s", args_buf);

	memset (&si, 0, sizeof(si));
	si.cb = sizeof(si);
	if (cfg->headless)
	{
		si.dwFlags = STARTF_USESHOWWINDOW;
		si.wShowWindow = SW_HIDE;
		flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
	}
	else
	{
		/* Interactive desktop launch: let the supervised server show its normal GUI / -oldconsole window */
		flags = CREATE_SUSPENDED;
	}

	memset (&pi, 0, sizeof(pi));

	if (!CreateProcessA (exe_path, cmdline, NULL, NULL, FALSE, flags, NULL,
		cfg->basedir[0] ? cfg->basedir : NULL, &si, &pi))
	{
		return NULL;
	}

	if (wd_job_object)
		AssignProcessToJobObject (wd_job_object, pi.hProcess);
	if (cfg->cpu_affinity)
		SetProcessAffinityMask (pi.hProcess, (DWORD_PTR)cfg->cpu_affinity);
	if (cfg->priority > 0)
		SetPriorityClass (pi.hProcess, ABOVE_NORMAL_PRIORITY_CLASS);
	else if (cfg->priority < 0)
		SetPriorityClass (pi.hProcess, BELOW_NORMAL_PRIORITY_CLASS);

	ResumeThread (pi.hThread);

	proc = (wd_plat_proc_t *)calloc (1, sizeof(*proc));
	if (!proc)
	{
		TerminateProcess (pi.hProcess, 1);
		CloseHandle (pi.hThread);
		CloseHandle (pi.hProcess);
		return NULL;
	}

	proc->process = pi.hProcess;
	proc->thread = pi.hThread;
	proc->pid = pi.dwProcessId;
	return proc;
}

qboolean WD_Plat_PollWorkerExit (wd_plat_proc_t *proc, int *out_exit_code)
{
	DWORD code = 0;

	if (!proc || !proc->process)
		return true;

	if (WaitForSingleObject (proc->process, 0) != WAIT_OBJECT_0)
		return false;

	if (GetExitCodeProcess (proc->process, &code) && out_exit_code)
		*out_exit_code = (int)code;
	return true;
}

void WD_Plat_WakeWorker (wd_plat_proc_t *proc, const wd_server_cfg_t *cfg, const wd_heartbeat_t *hb, wd_ctl_cmd_t cmd)
{
	SOCKET s;
	struct sockaddr_in dst;
	int port = (cfg && cfg->port > 0) ? cfg->port : (hb ? (int)hb->listen_port : 0);
	const char wake_byte = 0;

	(void)proc;
	(void)cmd;
	if (port <= 0)
		return;

	/* Send a 1-byte UDP packet to wake WSAEventSelect/NET_Sleep immediately (<1ms) */
	s = socket (AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET)
		return;

	memset (&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = htons ((u_short)port);
	dst.sin_addr.s_addr = inet_addr ((cfg && cfg->ip[0]) ? cfg->ip : "127.0.0.1");
	if (dst.sin_addr.s_addr == INADDR_NONE || dst.sin_addr.s_addr == 0)
		dst.sin_addr.s_addr = htonl (INADDR_LOOPBACK);

	sendto (s, &wake_byte, 1, 0, (struct sockaddr *)&dst, sizeof(dst));
	closesocket (s);
}

void WD_Plat_KillWorker (wd_plat_proc_t *proc)
{
	if (!proc || !proc->process)
		return;
	TerminateProcess (proc->process, 137);
	WaitForSingleObject (proc->process, 3000);
}

void WD_Plat_FreeWorker (wd_plat_proc_t *proc)
{
	if (!proc)
		return;
	if (proc->thread)
		CloseHandle (proc->thread);
	if (proc->process)
		CloseHandle (proc->process);
	free (proc);
}

uint32 WD_Plat_GetWorkerPid (wd_plat_proc_t *proc)
{
	return proc ? (uint32)proc->pid : 0u;
}

static void WD_WriteTextReport (const char *txt_path, const wd_heartbeat_t *hb, const char *server_id, const char *reason, uint32 pid)
{
	FILE *f = fopen (txt_path, "wb");
	uint32 seq, start, count, i;

	if (!f)
		return;

	fprintf (f, "kpxded2 watchdog crash/hang report\n");
	fprintf (f, "server_id      : %s\n", server_id ? server_id : "");
	fprintf (f, "reason         : %s\n", reason ? reason : "unknown");
	fprintf (f, "worker_pid     : %u\n", (unsigned)pid);
	if (hb)
	{
		fprintf (f, "state          : %d\n", (int)hb->state);
		fprintf (f, "current_map    : %s\n", hb->current_map);
		fprintf (f, "last_stage     : %s\n", hb->last_stage);
		fprintf (f, "frame_num      : %u\n", (unsigned)hb->frame_num);
		fprintf (f, "human_players  : %d\n", (int)hb->human_players);
		fprintf (f, "total_clients  : %d\n", (int)hb->total_clients);
		fprintf (f, "rss_kb         : %u\n", (unsigned)hb->rss_kb);
		fprintf (f, "crash_code     : 0x%08x\n", (unsigned)hb->crash_code);
		fprintf (f, "crash_thread   : %u\n", (unsigned)hb->crash_thread_id);
		fprintf (f, "--- log ring (oldest first) ---\n");
		seq = hb->log_seq;
		count = seq < WD_LOG_RING_LINES ? seq : WD_LOG_RING_LINES;
		start = seq - count;
		for (i = 0; i < count; i++)
			fprintf (f, "%s\n", hb->log_ring[(start + i) % WD_LOG_RING_LINES]);
	}
	fclose (f);
}

qboolean WD_Plat_CaptureDump (wd_plat_proc_t *proc, const wd_heartbeat_t *hb, const char *crash_dir, const char *server_id, const char *reason)
{
	typedef BOOL (WINAPI *mdwd_fn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
		PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
	SYSTEMTIME	st;
	char		base[460];
	char		txt_path[512];
	char		dmp_path[512];
	HMODULE		hDbg;
	mdwd_fn		pMiniDumpWriteDump = NULL;
	HANDLE		hf;
	qboolean	wrote_dmp = false;

	if (!proc || !proc->process || !crash_dir || !server_id)
		return false;

	WD_Plat_EnsureDir (crash_dir);
	GetLocalTime (&st);
	snprintf (base, sizeof(base), "%s\\kpxded2-%s-%04u%02u%02u-%02u%02u%02u-%s",
		crash_dir, server_id,
		(unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
		(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
		reason ? reason : "fault");

	snprintf (txt_path, sizeof(txt_path), "%s.txt", base);
	snprintf (dmp_path, sizeof(dmp_path), "%s.dmp", base);

	WD_WriteTextReport (txt_path, hb, server_id, reason, proc->pid);

	/* Out-of-process MiniDumpWriteDump survives worker stack overflow & heap corruption */
	hDbg = LoadLibraryA ("dbghelp.dll");
	if (hDbg)
	{
		FARPROC fp = GetProcAddress (hDbg, "MiniDumpWriteDump");
		if (fp)
			memcpy (&pMiniDumpWriteDump, &fp, sizeof(pMiniDumpWriteDump));
	}

	if (pMiniDumpWriteDump)
	{
		hf = CreateFileA (dmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (hf != INVALID_HANDLE_VALUE)
		{
			MINIDUMP_EXCEPTION_INFORMATION mei;
			PMINIDUMP_EXCEPTION_INFORMATION pmei = NULL;

			if (hb && hb->crash_ep_addr)
			{
				mei.ThreadId = (DWORD)hb->crash_thread_id;
				mei.ExceptionPointers = (PEXCEPTION_POINTERS)(uintptr_t)hb->crash_ep_addr;
				mei.ClientPointers = TRUE;
				pmei = &mei;
			}

			if (pMiniDumpWriteDump (proc->process, proc->pid, hf,
				(MINIDUMP_TYPE)(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
				pmei, NULL, NULL))
			{
				wrote_dmp = true;
			}
			CloseHandle (hf);
		}
	}

	if (hDbg)
		FreeLibrary (hDbg);

	return wrote_dmp;
}

qboolean WD_Plat_UdpPingProbe (const char *ip, int port, int timeout_ms)
{
	SOCKET				s;
	struct sockaddr_in	dst;
	const char			req[] = "\xff\xff\xff\xff" "ping\n";
	char				buf[128];
	fd_set				rfds;
	struct timeval		tv;
	int					n;

	if (port <= 0)
		return false;

	s = socket (AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET)
		return false;

	memset (&dst, 0, sizeof(dst));
	dst.sin_family = AF_INET;
	dst.sin_port = htons ((u_short)port);
	dst.sin_addr.s_addr = inet_addr (ip && ip[0] ? ip : "127.0.0.1");
	if (dst.sin_addr.s_addr == INADDR_NONE || dst.sin_addr.s_addr == 0)
		dst.sin_addr.s_addr = htonl (INADDR_LOOPBACK);

	sendto (s, req, (int)(sizeof(req) - 1), 0, (struct sockaddr *)&dst, sizeof(dst));

	FD_ZERO (&rfds);
	FD_SET (s, &rfds);
	tv.tv_sec = timeout_ms / 1000;
	tv.tv_usec = (timeout_ms % 1000) * 1000;

	n = select (0, &rfds, NULL, NULL, &tv);
	if (n > 0)
	{
		int r = recv (s, buf, sizeof(buf) - 1, 0);
		closesocket (s);
		if (r >= 7 && memcmp (buf, "\xff\xff\xff\xff" "ack", 7) == 0)
			return true;
		return false;
	}

	closesocket (s);
	return false;
}

static LONG WINAPI WD_WorkerCrashFilter (EXCEPTION_POINTERS *ep)
{
	DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0xC0000005UL;

	if (InterlockedExchange (&wd_crash_in_progress, 1) != 0)
		TerminateProcess (GetCurrentProcess (), code);

	if (wd_crash_hb)
	{
		int waited;
		wd_crash_hb->crash_code = (uint32)code;
		wd_crash_hb->crash_thread_id = (uint32)GetCurrentThreadId ();
		wd_crash_hb->crash_ep_addr = (uint64)(uintptr_t)ep;
		wd_crash_hb->crash_pending = 1;

		/* Allow supervisor up to 2s to capture out-of-process MiniDumpWriteDump cleanly */
		for (waited = 0; waited < 200 && wd_crash_hb->crash_pending; waited++)
			Sleep (10);
	}

	/* Tier C: NEVER continue corrupted state, NEVER show MessageBox/WER dialog */
	TerminateProcess (GetCurrentProcess (), code);
	return EXCEPTION_EXECUTE_HANDLER;
}

qboolean WD_Plat_IsLaunchedHidden (void)
{
	STARTUPINFOA si;

	memset (&si, 0, sizeof(si));
	si.cb = sizeof(si);
	GetStartupInfoA (&si);
	return ((si.dwFlags & STARTF_USESHOWWINDOW) && si.wShowWindow == SW_HIDE) ? true : false;
}

void WD_Plat_WorkerPrepareSilent (void)
{
	SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
}

/*
 * Stock Win32 ParseCommandLine splits strictly on whitespace and keeps literal quotes.
 * Parse GetCommandLineA() with proper quote handling so paths with spaces work reliably
 * in --fleet, --watchdog, --wd-crash-dir, and worker --wd-* options.
 */
void WD_Plat_GetCleanArgs (int *out_argc, char ***out_argv)
{
	static char		buf[8192];
	static char		*ptrs[256];
	const char		*src;
	char			*dst;
	char			*end;
	int				n = 0;

	if (!out_argc || !out_argv)
		return;

	src = GetCommandLineA ();
	if (!src || !src[0])
		return;

	dst = buf;
	end = buf + sizeof(buf) - 2;

	while (*src && n < 255 && dst < end)
	{
		while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n')
			src++;
		if (!*src)
			break;

		ptrs[n++] = dst;
		while (*src && dst < end)
		{
			if (*src == '"')
			{
				src++;
				while (*src && *src != '"' && dst < end)
					*dst++ = *src++;
				if (*src == '"')
					src++;
			}
			else if (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n')
			{
				break;
			}
			else
			{
				*dst++ = *src++;
			}
		}
		*dst++ = '\0';
	}
	ptrs[n] = NULL;

	if (n > 0)
	{
		*out_argc = n;
		*out_argv = ptrs;
	}
}

void WD_Plat_WorkerInstallCrashHandler (wd_heartbeat_t *hb, const char *crash_dir, const char *server_id)
{
	wd_crash_hb = hb;
	if (crash_dir && crash_dir[0])
	{
		strncpy (wd_crash_dir_local, crash_dir, sizeof(wd_crash_dir_local) - 1);
		wd_crash_dir_local[sizeof(wd_crash_dir_local) - 1] = '\0';
	}
	if (server_id && server_id[0])
	{
		strncpy (wd_crash_id_local, server_id, sizeof(wd_crash_id_local) - 1);
		wd_crash_id_local[sizeof(wd_crash_id_local) - 1] = '\0';
	}

	if (hb)
	{
		WD_Plat_WorkerPrepareSilent ();
		SetUnhandledExceptionFilter (WD_WorkerCrashFilter);
	}
}

#endif /* _WIN32 */
