#include <unistd.h>
#include <signal.h>
#include <stdlib.h>
#include <limits.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <string.h>
#include <ctype.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <errno.h>
#include <execinfo.h>
#include <sys/utsname.h>
#define __USE_GNU 1
#define _GNU_SOURCE
#include <link.h>
#include <sys/ucontext.h>
#include <sys/resource.h>
#include <sys/prctl.h>
#include <poll.h>
#include <time.h>

//for old headers
#if defined(__i386__) && !defined(REG_EIP)
#ifndef EIP
#define EIP 12 //aiee
#endif
#define REG_EIP EIP
#endif

//#include <fenv.h>
#include <dlfcn.h>

#include "../qcommon/qcommon.h"
#include "../server/sv_watchdog.h"

#ifndef DEDICATED_ONLY
#include "../linux/rw_linux.h"
#endif

cvar_t *nostdin;
cvar_t *nostdout;

extern cvar_t *sys_loopstyle;

unsigned	sys_frame_time;

//uid_t saved_euid;
qboolean stdin_active = true;

// =======================================================================
// General routines
// =======================================================================
#ifndef NO_SERVER
void Sys_ConsoleOutput (const char *string)
{
	char	text[2048];
	int		i, j;

	if (nostdout && nostdout->intvalue)
		return;

	i = 0;
	j = 0;

	//strip high bits
	while (string[j])
	{
		text[i] = string[j] & 127;

		//strip low bits
		if (text[i] >= 32 || text[i] == '\n' || text[i] == '\t')
			i++;

		j++;

		if (i == sizeof(text)-2)
		{
			text[i++] = '\n';
			break;
		}
	}
	text[i] = 0;

	fputs(text, stdout);
}
#endif

int Sys_FileLength (const char *path)
{
	struct stat st;

	if (stat (path, &st) || (st.st_mode & S_IFDIR))
		return -1;

	if (st.st_size < 0 || st.st_size > INT_MAX)
		return -1;

	return (int)st.st_size;
}

void Sys_getrusage_f (void)
{
	struct rusage usage;

	getrusage (RUSAGE_SELF, &usage);

	//FIXME
	Com_Printf ("user:", LOG_GENERAL);
}

void Sys_Sleep (int msec)
{
	usleep (msec*1000);
}

void Sys_SetWindowText (char *dummy)
{
}

void Sys_Printf (char *fmt, ...)
{
	va_list		argptr;
	char		text[1024];
	unsigned char		*p;

	if (nostdout && nostdout->intvalue)
		return;

	va_start (argptr,fmt);
	vsprintf (text,fmt,argptr);
	va_end (argptr);

	if (strlen(text) > sizeof(text))
		Sys_Error("memory overwrite in Sys_Printf");

	for (p = (unsigned char *)text; *p; p++) {
		*p &= 0x7f;
		if ((*p > 128 || *p < 32) && *p != 10 && *p != 13 && *p != 9)
			printf("[%02x]", *p);
		else
			putc(*p, stdout);
	}
}

void Sys_Quit (void)
{
#ifndef DEDICATED_ONLY
	CL_Shutdown ();
#endif
	Qcommon_Shutdown ();
	WD_WorkerShutdown (0);
    fcntl (0, F_SETFL, fcntl (0, F_GETFL, 0) & ~FNDELAY);
	exit(0);
}

static volatile sig_atomic_t sys_kill_signal = 0;

int64 Sys_Microseconds (void)
{
	static struct timespec	base_tp;
	static qboolean			initialized = false;
	struct timespec			tp;
	int64					sec, nsec;

	clock_gettime (CLOCK_MONOTONIC, &tp);
	if (!initialized)
	{
		base_tp = tp;
		initialized = true;
	}

	sec = (int64)(tp.tv_sec - base_tp.tv_sec);
	nsec = (int64)(tp.tv_nsec - base_tp.tv_nsec);
	return 1000000LL + sec * 1000000LL + nsec / 1000LL;
}

void Sys_SetIdleTimerMode (qboolean idle)
{
#ifdef PR_SET_TIMERSLACK
	static int last_mode = -1;
	int mode = idle ? 1 : 0;
	if (mode == last_mode)
		return;
	last_mode = mode;
	prctl (PR_SET_TIMERSLACK, idle ? 50000000UL : 50000UL, 0, 0, 0);
#else
	(void)idle;
#endif
}

void Sys_KillServer (int sig)
{
	if (sys_kill_signal)
		_exit (128 + (sig & 0x7f));
	sys_kill_signal = sig;
	NET_InterruptSleep (); /* async-signal-safe pipe write */
}

// MH: handle SIGHUP for log rotation
void Sys_RestartLog(int sig)
{
	extern volatile int logfile_restart;
	(void)sig;
	logfile_restart = 1;
}

#if R1RELEASE == 3
static int dlcallback (struct dl_phdr_info *info, size_t size, void *data)
{
	int		j;
	int		end;
	
	end = 0;

	if (!info->dlpi_name || !info->dlpi_name[0])
		return 0;
	
	for (j = 0; j < info->dlpi_phnum; j++)
	{
		end += info->dlpi_phdr[j].p_memsz;
	}

	//this is terrible.
#if __WORDSIZE == 64
	fprintf (stderr, "[0x%lx-0x%lx] %s\n", (unsigned long)info->dlpi_addr, (unsigned long)(info->dlpi_addr + end), info->dlpi_name);
#else
	fprintf (stderr, "[0x%x-0x%x] %s\n", (unsigned int)info->dlpi_addr, (unsigned int)(info->dlpi_addr + end), info->dlpi_name);
#endif
	return 0;
}
#endif

/* Obtain a backtrace and print it to stderr. 
 * Adapted from http://www.delorie.com/gnu/docs/glibc/libc_665.html
 */
#if !KINGPIN
#ifdef __i386__
void Sys_Backtrace (int sig, siginfo_t *siginfo, void *secret)
#else
void Sys_Backtrace (int sig)
#endif
{
	void		*array[32];
	struct utsname	info;
	size_t		size;
	size_t		i;
	char		**strings;
#ifdef __i386__
	ucontext_t 	*uc = (ucontext_t *)secret;
#endif

	signal (SIGSEGV, SIG_DFL);
	
	fprintf (stderr, "=====================================================\n"
			 "Segmentation Fault\n"
			 "=====================================================\n"
			 "A crash has occured within R1Q2 or the Game DLL (mod)\n"
			 "that you are running.  This is most  likely caused by\n"
			 "using the wrong server binary (eg, r1q2ded instead of\n"
			 "r1q2ded-old) for the mod you are running.  The server\n"
			 "README on the  R1Q2 forums has more information about\n"
			 "which binaries you should be using.\n"
			 "\n"
			 "If possible, try re-building R1Q2 and the mod you are\n"
			 "running from source code to ensure it isn't a compile\n"
			 "problem. If the crash still persists, please post the\n"
			 "following  debug info on the R1Q2 forums with details\n"
			 "including the mod name,  version,  Linux distribution\n"
			 "and any other pertinent information.\n"
			 "\n");

	size = backtrace (array, sizeof(array)/sizeof(void*));

#ifdef __i386__
	if (uc && size > 1)
		array[1] = (void *) (uintptr_t) uc->uc_mcontext.gregs[REG_EIP];
#endif
	
	strings = backtrace_symbols (array, size);

	fprintf (stderr, "Stack dump (%zd frames):\n", size);

	for (i = 0; i < size; i++)
		fprintf (stderr, "%.2zd: %s\n", i, strings[i]);

	fprintf (stderr, "\nVersion: " R1BINARY " " VERSION " (" BUILDSTRING " " CPUSTRING ") " RELEASESTRING "\n");

	uname (&info);
	fprintf (stderr, "OS Info: %s %s %s %s %s\n\n", info.sysname, info.nodename, info.release, info.version, info.machine);

#if R1RELEASE == 3
	fprintf (stderr, "Loaded libraries:\n");
	dl_iterate_phdr(dlcallback, NULL);
#endif
	
	free (strings);

	raise (SIGSEGV);
}
#endif

void Sys_ProcessTimes_f (void)
{
	struct rusage	usage;
	double		seconds;
	
	if (getrusage (RUSAGE_SELF, &usage))
	{
		Com_Printf ("getrusage(): %s\n", LOG_GENERAL, strerror(errno));
		return;
	}

	// MH: tweaked to use new time duration string function and show total

	seconds = usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1000000.0;
	Com_Printf ("kernel  %s\n", LOG_GENERAL, TimeDurationString(seconds, true));

	seconds = usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1000000.0;
	Com_Printf ("user    %s\n", LOG_GENERAL, TimeDurationString(seconds, true));

	seconds = usage.ru_stime.tv_sec + usage.ru_utime.tv_sec + (usage.ru_stime.tv_usec + usage.ru_utime.tv_usec) / 1000000.0;
	Com_Printf ("total   %s\n", LOG_GENERAL, TimeDurationString(seconds, true));
}

static unsigned int goodspins, badspins;

void Sys_Spinstats_f (void)
{
	Com_Printf ("%u fast spins, %u slow spins, %.2f%% slow.\n", LOG_GENERAL, goodspins, badspins, ((float)badspins / (float)(goodspins+badspins)) * 100.0f);
}

unsigned short Sys_GetFPUStatus (void)
{
	unsigned short fpuword;
	__asm__ __volatile__ ("fnstcw %0" : "=m" (fpuword));
	return fpuword;
}

/*
 * Round to zero, 24 bit precision
 */
void Sys_SetFPU (void)
{
	unsigned short fpuword;
	fpuword = Sys_GetFPUStatus ();
	fpuword &= ~(3 << 8);
	fpuword |= (0 << 8);
	fpuword &= ~(3 << 10);
	fpuword |= (0 << 10);
	__asm__ __volatile__ ("fldcw %0" : : "m" (fpuword));
}

void Sys_Init(void)
{
	if (sizeof(uint32) != 4)
		Sys_Error ("uint32 != 32 bits");
	else if (sizeof(uint64) != 8)
		Sys_Error ("uint64 != 64 bits");
	else if (sizeof(uint16) != 2)
		Sys_Error ("uint16 != 16 bits");

#ifdef __i386__
	Sys_SetFPU ();
	Sys_CheckFPUStatus ();
#endif

	/* Install async-signal-safe sigaltstack Tier C crash handler for Kingpin */
	WD_WorkerInit ();

	{
		struct sigaction kill_sa;
		memset (&kill_sa, 0, sizeof(kill_sa));
		kill_sa.sa_handler = Sys_KillServer;
		sigemptyset (&kill_sa.sa_mask);
		kill_sa.sa_flags = 0; /* interrupt poll/ppoll cleanly with EINTR */
		sigaction (SIGTERM, &kill_sa, NULL);
		sigaction (SIGINT, &kill_sa, NULL);
	}

	// MH: handle SIGHUP for log rotation
	signal (SIGHUP, Sys_RestartLog);

	//initialize timer base and active kernel timer slack (50 us)
	Sys_Milliseconds ();
	Sys_Microseconds ();
	Sys_SetIdleTimerMode (false);
}

void Sys_Error (const char *error, ...)
{ 
    va_list     argptr;
    char        string[1024];

// change stdin to non blocking
    fcntl (0, F_SETFL, fcntl (0, F_GETFL, 0) & ~FNDELAY);

#ifndef DEDICATED_ONLY
	CL_Shutdown ();
#endif
	Qcommon_Shutdown ();
    
    va_start (argptr,error);
    vsprintf (string,error,argptr);
    va_end (argptr);
	fprintf(stderr, "Error: %s\n", string);

	exit (1);

} 

void Sys_Warn (char *warning, ...)
{ 
    va_list     argptr;
    char        string[1024];
    
    va_start (argptr,warning);
    vsprintf (string,warning,argptr);
    va_end (argptr);
	fprintf(stderr, "Warning: %s", string);
} 

/*
============
Sys_FileTime

returns -1 if not present
============
*/
int	Sys_FileTime (char *path)
{
	struct	stat	buf;
	
	if (stat (path,&buf) == -1)
		return -1;
	
	return buf.st_mtime;
}

void floating_point_exception_handler(int whatever)
{
//	Sys_Warn("floating point exception\n");
	signal(SIGFPE, floating_point_exception_handler);
}

char *Sys_ConsoleInput(void)
{
	static char text[1024];
	int     len;
	struct pollfd fdset;

	if (!dedicated || !dedicated->intvalue)
		return NULL;

	if (!stdin_active || (nostdin && nostdin->intvalue))
		return NULL;

	// MH: use poll instead of select
	fdset.fd = 0; // stdin
	fdset.events = POLLIN;
	if (poll(&fdset, 1, 0) < 1)
		return NULL;

	len = read (0, text, sizeof(text));
	if (len == 0)
	{ // eof!
		stdin_active = false;
		return NULL;
	}
	else if (len == sizeof(text))
	{
		Com_Printf ("Sys_ConsoleInput: Line too long, discarded.\n", LOG_SERVER);
		return NULL;
	}

	if (len < 1)
		return NULL;

	text[len-1] = 0;    // rip off the /n and terminate

	return text;
}

/*****************************************************************************/

static void *game_library;

/*
=================
Sys_UnloadGame
=================
*/
void Sys_UnloadGame (void)
{
	if (game_library) 
		dlclose (game_library);
	game_library = NULL;
}

/*
=================
Sys_GetGameAPI

Loads the game dll
=================
*/
static qboolean Sys_TryOpenGameSO (const char *curpath, const char *dir, const char *gamename)
{
	char	name[MAX_OSPATH];
	char	newname[MAX_OSPATH];

	if (!dir || !dir[0])
		return false;

	if (dir[0] == '/')
	{
		Com_sprintf (name, sizeof(name), "%s/%s", dir, gamename);
		Com_sprintf (newname, sizeof(newname), "%s/%s.new", dir, gamename);
	}
	else
	{
		Com_sprintf (name, sizeof(name), "%s/%s/%s", curpath, dir, gamename);
		Com_sprintf (newname, sizeof(newname), "%s/%s/%s.new", curpath, dir, gamename);
	}

	// MH: check if a new file exists and replace existing if so
	if (Sys_FileLength(newname) != -1)
	{
		remove (name);
		if (rename (newname, name))
			Com_Printf ("WARNING: %s.new found, failed to replace %s\n", LOG_SERVER|LOG_WARNING, gamename, gamename);
		else
			Com_Printf ("%s.new found, renamed to %s\n", LOG_SERVER|LOG_NOTICE, gamename, gamename);
	}
	game_library = dlopen (name, RTLD_NOW);
	if (game_library)
	{
		Com_DPrintf ("LoadLibrary (%s)\n", name);
		return true;
	}
	// MH: don't display error or try lazy loading if file doesn't exist
	if (Sys_FileLength(name) != -1)
	{
		Com_Printf ("dlopen(): %s\n", LOG_SERVER, dlerror());
		Com_Printf ("Attempting to load with lazy symbols...", LOG_SERVER);
		game_library = dlopen (name, RTLD_LAZY);
		if (game_library)
		{
			Com_Printf ("ok\n", LOG_SERVER);
			return true;
		}
		Com_Printf ("dlopen(): %s\n", LOG_SERVER, dlerror());
	}
	return false;
}

static qboolean Sys_LoadGameSO (int baseq2)
{
	char	curpath[MAX_OSPATH];
	char	*path;
#ifdef __i386__
	const char *gamename = "gamei386.so";
#elif defined __alpha__
	const char *gamename = "gameaxp.so";
#elif defined __x86_64__
	const char *gamename = "gamex86_64.so";
#else
#error "Don't know what kind of dynamic objects to use for this architecture."
#endif

	if (game_library)
		Com_Error (ERR_FATAL, "Sys_GetGameAPI without Sys_UnloadingGame");

	if (!getcwd(curpath, sizeof(curpath)-1))
	{
		curpath[0] = '.';
		curpath[1] = 0;
	}
	curpath[sizeof(curpath)-1] = 0;

	Com_Printf("------- Loading %s -------\n", LOG_SERVER|LOG_NOTICE, gamename);

	if (baseq2)
		return Sys_TryOpenGameSO (curpath, BASEDIRNAME, gamename);

	/* Check FS_Gamedir() first so kp_packdirs asset overlays never shadow the selected Gameplay Base .so. */
	path = FS_Gamedir ();
	if (path && path[0] && Sys_TryOpenGameSO (curpath, path, gamename))
		return true;

	// now run through the search paths
	path = NULL;
	for (;;)
	{
		path = FS_NextPath (path);
		if (!path)
			return false;		// couldn't find one anywhere
		if (Sys_TryOpenGameSO (curpath, path, gamename))
			return true;
	}
}

void *Sys_GetGameAPI (void *parms, int baseq2)
{
	void	*(*GetGameAPI) (void *);

	if (!Sys_LoadGameSO (baseq2))
		return NULL;

	GetGameAPI = (void *(*)(void *))dlsym (game_library, "GetGameAPI");
	if (!GetGameAPI)
	{
		Com_Printf ("dlsym(): %s\n", LOG_SERVER, dlerror());
		Sys_UnloadGame ();		
		return NULL;
	}

	return GetGameAPI (parms);
}

void *Sys_GetGameAPIEx (void *parms, int baseq2, qboolean *found_ex)
{
	void	*(*GetGameAPIExFn) (void *);

	if (found_ex)
		*found_ex = false;
	if (!Sys_LoadGameSO (baseq2))
		return NULL;

	GetGameAPIExFn = (void *(*)(void *))dlsym (game_library, "GetGameAPIEx");
	if (!GetGameAPIExFn)
	{
		Sys_UnloadGame ();
		return NULL;
	}
	if (found_ex)
		*found_ex = true;
	return GetGameAPIExFn (parms);
}

/*****************************************************************************/

void Sys_AppActivate (void)
{
}

void Sys_SendKeyEvents (void)
{
#ifndef DEDICATED_ONLY
	if (KBD_Update_fp)
		KBD_Update_fp();
#endif

	// grab frame time 
	sys_frame_time = Sys_Milliseconds();
}

/*****************************************************************************/

char *Sys_GetClipboardData(void)
{
	return NULL;
}

int main (int argc, char **argv)
{
	unsigned int 	time, spins;
	int64			old_us, now_us, delta_us, rem_us = 0;

	// go back to real user for config loads
	//saved_euid = geteuid();
	//seteuid(getuid());
	//
	
	if (getuid() == 0 || geteuid() == 0)
#if KINGPIN
		Sys_Error ("For security reasons, do not run Kingpin as root.");
#else
		Sys_Error ("For security reasons, do not run Quake II as root.");
#endif

	binary_name = argv[0];

	{
		int wd_rc = 0;
		if (WD_MaybeRunSupervisor (argc, argv, &wd_rc))
			return wd_rc;
		WD_WorkerPreInit (argc, argv);
	}

	Qcommon_Init(argc, argv);

	fcntl(0, F_SETFL, fcntl (0, F_GETFL, 0) | FNDELAY);

	nostdin = Cvar_Get ("nostdin", "0", 0);
	nostdout = Cvar_Get("nostdout", "0", 0);
	if (!nostdout->intvalue) {
		fcntl(0, F_SETFL, fcntl (0, F_GETFL, 0) | FNDELAY);
//		printf ("Linux Quake -- Version %0.3f\n", LINUX_VERSION);
	}

    Sys_Milliseconds ();
    old_us = Sys_Microseconds ();
    while (1)
    {
		if (sys_kill_signal)
		{
			int sig = (int)sys_kill_signal;
			wd_ctl_cmd_t ctl = WD_WorkerPollControl ();
			signal (SIGTERM, SIG_DFL);
			signal (SIGINT, SIG_DFL);
			if (ctl == WD_CTL_RELOAD_EXIT)
			{
				Com_Printf ("Got reload signal %d, restarting worker cleanly.\n", LOG_SERVER|LOG_NOTICE, sig);
				SV_Shutdown ("Server restarting...\n", true, false);
				WD_WorkerShutdown (WD_EXIT_RESTART);
				fcntl (0, F_SETFL, fcntl (0, F_GETFL, 0) & ~FNDELAY);
				exit (WD_EXIT_RESTART);
			}
			Com_Printf ("Got sig %d, shutting down.\n", LOG_SERVER|LOG_NOTICE, sig);
			Cmd_TokenizeString (va("Exiting on signal %d\n", sig), 0);
			Com_Quit();
		}

		// find time spent rendering last frame (preserving fractional microseconds)
		if (dedicated->intvalue && sys_loopstyle->intvalue)
		{
			Sys_Milliseconds ();
			now_us = Sys_Microseconds ();
			delta_us = (now_us - old_us) + rem_us;
			if (delta_us < 0)
				delta_us = 0;
			time = (unsigned int)(delta_us / 1000LL);
			rem_us = delta_us - (int64)time * 1000LL;
			old_us = now_us;
			spins = 0;
		}
		else
		{
			spins = 0;
			do
			{
				Sys_Milliseconds ();
				now_us = Sys_Microseconds ();
				delta_us = (now_us - old_us) + rem_us;
				time = delta_us > 0 ? (unsigned int)(delta_us / 1000LL) : 0;
				spins++;
			} while (time < 1);
			rem_us = delta_us - (int64)time * 1000LL;
			old_us = now_us;
		}

		if (spins > 500)
			badspins++;
		else
			goodspins++;

#if KINGPIN
		// MH: enforce 24-bit precision to match client (only reload FPU CW if drifted)
		if (Sys_GetFPUStatus () & ((3 << 8) | (3 << 10)))
			Sys_SetFPU ();
#endif

		Qcommon_Frame (time);
    }

}

//r1 :redundant
void Sys_CopyProtect(void)
{
}

#if 0
/*
================
Sys_MakeCodeWriteable
================
*/
void Sys_MakeCodeWriteable (unsigned long startaddr, unsigned long length)
{

	int r;
	unsigned long addr;
	int psize = getpagesize();

	addr = (startaddr & ~(psize-1)) - psize;

//	fprintf(stderr, "writable code %lx(%lx)-%lx, length=%lx\n", startaddr,
//			addr, startaddr+length, length);

	r = mprotect((char*)addr, length + startaddr - addr + psize, 7);

	if (r < 0)
    		Sys_Error("Protection change failed\n");

}

#endif

qboolean Sys_CheckFPUStatus (void)
{
	static unsigned short	last_word = 0;
	unsigned short	fpu_control_word;

	fpu_control_word = Sys_GetFPUStatus ();

	Com_DPrintf ("Sys_CheckFPUStatus: rounding %d, precision %d\n", (fpu_control_word >> 10) & 3, (fpu_control_word >> 8) & 3);

	//check rounding (10) and precision (8) are set properly
	if (((fpu_control_word >> 10) & 3) != 0 ||
		((fpu_control_word >> 8) & 3) != 0)
	{
		if (fpu_control_word != last_word)
		{
			last_word = fpu_control_word;
			return false;
		}
	}

	last_word = fpu_control_word;
	return true;
}

void Sys_ShellExec (const char *cmd)
{
	//FIXME
}

void Sys_OpenURL (void)
{
	//FIXME
}

void Sys_UpdateURLMenu (const char *s)
{
	//FIXME
}

#if KINGPIN
// MH: worker thread stuff
#include <pthread.h>
#include <sys/syscall.h>

typedef struct
{
	void *(*func)(void*);
	void *param;
	int priority;
} threadparam;

static void *ThreadPriorityWrapper(void *param)
{
	threadparam *tp = param;
	void *ret;
	int tid = syscall(SYS_gettid);
	int p = getpriority(PRIO_PROCESS, tid);
	setpriority(PRIO_PROCESS, tid, p - tp->priority);
	ret = tp->func(tp->param);
	free(param);
	return ret;
}

intptr_t Sys_StartThread(void *(*func)(void*), void *param, int priority)
{
	pthread_t t;
	int rc;
	if (priority)
	{
		threadparam *tp = malloc(sizeof(*tp));
		if (!tp)
			return 0;
		tp->func = func;
		tp->param = param;
		tp->priority = priority;
		rc = pthread_create(&t, NULL, ThreadPriorityWrapper, tp);
		if (rc != 0)
		{
			free(tp);
			return 0;
		}
	}
	else
	{
		rc = pthread_create(&t, NULL, func, param);
		if (rc != 0)
			return 0;
	}
	return (intptr_t)t;
}

void Sys_WaitThread(intptr_t thread)
{
	void *r;
	if (!thread)
		return;
	pthread_join((pthread_t)thread, &r);
}
#endif
