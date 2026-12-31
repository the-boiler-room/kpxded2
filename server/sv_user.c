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
// sv_user.c -- server code for moving users

#include "server.h"
#include "sv_antilag_ext.h"
#include "../qcommon/cl_votecore.h"
#include "sv_dlpolicy.h"
#include "sv_httpdl.h"
#include <limits.h>

edict_t	*sv_player;
client_t *sv_thinking_client = NULL;

cvar_t	*sv_max_download_size;

char	svConnectStuffString[1100];
char	svBeginStuffString[1100];

#if KINGPIN
// MH: download caching/compression stuff (hardened with async cancel, on-demand 2-worker pool, and LRU cap)

#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
// MH: these functions are present in msvcrt.dll
#define stat _stati64
#define fstat _fstati64
#else
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#endif

#define DLCACHE_PENDING		0
#define DLCACHE_RUNNING		1
#define DLCACHE_DONE		2
#define DLCACHE_FAILED		3

#define DL_POOL_MAX_WORKERS	2
#define DL_WORKER_IDLE_MS	10000

typedef struct
{
	intptr_t		thread;
	volatile int	active;
	volatile int	exited;
} dl_worker_t;

static struct
{
	qboolean		initialized;
	qboolean		shutdown;
#ifdef _WIN32
	CRITICAL_SECTION lock;
	HANDLE			sem;
#else
	pthread_mutex_t	lock;
	pthread_cond_t	cond;
#endif
	download_t		*qhead;
	download_t		*qtail;
	int				queued;
	int				busy_workers;
	int				live_workers;
	dl_worker_t		workers[DL_POOL_MAX_WORKERS];
} dl_pool;

download_t *downloads;
static size_t dl_cache_bytes;

static void DL_PoolLock (void)
{
#ifdef _WIN32
	EnterCriticalSection (&dl_pool.lock);
#else
	pthread_mutex_lock (&dl_pool.lock);
#endif
}

static void DL_PoolUnlock (void)
{
#ifdef _WIN32
	LeaveCriticalSection (&dl_pool.lock);
#else
	pthread_mutex_unlock (&dl_pool.lock);
#endif
}

static void DL_PoolInit (void)
{
	if (dl_pool.initialized)
		return;

	memset (&dl_pool, 0, sizeof(dl_pool));
#ifdef _WIN32
	InitializeCriticalSection (&dl_pool.lock);
	dl_pool.sem = CreateSemaphoreA (NULL, 0, 1024, NULL);
#else
	pthread_mutex_init (&dl_pool.lock, NULL);
	pthread_cond_init (&dl_pool.cond, NULL);
#endif
	dl_pool.initialized = true;
}

static void DL_RunJob (download_t *d)
{
	int			c;
	int			comp_ok = 0;
	qboolean	z_inited = false;
	z_stream	zs;

	c = d->size - d->offset;

	if (d->cancel || d->fd < 0 || c <= 0)
		goto finish;

	if (d->compbuf)
	{
		memset (&zs, 0, sizeof(zs));
		if (deflateInit2 (&zs, d->comp_level, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
		{
			d->compres = Z_MEM_ERROR;
			goto finish;
		}
		z_inited = true;
		zs.next_out = d->compbuf;
		zs.avail_out = (uInt)(c - 1);
	}

	do
	{
		byte	buf[0x8000];
		int		to_read;
		int		r;

		if (d->cancel)
			break;

		to_read = c < (int)sizeof(buf) ? c : (int)sizeof(buf);
		r = (int)read (d->fd, buf, (unsigned int)to_read);
		if (r <= 0)
			break;

		if (d->cancel)
			break;

		c -= r;
		if (d->compbuf)
		{
			zs.next_in = (Bytef *)buf;
			zs.avail_in = (uInt)r;
			d->compres = deflate (&zs, 0);
			if (d->compres != Z_OK || !zs.avail_out)
				break;
		}
	} while (c > 0);

	if (d->compbuf && z_inited)
	{
		if (!d->cancel && c == 0 && (d->compres = deflate (&zs, Z_FINISH)) == Z_STREAM_END)
		{
			d->compsize = (int)zs.total_out;
			comp_ok = 1;
		}
		deflateEnd (&zs);
	}
	else if (!d->compbuf && !d->cancel && c == 0)
	{
		comp_ok = 1;
	}

finish:
	if (d->fd >= 0)
	{
		close (d->fd);
		d->fd = -1;
	}

	DL_PoolLock ();
	d->state = comp_ok ? DLCACHE_DONE : DLCACHE_FAILED;
	DL_PoolUnlock ();

	NET_InterruptSleep ();
}

#ifdef _WIN32
static unsigned long __stdcall DL_PoolWorker (void *arg)
#else
static void *DL_PoolWorker (void *arg)
#endif
{
	dl_worker_t *w = (dl_worker_t *)arg;

	for (;;)
	{
		download_t *d = NULL;

		DL_PoolLock ();
		while (!dl_pool.qhead && !dl_pool.shutdown)
		{
#ifdef _WIN32
			DWORD wr;
			DL_PoolUnlock ();
			wr = WaitForSingleObject (dl_pool.sem, DL_WORKER_IDLE_MS);
			DL_PoolLock ();
			if (wr == WAIT_TIMEOUT && !dl_pool.qhead)
				break;
#else
			struct timespec ts;
			int rc;
			clock_gettime (CLOCK_REALTIME, &ts);
			ts.tv_sec += DL_WORKER_IDLE_MS / 1000;
			ts.tv_nsec += (DL_WORKER_IDLE_MS % 1000) * 1000000L;
			if (ts.tv_nsec >= 1000000000L)
			{
				ts.tv_sec++;
				ts.tv_nsec -= 1000000000L;
			}
			rc = pthread_cond_timedwait (&dl_pool.cond, &dl_pool.lock, &ts);
			if (rc == ETIMEDOUT && !dl_pool.qhead)
				break;
#endif
		}

		if (!dl_pool.qhead)
		{
			dl_pool.live_workers--;
			w->exited = 1;
			DL_PoolUnlock ();
			return 0;
		}

		d = dl_pool.qhead;
		dl_pool.qhead = d->qnext;
		if (!dl_pool.qhead)
			dl_pool.qtail = NULL;
		d->qnext = NULL;
		dl_pool.queued--;
		dl_pool.busy_workers++;
		d->state = DLCACHE_RUNNING;
		DL_PoolUnlock ();

		DL_RunJob (d);

		DL_PoolLock ();
		dl_pool.busy_workers--;
		DL_PoolUnlock ();
	}
}

static void DL_ReapExitedWorkers (void)
{
	intptr_t	to_reap[DL_POOL_MAX_WORKERS];
	int			nreap = 0;
	int			i;

	if (!dl_pool.initialized)
		return;

	DL_PoolLock ();
	for (i = 0; i < DL_POOL_MAX_WORKERS; i++)
	{
		if (dl_pool.workers[i].active && dl_pool.workers[i].exited)
		{
			to_reap[nreap++] = dl_pool.workers[i].thread;
			dl_pool.workers[i].thread = 0;
			dl_pool.workers[i].active = 0;
			dl_pool.workers[i].exited = 0;
		}
	}
	DL_PoolUnlock ();

	for (i = 0; i < nreap; i++)
		Sys_WaitThread (to_reap[i]);
}

static size_t DL_CacheMaxBytes (void)
{
	int mb = sv_download_cache_maxmb ? sv_download_cache_maxmb->intvalue : 24;
	if (mb <= 0)
		return 0;
	if (mb > 512)
		mb = 512;
	return (size_t)mb * 1024u * 1024u;
}

static void DL_FreeEntry (download_t *d)
{
	if (d->fd >= 0)
	{
		close (d->fd);
		d->fd = -1;
	}
	if (d->alloc_size > 0)
	{
		if (dl_cache_bytes >= (size_t)d->alloc_size)
			dl_cache_bytes -= (size_t)d->alloc_size;
		else
			dl_cache_bytes = 0;
		d->alloc_size = 0;
	}
	if (d->compbuf)
	{
		Z_Free (d->compbuf);
		d->compbuf = NULL;
	}
	if (d->name)
	{
		Z_Free (d->name);
		d->name = NULL;
	}
	Z_Free (d);
}

static qboolean DL_EvictOneLRU (void)
{
	download_t **best_p = NULL;
	download_t **p = &downloads;
	download_t *d;
	uint32 oldest_age = 0;

	while ((d = *p) != NULL)
	{
		if (d->refc == 0 && d->state >= DLCACHE_DONE)
		{
			uint32 age = curtime - d->last_used;
			if (!best_p || age >= oldest_age)
			{
				oldest_age = age;
				best_p = p;
			}
		}
		p = &d->next;
	}

	if (!best_p)
		return false;

	d = *best_p;
	*best_p = d->next;
	DL_FreeEntry (d);
	return true;
}

static void DL_EnforceLRUCap (size_t reserve_bytes)
{
	size_t max_bytes = DL_CacheMaxBytes ();

	while (dl_cache_bytes + reserve_bytes > max_bytes)
	{
		if (!DL_EvictOneLRU ())
			break;
	}
}

static qboolean DL_EnqueueJob (download_t *d)
{
	int			i;
	qboolean	need_worker = false;
	qboolean	enqueued = true;

	DL_PoolInit ();
	DL_ReapExitedWorkers ();

	DL_PoolLock ();
	d->qnext = NULL;
	if (dl_pool.qtail)
		dl_pool.qtail->qnext = d;
	else
		dl_pool.qhead = d;
	dl_pool.qtail = d;
	dl_pool.queued++;

	if (dl_pool.live_workers < DL_POOL_MAX_WORKERS &&
		(dl_pool.busy_workers + dl_pool.queued) > dl_pool.live_workers)
	{
		need_worker = true;
	}

	if (need_worker)
	{
		for (i = 0; i < DL_POOL_MAX_WORKERS; i++)
		{
			if (!dl_pool.workers[i].active)
			{
				dl_pool.workers[i].active = 1;
				dl_pool.workers[i].exited = 0;
				dl_pool.live_workers++;
				dl_pool.workers[i].thread = Sys_StartThread (DL_PoolWorker, &dl_pool.workers[i], -1);
				if (!dl_pool.workers[i].thread)
				{
					dl_pool.workers[i].active = 0;
					dl_pool.live_workers--;
				}
				break;
			}
		}
	}

	if (dl_pool.live_workers == 0)
	{
		// Thread creation failed with no workers running; dequeue and fail gracefully
		download_t **qp = &dl_pool.qhead;
		download_t *prev = NULL;
		while (*qp)
		{
			if (*qp == d)
			{
				*qp = d->qnext;
				if (dl_pool.qtail == d)
					dl_pool.qtail = prev;
				dl_pool.queued--;
				break;
			}
			prev = *qp;
			qp = &(*qp)->qnext;
		}
		d->qnext = NULL;
		d->state = DLCACHE_FAILED;
		enqueued = false;
	}
	else
	{
#ifdef _WIN32
		if (dl_pool.sem)
			ReleaseSemaphore (dl_pool.sem, 1, NULL);
#else
		pthread_cond_signal (&dl_pool.cond);
#endif
	}
	DL_PoolUnlock ();

	return enqueued;
}

qboolean CheckCachedDownload (download_t *download)
{
	int st;

	if (!download)
		return true;

	DL_PoolLock ();
	st = download->state;
	DL_PoolUnlock ();

	if (st < DLCACHE_DONE)
		return false;

	download->last_used = curtime;

	if (download->compbuf)
	{
		if (st == DLCACHE_DONE && download->compsize > 0)
		{
			if (!download->shrunk)
			{
				int old_alloc = download->alloc_size;
				download->compbuf = Z_Realloc (download->compbuf, download->compsize);
				download->alloc_size = download->compsize;
				download->shrunk = true;
				if (old_alloc > download->compsize && dl_cache_bytes >= (size_t)(old_alloc - download->compsize))
					dl_cache_bytes -= (size_t)(old_alloc - download->compsize);
				Com_Printf ("Compressed %s from %d to %d (%d%%)\n", LOG_SERVER | LOG_DOWNLOAD | LOG_NOTICE,
					download->name, download->size - download->offset, download->compsize,
					100 * download->compsize / (download->size - download->offset));
			}
		}
		else
		{
			if (download->alloc_size > 0)
			{
				if (dl_cache_bytes >= (size_t)download->alloc_size)
					dl_cache_bytes -= (size_t)download->alloc_size;
				else
					dl_cache_bytes = 0;
				download->alloc_size = 0;
			}
			Z_Free (download->compbuf);
			download->compbuf = NULL;
			if (download->compres && !download->cancel)
				Com_Printf ("Download compression error (%d)\n", LOG_SERVER | LOG_DOWNLOAD | LOG_WARNING, download->compres);
		}
		download->compres = 0;
	}

	return true;
}

download_t *NewCachedDownload (client_t *cl, qboolean compress)
{
	struct stat	s;
	download_t	*d;
	size_t		max_bytes;
	int			fd;

	// Only cache/compress full files (offset == 0); resumes stream cleanly via fseek.
	if (cl->downloadoffset != 0 || cl->downloadsize <= 0)
		return NULL;

	DL_PoolInit ();
	SV_ReapDownloadCache ();

	max_bytes = DL_CacheMaxBytes ();
	if (compress && (max_bytes == 0 || (size_t)cl->downloadsize > max_bytes))
		return NULL;

	memset (&s, 0, sizeof(s));
	if (compress)
		fstat (fileno (cl->download), &s);

	for (d = downloads; d; d = d->next)
	{
		if (d->evict_pending || d->cancel)
			continue;
		if (!strcmp (d->name, cl->downloadFileName))
		{
			if (compress)
			{
				if (d->compbuf && d->offset == 0 && d->mtime == s.st_mtime && d->size == cl->downloadsize)
				{
					d->refc++;
					d->last_used = curtime;
					return d;
				}
			}
			else if (d->offset == 0 && d->state < DLCACHE_DONE)
			{
				d->refc++;
				d->last_used = curtime;
				return d;
			}
		}
	}

	if (compress)
	{
		DL_EnforceLRUCap ((size_t)cl->downloadsize);
		if (dl_cache_bytes + (size_t)cl->downloadsize > max_bytes)
			return NULL;
	}

	fflush (cl->download);
	fd = dup (fileno (cl->download));
	if (fd < 0)
		return NULL;
	if (lseek (fd, cl->downloadstart, SEEK_SET) < 0)
	{
		close (fd);
		return NULL;
	}

	d = Z_TagMalloc (sizeof(*d), TAGMALLOC_DOWNLOAD_CACHE);
	memset (d, 0, sizeof(*d));
	d->refc = 1;
	d->size = cl->downloadsize;
	d->offset = 0;
	d->state = DLCACHE_PENDING;
	d->last_used = curtime;
	d->fd = fd;
	d->comp_level = sv_compress_downloads->intvalue;
	if (d->comp_level < 1)
		d->comp_level = 1;
	else if (d->comp_level > Z_BEST_COMPRESSION)
		d->comp_level = Z_BEST_COMPRESSION;

	if (compress)
	{
		d->mtime = s.st_mtime;
		d->compbuf = Z_TagMalloc (d->size, TAGMALLOC_DOWNLOAD_CACHE);
		if (!d->compbuf)
		{
			close (d->fd);
			Z_Free (d);
			return NULL;
		}
		d->alloc_size = d->size;
		dl_cache_bytes += (size_t)d->alloc_size;
	}

	d->name = CopyString (cl->downloadFileName, TAGMALLOC_DOWNLOAD_CACHE);
	d->next = downloads;
	downloads = d;

	if (!DL_EnqueueJob (d))
	{
		downloads = d->next;
		DL_FreeEntry (d);
		return NULL;
	}
	return d;
}

void ReleaseCachedDownload (download_t *download)
{
	download_t *d;

	if (!download)
		return;

	for (d = downloads; d; d = d->next)
	{
		if (d == download)
		{
			if (d->refc > 0)
				d->refc--;
			d->last_used = curtime;
			if (d->refc == 0)
			{
				int st;
				DL_PoolLock ();
				st = d->state;
				if (st < DLCACHE_DONE)
				{
					// Async cancel: never block main thread with Sys_WaitThread!
					d->cancel = 1;
					d->evict_pending = 1;
				}
				else if (!d->compbuf || st == DLCACHE_FAILED)
				{
					d->evict_pending = 1;
				}
				DL_PoolUnlock ();
			}
			return;
		}
	}
}

void SV_ReapDownloadCache (void)
{
	download_t **p = &downloads;
	download_t *d;

	if (!dl_pool.initialized && !downloads)
		return;

	DL_ReapExitedWorkers ();

	while ((d = *p) != NULL)
	{
		int st;

		DL_PoolLock ();
		st = d->state;
		DL_PoolUnlock ();

		if (st == DLCACHE_DONE && d->compbuf && !d->shrunk && d->compsize > 0)
		{
			int old_alloc = d->alloc_size;
			d->compbuf = Z_Realloc (d->compbuf, d->compsize);
			d->alloc_size = d->compsize;
			d->shrunk = true;
			if (old_alloc > d->compsize && dl_cache_bytes >= (size_t)(old_alloc - d->compsize))
				dl_cache_bytes -= (size_t)(old_alloc - d->compsize);
		}

		if (d->refc == 0 && st >= DLCACHE_DONE && (d->evict_pending || st == DLCACHE_FAILED || !d->compbuf))
		{
			*p = d->next;
			DL_FreeEntry (d);
			continue;
		}

		p = &d->next;
	}

	DL_EnforceLRUCap (0);
}

void ClearCachedDownloads (void)
{
	download_t *d;

	if (!downloads)
		return;

	for (d = downloads; d; d = d->next)
	{
		if (d->refc == 0)
		{
			DL_PoolLock ();
			if (d->state < DLCACHE_DONE)
				d->cancel = 1;
			d->evict_pending = 1;
			DL_PoolUnlock ();
		}
	}

	// Free already-finished entries immediately; any running cancelled job is reaped asynchronously.
	SV_ReapDownloadCache ();
}

void SV_ShutdownDownloadCache (void)
{
	download_t	*d;
	int			i;

	sv_active_dlcache_clients = 0;

	if (dl_pool.initialized)
	{
		DL_PoolLock ();
		dl_pool.shutdown = true;
		for (d = downloads; d; d = d->next)
		{
			d->cancel = 1;
			d->evict_pending = 1;
		}
#ifdef _WIN32
		if (dl_pool.sem)
			ReleaseSemaphore (dl_pool.sem, DL_POOL_MAX_WORKERS + 4, NULL);
#else
		pthread_cond_broadcast (&dl_pool.cond);
#endif
		DL_PoolUnlock ();

		for (i = 0; i < DL_POOL_MAX_WORKERS; i++)
		{
			if (dl_pool.workers[i].active)
			{
				Sys_WaitThread (dl_pool.workers[i].thread);
				dl_pool.workers[i].thread = 0;
				dl_pool.workers[i].active = 0;
				dl_pool.workers[i].exited = 0;
			}
		}

#ifdef _WIN32
		if (dl_pool.sem)
		{
			CloseHandle (dl_pool.sem);
			dl_pool.sem = NULL;
		}
		DeleteCriticalSection (&dl_pool.lock);
#else
		pthread_cond_destroy (&dl_pool.cond);
		pthread_mutex_destroy (&dl_pool.lock);
#endif
		dl_pool.initialized = false;
	}

	while ((d = downloads) != NULL)
	{
		downloads = d->next;
		DL_FreeEntry (d);
	}
	dl_cache_bytes = 0;
}
#endif

/*
============================================================

USER STRINGCMD EXECUTION

sv_client and sv_player will be valid.
============================================================
*/

static void SV_BaselinesMessage (qboolean userCmd);

/*
==================
SV_BeginDemoServer
==================
*/
static void SV_BeginDemoserver (void)
{
	char		name[MAX_OSPATH];
	qboolean	dummy;

	Com_sprintf (name, sizeof(name), "demos/%s", sv.name);
	FS_FOpenFile (name, &sv.demofile, HANDLE_DUPE, &dummy);

	if (!sv.demofile)
		Com_Error (ERR_HARD, "Couldn't open demo %s", name);
}

/*
================
SV_CreateBaseline

Entity baselines are used to compress the update messages
to the clients -- only the fields that differ from the
baseline will be transmitted
================
*/
static void SV_CreateBaseline (client_t *cl)
{
	edict_t			*svent;
	int				entnum;
	int				max_edicts = (cl->protocol == PROTOCOL_KPX) ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	static int		kpx_baseline_spawncount = 0;

	if (!cl->lastlines)
		return;

	if (cl->protocol == PROTOCOL_KPX)
	{
		if (kpx_baseline_spawncount == svs.spawncount)
			return;
		kpx_baseline_spawncount = svs.spawncount;
	}

	memset (cl->lastlines, 0, sizeof(entity_state_t) * (size_t)max_edicts);

	for (entnum = 1; entnum < ge->num_edicts ; entnum++)
	{
		svent = EDICT_NUM(entnum);

		if (!svent->inuse)
			continue;

#if KINGPIN
		// MH: include props in baselines
		if (!svent->s.num_parts)
#endif
		if (!svent->s.modelindex && !svent->s.sound && !svent->s.effects)
			continue;

		svent->s.number = entnum;

		//
		// take current state as baseline
		//
		//VectorCopy (svent->s.origin, svent->s.old_origin);
		cl->lastlines[entnum] = svent->s;

		// MH: don't bother including player positions/angles as they'll soon change
		if (svent->client)
		{
			memset(&cl->lastlines[entnum].origin, 0, sizeof(cl->lastlines[entnum].origin));
			memset(&cl->lastlines[entnum].angles, 0, sizeof(cl->lastlines[entnum].angles));
#if KINGPIN
			// directional lighting too
			memset(&cl->lastlines[entnum].model_lighting, 0, sizeof(cl->lastlines[entnum].model_lighting));
#endif
		}
		// MH: don't include frames/events either for the same reason
		cl->lastlines[entnum].frame = cl->lastlines[entnum].event = 0;

		FastVectorCopy (cl->lastlines[entnum].origin, cl->lastlines[entnum].old_origin);
	}
}

static void SV_AddConfigstrings (void)
{
	int		start;
	int		wrote;
	int		len;

	if (sv_client->state != cs_spawning)
	{
		//r1: dprintf to avoid console spam from idiot client
		Com_Printf ("configstrings for %s not valid -- not spawning\n", LOG_SERVER|LOG_WARNING, sv_client->name);
		return;
	}

	start = 0;
	wrote = 0;

	// write a packet full of data
#if !defined(NO_ZLIB) && !KINGPIN
	if (sv_client->protocol == PROTOCOL_ORIGINAL)
#endif
	{
		const sv_codec_t *codec = SV_Codec_ForClient (sv_client);
		int nextdl = 0;
		int max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
		int cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
		int max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
		int cs_sounds = sv.kpx_active ? sv.kpx_caps.cs_sounds : CS_SOUNDS;
		int max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;
		int cs_playerskins = sv.kpx_active ? sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
		int max_cl = maxclients ? maxclients->intvalue : MAX_CLIENTS;
		qboolean is_crash_game = (KP_Vote_IsCrashGamedir (FS_Gamedir ())
			|| KP_Vote_IsCrashGamedir (Cvar_VariableString ("game"))) ? true : false;

		while (start < max_cs)
		{
			int cs = start;
			// MH: send downloadables in place of images
			if (cs >= cs_images && cs < cs_images + max_images)
			{
recheckdl:
				cs = max_cs + nextdl;
				nextdl++;
				if (nextdl > max_images || !sv.configstrings[cs][0])
				{
					start = cs_images + max_images;
					continue;
				}
				// Codec filter: hide @moddir/ from non-modstack clients and hide .ogg/.mp3 from legacy clients
				if (codec->filter_dl_configstring && !codec->filter_dl_configstring (sv_client, sv.configstrings[cs]))
					goto recheckdl;
				// On Crash, legacy clients use pak1/pak2 056/057/031 via translate_playerskin; skip unused loose csq/cmf TGAs
				if (is_crash_game && codec->translate_playerskin && SV_Legacy_IsCrashUniqueSkinDlPath (sv.configstrings[cs]))
					goto recheckdl;
				// don't push CS_SOUND files when client will request them itself (assuming newer/custom clients will do so)
				if ((sv_client->protocol_version > 121 || sv_client->patched >= 9) && !strncmp(sv.configstrings[cs], "sound/", 6))
				{
					int i;
					for (i = 1; i < max_sounds; i++)
					{
						if (!sv.configstrings[cs_sounds + i][0])
							break;
						if (!strcmp(sv.configstrings[cs_sounds + i], sv.configstrings[cs] + 6))
							goto recheckdl;
					}
				}
				// don't push sky files when client will request them itself (doesn't include winrefl)
				if ((sv_client->protocol_version > 121 || sv_client->patched >= 12) && !strncmp(sv.configstrings[cs], "env/", 4) && strcmp(sv.configstrings[cs] + strlen(sv.configstrings[cs]) - 11, "winrefl.tga"))
					goto recheckdl;
				// don't send hi-res files without supporting patch
				if (sv_client->patched < 10 && !strncmp(sv.configstrings[cs], "hires/", 6))
					goto recheckdl;
			}
			if (sv.configstrings[cs][0])
			{
				const char *send_str = sv.configstrings[cs];
				char translated_skin[MAX_QPATH];

				if (codec->translate_playerskin
					&& start >= cs_playerskins && start < cs_playerskins + max_cl
					&& codec->translate_playerskin (sv_client, is_crash_game, send_str, translated_skin, sizeof(translated_skin)))
				{
					send_str = translated_skin;
				}

				len = (int)strlen(send_str);
				len = len > MAX_QPATH ? MAX_QPATH : len;

				MSG_BeginWriting (svc_configstring);
				MSG_WriteShort (start);
				MSG_Write (send_str, len);
				MSG_Write ("\0", 1);
				// MH: count full message length
				wrote += MSG_GetLength();
				SV_AddMessage (sv_client, true);

				//we add in a stuffcmd every 500 bytes to ensure that old clients will transmit a
				//netchan ack asap. uuuuuuugly...
#if KINGPIN
				if (sv_client->patched < 4 && wrote >= 1300) // MH: patched client doesn't need this
#else
				if (wrote >= 500)
#endif
				{
					MSG_BeginWriting (svc_stufftext);
					MSG_WriteString ("cmd \177n\n");
					SV_AddMessage (sv_client, true);
					wrote = 0;
				}
			}
			start++;
		}
	}
#if !defined(NO_ZLIB) && !KINGPIN
	else
	{
		int			index;
		uint32		realBytes;
		int			result;
		z_stream	z;
		sizebuf_t	zBuff;
		byte		tempConfigStringPacket[MAX_USABLEMSG-5];
		byte		compressedStringStream[MAX_USABLEMSG-5];

		while (start < MAX_CONFIGSTRINGS)
		{
			memset (&z, 0, sizeof(z));
			realBytes = 0;

			z.next_out = compressedStringStream;
			z.avail_out = sizeof(compressedStringStream);

			if (deflateInit2 (&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflateInit2() failed.\n");
				goto plainStrings;
			}

			SZ_Init (&zBuff, tempConfigStringPacket, sizeof (tempConfigStringPacket));

			index = start;

			while ( z.total_out < sv_client->netchan.message.buffsize - 200)
			{
				SZ_Clear (&zBuff);

				while (index < MAX_CONFIGSTRINGS)
				{
					if (sv.configstrings[index][0])
					{
						len = (int)strlen(sv.configstrings[index]);

						MSG_BeginWriting (svc_configstring);
						MSG_WriteShort (index);
						MSG_Write (sv.configstrings[index], len > MAX_QPATH ? MAX_QPATH : len);
						MSG_Write ("\0", 1);
						MSG_EndWriting (&zBuff);

						if (zBuff.cursize >= 300 || z.total_out > sv_client->netchan.message.buffsize - 300)
						{
							index++;
							break;
						}
					}
					index++;
				}

				if (!zBuff.cursize)
					break;

				z.avail_in = zBuff.cursize;
				z.next_in = zBuff.data;

				realBytes += zBuff.cursize;

				result = deflate(&z, Z_SYNC_FLUSH);
				if (result != Z_OK)
				{
					SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() Z_SYNC_FLUSH failed.\n");
					goto plainStrings;
				}
				if (z.avail_out == 0)
				{
					SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() ran out of buffer space.\n");
					goto plainStrings;
				}
			}

			result = deflate(&z, Z_FINISH);
			if (result != Z_STREAM_END) {
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() Z_FINISH failed.\n");
				goto plainStrings;
			}

			result = deflateEnd(&z);
			if (result != Z_OK) {
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflateEnd() failed.\n");
				goto plainStrings;
			}

			if (z.total_out > realBytes)
			{
				Com_DPrintf ("SV_Configstrings_f: %d bytes would be a %lu byte zPacket\n", realBytes, z.total_out);
				goto plainStrings;
			}

			start = index;

			Com_DPrintf ("SV_Configstrings_f: wrote %d bytes in a %lu byte zPacket\n", realBytes, z.total_out);

			MSG_BeginWriting (svc_zpacket);
			MSG_WriteShort (z.total_out);
			MSG_WriteShort (realBytes);
			MSG_Write (compressedStringStream, z.total_out);
			SV_AddMessage (sv_client, true);
#ifndef NPROFILE
			svs.proto35CompressionBytes += realBytes - z.total_out;
#endif
		}
	}
#endif

	// send next command

	SV_BaselinesMessage (false);
}

/*
================
SV_New_f

Sends the first message from the server to a connected client.
This will be sent on the initial connection and upon each server load.
================
*/
static void SV_New_f (void)
{
	const char			*gamedir;
	int					playernum;
	edict_t				*ent;
	varban_t			*bans;

	Com_DPrintf ("New() from %s\n", sv_client->name);

	if (sv_client->state != cs_connected)
	{
		if (sv_client->state == cs_spawning)
		{
			//client typed 'reconnect/new' while connecting.
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString ("\ndisconnect\nreconnect\n");
			SV_AddMessage (sv_client, true);
			SV_DropClient (sv_client, true);
			//SV_WriteReliableMessages (sv_client, sv_client->netchan.message.buffsize);
		}
		else
		{
			//shouldn't be here!
			Com_DPrintf ("WARNING: Illegal 'new' from %s, client state %d. This shouldn't happen...\n", sv_client->name, sv_client->state);
		}
		return;
	}

	// On map change (P32 <-> P33 or IBSP >2MB lightmap), validate compatibility and
	// dynamically switch KPX-capable clients between Protocol 32 and Protocol 33 safely.
	{
		char reject_msg[256];
		if (!SV_TransitionClientProtocol (sv_client, sv.kpx_active, sv.kpx_reason, sv.name,
			sv.ibsp_lightmap_bytes, sv.ibsp_num_faces, sv.ibsp_num_verts, reject_msg, sizeof(reject_msg)))
		{
			SV_EnsureClientBuffers (sv_client);
			if (reject_msg[0])
				SV_ClientPrintf (sv_client, PRINT_HIGH, "%s", reject_msg);
			SV_DropClient (sv_client, true);
			return;
		}
	}

	// Allocate or refresh per-client buffers (messageListData, entities/lastlines, entity_state) now
	// so half-open cs_connected slots allocate 0 heap bytes and P33->P33 refreshes sv.kpx_baselines.
	SV_EnsureClientBuffers (sv_client);

	// demo servers just dump the file message
	if (sv.state == ss_demo)
	{
		SV_BeginDemoserver ();
		return;
	}

#if !KINGPIN
	//warn if client is newer than server
	if (sv_client->protocol_version > MINOR_VERSION_R1Q2)
		Com_Printf ("NOTICE: Client %s[%s] uses R1Q2 protocol version %d, server is using %d. Check you have the latest R1Q2 installed.\n", LOG_NOTICE|LOG_SERVER, sv_client->name, NET_AdrToString(&sv_client->netchan.remote_address), sv_client->protocol_version, MINOR_VERSION_R1Q2);
#endif

	//r1: new client state now to prevent multiple new from causing high cpu / overflows.
	sv_client->state = cs_spawning;
	sv_client->tracked_state = cs_spawning;
	sv_client->tracked_spawncount = svs.spawncount;
	sv_client->state_time = curtime;

	//r1: fix for old clients that don't respond to stufftext due to pending cmd buffer
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString ("\n");
	SV_AddMessage (sv_client, true);

	if (sv_client->has_modstack)
	{
		const char *stack = FS_GetModStackString();
		const char *rgt = NULL;
		int p, npacks = FS_GetPackDirCount();

		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (va("\177p modstack %s\n", (stack && stack[0]) ? stack : "-"));
		SV_AddMessage (sv_client, true);

		if (sv_ragdoll_tuning && sv_ragdoll_tuning->string[0])
		{
			rgt = sv_ragdoll_tuning->string;
		}
		else
		{
			for (p = npacks - 1; p >= 0; p--)
			{
				const char *m = FS_GetPackDir(p);
				if (m && FS_OpenFileInModDir(m, "ragdoll.rgt", NULL, HANDLE_NONE, NULL) > 0)
				{
					rgt = "ragdoll.rgt";
					break;
				}
			}
		}
		if (rgt && rgt[0])
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (va("\177p rgt %s\n", rgt));
			SV_AddMessage (sv_client, true);
		}
	}

	if (SV_UserInfoBanned (sv_client))
		return;

	//
	// serverdata needs to go over for all types of servers
	// to make sure the protocol is right, and to set the gamedir
	//
#if KINGPIN
	// MH: send client-side "gamedir" value
	gamedir = Cvar_VariableString ("clientdir");
#else
	gamedir = Cvar_VariableString ("gamedir");
#endif

	// send the serverdata
	MSG_BeginWriting (svc_serverdata);

	//r1: report back the same protocol they used in their connection
	MSG_WriteLong (sv_client->protocol);
	if (sv_client->protocol == PROTOCOL_KPX)
		KPX_WriteCaps (&sv.kpx_caps);
	MSG_WriteLong (svs.spawncount);
	MSG_WriteByte (sv.attractloop);
	MSG_WriteString (gamedir);

	if (sv.state == ss_cinematic || sv.state == ss_pic)
		playernum = -1;
	else
		playernum = (int)(sv_client - svs.clients);
	MSG_WriteShort (playernum);

	// send full levelname
	MSG_WriteString (sv.configstrings[CS_NAME]);

#if !KINGPIN
	if (sv_client->protocol == PROTOCOL_R1Q2)
	{
		//are we enhanced?
		MSG_WriteByte (0);

		//forced protocol breakage for 34 fallback
		MSG_WriteShort (MINOR_VERSION_R1Q2);

		MSG_WriteByte (0);	//was adv.deltas
		MSG_WriteByte (sv_strafejump_hack->intvalue);
	}
#endif

	SV_AddMessage (sv_client, true);

	//r1: we have to send another \n in case serverdata caused game switch -> autoexec without \n
	//this will still cause failure if the last line of autoexec exec's another config for example.
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString ("\n");
	SV_AddMessage (sv_client, true);

	if (sv_client->has_modstack)
	{
		const char *stack = FS_GetModStackString();
		const char *rgt = NULL;
		int p, npacks = FS_GetPackDirCount();

		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (va("\177p modstack %s\n", (stack && stack[0]) ? stack : "-"));
		SV_AddMessage (sv_client, true);

		if (sv_ragdoll_tuning && sv_ragdoll_tuning->string[0])
		{
			rgt = sv_ragdoll_tuning->string;
		}
		else
		{
			for (p = npacks - 1; p >= 0; p--)
			{
				const char *m = FS_GetPackDir(p);
				if (m && FS_OpenFileInModDir(m, "ragdoll.rgt", NULL, HANDLE_NONE, NULL) > 0)
				{
					rgt = "ragdoll.rgt";
					break;
				}
			}
		}
		if (rgt && rgt[0])
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (va("\177p rgt %s\n", rgt));
			SV_AddMessage (sv_client, true);
		}
	}

	if ((sv_client->has_kpxopts || sv_client->kpx_capable) && sv_downloadurl && sv_downloadurl->string[0])
	{
		char httpdl_cmd[640];
		qboolean allow_priv = (sv_downloadurl_allow_private && sv_downloadurl_allow_private->intvalue != 0) ? true : false;
		if (SV_HttpDL_FormatBaseDirective (sv_downloadurl->string, allow_priv, httpdl_cmd, sizeof(httpdl_cmd)))
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (httpdl_cmd);
			SV_AddMessage (sv_client, true);
		}
	}

	if (!sv_client->versionString)
	{
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString ("cmd \177c version $version\n"
		//as much as I hate to do it this way, wasting userinfo space is equally bad
		);
		SV_AddMessage (sv_client, true);
	}

	// Stufftext handshake proof: real clients execute cmd \177n <nonce>; bare cmd \177n stays a silent NOP.
	if (!sv_client->verified && !sv_client->nodata && !NET_IsLocalHost (&sv_client->netchan.remote_address))
	{
		uint32 nonce = SV_Sec_RandomU32 ();
		if (!nonce)
			nonce = 1;
		Com_sprintf (sv_client->handshake_nonce, sizeof(sv_client->handshake_nonce), "%08x", nonce);
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (va ("cmd \177n %s\n", sv_client->handshake_nonce));
		SV_AddMessage (sv_client, true);
	}

	/* Wave 2 WC-1 & WC-2: reset per-map wire contract state before re-offering */
	sv_client->kpxnet_active = 0;
	sv_client->has_cmd_seq = false;
	sv_client->cmdqueue_count = 0;
	sv_client->cmdqueue_head = 0;
	sv_client->evred_prev_count = 0;
	sv_client->has_subtick_fire = false;
	sv_client->clk_ewma_inited = false;
	sv_client->clk_last_ppm = 0;

#if KINGPIN
	if (sv_client->kpxnet_offered)
	{
		int dict_id = 0;
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (va ("\177p kpxnet %x %d\n", sv_client->kpxnet_offered, dict_id));
		SV_AddMessage (sv_client, true);
	}

	// MH + Wave 2 A3.5: auto-upgrade stock 1999 modem/ISDN rate presets (<15000) to 25000 without forcing custom 15000-25000 settings
	if (sv_rate_fix_legacy && sv_rate_fix_legacy->intvalue)
	{
		if (sv_client->rate == 2500 || sv_client->rate == 3200 || sv_client->rate == 4000
			|| sv_client->rate == 5000 || sv_client->rate == 8000 || sv_client->rate == 10000)
		{
			int old_rate = sv_client->rate;
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (va ("echo \"Your 'rate' setting is being raised from legacy %d to 25000 for a smoother game\"\nset rate 25000\n", old_rate));
			SV_AddMessage (sv_client, true);
			sv_client->rate = 25000;
		}
	}
	else if (sv_client->rate == 4000)
	{
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString ("echo \"Your 'rate' setting is being raised from the default 4000 to 25000 for a smoother game\"\nset rate 25000\n");
		SV_AddMessage (sv_client, true);
		sv_client->rate = 25000;
	}
#endif

	bans = &cvarbans;

	while (bans->next)
	{
		bans = bans->next;
		if (!(!sv_client->versionString && !strcmp (bans->varname, "version")))
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (va("cmd \177c %s $%s\n", bans->varname, bans->varname));
			SV_AddMessage (sv_client, true);
		}
	}

	// MH: only sending these on new connections (not gamemap changes)
	if (!sv_client->spawncount)
	{
		if (sv_fps->intvalue != 10)
		{
#if KINGPIN
			if (sv_client->has_varfps)
			{
				MSG_BeginWriting(svc_stufftext);
				MSG_WriteString(va("\177p fps %d\n", sv_fps->intvalue));
				SV_AddMessage(sv_client, true);
			}
			else
				SV_ClientPrintf(sv_client, PRINT_CHAT, "NOTE: This is a %d FPS server. You will experience reduced latency if you use the latest MH patch or a compatible client.\n", sv_fps->intvalue);
#else
			if (sv_client->protocol == PROTOCOL_R1Q2)
			{
				/*MSG_WriteByte (svc_setting);
				MSG_WriteLong (SVSET_FPS);
				MSG_WriteLong (sv_fps->intvalue);
				SV_AddMessage (sv_client, true);*/
			}
			else
				SV_ClientPrintf(sv_client, PRINT_CHAT, "NOTE: This is a %d FPS server. You will experience reduced latency and smoother gameplay if you use a compatible client such as R1Q2, AprQ2 or EGL.\n", sv_fps->intvalue);
#endif
		}

		if (svConnectStuffString[0])
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (svConnectStuffString);
			SV_AddMessage (sv_client, true);
		}

#if KINGPIN
		// MH: let patched client know compression is supported by server (11+ requests it in connect packet)
		if (sv_compress->intvalue > 0 && sv_client->patched >= 4 && sv_client->patched < 11)
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString ("\177p cmp\n");
			SV_AddMessage (sv_client, true);
		}

		// MH: let patched client know improved PM_SnapPosition is used
		if (sv_client->has_snapfix)
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString ("\177p snp\n");
			SV_AddMessage (sv_client, true);
		}

		// MH: check parental lock
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString ("cmd \177c \177nc $nocurse $cl_parental_lock $cl_parental_override\n");
		SV_AddMessage (sv_client, true);
#endif
	}

	// MH: retain current spawncount value to detect a map change while downloading
	sv_client->spawncount = svs.spawncount;

	//
	// game server
	// 
	switch (sv.state)
	{
		case ss_game:
			// set up the entity for the client
			ent = EDICT_NUM(playernum+1);
			ent->s.number = playernum+1;
			sv_client->edict = ent;

			memset (&sv_client->lastcmd, 0, sizeof(sv_client->lastcmd));

			//r1: per-client baselines
			SV_CreateBaseline (sv_client);

			// begin fetching configstrings
			//MSG_BeginWriting (svc_stufftext);
			//MSG_WriteString (va("cmd configstrings %i 0\n", svs.spawncount) );
			//SV_AddMessage (sv_client, true);

			SV_AddConfigstrings ();
			break;

		case ss_pic:
		case ss_cinematic:
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (va("cmd begin %i\n", svs.spawncount));
			SV_AddMessage (sv_client, true);
			break;

		default:
			break;
	}
}

/*
==================
SV_Baselines_f
==================
*/
static void SV_BaselinesMessage (qboolean userCmd)
{
	int				startPos;
	int				start;
	int				wrote;

	entity_state_t	*base;

	Com_DPrintf ("Baselines() from %s\n", sv_client->name);

	if (sv_client->state != cs_spawning)
	{
		Com_DPrintf ("%s: baselines not valid -- not spawning\n", sv_client->name);
		return;
	}
	
	// handle the case of a level changing while a client was connecting
	if (userCmd)
	{
		if ( atoi(Cmd_Argv(1)) != svs.spawncount)
		{
			Com_Printf ("SV_Baselines_f from %s from a different level\n", LOG_SERVER|LOG_NOTICE, sv_client->name);
			SV_New_f ();
			return;
		}

		startPos = atoi(Cmd_Argv(2));
	}
	else
	{
		startPos = 0;
	}

	//r1: huge security fix !! remote DoS by negative here.
	if (startPos < 0)
	{
		Com_Printf ("Illegal baseline offset from %s[%s], client dropped\n", LOG_SERVER|LOG_EXPLOIT, sv_client->name, NET_AdrToString (&sv_client->netchan.remote_address));
		Blackhole (&sv_client->netchan.remote_address, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "attempted DoS (negative baselines)");
		SV_DropClient (sv_client, false);
		return;
	}

	start = startPos;
	wrote = 0;

	// write a packet full of data
	//r1: use new per-client baselines
#if !defined(NO_ZLIB) && !KINGPIN
	if (sv_client->protocol == PROTOCOL_ORIGINAL)
#endif
	{
#if KINGPIN && 0 // not needed with parental lock check
		if (sv_client->patched < 4)
		{
			// MH: stuffing one at the start and then every 1300 bytes (below)
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString ("cmd \177n\n");
			SV_AddMessage (sv_client, true);
		}
#endif

#if !defined(NO_ZLIB) && !KINGPIN
plainLines:
#endif
		start = startPos;
		{
			int max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
			int prev_proto = MSG_GetWriteProtocol ();
			MSG_SetWriteProtocol (sv_client->protocol);
			while (start < max_edicts)
			{
				base = &sv_client->lastlines[start];
				if (base->number)
				{
					MSG_BeginWriting (svc_spawnbaseline);
					SV_WriteDeltaEntity (&null_entity_state, base, true, true, false, 100);
					wrote += MSG_GetLength();
					SV_AddMessage (sv_client, true);

					if (sv_client->patched < 4 && wrote >= 1300) // MH: patched client doesn't need this
					{
						MSG_BeginWriting (svc_stufftext);
						MSG_WriteString ("cmd \177n\n");
						SV_AddMessage (sv_client, true);
						wrote = 0;
					}
				}
				start++;
			}
			MSG_SetWriteProtocol (prev_proto);
		}
	}
#if !defined(NO_ZLIB) && !KINGPIN
	else
	{
		uint32		realBytes;
		int			result;
		z_stream	z;
		sizebuf_t	zBuff;
		byte		tempBaseLinePacket[MAX_USABLEMSG];
		byte		compressedLineStream[MAX_USABLEMSG];

		while (start < MAX_EDICTS)
		{
			memset (&z, 0, sizeof(z));
			z.next_out = compressedLineStream;
			z.avail_out = sizeof(compressedLineStream);

			realBytes = 0;

			if (deflateInit2 (&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflateInit2() failed.\n");
				goto plainLines;
			}

			SZ_Init (&zBuff, tempBaseLinePacket, sizeof (tempBaseLinePacket));

			while ( z.total_out < sv_client->netchan.message.buffsize - 200 )
			{
				SZ_Clear (&zBuff);
				while (start < MAX_EDICTS)
				{
					base = &sv_client->lastlines[start];
					if (base->number)
					{
						MSG_BeginWriting (svc_spawnbaseline);
						SV_WriteDeltaEntity (&null_entity_state, base, true, true, sv_client->protocol, sv_client->protocol_version);
						MSG_EndWriting (&zBuff);

						if (zBuff.cursize >= 300 || z.total_out > sv_client->netchan.message.buffsize - 300)
						{
							start++;
							break;
						}
					}
					start++;
				}

				if (!zBuff.cursize)
					break;

				z.avail_in = zBuff.cursize;
				z.next_in = zBuff.data;

				realBytes += zBuff.cursize;

				result = deflate(&z, Z_SYNC_FLUSH);
				if (result != Z_OK)
				{
					SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() Z_SYNC_FLUSH failed.\n");
					goto plainLines;
				}
				if (z.avail_out == 0)
				{
					SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() ran out of buffer space.\n");
					goto plainLines;
				}
			}

			result = deflate(&z, Z_FINISH);
			if (result != Z_STREAM_END) {
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() Z_FINISH failed.\n");
				goto plainLines;
			}

			result = deflateEnd(&z);
			if (result != Z_OK) {
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflateEnd() failed.\n");
				goto plainLines;
			}

			if (z.total_out > realBytes)
			{
				Com_DPrintf ("SV_Baselines_f: %d bytes would be a %lu byte zPacket\n", realBytes, z.total_out);
				goto plainLines;
			}

			startPos = start;

			Com_DPrintf ("SV_Baselines_f: wrote %d bytes in a %lu byte zPacket\n", realBytes, z.total_out);

			MSG_BeginWriting (svc_zpacket);
			MSG_WriteShort (z.total_out);
			MSG_WriteShort (realBytes);
			MSG_Write (compressedLineStream, z.total_out);
			SV_AddMessage (sv_client, true);
#ifndef NPROFILE
			svs.proto35CompressionBytes += realBytes - z.total_out;
#endif
		}
	}
#endif

	// send next command
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString (va("precache %i\n", svs.spawncount));
	SV_AddMessage (sv_client, true);
}

int SV_CountPlayers (void)
{
	int i;
	int count = 0;
	client_t *cl;

	if (!svs.initialized)
		return 0;

	for (i=0,cl=svs.clients; i < maxclients->intvalue ; i++,cl++)
	{
		if (cl->state < cs_connected) // MH: include all connected players (not only spawned)
			continue;

		count++;
	}

	return count;
}

static void SV_BadCommand_f (void)
{
	Com_Printf ("WARNING: Illegal '%s' from %s, client dropped.\n", LOG_SERVER|LOG_WARNING, Cmd_Argv(0), sv_client->name);
	SV_DropClient (sv_client, false);
	return;
}

void SV_ClientBegin (client_t *cl)
{
	if (!cl->versionString)
	{
		//r1: they didn't respond to version probe
		Com_Printf ("WARNING: Didn't receive 'version' string from %s[%s], hacked/broken client? Client dropped.\n", LOG_SERVER|LOG_WARNING, cl->name, NET_AdrToString (&cl->netchan.remote_address));
		SV_DropClient (cl, false);
		return;
	}
	else if (cl->handshake_nonce[0] && !cl->nodata && !NET_IsLocalHost (&cl->netchan.remote_address))
	{
		Com_Printf ("WARNING: Didn't receive handshake proof from %s[%s], client dropped.\n", LOG_SERVER|LOG_WARNING, cl->name, NET_AdrToString (&cl->netchan.remote_address));
		SV_DropClient (cl, false);
		return;
	}
	else if (cl->download)
	{
#if KINGPIN
		// MH: free download stuff
		SV_CloseDownload(cl);
#else
		//r1: they're still downloading? shouldn't be...
		Com_Printf ("WARNING: Begin from %s[%s] while still downloading.\n", LOG_SERVER|LOG_WARNING, cl->name, NET_AdrToString (&cl->netchan.remote_address));
		SV_DropClient (cl, false);
		return;
#endif
	}

	if (cl->spawncount != svs.spawncount )
	{
		Com_Printf ("SV_ClientBegin from %s for a different level\n", LOG_SERVER|LOG_NOTICE, cl->name);
		cl->state = cs_connected;

		//ick
		sv_client = cl;
		SV_New_f ();
		return;
	}

	//start everyone out at 10 fps if they didn't specify otherwise
	if (!cl->settings[CLSET_FPS])
		cl->settings[CLSET_FPS] = 10;
#if KINGPIN
	// MH: inform the game
	if (svs.game_features & GMF_VARIABLE_FPS)
		cl->edict->client->framerate = cl->settings[CLSET_FPS];
#endif

	// MH: set framenum divisor
	cl->framediv = sv_fps->intvalue / cl->settings[CLSET_FPS];
	if (cl->framediv < 1)
		cl->framediv = 1;

	cl->downloadsize = 0;

	cl->state = cs_spawned;
	cl->tracked_state = cs_spawned;
	cl->tracked_spawncount = svs.spawncount;
	cl->state_time = curtime;
	SV_NotifyClientVerified (cl);
	SV_InvalidateStatusCache ();
	SV_AutoRecordCheckHumans ();

	// MH: reset client-private entity information
	if (cl->entity_state && cl->entity_state_count > 0)
		memset (cl->entity_state, 0, sizeof(*cl->entity_state) * (size_t)cl->entity_state_count);
	cl->num_dirty_ents = 0;

	// MH: write serverdata to client demo
	if (cl->demofile)
		SV_WriteClientDemoServerData(cl);

#if !KINGPIN
	//r1: check dll versions for struct mismatch
	if (cl->edict->client == NULL)
		Com_Error (ERR_HARD, "Tried to run API V4 game on a V3 server!!");

	if (sv_deny_q2ace->intvalue)
	{
		SV_ClientPrintf (cl, PRINT_CHAT, "console: p_auth q2acedetect\r                                         \rWelcome to %s! [%d/%d players, %d minutes into game]\n", hostname->string, SV_CountPlayers(), maxclients->intvalue, (int)((float)sv.time / 1000 / 60));
		//SV_ClientPrintf (sv_client, PRINT_CHAT, "p_auth                                                                                                                                                                                                                                                                                                                                \r                 \r");
	}
#endif

#if KINGPIN
	// MH: send image configstrings now (downloadables were sent in their place earlier)
	{
		int i;
		int cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
		int max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
		for (i=0; i<max_images; i++)
		{
			if (sv.configstrings[cs_images + i][0] || (!i && sv.dlconfigstrings[i][0]))
			{
				MSG_BeginWriting (svc_configstring);
				MSG_WriteShort (cs_images + i);
				MSG_WriteString (sv.configstrings[cs_images + i]);
				SV_AddMessage (cl, true);
			}
		}
	}

	if (!cl->patched && !cl->has_xdownload)
	{
		if (cl->cl_maxfps && cl->cl_maxfps != -1)
		{
			// MH: reset cl_maxfps and gl_swapinterval back to original values
			MSG_BeginWriting (svc_stufftext);
			if (cl->cl_maxfps < 0)
				MSG_WriteString (va("set cl_maxfps %d\nset gl_swapinterval 1\nset kpded2_fps \"\"\n", -cl->cl_maxfps));
			else
				MSG_WriteString (va("set cl_maxfps %d\nset kpded2_fps \"\"\n", cl->cl_maxfps));
			SV_AddMessage (cl, true);
			cl->cl_maxfps = 0;
		}
		else if (!cl->fps)
		{
			// MH: check if cl_maxfps and gl_swapinterval needs resetting
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString ("cmd \177c \177d2 $kpded2_fps\n");
			SV_AddMessage (cl, true);
		}
	}
#endif

	if (svBeginStuffString[0])
	{
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (svBeginStuffString);
		SV_AddMessage (cl, true);
	}

	if (!cl->has_modstack && sv_modstack_notice && sv_modstack_notice->intvalue && FS_GetModStackString()[0])
	{
		SV_ClientPrintf (cl, PRINT_CHAT,
			"Note: Server runs Joyeuse mod stack (%s). MH Patch clients play normally; use side-by-side Joyeuse for client ragdolls & per-mod folders.\n",
			FS_GetModStackString());
	}

	if (!cl->has_kpxopts && !cl->kpx_advertised && sv_kpx_advertise && sv_kpx_advertise->intvalue)
	{
		SV_ClientPrintf (cl, PRINT_CHAT,
			"Tip: Download KPX (%s) for enhanced visuals, voting UI, and extended map support.\n",
			KPX_UPDATE_SITE_URL);
		cl->kpx_advertised = true;
	}

	// call the game begin function
	ge->ClientBegin (cl->edict);

	SV_SendKPXOptionsToClient (cl);
	SV_ItemTimers_SyncClient (cl);
	SV_Vote_ClientBegin (cl);

	//r1: this is in bad place
	//Cbuf_InsertFromDefer ();
}

#if KINGPIN
// MH: load downloaded PAK file(s)
static void ClientLoadNewPAK()
{
	Com_DPrintf ("Reconnecting %s to load new PAK file\n", sv_client->name);

	// the client needs to change "game" to load new PAK file(s)
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString ("echo \"Reconnecting to load the new PAK file...\"\ndisconnect\ngame -\nreconnect\n");
	SV_AddMessage (sv_client, true);
	sv_client->edict->client->ping = -2; // indicate to the game that the player is reconnecting to load the PAK
	SV_DropClient (sv_client, true);
}
#endif

/*
==================
SV_Begin_f
==================
*/
static void SV_Begin_f (void)
{
	Com_DPrintf ("Begin() from %s\n", sv_client->name);

	//r1: could be abused to respawn or cause spam/other mod-specific problems
	if (sv_client->state != cs_spawning)
	{
		Com_Printf ("EXPLOIT: Illegal 'begin' from %s[%s] (already spawned), client dropped.\n", LOG_SERVER|LOG_WARNING, sv_client->name, NET_AdrToString (&sv_client->netchan.remote_address));
		SV_DropClient (sv_client, false);
		return;
	}

#if KINGPIN
	// MH: load downloaded PAK file(s)
	if (sv_client->downloadpak)
	{
		ClientLoadNewPAK();
		return;
	}
#endif

	// handle the case of a level changing while a client was connecting
	if ( atoi(Cmd_Argv(1)) != svs.spawncount )
	{
		Com_Printf ("SV_Begin_f from %s for a different level\n", LOG_SERVER|LOG_NOTICE, sv_client->name);
		sv_client->state = cs_connected;
		SV_New_f ();
		return;
	}

	sv_client->spawncount = atoi(Cmd_Argv(1));

	SV_ClientBegin (sv_client);
}

//=============================================================================

/*void SV_Protocol_Test_f (void)
{
	SV_BroadcastPrintf (PRINT_HIGH, "%s is protocol %d\n", sv_client->name, sv_client->netchan.protocol);
}*/

/*
==================
SV_NextDownload_f
==================
*/
#if !KINGPIN
static void SV_NextDownload_f (void)
{
	uint32		r;
	int			percent;
	int			size;
	int			remaining;
	byte		buff[MAX_USABLEMSG]; // MH: read buffer

//	sizebuf_t	*queue;

	if (!sv_client->download)
		return;

	remaining = sv_client->downloadsize - sv_client->downloadcount;
	
#ifndef NO_ZLIB
	if (sv_client->downloadCompressed)
	{
		byte		zOut[0xFFFF];
		z_stream	z = {0};
		int			i, j;
		uint32		realBytes;
		int			result;

		z.next_out = zOut;
		z.avail_out = sizeof(zOut);

		realBytes = 0;

		if (deflateInit2 (&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK)
		{
			SV_ClientPrintf (sv_client, PRINT_HIGH, "deflateInit2() failed.\n");
			SV_DropClient (sv_client, true);
			return;
		}

		j = 0;

		//r = sv_client->downloadsize - sv_client->downloadcount;

		if (remaining > sv_client->netchan.message.buffsize - 300)
			r = sv_client->netchan.message.buffsize - 300;
		else
			r = remaining;

		//if (r + sv_client->datagram.cursize >= MAX_USABLEMSG)
		//	r = MAX_USABLEMSG - sv_client->datagram.cursize - 400;

		//if (sv_client->downloadcount >= 871224)
		//	Sys_DebugBreak ();

		while ( z.total_out < r )
		{
			i = 300;

			if (sv_client->downloadcount + j + i > sv_client->downloadsize)
				i = sv_client->downloadsize - (sv_client->downloadcount + j);

			//in case of really good compression...
			if (realBytes + i > 0xFFFF)
				break;

			// MH: read from file
			FS_Read(buff, i, sv_client->download);

			z.avail_in = i;
			z.next_in = buff;

			realBytes += i;

			j += i;

			result = deflate(&z, Z_SYNC_FLUSH);
			if (result != Z_OK)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() Z_SYNC_FLUSH failed.\n");
				SV_DropClient (sv_client, true);
				return;
			}

			if (z.avail_out == 0)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() ran out of buffer space.\n");
				SV_DropClient (sv_client, true);
				return;
			}

			if (sv_client->downloadcount + j == sv_client->downloadsize)
				break;
		}

		result = deflate(&z, Z_FINISH);
		if (result != Z_STREAM_END)
		{
			SV_ClientPrintf (sv_client, PRINT_HIGH, "deflate() Z_FINISH failed.\n");
			SV_DropClient (sv_client, true);
			return;
		}

		result = deflateEnd(&z);
		if (result != Z_OK)
		{
			SV_ClientPrintf (sv_client, PRINT_HIGH, "deflateEnd() failed.\n");
			SV_DropClient (sv_client, true);
			return;
		}

		if (z.total_out >= realBytes || z.total_out >= (sv_client->netchan.message.buffsize - 6) || realBytes < sv_client->netchan.message.buffsize - 100)
		{
			fseek(sv_client->download, sv_client->downloadstart + sv_client->downloadcount, SEEK_SET); // MH: seek back to download position
			goto olddownload;
		}

		//r1: use message queue so other reliable messages put in the stream perhaps by game won't cause overflow
		//queue = MSGQueueAlloc (sv_client, 6 + z.total_out, svc_zdownload);

		MSG_BeginWriting (svc_zdownload);
		MSG_WriteShort (z.total_out);

		size = sv_client->downloadsize;

		if (!size)
			size = 1;

		sv_client->downloadcount += realBytes;
		percent = sv_client->downloadcount*100/size;
		
		MSG_WriteByte (percent);

		MSG_WriteShort (realBytes);
		MSG_Write (zOut, z.total_out);
		SV_AddMessage (sv_client, true);
#ifndef NPROFILE
		svs.proto35CompressionBytes += realBytes - z.total_out;
#endif
	}
	else
#endif
	{
#ifndef NO_ZLIB
olddownload:
#endif
		//r1: use message queue so other reliable messages put in the stream perhaps by game won't cause overflow
		//queue = MSGQueueAlloc (sv_client, 4 + r, svc_zdownload);

		if (remaining > sv_client->netchan.message.buffsize - 100)
			r = sv_client->netchan.message.buffsize - 100;
		else
			r = remaining;

		// MH: just in case
		if (r > sizeof(buff))
			r = sizeof(buff);

		// MH: read from file
		FS_Read(buff, r, sv_client->download);

		MSG_BeginWriting (svc_download);
		MSG_WriteShort (r);

		sv_client->downloadcount += r;
		size = sv_client->downloadsize;

		if (!size)
			size = 1;

		percent = sv_client->downloadcount*100/size;
		MSG_WriteByte (percent);

		MSG_Write (buff, r); // MH: changed to use read buffer
		SV_AddMessage (sv_client, true);
	}

	sv_client->download_last_progress = curtime;

	if (sv_client->downloadcount != sv_client->downloadsize)
		return;

	// MH: free download stuff
	SV_CloseDownload(sv_client);
}
#endif

#if KINGPIN
// MH: send a download message to a client
void PushDownload (client_t *cl, qboolean start)
{
	int		r;

	if (start && cl->downloadcache)
	{
		if (cl->downloadcache->compbuf)
		{
			// starting a compressed download
			cl->downloadsize = cl->downloadcache->compsize;
			cl->downloadpos = cl->downloadcount = 0;
		}
		else
		{
			// starting a cached download
			ReleaseCachedDownload(cl->downloadcache);
			cl->downloadcache = NULL;
			if (sv_active_dlcache_clients > 0)
				sv_active_dlcache_clients--;
			fseek(cl->download, cl->downloadstart + cl->downloadoffset, SEEK_SET);
		}
	}

	r = cl->downloadsize - cl->downloadpos;
	if (r < 0)
		return;

	if (cl->has_xdownload)
	{
		// svc_xdownload message for patched client
		if (r > 1366)
			r = 1366;

		MSG_BeginWriting (svc_xdownload);
		MSG_WriteShort (r);
		MSG_WriteLong (cl->downloadid);
		if (start)
		{
			MSG_WriteLong (-cl->downloadoffset >> 10);
			MSG_WriteLong (cl->downloadsize);
			MSG_WriteLong (cl->downloadcache ? cl->downloadcache->size : 0);
		}
		else if (cl->downloadcache)
			MSG_WriteLong (cl->downloadpos / 1366);
		else
			MSG_WriteLong ((cl->downloadpos - cl->downloadoffset) / 1366);
		if (cl->downloadcache)
			MSG_Write (cl->downloadcache->compbuf + cl->downloadpos, r);
		else 
			FS_Read(SZ_GetSpace(MSG_GetRawMsg(), r), r, cl->download);
	}
	else
	{
		// svc_pushdownload message
		if (r > 1024)
			r = 1024;

		MSG_BeginWriting (svc_pushdownload);
		MSG_WriteShort (r);
		MSG_WriteLong (cl->downloadsize);
		MSG_WriteLong (cl->downloadid);
		MSG_WriteLong (cl->downloadpos >> 10);
		FS_Read(SZ_GetSpace(MSG_GetRawMsg(), r), r, cl->download);
	}

	cl->downloadpos += r;
	if (cl->downloadcount < cl->downloadpos)
		cl->downloadcount = cl->downloadpos;
	cl->download_last_progress = curtime;

	// first block is sent in a reliable message
	if (!start)
	{
		int msglen = MSG_GetLength();
		int packetdup = cl->netchan.packetdup;
		// send reliable separately first if needed to avoid overflow
		int send_reliable =
			(
				(	cl->netchan.incoming_acknowledged > cl->netchan.last_reliable_sequence &&
					cl->netchan.incoming_reliable_acknowledged != cl->netchan.reliable_sequence &&
					cl->netchan.reliable_length + msglen > MAX_MSGLEN - 8
				)
				||
				(
					!cl->netchan.reliable_length && cl->netchan.message.cursize + msglen > MAX_MSGLEN - 8
				)
			);
		if (send_reliable)
			Netchan_Transmit (&cl->netchan, 0, NULL);
		cl->netchan.packetdup = 0; // disable duplicate packets (client will re-request lost blocks)
		Netchan_Transmit (&cl->netchan, msglen, MSG_GetData());
		cl->netchan.packetdup = packetdup;
		MSG_FreeData();
	}
	else
		SV_AddMessage (cl, true);
}

static qboolean SV_ClientIsFastDL (const client_t *cl)
{
	return (cl && cl->has_xdownload && (cl->has_kpxopts || cl->has_modstack || cl->has_vote_proto || cl->protocol == PROTOCOL_KPX)) ? true : false;
}

// MH: handle a download chunk request
void SV_NextPushDownload_f (void)
{
	int offset;
	int n;
	int max_burst;

	if (!sv_client->download || (sv_client->downloadcache && sv_client->downloadsize != sv_client->downloadcache->compsize))
		return;

	// KPX: smooth millisecond token refill when bandwidth or maxrate is enforced
	if (sv_bandwidth->intvalue > 0 || sv_download_maxrate->intvalue > 0)
	{
		int dt = curtime - sv_client->downloadtoken_time;
		int rate = sv_client->downloadrate > 0 ? sv_client->downloadrate : SV_GetDownloadRateForClient (sv_client);
		float cap = rate * 0.25f;

		if (cap < 32.0f)
			cap = 32.0f;
		if (dt > 0)
		{
			sv_client->downloadtokens += (float)rate * (dt / 1000.0f);
			if (sv_client->downloadtokens > cap)
				sv_client->downloadtokens = cap;
			sv_client->downloadtoken_time = curtime;
		}
		else if (dt < 0)
		{
			sv_client->downloadtoken_time = curtime;
		}
	}

	max_burst = SV_ClientIsFastDL (sv_client) ? SV_MAX_XDL_BURST : 16;

	// Cap chunks per packet to prevent single-packet UDP amplification while supporting KPX FastDL burst.
	for (n = 1; n <= max_burst; n++)
	{
		if (!Cmd_Argv(n)[0])
			break;

		// check that the client has tokens available if bandwidth or maxrate is limited
		if (sv_bandwidth->intvalue > 0 || sv_download_maxrate->intvalue > 0)
		{
			if (sv_client->downloadtokens < 1)
				return;
			sv_client->downloadtokens -= (sv_client->has_xdownload ? 1.333f : 1);
		}

		if (sv_client->has_xdownload)
		{
			offset = atoi(Cmd_Argv(n)) * 1366;
			if (!sv_client->downloadcache)
				offset += sv_client->downloadoffset;
		}
		else
			offset = atoi(Cmd_Argv(n)) << 10;
		if (offset < 0 || offset >= sv_client->downloadsize)
			return;

		if (sv_client->downloadpos != offset)
		{
			// seek to requested position
			sv_client->downloadpos = offset;
			if (!sv_client->downloadcache)
				fseek(sv_client->download, sv_client->downloadstart + sv_client->downloadpos, SEEK_SET);
		}

		PushDownload(sv_client, false);

		// patched clients can request multiple chunks at a time
		if (!sv_client->has_xdownload || !sv_client->download)
			break;
	}
}

// MH + KPX: calculate per-client download speed limit (reserves bandwidth for active in-game players first)
int SV_GetDownloadRateForClient (const client_t *cl)
{
	sv_dlrate_in_t	in;
	int				j;
	int				player_reserve = (sv_fps && sv_fps->intvalue > 10) ? 25000 : 14000;

	memset (&in, 0, sizeof(in));
	in.patched_or_xdl = (cl && (cl->patched || cl->has_xdownload)) ? true : false;
	in.kpx_fastdl = SV_ClientIsFastDL (cl);
	in.sv_bandwidth = sv_bandwidth ? sv_bandwidth->intvalue : 0;
	in.sv_download_maxrate = sv_download_maxrate ? sv_download_maxrate->intvalue : 0;
	in.sv_download_global_maxrate = sv_download_global_maxrate ? sv_download_global_maxrate->intvalue : 0;

	if (in.sv_bandwidth > 0 || in.sv_download_global_maxrate > 0)
	{
		for (j = 0; j < maxclients->intvalue; j++)
		{
			if (svs.clients[j].state <= cs_zombie)
				continue;
			if (svs.clients[j].download)
			{
				in.total_downloaders++;
				if (svs.clients[j].patched || svs.clients[j].has_xdownload)
					in.patched_downloaders++;
			}
			else
			{
				int r = svs.clients[j].rate > player_reserve ? player_reserve : svs.clients[j].rate;
				in.reserved_player_kbps += r / 1000;
			}
		}
	}
	return SV_ComputeDownloadRate (&in);
}

int GetDownloadRate (void)
{
	return SV_GetDownloadRateForClient (sv_client);
}

// MH: check if a file is in the downloadables list
static qboolean IsDownloadable(const char *file)
{
	int i;
	int max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;

	for (i=0; i<max_images; i++)
	{
		if (!sv.dlconfigstrings[i][0])
			break;
		if (!Q_stricmp(file, sv.dlconfigstrings[i]))
			return true;
	}
	return false;
}
#endif

#define	DL_UDP	0x00000001
#define	DL_TCP	0x00000002

/*
==================
SV_BeginDownload_f
==================
*/
static void SV_BeginDownload_f(void)
{
	char		*name, *p;
	int			offset = 0;
	size_t		length;
	qboolean	valid;
#if KINGPIN
	char		*pe;
	qboolean	ispak = false;
	qboolean	ismodpath = false;
	char		moddir[64];
	const char	*relpath = NULL;
#endif

	// MH: free previous download
	if (sv_client->download)
		SV_CloseDownload(sv_client);

	// MH: don't waste time on files from a previous map
	if (sv_client->spawncount != svs.spawncount)
	{
		Com_Printf ("SV_BeginDownload_f from %s for a different level\n", LOG_SERVER|LOG_DOWNLOAD|LOG_NOTICE, sv_client->name);
		sv_client->state = cs_connected;
		SV_New_f ();
		return;
	}

#if KINGPIN
	// MH: should never happen, but just in case (exploit?)
	if (sv_client->state != cs_spawning)
	{
		Com_Printf ("Refusing unexpected download from %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_NOTICE, sv_client->name);
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	// MH: old/slow download method shouldn't be used
	if (!strcmp(Cmd_Argv(0), "download"))
	{
		Com_Printf ("Refusing old download method from %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_NOTICE, sv_client->name);
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	// MH: can't reliably use Cmd_Argv because there may be spaces in the filename and no quotes
	name = Cmd_Args();
	pe = NULL;
	for (p = name + strlen(name); p != name;)
	{
		p--;
		if (*p == ' ')
			pe = p;
		else if (*p < '0' || *p > '9')
			break;
	}
	if (!pe)
	{
		Com_Printf("Dropping %s for invalid download request.\n", LOG_SERVER | LOG_DOWNLOAD, sv_client->name);
		SV_ClientPrintf(sv_client, PRINT_HIGH, "Invalid download request\n");
		SV_DropClient(sv_client, true);
		return;
	}
	*pe = 0;
	sv_client->downloadid = atoi(pe + 1);
	if ((p = strchr(pe + 1, ' ')))
	{
		long raw_off = strtol(p + 1, NULL, 10);
		if (raw_off < 0 || raw_off > (LONG_MAX >> 10) || raw_off > (INT_MAX >> 10))
			offset = -1;
		else
			offset = (int)(raw_off << 10); // downloaded offset
	}
#else
	name = Cmd_Argv(1);

	if (Cmd_Argc() > 2)
		offset = atoi(Cmd_Argv(2)); // downloaded offset
#endif

	//name is always filtered for security reasons
	StripHighBits (name, 1);

#if !KINGPIN
	//ugly hack to allow server to see clients who are using http dl.
	if (!strcmp (name, "http"))
	{
		if (sv_client->download)
			SV_DropClient (sv_client, false);
		else
			sv_client->downloadsize = 1;
		return;
	}
#endif

	// hacked by zoid to allow more conrol over download
	// first off, no .. or global allow check

	if (sv_download_drop_file->string[0] && !Q_stricmp (name, sv_download_drop_file->string))
	{
		if (sv_download_drop_message->modified)
		{
			ExpandNewLines (sv_download_drop_message->string);
			
			if (strlen (sv_download_drop_message->string) >= MAX_USABLEMSG - 16)
			{
				Com_Printf ("WARNING: sv_download_drop_message string is too long!\n", LOG_SERVER|LOG_WARNING);
				Cvar_Set ("sv_download_drop_message", "");
			}
			sv_download_drop_message->modified = false;
		}
		Com_Printf ("Dropping %s for trying to download %s.\n", LOG_SERVER|LOG_DOWNLOAD, sv_client->name, name);
		SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", sv_download_drop_message->string);
		SV_DropClient (sv_client, true);
		return;
	}

	if (sv_download_refuselimit->intvalue && SV_CountPlayers() >= sv_download_refuselimit->intvalue)
	{
#if KINGPIN
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Download refused: too many players connected\n");
#else
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Too many players connected, refusing download: ");
#endif
		MSG_BeginWriting (svc_download);
#if KINGPIN
		// MH: tell patched client to not show standard download fail message
		if (sv_client->patched || sv_client->has_xdownload)
			MSG_WriteShort (-2);
		else
#endif
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	// Cap simultaneous unverified downloads to 2/IP (verified NAT downloaders are unlimited).
	if (!sv_client->verified && !sv_client->versionString &&
		!NET_IsLocalHost (&sv_client->netchan.remote_address) &&
		!SV_Sec_IsWhiteholed (&sv_client->netchan.remote_address))
	{
		int unverified_dls = 0;
		int di;
		for (di = 0; di < maxclients->intvalue; di++)
		{
			client_t *other = &svs.clients[di];
			if (other == sv_client || other->state <= cs_zombie || !other->download)
				continue;
			if (!other->verified && !other->versionString &&
				NET_CompareBaseAdr (&sv_client->netchan.remote_address, &other->netchan.remote_address))
				unverified_dls++;
		}
		if (unverified_dls >= 2)
		{
			Com_DPrintf ("Refusing unverified concurrent download for %s (%d active)\n", sv_client->name, unverified_dls);
			MSG_BeginWriting (svc_download);
			MSG_WriteShort (-1);
			MSG_WriteByte (0);
			SV_AddMessage (sv_client, true);
			return;
		}
	}

	length = strlen(name);

	// Reject ".." before normalizing "./" so malformed inputs like ".../" cannot slip past.
	// Refuse cleanly without blackholing the IP (NAT-safe).
	if (strstr (name, ".."))
	{
		Com_Printf ("Refusing illegal download path %s to %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_WARNING, name, sv_client->name);
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	//fix some ./ references in maps, eg ./textures/map/file
	p = name;
	while ((p = strstr (p, "./")))
	{
		if (p == name || p[-1] == '/')
		{
			memmove (p, p+2, length - (p - name) - 1);
			length -= 2;
		}
		else
			p += 2;
	}

	//negative offset will crash on read (refuse cleanly without blackholing IP)
	if (offset < 0)
	{
		Com_Printf ("Refusing illegal download offset %d to %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_WARNING, offset, sv_client->name);
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}
	else if ((name[0] != '@' && (!SV_IsSafeRelPath (name, true) || !isvalidchar (name[0])))
		|| strchr (name, '\\')
		|| !isvalidchar (name[length-1])
		)
	{
		Com_Printf ("Refusing bad download path %s to %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_WARNING, name, sv_client->name);
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	// MH: filename must be lowercase for path checks
	Q_strlwr (name);

	if (SV_IsBlockedDownloadExt (name))
	{
		Com_Printf ("Refusing blocked file extension download %s to %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_WARNING, name, sv_client->name);
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	if (name[0] == '@')
	{
		if (!sv_client->has_modstack ||
			!SV_ParseModStackPath (name, moddir, sizeof(moddir), &relpath) ||
			!SV_IsSafeRelPath (relpath, true) ||
			!isvalidchar (relpath[0]) || !isvalidchar (relpath[strlen(relpath) - 1]))
		{
			Com_Printf ("Refusing invalid modstack download path %s to %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_WARNING, name, sv_client->name);
			MSG_BeginWriting (svc_download);
			MSG_WriteShort (-1);
			MSG_WriteByte (0);
			SV_AddMessage (sv_client, true);
			return;
		}
		ismodpath = true;
	}
	else
	{
		relpath = name;
	}

	valid = true;

	if	(!allow_download->intvalue)
	{
		valid = false;
	}
	else if (strncmp(relpath, "players/", 8) == 0) 
	{
		if (!(allow_download_players->intvalue & DL_UDP))
			valid = false;
	}
	else if (strncmp(relpath, "models/", 7) == 0)
	{
		if (!(allow_download_models->intvalue & DL_UDP))
			valid = false;
	}
	else if (strncmp(relpath, "sound/", 6) == 0 || strncmp(relpath, "music/", 6) == 0)
	{
		if (!(allow_download_sounds->intvalue & DL_UDP))
			valid = false;
	}
	else if (strncmp(relpath, "maps/", 5) == 0)
	{
		if (!(allow_download_maps->intvalue & DL_UDP))
			valid = false;
	}
	else if (strncmp(relpath, "pics/", 5) == 0)
	{
		if (!(allow_download_pics->intvalue & DL_UDP))
			valid = false;
	}
	else if ((strncmp(relpath, "env/", 4) == 0 || strncmp(relpath, "textures/", 9) == 0))
	{
		if (!(allow_download_maps->intvalue & DL_UDP))
			valid = false;
	}
	else if (ismodpath && !Q_stricmp(relpath, "ragdoll.rgt"))
	{
		/* allowed when allow_download != 0 */
	}
	// MH: check downloadable files list
	else if (!IsDownloadable(name))
	{
		valid = false;
	}

	if (valid)
	{
		size_t rlen = strlen(relpath);
		if (rlen == 8 && !strncmp(relpath, "pak", 3) && relpath[3] >= '0' && relpath[3] <= '9' && !strcmp(relpath + 4, ".pak"))
			ispak = true;
	}

#if KINGPIN
	// MH: if just downloaded a PAK file then tell client to load it
	if (!ispak && sv_client->downloadpak)
	{
		ClientLoadNewPAK();
		return;
	}
#endif

	if (!valid)
	{
		Com_DPrintf ("Refusing to download %s to %s\n", name, sv_client->name);
		if (strncmp(name, "maps/", 5) == 0 && !(allow_download_maps->intvalue & DL_UDP))
		{
			if (sv_mapdownload_denied_message->modified)
			{
				ExpandNewLines (sv_mapdownload_denied_message->string);
				
				if (strlen (sv_mapdownload_denied_message->string) >= MAX_USABLEMSG - 16)
				{
					Com_Printf ("WARNING: sv_mapdownload_denied_message string is too long!\n", LOG_SERVER|LOG_WARNING);
					Cvar_Set ("sv_mapdownload_denied_message", "");
				}
				sv_mapdownload_denied_message->modified = false;
			}

			if (sv_mapdownload_denied_message->string[0])
				SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", sv_mapdownload_denied_message->string);
		}
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	if (ismodpath)
		sv_client->downloadsize = FS_OpenFileInModDir (moddir, relpath, NULL, HANDLE_NONE, NULL);
	else
		sv_client->downloadsize = FS_LoadFile (name, NULL);

	if (sv_client->downloadsize == -1)
	{
		Com_Printf ("Couldn't download %s to %s\n", LOG_SERVER|LOG_DOWNLOAD|LOG_NOTICE, name, sv_client->name);
fail:
		MSG_BeginWriting (svc_pushdownload);
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;
	}

	// MH: client may request files (models) before the PAK containing them is downloaded - refuse them
	if (lastpakfile && !ispak)
	{
		const char *pakbase = strrchr(lastpakfile, '/');
		const char *checkname = pakbase ? (pakbase + 1) : lastpakfile;
		qboolean dlable = ismodpath
			? IsDownloadable(va("@%s/%s", moddir, checkname))
			: IsDownloadable(checkname);
		if (dlable)
		{
			Com_DPrintf ("Refusing to download %s to %s\n", name, sv_client->name);
			SV_ClientPrintf (sv_client, PRINT_HIGH, "Download refused: file is in %s\n", checkname);
			MSG_BeginWriting (svc_download);
			if (sv_client->patched || sv_client->has_xdownload)
				MSG_WriteShort (-2);
			else
				MSG_WriteShort (-1);
			MSG_WriteByte (0);
			SV_AddMessage (sv_client, true);
			return;
		}
	}

	if (sv_max_download_size->intvalue && sv_client->downloadsize > sv_max_download_size->intvalue)
	{
#if KINGPIN
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Download refused: file is %d bytes larger than allowed\n", sv_client->downloadsize - sv_max_download_size->intvalue);
#else
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Refusing download, file is %d bytes larger than allowed: ", sv_client->downloadsize - sv_max_download_size->intvalue);
#endif

		MSG_BeginWriting (svc_download);
#if KINGPIN
		// MH: tell patched client to not show standard download fail message
		if (sv_client->patched || sv_client->has_xdownload)
			MSG_WriteShort (-2);
		else
#endif
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		Com_Printf ("Refused %s to %s because it exceeds sv_max_download_size\n", LOG_SERVER|LOG_DOWNLOAD|LOG_NOTICE, name, sv_client->name);
		return;
	}

	if (offset > sv_client->downloadsize)
	{
		char	*ext;
		Com_Printf ("Refused %s to %s because offset %d is larger than file size %d\n", LOG_SERVER|LOG_DOWNLOAD|LOG_NOTICE, name, sv_client->name, offset, sv_client->downloadsize);

		ext = strrchr (name, '.');
		if (ext)
		{
#if KINGPIN
			strncpy (ext+1, "tm2", length - ((ext+1) - name));
#else
			strncpy (ext+1, "tmp", length - ((ext+1) - name));
#endif
		}
#if KINGPIN
		{
			const char *clientdir = Cvar_VariableString ("clientdir");
			SV_ClientPrintf (sv_client, PRINT_HIGH, "Download refused: file size differs. Please delete %s\n", va("%s/%s", !clientdir[0] || !strncmp(name, "players/", 8) ? BASEDIRNAME : clientdir, name));
		}
#else
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Refusing download, file size differs. Please delete %s: ", name);
#endif

		MSG_BeginWriting (svc_download);
#if KINGPIN
		// MH: tell patched client to not show standard download fail message and delete the existing file
		if (sv_client->patched || sv_client->has_xdownload)
			MSG_WriteShort (-3);
		else
#endif
		MSG_WriteShort (-1);
		MSG_WriteByte (0);
		SV_AddMessage (sv_client, true);
		return;		
	}
	else if (offset == sv_client->downloadsize)
	{
		//they have the full file but don't realise it
		MSG_BeginWriting (svc_download);
		MSG_WriteShort (0);
		MSG_WriteByte (100);
		SV_AddMessage (sv_client, true);
		return;
	}

	//download should be ok by here
	if (offset == 0
		&& (sv_client->has_kpxopts || sv_client->kpx_capable)
		&& sv_downloadurl && sv_downloadurl->string[0])
	{
		char httpdl_cmd[768];
		qboolean allow_priv = (sv_downloadurl_allow_private && sv_downloadurl_allow_private->intvalue != 0) ? true : false;
		if (SV_HttpDL_FormatFileDirective (sv_downloadurl->string, ismodpath ? name : relpath, NULL,
			(uint64)sv_client->downloadsize, allow_priv, httpdl_cmd, sizeof(httpdl_cmd)))
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (httpdl_cmd);
			SV_AddMessage (sv_client, true);
		}
	}

	{ // MH: streaming the file from disk/cache instead of preloading it all to memory
		qboolean closeHandle;
		int openret = ismodpath
			? FS_OpenFileInModDir(moddir, relpath, &sv_client->download, HANDLE_DUPE, &closeHandle)
			: FS_FOpenFile(name, &sv_client->download, HANDLE_DUPE, &closeHandle);
		if (openret == -1)
		{
			Com_Printf("Couldn't open %s\n", LOG_SERVER | LOG_DOWNLOAD | LOG_NOTICE, name);
			goto fail;
		}
		sv_client->downloadstart = ftell(sv_client->download);
		if (offset)
			fseek(sv_client->download, sv_client->downloadstart + offset, SEEK_SET);
	}

#if KINGPIN
	sv_client->downloadoffset = sv_client->downloadpos =
#endif
	sv_client->downloadcount = offset;
	sv_client->download_last_progress = curtime;

	if (strncmp(name, "maps/", 5) == 0)
	{
		if (sv_mapdownload_ok_message->modified)
		{
			ExpandNewLines (sv_mapdownload_ok_message->string);

			//make sure it fits
			if (strlen (sv_mapdownload_ok_message->string) >= MAX_USABLEMSG-16)
			{
				Com_Printf ("WARNING: sv_mapdownload_ok_message string is too long!\n", LOG_SERVER|LOG_WARNING);
				Cvar_Set ("sv_mapdownload_ok_message", "");
			}
			sv_mapdownload_ok_message->modified = false;
		}
		if (sv_mapdownload_ok_message->string[0])
			SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", sv_mapdownload_ok_message->string);
	}

#if KINGPIN
	// MH: show PAK download message if there is one
	if (ispak && !sv_client->downloadpak)
	{
		if (sv_pakdownload_message->modified)
		{
			ExpandNewLines (sv_pakdownload_message->string);
			if (strlen (sv_pakdownload_message->string) >= MAX_USABLEMSG-16)
			{
				Com_Printf ("WARNING: sv_pakdownload_message string is too long!\n", LOG_SERVER|LOG_WARNING);
				Cvar_Set ("sv_pakdownload_message", "");
			}
			sv_pakdownload_message->modified = false;
		}
		if (sv_pakdownload_message->string[0])
			SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", sv_pakdownload_message->string);
	}
#endif

#if !KINGPIN
	//r1: r1q2 zlib udp downloads?
#ifndef NO_ZLIB
	if (!Q_stricmp (Cmd_Argv(3), "udp-zlib"))
		sv_client->downloadCompressed = true;
	else
#endif
		sv_client->downloadCompressed = false;
#endif

	sv_client->downloadFileName = CopyString (name, TAGMALLOC_CLIENT_DOWNLOAD);

#if KINGPIN
	Com_Printf (offset ? "Downloading %s to %s (offset %d)\n" : "Downloading %s to %s\n", LOG_SERVER|LOG_DOWNLOAD, name, sv_client->name, offset);
#else
	Com_Printf ("UDP downloading %s to %s%s\n", LOG_SERVER|LOG_DOWNLOAD, name, sv_client->name, sv_client->downloadCompressed ? " with zlib" : "");
#endif

#if KINGPIN
	sv_client->downloadpak = ispak;

	{
		// MH + KPX (#186 token-bucket carryover fix): preserve elapsed-time token balance across
		// sequential <1 MB files so kpx_fastdl strictly honors sv_download_maxrate / sv_download_global_maxrate!
		int dlrate = SV_GetDownloadRateForClient (sv_client);
		float cap = dlrate * 0.25f;
		if (cap < 32.0f)
			cap = 32.0f;
		if (sv_client->downloadtoken_time == 0)
		{
			sv_client->downloadtokens = (cap > 256.0f) ? 256.0f : cap;
			sv_client->downloadtoken_time = curtime ? curtime : 1;
		}
		else
		{
			int dt = curtime - sv_client->downloadtoken_time;
			if (dt > 0)
			{
				sv_client->downloadtokens += (float)dlrate * (dt / 1000.0f);
				sv_client->downloadtoken_time = curtime ? curtime : 1;
			}
			else if (dt < 0)
			{
				sv_client->downloadtoken_time = curtime ? curtime : 1;
			}
			if (sv_client->downloadtokens > cap)
				sv_client->downloadtokens = cap;
		}
		// MH: update patched client's download speed limit
		if ((sv_client->patched || sv_client->has_xdownload) && sv_client->downloadrate != dlrate)
		{
			sv_client->downloadrate = dlrate;
			MSG_BeginWriting (svc_stufftext);
			// MH: 2nd arg (1) informs that the final block doesn't need to be delayed until after all others are received (because the download is kept open)
			MSG_WriteString (va("\177p dlr %d 1\n", dlrate));
			SV_AddMessage (sv_client, true);
		}
	}

	// MH: set non-patched client's download speed limit
	if (!sv_client->patched && !sv_client->has_xdownload && !sv_client->cl_maxfps)
	{
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString ("cmd \177c \177d1 $kpded2_fps $cl_maxfps / $gl_swapinterval\n");
		SV_AddMessage (sv_client, true);
	}

	// MH + KPX: compress compressible full files >= 16 KB (skipping already-compressed formats; async pool + LRU cap)
	if (offset == 0 && sv_compress_downloads->intvalue > 0 && sv_client->has_xdownload && SV_DownloadShouldCompress (name, sv_client->downloadsize))
	{
		if (sv_compress_downloads->intvalue > Z_BEST_COMPRESSION)
			Cvar_Set("sv_compress_downloads", va("%d", Z_BEST_COMPRESSION));
		sv_client->downloadcache = NewCachedDownload(sv_client, true);
	}
	// MH: if enabled, cache full file in memory for download (map should already be cached)
	if (offset == 0 && !sv_client->downloadcache && sv_download_precache->intvalue && strncmp(name, "maps/", 5))
		sv_client->downloadcache = NewCachedDownload(sv_client, false);
	if (sv_client->downloadcache)
		sv_active_dlcache_clients++;
	// MH: if not compressing/caching, begin sending the file immediately
	if (!sv_client->downloadcache || CheckCachedDownload(sv_client->downloadcache))
		PushDownload(sv_client, true);
#else
	SV_NextDownload_f ();
#endif
}

// MH: free download stuff
void SV_CloseDownload(client_t *cl)
{
	if (!cl->download)
		return;

	fclose (cl->download);
	cl->download = NULL;
	cl->downloadsize = 0;

	Z_Free (cl->downloadFileName);
	cl->downloadFileName = NULL;

#if KINGPIN
	if (cl->downloadcache)
	{
		ReleaseCachedDownload(cl->downloadcache);
		cl->downloadcache = NULL;
		if (sv_active_dlcache_clients > 0)
			sv_active_dlcache_clients--;
	}
#endif
}
//============================================================================


/*
=================
SV_Disconnect_f

The client is going to disconnect, so remove the connection immediately
=================
*/
static void SV_Disconnect_f (void)
{
//	SV_EndRedirect ();
	Com_Printf ("Dropping %s, client issued 'disconnect'.\n", LOG_SERVER|LOG_DROP, sv_client->name);
	SV_DropClient (sv_client, true);
}


/*
==================
SV_ShowServerinfo_f

Dumps the serverinfo info string
==================
*/
static void SV_ShowServerinfo_f (void)
{
	char	*s;
	char	*p;

	int		flip;

	//r1: this is a client issued command !
	//Info_Print (Cvar_Serverinfo());

	s = Cvar_Serverinfo();

#if KINGPIN
	// MH: set "game" to client-side value
	Info_SetValueForKey(s, "game", Cvar_VariableString("clientdir"));
#endif

	//skip beginning \\ char
	s++;

	flip = 0;
	p = s;

	//make it more readable
	while (p[0])
	{
		if (p[0] == '\\')
		{
			if (flip)
				p[0] = '\n';
			else
				p[0] = '=';
			flip ^= 1;
		}
		p++;
	}

	SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", s);
}

static void SV_ClientServerinfo_f (void)
{
#if !KINGPIN
	const char	*strafejump_msg;
	const char	*optimize_msg;
	int			maxLen;
#endif
	int			sfps;
	unsigned long cfps;

	sfps = sv_fps->intvalue > 0 ? sv_fps->intvalue : 10;
	cfps = sv_client->settings[CLSET_FPS] > 0 ? sv_client->settings[CLSET_FPS] : 10;

#if !KINGPIN
	strafejump_msg = sv_strafejump_hack->intvalue == 2 ? "Forced" : sv_strafejump_hack->intvalue ? "Enabled (requires protocol 35 client)" : "Disabled";
	optimize_msg = sv_optimize_deltas->intvalue == 2 ? "Forced" : sv_optimize_deltas->intvalue ? "Enabled" : "Disabled";
#endif

#if !KINGPIN
	maxLen = Cvar_IntValue ("net_maxmsglen");
	if (maxLen == 0)
		maxLen = MAX_USABLEMSG;
#endif

	SV_ClientPrintf (sv_client, PRINT_HIGH, 
		"Server Protocol Settings\n"
		"------------------------\n"
		"Server FPS     : %d (%d ms)\n"
		"Your FPS       : %lu (%lu ms)\n",
		sfps, 1000 / sfps,
		cfps, 1000UL / cfps);
}

static void SV_NoGameData_f (void)
{
	sv_client->nodata ^= 1;
}

static void CvarBanDrop (const char *match, const banmatch_t *ban, const char *result)
{
	if (ban->message[0])
		SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", ban->message);

	if (ban->blockmethod == CVARBAN_BLACKHOLE)
		Blackhole (&sv_client->netchan.remote_address, false, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "cvar: %s = %s", match, result);

	Com_Printf ("Dropped client %s, banned cvar: %s = %s\n", LOG_SERVER|LOG_DROP, sv_client->name, match, result);

	SV_DropClient (sv_client, (ban->blockmethod == CVARBAN_BLACKHOLE) ? false : true);
}

const banmatch_t *VarBanMatch (varban_t *bans, const char *var, const char *result)
{
	banmatch_t			*match;
	char				*matchvalue;
	int					not;

	while (bans->next)
	{
		bans = bans->next;

		if (!Q_stricmp (bans->varname, var))
		{
			match = &bans->match;

			while (match->next)
			{
				match = match->next;

				matchvalue = match->matchvalue;

				not = 1;

				if (matchvalue[0] == '!')
				{
					not = 0;
					matchvalue++;
				}

				if (matchvalue[0] == '*')
				{
					if ((result[0] == 0 ? 0 : 1) == not)
						return match;
					continue;
				}
				else
				{
					// MH: empty string = 0
/*					if (!result[0])
						continue;*/
				}

				if (matchvalue[1])
				{
					float intresult, matchint;
					intresult = (float)atof(result);

					matchint = (float)atof(matchvalue+1);

					switch (matchvalue[0])
					{
						case '>':
							if ((intresult > matchint) == not)
								return match;
							continue;

						case '<':
							if ((intresult < matchint) == not)
								return match;
							continue;
						
						case '=':
							if ((intresult == matchint) == not)
								return match;
							continue;
						
						case '~':
							if ((strstr (result, matchvalue + 1) == NULL ? 0 : 1) == not)
								return match;
							continue;
						
						case '#':
							if (!Q_stricmp (matchvalue+1, result) ==  not)
								return match;
							continue;
						default:
							break;
					}
				}

				if (!Q_stricmp (matchvalue, result) ==  not)
					return match;
			}

			return NULL;
		}
	}

	return NULL;
}

static void SV_CvarResult_f (void)
{
	const banmatch_t	*match;
	const char			*result;

	result = Cmd_Args2(2);

	if (!strcmp (Cmd_Argv(1), "version"))
	{
		if (!sv_client->versionString && dedicated->intvalue)
			Com_Printf ("%s[%s]: protocol %d: \"%s\"\n", LOG_SERVER|LOG_CONNECT, sv_client->name, NET_AdrToString(&sv_client->netchan.remote_address), sv_client->protocol, result);
		if (sv_client->versionString)
			Z_Free (sv_client->versionString);
		sv_client->versionString = CopyString (result, TAGMALLOC_CVARBANS);
	}
	// MH: check that cl_maxfps is within sv_minpps - sv_maxpps range
	else if (!strcmp (Cmd_Argv(1), "\177fps"))
	{
		int minpps;
		if (sv_client->cl_maxfps > 0)
			return;
		sv_client->cl_maxfps = atoi(result);
		// MH: require clients to at least match the server's FPS to avoid very stuttery movement
		minpps = ceil(1000.f / (1000 / (sv_minpps->intvalue > sv_fps->intvalue ? sv_minpps->intvalue : sv_fps->intvalue)));
		if (sv_maxpps->intvalue && sv_client->cl_maxfps > sv_maxpps->intvalue)
		{
			SV_ClientPrintf(sv_client, PRINT_HIGH, "Server restricting cl_maxfps to %d\n", sv_maxpps->intvalue);
			sv_client->cl_maxfps = sv_maxpps->intvalue;
		}
		else if (sv_client->cl_maxfps < minpps)
			sv_client->cl_maxfps = minpps;
		else
			return;
		MSG_BeginWriting(svc_stufftext);
		MSG_WriteString(va("set cl_maxfps %d\n", sv_client->cl_maxfps));
		SV_AddMessage(sv_client, true);
		// MH: restart packet counts
		sv_client->lastfpscheck = 0;
		return;
	}
#if KINGPIN
	// MH: check parental control and "nocurse" cvars
	else if (!strcmp (Cmd_Argv(1), "\177nc"))
	{
		int nocurse, cl_parental_lock, cl_parental_override;
		int p = 2;
		if (Cmd_Argc() == 5)
			nocurse = atoi(Cmd_Argv(p++));
		else
			nocurse = 0;
		cl_parental_lock = atoi(Cmd_Argv(p));
		cl_parental_override = atoi(Cmd_Argv(p+1));
		sv_client->nocurse = nocurse | (cl_parental_lock && !cl_parental_override);
		return;
	}
	// MH: get cl_maxfps and gl_swapinterval values and adjust for download speed limit
	else if (!strcmp (Cmd_Argv(1), "\177d1"))
	{
		if (sv_client->state == cs_spawning)
		{
			const char *d = strchr(result, '/');
			int rate;
			sv_client->cl_maxfps = atoi(result);
			if (!sv_client->cl_maxfps || !d)
			{
				sv_client->cl_maxfps = -1;
				return;
			}
			if (sv_client->cl_maxfps > 0 && atoi(d + 1))
				sv_client->cl_maxfps = -sv_client->cl_maxfps;
			rate = GetDownloadRate();
			if (rate > 200) // no higher than 200KB/s
				rate = 200;
			sv_client->downloadrate = rate;
			MSG_BeginWriting (svc_stufftext);
			if (sv_client->cl_maxfps < 0)
				MSG_WriteString(va("set kpded2_fps %d\nset cl_maxfps %d\nset gl_swapinterval 0\n", sv_client->cl_maxfps, rate));
			else
				MSG_WriteString(va("set kpded2_fps %d\nset cl_maxfps %d\n", sv_client->cl_maxfps, rate));
			SV_AddMessage(sv_client, true);
		}
		return;
	}
	// MH: reset cl_maxfps and gl_swapinterval if needed
	else if (!strcmp (Cmd_Argv(1), "\177d2"))
	{
		int cl_maxfps = atoi(result);
		if (cl_maxfps)
		{
			MSG_BeginWriting(svc_stufftext);
			if (cl_maxfps < 0)
				MSG_WriteString(va("set cl_maxfps %d\nset gl_swapinterval 1\nset kpded2_fps \"\"\n", -cl_maxfps));
			else
				MSG_WriteString(va("set cl_maxfps %d\nset kpded2_fps \"\"\n", cl_maxfps));
			SV_AddMessage(sv_client, true);
		}
		return;
	}
#endif

	match = VarBanMatch (&cvarbans, Cmd_Argv(1), result);

	if (match)
	{
		switch (match->blockmethod)
		{
			case CVARBAN_LOGONLY:
				Com_Printf ("LOG: %s[%s] cvar check: %s = %s\n", LOG_SERVER, sv_client->name, NET_AdrToString (&sv_client->netchan.remote_address), Cmd_Argv(1), result);
				break;
			case CVARBAN_MESSAGE:
				SV_ClientPrintf (sv_client, PRINT_HIGH, "%s\n", match->message);
				break;
			case CVARBAN_EXEC:
				Cbuf_AddText (match->message);
				Cbuf_AddText ("\n");
				break;
			case CVARBAN_STUFF:
				MSG_BeginWriting (svc_stufftext);
				MSG_WriteString (va ("%s\n",match->message));
				SV_AddMessage (sv_client, true);
				break;
			default:
				CvarBanDrop (Cmd_Argv(1), match, result);
		}
	}
	else
	{
		varban_t	*bans;

		if (!strcmp (Cmd_Argv(1), "version"))
			return;

		bans = &cvarbans;

		while (bans->next)
		{
			bans = bans->next;

			if (!strcmp (Cmd_Argv(1), bans->varname))
				return;
		}

		if (sv_badcvarcheck->intvalue == 0)
		{
			Com_Printf ("LOG: %s[%s] sent unrequested cvar check response: %s = %s\n", LOG_SERVER, sv_client->name, NET_AdrToString (&sv_client->netchan.remote_address), Cmd_Argv(1), result);
		}
		else
		{
			//note that certain versions of frkq2 can trigger this since the frkq2_cvar hiding code is bugged
			Com_Printf ("Dropping %s for bad cvar check result ('%s' unrequested).\n", LOG_SERVER|LOG_DROP, sv_client->name, Cmd_Argv(1));
			if (sv_badcvarcheck->intvalue == 2)
				Blackhole (&sv_client->netchan.remote_address, false, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "unrequested cvar check result '%s'", Cmd_Argv(1));
			SV_DropClient (sv_client, false);
		}
	}
}

void SV_Nextserver (void)
{
	const char	*v;

	//ZOID, ss_pic can be nextserver'd in coop mode
	if (sv.state == ss_game || (sv.state == ss_pic && !Cvar_IntValue("coop")))
		return;		// can't nextserver while playing a normal game

	svs.spawncount++;	// make sure another doesn't sneak in
	v = Cvar_VariableString ("nextserver");
	if (!v[0])
		Cbuf_AddText ("killserver\n");
	else
	{
		Cbuf_AddText (v);
		Cbuf_AddText ("\n");
	}
	Cvar_Set ("nextserver","");
}

/*
==================
SV_Nextserver_f

A cinematic has completed or been aborted by a client, so move
to the next server,
==================
*/
static void SV_Nextserver_f (void)
{
	if ( atoi(Cmd_Argv(1)) != svs.spawncount ) {
		Com_DPrintf ("Nextserver() from wrong level, from %s\n", sv_client->name);
		return;		// leftover from last server
	}

	Com_DPrintf ("Nextserver() from %s\n", sv_client->name);

	SV_Nextserver ();
}

static void SV_Lag_f (void)
{
	ptrdiff_t	clientID;
	client_t	*cl;
	const char	*substring;
	int			avg_ping, min_ping, max_ping, count, j;
	int			delay, delay2, delaytime;

	if (Cmd_Argc() == 1)
	{
		cl = sv_client;
	}
	else
	{
		substring = Cmd_Argv (1);

		clientID = -1;

		if (StringIsNumeric (substring))
		{
			clientID = atoi (substring);
			if (clientID >= maxclients->intvalue || clientID < 0)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "Invalid client ID.\n");
				return;
			}
		}
		else
		{
			for (cl = svs.clients; cl < svs.clients + maxclients->intvalue; cl++)
			{
				if (cl->state < cs_spawned)
					continue;

				if (strstr (cl->name, substring))
				{
					clientID = cl - svs.clients;
					break;
				}
			}
		}

		if (clientID == -1)
		{
			SV_ClientPrintf (sv_client, PRINT_HIGH, "Player not found.\n");
			return;
		}

		cl = &svs.clients[clientID];
	}

	if (cl->state < cs_spawned)
	{
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Player is not active.\n");
		return;
	}

	// MH: get min/max/avg ping
	max_ping = min_ping = avg_ping = 0;
	count = 0;
	for (j=0 ; j<LATENCY_COUNTS ; j++)
	{
		if (cl->frame_latency[j] > 0)
		{
			count++;
			avg_ping += cl->frame_latency[j];
			if (!min_ping || min_ping > cl->frame_latency[j])
				min_ping = cl->frame_latency[j];
			if (max_ping < cl->frame_latency[j])
				max_ping = cl->frame_latency[j];
		}
	}
	if (count)
		avg_ping /= count;

	SV_ClientPrintf(sv_client, PRINT_HIGH,
		"Recent lag stats for %s:\n"
		"Ping (min/avg/max)    : %d / %d / %d ms\n"
		"Latency stability     : %.0f%%\n"
		"Server to Client loss : %.2f%%\n"
		"Client to Server loss : %.2f%%\n",
		cl->name,
		min_ping, avg_ping, max_ping,
		100 - cl->quality, // MH:
		((float)cl->netchan.out_dropped / (float)cl->netchan.out_total) * 100,
		((float)cl->netchan.in_dropped / (float)cl->netchan.in_total) * 100);

	// MH: show max client delay
	delaytime = delay = 0;
	for (j = 0; j < 20; j++)
	{
		int d = cl->cmd_delays[(cl->cmd_delayindex - j + 20) % 20];
		if (abs(delay) < abs(d))
		{
			delay = d;
			delaytime = j + sv.time / 1000 - cl->cmd_delayindex;
		}
	}
	SV_ClientPrintf(sv_client, PRINT_HIGH,
		delaytime >= 3 ? "Client delay (max)    : %d%s ms (%ds ago)\n" : "Client delay (max)    : %d%s ms\n",
		abs(delay), delay < 0 ? "+" : "", delaytime);

	// MH: show max server frame delay in last 3s and 30s
	delaytime = delay2 = delay = 0;
	for (j = 0; j < 30; j++)
	{
		int d = sv.frame_delays[(sv.framenum / sv_fps->intvalue - j + 30) % 30];
		if (delay < d)
		{
			delay = d;
			delaytime = j;
			if (j < 3)
				delay2 = d;
		}
	}
	SV_ClientPrintf(sv_client, PRINT_HIGH,
		delay > delay2 ? "Server delay (max)    : %d - %d ms (%ds ago)\n" : "Server delay (max)    : %d ms\n",
		delay2, delay, delaytime);
}

static void SV_PacketDup_f (void)
{
	unsigned	i;

	if (Cmd_Argc() == 1)
	{
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Server is sending you %d duplicate packets when there is packet loss.\n", sv_client->netchan.packetdup);
		return;
	}

	i = atoi (Cmd_Argv(1));

	if (i > sv_max_packetdup->intvalue)
	{
		SV_ClientPrintf (sv_client, PRINT_HIGH, "Invalid packetdup value, this server allows a maximum of %d duplicate packets.\n", sv_max_packetdup->intvalue);
		return;
	}

	sv_client->netchan.packetdup = i;
	SV_ClientPrintf (sv_client, PRINT_HIGH, "Duplicate packets now set to %d.\n", i);
}

// MH: set client's update rate
void SetClientUpdateRate(client_t *cl, int fps)
{
	if (fps <= 0 || fps >= sv_fps->intvalue)
		fps = sv_fps->intvalue;
	else
	{
		// make sure it's a factor of the server's rate and a multiple of 10
		int d, v;
		for (d = 2;; d++)
		{
			v = sv_fps->intvalue / d;
			if (v <= 10)
			{
				fps = 10;
				break;
			}
			if (v <= fps && !(v % 10))
			{
				fps = v;
				break;
			}
		}
	}
	{
		int old_div = cl->framediv;
		int sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;

		cl->settings[CLSET_FPS] = fps;
		cl->framediv = sfps / fps;
		if (cl->framediv < 1)
			cl->framediv = 1;
		/* CD-5: reset ring epoch on framediv change so RING64 demotion never aliases stale slots */
		if (old_div > 0 && cl->framediv != old_div)
		{
			cl->lastframe = -1;
			cl->oldframes = 0;
		}
		cl->netchan.s2c_tick_ms = (1000 * cl->framediv) / sfps;
		if (cl->netchan.s2c_tick_ms < 10)
			cl->netchan.s2c_tick_ms = 10;
	}

#if KINGPIN
	if (cl->edict && cl->edict->client)
		cl->edict->client->framerate = fps;
	MSG_BeginWriting(svc_stufftext);
	MSG_WriteString(va("\177p upd %d\n", fps));
	SV_AddMessage(cl, true);
#else
	MSG_BeginWriting(svc_setting);
	MSG_WriteLong(SVSET_FPS);
	MSG_WriteLong(fps);
	SV_AddMessage(cl, true);
#endif
}

#if KINGPIN
// MH: handle messages from patched/custom clients
static void SV_Patched_f (void)
{
	const char *cmd;

	cmd = Cmd_Argv(1);
	if (!strcmp(cmd, "cmp"))
	{
		sv_client->compress = atoi(Cmd_Argv(2));
	}
	else if (!strcmp(cmd, "upd"))
	{
		if (svs.game_features & GMF_VARIABLE_FPS)
		{
			int req = atoi(Cmd_Argv(2));
			int sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
			sv_client->requested_fps = (req <= 0 || req > sfps) ? sfps : req;
			sv_client->clean_delta_frames = 0;
			sv_client->promote_backoff_s = 10;
			SetClientUpdateRate(sv_client, req);
		}
	}
	else if (!strcmp(cmd, "kpxack"))
	{
		/* Wave 2 WC-1: two-phase atomic activation of negotiated kpxnet mask */
		uint32 ack_mask = (uint32)strtoul (Cmd_Argv(2), NULL, 16);
		int ack_dict = (Cmd_Argc() >= 4) ? atoi (Cmd_Argv(3)) : 0;
		uint32 prev_active = sv_client->kpxnet_active;

		sv_client->kpxnet_active = sv_client->kpxnet_offered & ack_mask;
		sv_client->kpxnet_dict_id = (ack_dict == 1) ? 1 : 0;
		if ((sv_client->kpxnet_active & KPXNET_RING64) && !(prev_active & KPXNET_RING64))
			SV_EnsureClientBuffers (sv_client);
	}
	else if (!strcmp(cmd, "ilrp"))
	{
		/* Wave 2 B1: client render interpolation delay bias (clamped [0..75] ms) */
		int bias = atoi (Cmd_Argv(2));
		if (bias < 0)
			bias = 0;
		if (bias > 75)
			bias = 75;
		sv_client->interp_bias_ms = bias;
	}
	else
	{
		SV_Vote_HandlePatchCmd (sv_client);
	}
}
#endif

static void SV_HandshakeNonce_f (void)
{
	// Upstream stuffs bare "cmd \177n" as a keepalive every 1300B -> keep silent NOP when Cmd_Argc() < 2!
	if (Cmd_Argc () != 2)
		return;

	if (sv_client->handshake_nonce[0] && SV_ConstTimeStrEqual (Cmd_Argv (1), sv_client->handshake_nonce))
	{
		sv_client->handshake_nonce[0] = 0;
		sv_client->nonce_verified = true;
		SV_NotifyClientVerified (sv_client);
	}
}

typedef struct
{
	char	/*@null@*/ *name;
	void	/*@null@*/ (*func) (void);
} ucmd_t;

static ucmd_t ucmds[] =
{
	// auto issued
	{"new", SV_New_f},
	{"configstrings", SV_BadCommand_f},	//these no longer work as commands under r1q2
	{"baselines", SV_BadCommand_f},
	{"begin", SV_Begin_f},

	{"nextserver", SV_Nextserver_f},

	{"disconnect", SV_Disconnect_f},

	// issued by hand at client consoles	
	{"info", SV_ShowServerinfo_f},

	{"sinfo", SV_ClientServerinfo_f},
	{"\177c", SV_CvarResult_f},
	{"\177n", SV_HandshakeNonce_f},
#if KINGPIN
	{"\177p", SV_Patched_f},
#endif

	{"nogamedata", SV_NoGameData_f},
	{"lag", SV_Lag_f},
	{"packetdup", SV_PacketDup_f},

	{"download", SV_BeginDownload_f},
#if KINGPIN
	{"download5", SV_BeginDownload_f},
	{"nextdl2", SV_NextPushDownload_f},
#else
	{"nextdl", SV_NextDownload_f},
#endif

	{NULL, NULL}
};

//metavars
const char *SV_GetClientID (void)
{
	static char	idBuff[4];

	if (!sv_client)
		return "";

	sprintf (idBuff, "%d", (int)(sv_client - svs.clients));
	return idBuff;
}

const char *SV_GetClientIP (void)
{
	char	*p;
	char	*q;

	if (!sv_client)
		return "";

	p = NET_AdrToString (&sv_client->netchan.remote_address);
	q = strchr (p, ':');
	if (q)
		q[0] = 0;

	return p;
}

const char *SV_GetClientName (void)
{
	if (!sv_client)
		return "";

	return sv_client->name;
}

/*
==================
SV_ExecuteUserCommand
==================
*/
void SV_ExecuteUserCommand (char *s)
{
	const char			*teststring;
	const char			*flattened;

	ucmd_t				*u;
	bannedcommands_t	*x;
	linkednamelist_t	*y;
	linkedvaluelist_t	*z;
	
	//r1: catch attempted command expansions
	if (strchr(s, '$'))
	{
		teststring = Cmd_MacroExpandString(s);
		if (!teststring)
			return;

		if (strcmp (teststring, s))
		{
			Com_Printf ("EXPLOIT: Client %s[%s] attempted macro-expansion: %s\n", LOG_EXPLOIT|LOG_SERVER, sv_client->name, NET_AdrToString(&sv_client->netchan.remote_address), MakePrintable(s, 0));
			//we no longer kick or blackhole for this since the new "cool" thing to do is to tell people
			//to type "$GOD" FOR GOD MODE!!! and other stupid stuff that some server admins seem to fall for.
			//we still return instead of processing the command though in case something else could expand it.
			//SV_KickClient (sv_client, "attempted server exploit", NULL);
			return;
		}
	}

	//r1: catch end-of-message exploit (drop offending slot without auto-blackholing shared NAT IP)
	if (strchr (s, '\xFF'))
	{
		const char	*ptr;
		const char	*p;
		ptr = strchr (s, '\xFF');
		ptr -= 8;
		if (ptr < s)
			ptr = s;
		p = MakePrintable (ptr, 0);
		Com_Printf ("EXPLOIT: Client %s[%s] tried to use a command containing 0xFF: %s\n", LOG_EXPLOIT|LOG_SERVER, sv_client->name, NET_AdrToString(&sv_client->netchan.remote_address), p);
		SV_KickClient (sv_client, "attempted command exploit", NULL);
		return;
	}

	if (sv_format_string_hack->intvalue == 3)
	{
		SV_SanitizeFormatString (s);
	}
	else if (sv_format_string_hack->intvalue)
	{
		char	*p = s;
		while ((p = strchr (p, '%')))
			p[0] = ' ';
	}

	//r1: allow filter of high bit commands (eg \n\r in say cmds)
	if (sv_filter_stringcmds->intvalue)
		StripHighBits(s, (int)sv_filter_stringcmds->intvalue == 2);

	Cmd_TokenizeString (s, false);

	flattened = Cmd_Args2 (0);

	sv_player = sv_client->edict;

	for (z = serveraliases.next; z; z = z->next)
	{
		if (!strcmp (Cmd_Argv(0), z->name) || !strcmp (flattened, z->name))
		{
			MSG_BeginWriting (svc_stufftext);
			MSG_WriteString (z->value);
			SV_AddMessage (sv_client, true);
			break;
		}
	}

	for (x = bannedcommands.next; x; x = x->next)
	{
		if (!strcmp (Cmd_Argv(0), x->name) || !strcmp (flattened, x->name))
		{
			if (x->logmethod == CMDBAN_LOG_MESSAGE)
				Com_Printf ("LOG: %s[%s] tried to use '%s' command\n", LOG_SERVER, sv_client->name, NET_AdrToString (&sv_client->netchan.remote_address), s);

			if (x->kickmethod == CMDBAN_MESSAGE)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "The '%s' command has been disabled by the server administrator.\n", x->name);
			}
			else if (x->kickmethod == CMDBAN_KICK)
			{
				Com_Printf ("Dropping %s, banned command '%s'.\n", LOG_SERVER|LOG_DROP, sv_client->name, x->name);
				SV_DropClient (sv_client, true);
			}
			else if (x->kickmethod == CMDBAN_BLACKHOLE)
			{
				Blackhole (&sv_client->netchan.remote_address, false, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "command: %s", x->name);
				SV_DropClient (sv_client, false);
			}

			return;
		}
	}

	for (u=ucmds ; u->name ; u++)
	{
		if (!strcmp (Cmd_Argv(0), u->name) )
		{
			u->func ();

			//r1ch: why break?
			return;
		}
	}

	//r1: do we really want to be passing commands from unconnected players
	//to the game dll at this point? doesn't sound like a good idea to me
	//especially if the game dll does its own banning functions after connect
	//as banned players could spam game commands (eg say) whilst connecting
	if (sv_client->state < cs_spawned && !sv_allow_unconnected_cmds->intvalue)
		return;

	// Per-client rate limit on game commands (burst 20, refill 10/s; never kicks)
	if (!NET_IsLocalHost (&sv_client->netchan.remote_address))
	{
		if (!SV_Sec_TokenConsume (&sv_client->str_cmd_tokens, &sv_client->str_cmd_last_ms, 20000u, 10000u, 1000u))
			return;
	}

#if KINGPIN
	// Forward -activate for Crash (including joybots_crash / crash_xmas), sv_stealth_doors, OR sv_pull_doors
	if (!strcmp(Cmd_Argv(0), "-activate")
		&& !KP_Vote_IsCrashGamedir(Cvar_VariableString("game"))
		&& !KP_Vote_IsCrashGamedir(Cvar_VariableString("gamedir")))
	{
		cvar_t *sd = Cvar_FindVar ("sv_stealth_doors");
		cvar_t *pd = Cvar_FindVar ("sv_pull_doors");
		if ((!sd || sd->intvalue == 0) && (!pd || pd->intvalue == 0))
			return;
	}

	if (!strcmp(Cmd_Argv(0), "putaway") && SV_Vote_TextMenuActive (sv_client))
	{
		SV_Vote_HandleClientCmd (sv_client);
		return;
	}

	// MH: open options menu even if scoreboard is showing when Esc key is pressed (unless disabled by game)
	if (!strcmp(Cmd_Argv(0), "putaway") && !(sv_client->edict->client->ps.stats[STAT_LAYOUTS] & 6))
	{
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString ("menu_main\n");
		SV_AddMessage (sv_client, true);
		return;
	}
#endif

	// Per-client chat broadcast rate limit (say / say_team: burst 5, refill 1.5/s; drop + local notice, never kick)
	if ((!strcmp (Cmd_Argv(0), "say") || !strcmp (Cmd_Argv(0), "say_team")) &&
		!NET_IsLocalHost (&sv_client->netchan.remote_address))
	{
		if (!SV_Sec_TokenConsume (&sv_client->chat_tokens, &sv_client->chat_last_ms, 5000u, 1500u, 1000u))
		{
			if (!sv_client->chat_warn_last_ms || (curtime - sv_client->chat_warn_last_ms) >= 2000u)
			{
				SV_ClientPrintf (sv_client, PRINT_HIGH, "Chat rate limit exceeded, please wait a moment.\n");
				sv_client->chat_warn_last_ms = curtime;
			}
			return;
		}
	}

	//r1: say parser (ick)
	if (!strcmp (Cmd_Argv(0), "say"))
	{
#if !KINGPIN
		//r1: nocheat kicker/spam filter
		if (!Q_strncasecmp (Cmd_Args(), "\"NoCheat V2.", 12))
		{
			if (sv_nc_kick->intvalue)
			{
				if ((int)(sv_nc_kick->intvalue) & 256)
				{
					Com_Printf ("%s was dropped for using NoCheat\n", LOG_SERVER|LOG_DROP, sv_client->name);
					if (((int)sv_nc_announce->intvalue & 256) && sv_client->state == cs_spawned && sv_client->name[0])
						SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: client is using NoCheat\n", sv_client->name);

					SV_ClientPrintf (sv_client, PRINT_HIGH, "NoCheat is not permitted on this server, please use regular Quake II.\n");
					SV_DropClient (sv_client, true);
					return;
				}
				else if (((int)(sv_nc_kick->intvalue) & 1) && strstr(Cmd_Args(), "Code\\-1\\"))
				{
					Com_Printf ("%s was dropped for failing NoCheat code check\n", LOG_SERVER|LOG_DROP, sv_client->name);
					if (((int)sv_nc_announce->intvalue & 1) && sv_client->state == cs_spawned && sv_client->name[0])
						SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: invalid NoCheat code\n", sv_client->name);

					SV_ClientPrintf (sv_client, PRINT_HIGH, "This server requires a valid NoCheat code. Please check you are running in OpenGL mode.\n");
					SV_DropClient (sv_client, true);
					return;
				}
				else if (((int)(sv_nc_kick->intvalue) & 2) && strstr(Cmd_Args(), "Video"))
				{
					Com_Printf ("%s was dropped for failing NoCheat video check\n", LOG_SERVER|LOG_DROP, sv_client->name);
					if (((int)sv_nc_announce->intvalue & 2) && sv_client->state == cs_spawned && sv_client->name[0])
						SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: failed NoCheat video check\n", sv_client->name);

					SV_ClientPrintf (sv_client, PRINT_HIGH, "This server requires a NoCheat approved vid_ref.\n");
					SV_DropClient (sv_client, true);
					return;
				}
				else if (((int)(sv_nc_kick->intvalue) & 4) && strstr(Cmd_Args(), "modelCheck"))
				{
					Com_Printf ("%s was dropped for failing NoCheat model check\n", LOG_SERVER|LOG_DROP, sv_client->name);
					if (((int)sv_nc_announce->intvalue & 4) && sv_client->state == cs_spawned && sv_client->name[0])
						SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: failed NoCheat model check\n", sv_client->name);

					SV_ClientPrintf (sv_client, PRINT_HIGH, "This server requires NoCheat approved models.\n");
					SV_DropClient (sv_client, true);
					return;
				}
				else if (((int)(sv_nc_kick->intvalue) & 8) && (strstr(Cmd_Args(), "FrkQ2") || strstr(Cmd_Args(), "Hack") || strstr(Cmd_Args(), "modelCheck") || strstr(Cmd_Args(), "glCheck")))
				{
					Com_Printf ("%s was dropped for failing additional NoCheat checks\n", LOG_SERVER|LOG_DROP, sv_client->name);
					if (((int)sv_nc_announce->intvalue & 8) && sv_client->state == cs_spawned && sv_client->name[0])
						SV_BroadcastPrintf (PRINT_HIGH, "%s was dropped: failed NoCheat hack checks\n", sv_client->name);

					SV_ClientPrintf (sv_client, PRINT_HIGH, "This server requires NoCheat approved video settings.\n");
					SV_DropClient (sv_client, true);
					return;
				}

				Com_Printf ("%s passed NoCheat verifications\n", LOG_SERVER|LOG_NOTICE, sv_client->name);
				if (((int)sv_nc_announce->intvalue & 128) && sv_client->state == cs_spawned && sv_client->name[0])
					SV_BroadcastPrintf (PRINT_HIGH, "%s passed NoCheat verifications\n", sv_client->name);
			}

			sv_client->notes |= NOTE_CLIENT_NOCHEAT;

			if (sv_filter_nocheat_spam->intvalue)
				return;
		}

		//r1: anti q2ace code (for the various hacks that have turned q2ace into cheat)
		if (sv_deny_q2ace->intvalue && !strncmp (Cmd_Args(), "q2ace v", 7) && (
			strstr (Cmd_Args(), "- Authentication") ||
			strstr (Cmd_Args(), "- Failed Auth")
			))
		{
			SV_KickClient (sv_client, "client is using q2ace", "q2ace is not permitted on this server, please use regular Quake II.\n");
			return;
		}
#endif

		//r1: note, we can reset on say as it's a "known good" command. resetting on every command is bad
		//since stuff like q2admin spams tons of stuffcmds all the time...
		sv_client->idletime = 0;
	}

#if KINGPIN
	// MH: the " character can't be reliably used in chat commands, so the patch replaces them with 0x7e,
	// which looks the same in game but not in logs, so put " back now
	if (!strcmp (Cmd_Argv(0), "say") || !strcmp (Cmd_Argv(0), "say_team"))
	{
		char	*p = Cmd_Args();
		while ((p = strchr (p, 0x7e)))
			p[0] = '\"';
	}
#endif

	for (y = nullcmds.next; y; y = y->next)
	{
		if (!strcmp (Cmd_Argv(0), y->name) || !strcmp (flattened, y->name))
			return;
	}

	//r1ch: pointless if !u->name, why would we be here?
	if (sv.state == ss_game)
	{
		if (!SV_Vote_HandleClientCmd (sv_client))
			ge->ClientCommand (sv_player);
	}
}

/*
===========================================================================

USER CMD EXECUTION

===========================================================================
*/
void SV_ClientThink (client_t *cl, usercmd_t *cmd)
{
	qboolean	interpolate;
	usercmd_t	fire_cmd;
	usercmd_t	*run_cmd;

#if KINGPIN
	// MH: check if the patch skipped a packet and remove it from PL counter
	if (cl->patched >= 3 && cl->patched < 9 && (cmd->buttons & 64) && cl->netchan.in_dropped)
		cl->netchan.in_dropped--;
#endif

	// MH: update client's time for antilag
	cl->antilag_time += cmd->msec;
	if (cl->lastframe > 0)
	{
		int frametime = (cl->lastframe - sv.randomframe) * cl->framediv * (1000 / sv_fps->intvalue);
		if (cl->antilag_time > frametime)
			cl->antilag_time = frametime;
	}

	// MH: limit excess movement time to 10ms if enforced to prevent speed cheating and warping
	// Note (CD-2): cl->commandMsec refills at strictly 1.000x wall-clock time capped at sv_enforcetime_burst (220ms),
	// so sustained speedhacks are already bounded to 1.000x without false post-hitch dropZero clips.
	if (cl->commandMsec - cmd->msec < -10 && sv_enforcetime->intvalue)
	{
		if (cl->commandMsec < -10)
			cl->commandMsec = -10;
		cmd->msec = cl->commandMsec + 10;
		if (!cmd->msec && !(cmd->buttons & BUTTON_ATTACK))
			return;
	}
	cl->commandMsec -= cmd->msec;

	interpolate = false;

#if !KINGPIN
	//r1: interpolate the move over the msec to smooth out
	//laggy players. if ClientThink messes with origin in non-obvious
	//way (eg teleport (which it shouldn't(?))) then this may break
	if (sv_interpolated_pmove->intvalue)
	{
		//old move didn't complete in time, finish it immediately
		if (cl->current_move.elapsed < cl->current_move.msec)
		{
			FastVectorCopy (cl->current_move.origin_end, cl->edict->s.origin);
			SV_LinkEdict (cl->edict);
		}

		if (cmd->msec >= sv_interpolated_pmove->intvalue)
		{
			cl->current_move.msec = cmd->msec;
			cl->current_move.elapsed = 0;
			FastVectorCopy (cl->edict->s.origin, cl->current_move.origin_start);
			interpolate = true;
		}
		else
			cl->current_move.elapsed = cl->current_move.msec = cmd->msec;
	}
#endif

	/* Wave 2 B3 (CD-4 / KPX-1): apply +/-2.0 deg anti-cheat-clamped sub-tick fire angles in cmd-angle space
	 * (cl.viewangles pre-delta_angles, matching kpx_wire_contract.md §3.1 and KPX cl_input.c) to a temporary copy */
	run_cmd = cmd;
	if (cl->has_subtick_fire && cl->edict && cl->edict->client)
	{
		float base_pitch = SHORT2ANGLE ((short)cmd->angles[PITCH]);
		float base_yaw   = SHORT2ANGLE ((short)cmd->angles[YAW]);
		float dp = cl->subtick_pitch - base_pitch;
		float dy = cl->subtick_yaw   - base_yaw;

		while (dp > 180.0f)  dp -= 360.0f;
		while (dp < -180.0f) dp += 360.0f;
		while (dy > 180.0f)  dy -= 360.0f;
		while (dy < -180.0f) dy += 360.0f;

		if (dp > 2.0f)  dp = 2.0f;
		if (dp < -2.0f) dp = -2.0f;
		if (dy > 2.0f)  dy = 2.0f;
		if (dy < -2.0f) dy = -2.0f;

		fire_cmd = *cmd;
		fire_cmd.angles[PITCH] = (short)(((int)cmd->angles[PITCH] + ANGLE2SHORT (dp)) & 65535);
		fire_cmd.angles[YAW]   = (short)(((int)cmd->angles[YAW]   + ANGLE2SHORT (dy)) & 65535);
		run_cmd = &fire_cmd;
	}

	sv_thinking_client = cl;
	ge->ClientThink (cl->edict, run_cmd);
	if (AntiLagExt_InFireScope ())
		AntiLagExt_EndFireScope ();
	sv.antilag_lastclient = 0;
	VectorClear (sv.antilag_lastdelta);
	sv_thinking_client = NULL;

	if (interpolate)
	{
		float	length;
		vec3_t	move;

		VectorSubtract (cl->edict->s.origin, cl->current_move.origin_start, move);

		length = VectorLength (move);

		//try to avoid if a teleport or such happened
		if (cl->edict->s.event || length > 600)
			cl->current_move.elapsed = cmd->msec;
		else
		{
			FastVectorCopy (cl->edict->s.origin, cl->current_move.origin_end);
			FastVectorCopy (cl->current_move.origin_start, cl->edict->s.origin);
			SV_LinkEdict (cl->edict);
		}
	}
}

#if !KINGPIN
static void SV_SetClientSetting (client_t *cl)
{
	uint32	setting;
	uint32	value;

	setting = MSG_ReadShort (&net_message);
	value = MSG_ReadShort (&net_message);

	//unknown settings are ignored
	if (setting >= CLSET_MAX)
		return;

	switch (setting)
	{
		case CLSET_PLAYERUPDATE_REQUESTS:
			if (value > sv_max_player_updates->intvalue)
				value = sv_max_player_updates->intvalue;

			//confirm to client
			MSG_BeginWriting (svc_setting);
			MSG_WriteLong (SVSET_PLAYERUPDATES);
			MSG_WriteLong (value);
			SV_AddMessage (cl, true);
			break;

		case CLSET_FPS:
			// MH: check and apply the requested value
			SetClientUpdateRate(cl, value);
			return;
	}

	cl->settings[setting] = value;
}

//#ifdef _DEBUG
void SV_RunMultiMoves (client_t *cl)
{
	int			i;
	unsigned	bits;
	unsigned	offset;
	unsigned	nummoves;

	int			lastframe;

	usercmd_t	last;
	usercmd_t	move;
	usercmd_t	*oldcmd;

	bits = MSG_ReadByte (&net_message);

	//3 bits   5 bits
	//[xxx]    [xxxxx]
	//nummoves offset

	nummoves = (bits & 0xE0) >> 5;
	offset = bits & 0x1F;

	//special value 31 indicates lastframe is beyond representation of 5 bits, suck up long
	if (offset == 31)
	{
		lastframe = MSG_ReadLong (&net_message);
	}
	else
	{
		if (cl->lastframe == -1)
		{
			SV_KickClient (cl, NULL, "invalid delta offset with lastframe -1\n");
			return;
		}
	}
	
	lastframe = cl->lastframe + offset;

	//r1ch: allow server admins to stop clients from using nodelta
	//note, this doesn't affect server->client if the clients frame
	//was too old (ie client lagged out) so should be safe to enable
	//nodelta clients typically consume 4-5x bandwidth than normal.
	if (lastframe == -1 && cl->lastframe == -1)
	{
		if (++cl->nodeltaframes >= 100 && !sv_allownodelta->intvalue)
		{
			SV_KickClient (cl, "too many nodelta packets", "ERROR: You may not use cl_nodelta on this server as it consumes excessive bandwidth. Please set cl_nodelta 0. This error may also be caused by a very laggy connection.\n");
			return;
		}
	}
	else
	{
		cl->nodeltaframes = 0;
	}

	if (lastframe != cl->lastframe)
	{
		cl->lastframe = lastframe;
		if (cl->lastframe > 0)
		{
			//FIXME: should we adjust for FPS latency?
			cl->frame_latency[cl->lastframe&(LATENCY_COUNTS-1)] = 
				curtime - cl->frames[cl->lastframe & SV_ClientUpdateMask (cl)].senttime; // MH: using wall clock (not server time)
		}
	}

	if ( cl->state != cs_spawned )
	{
		cl->lastframe = -1;
		return;
	}

	memset (&last, 0, sizeof(last));

	oldcmd = &cl->lastcmd;

	//r1: check there are actually enough usercmds in the message!
	for (i = 0; i < nummoves; i++)
	{
		MSG_ReadDeltaUsercmd (&net_message, &last, &move, cl->protocol == PROTOCOL_R1Q2 ? MINOR_VERSION_R1Q2 : 0);

		if (net_message.readcount > net_message.cursize)
		{
			SV_KickClient (cl, "bad usercmd read", NULL);
			return;
		}

		//r1: normal q2 client caps at 250 internally so this is a nice hack check
		if (cl->state == cs_spawned && move.msec > 250)
		{
			Com_Printf ("EXPLOIT: Client %s[%s] tried to use illegal msec value: %d\n", LOG_EXPLOIT|LOG_SERVER, cl->name, NET_AdrToString (&cl->netchan.remote_address), move.msec);
			Blackhole (&cl->netchan.remote_address, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "illegal msec value (%d)", move.msec);
			SV_KickClient (cl, "illegal pmove msec detected", NULL);
			return;
		}

		//r1: reset idle time on activity
		if (move.buttons != oldcmd->buttons ||
			move.forwardmove != oldcmd->forwardmove ||
			move.upmove != oldcmd->upmove)
			cl->idletime = 0;

		SV_ClientThink (cl, &move);
		last = move;
	}

	//flag to see if this is actually a player or what (used in givemsec)
	cl->moved = true;
	cl->lastcmd = move;
}
//#endif
#endif

static void SV_RecordPingSample (client_t *cl, int ping_ms)
{
	if (ping_ms < 0)
		ping_ms = 0;
	if (ping_ms > 2000)
		ping_ms = 2000;
	cl->ping_samples[cl->ping_sample_idx & 15] = ping_ms;
	cl->ping_sample_idx = (cl->ping_sample_idx + 1) & 15;
	if (cl->ping_sample_count < 16)
		cl->ping_sample_count++;
}

static void SV_SortIntsSmall (int *arr, int n)
{
	int i, j, key;
	for (i = 1; i < n; i++)
	{
		key = arr[i];
		j = i - 1;
		while (j >= 0 && arr[j] > key)
		{
			arr[j + 1] = arr[j];
			j--;
		}
		arr[j + 1] = key;
	}
}

// MH: per-client version of SV_CalcPings (plus Wave 2 trimmed-median RTT & p95/jitter stats)
static void SV_CalcPing (client_t *cl)
{
	int			j;
	int			total, count;
	int			best;

	if (sv_calcpings_method->intvalue == 1)
	{
		total = 0;
		count = 0;
		for (j=0 ; j<LATENCY_COUNTS ; j++)
		{
			if (cl->frame_latency[j] > 0)
			{
				count++;
				total += cl->frame_latency[j];
			}
		}
		if (!count)
			cl->ping = 0;
		else
			cl->ping = total / count;
	}
	else if (sv_calcpings_method->intvalue == 2)
	{
		best = 9999;
		for (j=0 ; j<LATENCY_COUNTS ; j++)
		{
			if (cl->frame_latency[j] > 0 && cl->frame_latency[j] < best)
			{
				best = cl->frame_latency[j];
			}
		}

		cl->ping = best != 9999 ? best : 0;
	}
	else
	{
		cl->ping = 0;
	}

	/* Wave 2 A1 / A3.4: trimmed-median ping_net_ms, ping_p95_ms, and jitter_p95_ms */
	if (cl->ping_sample_count > 0)
	{
		int n = cl->ping_sample_count;
		int sorted[16];
		int deltas[16];
		int nd = 0;
		int start_idx = (cl->ping_sample_idx + 16 - n) & 15;

		for (j = 0; j < n; j++)
			sorted[j] = cl->ping_samples[(start_idx + j) & 15];

		for (j = 1; j < n; j++)
		{
			int d = sorted[j] - sorted[j - 1];
			if (d < 0)
				d = -d;
			deltas[nd++] = d;
		}

		SV_SortIntsSmall (sorted, n);
		cl->ping_net_ms = sorted[n / 2];
		cl->ping_p95_ms = (n >= 8) ? sorted[n - 2] : sorted[n - 1];

		if (nd > 0)
		{
			SV_SortIntsSmall (deltas, nd);
			cl->jitter_p95_ms = (nd >= 8) ? deltas[nd - 2] : deltas[nd - 1];
		}
		else
		{
			cl->jitter_p95_ms = 0;
		}
	}
	else
	{
		cl->ping_net_ms = cl->ping;
		cl->ping_p95_ms = cl->ping;
		cl->jitter_p95_ms = 0;
	}

	// let the game dll know about the ping
	cl->edict->client->ping = cl->ping;
}

/*
===================
Wave 2 A4 Tier 1 (sv_cmdqueue) & B4 (clock dilation) Helpers
===================
*/
static void SV_DrainClientCmdQueue (client_t *cl, int64 *out_newest_arrival_us)
{
	int			drained = 0;
	int64		newest_us = 0;
	client_t	*saved_client = sv_client;
	edict_t		*saved_player = sv_player;

	if (!cl || cl->cmdqueue_count <= 0)
		return;

	if (cl->state != cs_spawned || !cl->edict || !cl->edict->inuse)
	{
		cl->cmdqueue_count = 0;
		cl->cmdqueue_head = 0;
		return;
	}

	sv_client = cl;
	sv_player = cl->edict;

	while (cl->cmdqueue_count > 0)
	{
		int idx = cl->cmdqueue_head;
		usercmd_t cmd = cl->cmdqueue[idx].cmd;
		int entry_al = cl->cmdqueue[idx].antilag_time;
		qboolean entry_subtick = cl->cmdqueue[idx].has_subtick;
		int saved_al = cl->antilag_time;

		if (cl->cmdqueue[idx].arrival_us > newest_us)
			newest_us = cl->cmdqueue[idx].arrival_us;

		cl->cmdqueue_head = (cl->cmdqueue_head + 1) % SV_CMDQUEUE_MAX;
		cl->cmdqueue_count--;

		cl->antilag_time = entry_al;
		if (entry_subtick)
		{
			cl->has_subtick_fire = true;
			cl->subtick_render_frame = cl->cmdqueue[idx].subtick_render_frame;
			cl->subtick_render_offset_ms = cl->cmdqueue[idx].subtick_render_offset_ms;
			cl->subtick_pitch = cl->cmdqueue[idx].subtick_pitch;
			cl->subtick_yaw = cl->cmdqueue[idx].subtick_yaw;
		}
		else
		{
			cl->has_subtick_fire = false;
		}

		SV_ClientThink (cl, &cmd);
		cl->has_subtick_fire = false;

		if (saved_al > cl->antilag_time)
			cl->antilag_time = saved_al;

		drained++;
		if (cl->state != cs_spawned)
		{
			cl->cmdqueue_count = 0;
			cl->cmdqueue_head = 0;
			break;
		}
	}

	sv_client = saved_client;
	sv_player = saved_player;

	if (out_newest_arrival_us && drained > 0)
		*out_newest_arrival_us = newest_us;
}

static void SV_EnqueueOrRunCmd (client_t *cl, usercmd_t *cmd, qboolean use_subtick)
{
	if (!sv_cmdqueue || !sv_cmdqueue->intvalue || cl->cmdqueue_count >= SV_CMDQUEUE_MAX)
	{
		if (cl->cmdqueue_count > 0)
			SV_DrainClientCmdQueue (cl, NULL);
		if (!use_subtick)
			cl->has_subtick_fire = false;
		SV_ClientThink (cl, cmd);
		cl->has_subtick_fire = false;
		return;
	}

	{
		int slot = (cl->cmdqueue_head + cl->cmdqueue_count) % SV_CMDQUEUE_MAX;
		cl->cmdqueue[slot].cmd = *cmd;
		cl->cmdqueue[slot].antilag_time = cl->antilag_time;
		cl->cmdqueue[slot].has_subtick = (use_subtick && cl->has_subtick_fire) ? true : false;
		if (cl->cmdqueue[slot].has_subtick)
		{
			cl->cmdqueue[slot].subtick_render_frame = cl->subtick_render_frame;
			cl->cmdqueue[slot].subtick_render_offset_ms = cl->subtick_render_offset_ms;
			cl->cmdqueue[slot].subtick_pitch = cl->subtick_pitch;
			cl->cmdqueue[slot].subtick_yaw = cl->subtick_yaw;
			cl->has_subtick_fire = false;
		}
		cl->cmdqueue[slot].arrival_us = Sys_Microseconds ();
		cl->cmdqueue_count++;

		/* Advance shadow antilag_time so subsequent queued cmds in same tick preserve exact held-spray rewind timestamps */
		cl->antilag_time += cmd->msec;
		if (cl->lastframe > 0)
		{
			int sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
			int frametime = (cl->lastframe - sv.randomframe) * cl->framediv * (1000 / sfps);
			if (cl->antilag_time > frametime)
				cl->antilag_time = frametime;
		}
	}
}

void SV_DrainCommandQueues (int64 tick_deadline_us)
{
	int			i;
	client_t	*cl;

	(void)tick_deadline_us;

	if (!svs.clients || !maxclients || sv_paused->intvalue)
		return;

	for (i = 0, cl = svs.clients; i < maxclients->intvalue; i++, cl++)
	{
		int64 newest_us = 0;

		if (cl->state != cs_spawned || cl->cmdqueue_count <= 0)
			continue;

		SV_DrainClientCmdQueue (cl, &newest_us);

		/* Wave 2 B4 (CD-3): crystal-drift clock feedback driven strictly from post-drain cl->commandMsec
		 * headroom EWMA vs +20ms target cushion (clamped +/-2000ppm, <= 2Hz, +ppm gated on dropped==0). */
#if KINGPIN
		if (newest_us > 0 && sv_clock_feedback && sv_clock_feedback->intvalue
			&& (cl->kpxnet_active & KPXNET_CLKDIL) && cl->state == cs_spawned
			&& !(cl->edict->svflags & SVF_NOCLIENT))
		{
			float headroom = (float)cl->commandMsec;
			int ppm = 0;

			if (headroom < -20.0f)
				headroom = -20.0f;
			if (headroom > 100.0f)
				headroom = 100.0f;

			if (!cl->clk_ewma_inited)
			{
				cl->cmd_headroom_ewma_ms = headroom;
				cl->clk_ewma_inited = true;
			}
			else
			{
				cl->cmd_headroom_ewma_ms += (headroom - cl->cmd_headroom_ewma_ms) * 0.0625f;
			}

			if (cl->cmd_headroom_ewma_ms < 10.0f)
			{
				ppm = (int)((cl->cmd_headroom_ewma_ms - 20.0f) * 100.0f);
				if (ppm < -2000)
					ppm = -2000;
				if (ppm > -100)
					ppm = -100;
			}
			else if (cl->cmd_headroom_ewma_ms > 40.0f && cl->netchan.dropped == 0)
			{
				ppm = (int)((cl->cmd_headroom_ewma_ms - 20.0f) * 50.0f);
				if (ppm > 2000)
					ppm = 2000;
				if (ppm < 100)
					ppm = 100;
			}
			else
			{
				ppm = 0;
			}

			if (ppm != cl->clk_last_ppm && (curtime - cl->clk_last_sent_ms) >= 500u)
			{
				MSG_BeginWriting (svc_stufftext);
				MSG_WriteString (va ("\177p clk %d\n", ppm));
				SV_AddMessage (cl, true);
				cl->clk_last_ppm = ppm;
				cl->clk_last_sent_ms = curtime;
			}
		}
#endif
	}
}

/*
===================
SV_HandleClientLastFrame

Shared delta-ack, ping/jitter telemetry, antilag_time, and A3.4 framediv
auto-promotion handler for both clc_move and clc_move_ext.
===================
*/
static void SV_HandleClientLastFrame (client_t *cl, int lastframe, int cmd_msec)
{
	int framenum, ping, time;
	int backup, sfps;

	if (lastframe == cl->lastframe)
		return;

	cl->lastframe = lastframe;
	sfps = (sv_fps && sv_fps->intvalue > 0) ? sv_fps->intvalue : 10;
	framenum = sv.randomframe + sv.framenum / cl->framediv;

	if (cl->lastframe <= 0 || cl->lastframe > framenum)
		return;

	backup = (int)SV_ClientUpdateBackup (cl);
	if (framenum - cl->lastframe >= backup)
	{
		int cfps = cl->settings[CLSET_FPS] > 0 ? (int)cl->settings[CLSET_FPS] : 10;
		ping = backup * (1000 / cfps);
		cl->clean_delta_frames = 0;

		// MH: reduce client's update rate if it's preventing delta compression
		if (++cl->oldframes >= 20 && cl->settings[CLSET_FPS] > 10)
		{
			if (!cl->requested_fps)
				cl->requested_fps = (int)cl->settings[CLSET_FPS];
			SetClientUpdateRate (cl, cl->settings[CLSET_FPS] - 1);
			cl->oldframes = 0;
			cl->last_demote_ms = curtime;
			if (cl->promote_backoff_s < 10)
				cl->promote_backoff_s = 10;
			else if (cl->promote_backoff_s < 30)
				cl->promote_backoff_s = 30;
			else
				cl->promote_backoff_s = 60;
		}
	}
	else
	{
		ping = curtime - cl->frames[cl->lastframe & SV_ClientUpdateMask (cl)].senttime;
		cl->oldframes = 0;
		SV_RecordPingSample (cl, ping);
		cl->clean_delta_frames++;

		/* Wave 2 A3.4: safe hysteresis auto-promotion back toward requested_fps */
		if (sv_updaterate_promote && sv_updaterate_promote->intvalue
			&& (svs.game_features & GMF_VARIABLE_FPS) && cl->has_varfps)
		{
			int cfps = cl->settings[CLSET_FPS] > 0 ? (int)cl->settings[CLSET_FPS] : 10;
			int target_fps = cl->requested_fps > 0 ? cl->requested_fps : sfps;
			int backoff_s = cl->promote_backoff_s >= 10 ? cl->promote_backoff_s : 10;

			if (target_fps > sfps)
				target_fps = sfps;

			if (cfps < target_fps && cl->clean_delta_frames >= cfps * backoff_s
				&& Netchan_GetLossPct64 (&cl->netchan) < 2)
			{
				int cand_fps = 0;
				int cur_div = (cfps > 0) ? (sfps / cfps) : sfps;
				int d;

				for (d = cur_div - 1; d >= 1; d--)
				{
					int v;
					if (sfps % d)
						continue;
					v = sfps / d;
					if (v > cfps && v <= target_fps && (v % 10) == 0)
					{
						cand_fps = v;
						break;
					}
				}

				if (cand_fps > cfps)
				{
					int cand_tick = 1000 / cand_fps;
					qboolean safe = true;

					/* Fixed-16-frame clients MUST satisfy RTT+jitter safety gate before promoting */
					if (!(cl->kpxnet_active & KPXNET_RING64))
					{
						if (cl->ping_p95_ms + 2 * cl->jitter_p95_ms + 2 * cand_tick >= 11 * cand_tick)
							safe = false;
					}

					if (safe)
						SetClientUpdateRate (cl, cand_fps);
				}
				cl->clean_delta_frames = 0;
			}
		}
	}

	cl->frame_latency[cl->lastframe & (LATENCY_COUNTS - 1)] = ping;
	SV_CalcPing (cl);

	// MH: update client's time for antilag
	if (cl->netchan.dropped < 3 || cmd_msec >= cl->commandMsec)
	{
		time = (cl->lastframe - sv.randomframe - 1) * cl->framediv * (1000 / sfps) - cmd_msec;
		if (cl->antilag_time < time)
			cl->antilag_time = time;
	}
}

#define	MAX_STRINGCMDS			8
#define	MAX_CTRL_STRINGCMDS		16
#define	MAX_DL_STRINGCMDS		16
#define	MAX_USERINFO_UPDATES	8
/*
===================
SV_ExecuteClientMessage

The current net_message is parsed for the given client
===================
*/
void SV_ExecuteClientMessage (client_t *cl)
{
	int			c;
	char		*s;
	usercmd_t	oldest, oldcmd, newcmd;
	int			net_drop;
	int			stringCmdCount;
	int			ctrlCmdCount;
	int			dlCmdCount;
	qboolean	move_issued, interpolating;
	qboolean	packet_has_userinfo;
	char		packet_userinfo[MAX_INFO_STRING];
	int			lastframe;
	int			cmd_msec;
#if !KINGPIN
	vec3_t		oldorigin;
#endif
#if KINGPIN
	int			checksum, calculatedChecksum;
	int			checksumIndex;
#endif

	sv_client = cl;
	sv_player = sv_client->edict;

	// only allow one move command
	move_issued = false;

	stringCmdCount = 0;
	ctrlCmdCount = 0;
	dlCmdCount = 0;
	packet_has_userinfo = false;
	packet_userinfo[0] = 0;

	for (;;)
	{
		if (net_message.readcount > net_message.cursize)
		{
			SV_KickClient (cl, "bad read", "SV_ExecuteClientMessage: bad read\n");
			return;
		}

		c = MSG_ReadByte (&net_message);
		if (c == -1)
			break;

		switch (c)
		{
		case clc_move:
			if (move_issued)
			{
				SV_KickClient (cl, "client issued clc_move when move_issued", "SV_ExecuteClientMessage: clc_move when move_issued\n");
				return;		// someone is trying to cheat...
			}

			move_issued = true;

#if KINGPIN
			checksumIndex = net_message.readcount;
			checksum = MSG_ReadByte (&net_message);
#else
			//checksumIndex = net_message.readcount;

			//r1ch: suck up the extra checksum byte that is no longer used
			if (cl->protocol == PROTOCOL_ORIGINAL)
			{
				MSG_ReadByte (&net_message);
			}
			else if (cl->protocol != PROTOCOL_R1Q2)
			{
				Com_Printf ("SV_ExecuteClientMessage: bad protocol %d (memory overwritten!)\n", LOG_SERVER, cl->protocol);
				SV_KickClient (cl, "client state corrupted", "SV_ExecuteClientMessage: client state corrupted\n");
				return;
			}
#endif

			lastframe = MSG_ReadLong (&net_message);

			//r1ch: allow server admins to stop clients from using nodelta
			//note, this doesn't affect server->client if the clients frame
			//was too old (ie client lagged out) so should be safe to enable
			//nodelta clients typically consume 4-5x bandwidth than normal.
			if (lastframe == -1 && cl->lastframe == -1)
			{
				if (++cl->nodeltaframes >= 100 && !sv_allownodelta->intvalue)
				{
					SV_KickClient (cl, "too many nodelta packets", "ERROR: You may not use cl_nodelta on this server as it consumes excessive bandwidth. Please set cl_nodelta 0. This error may also be caused by a very laggy connection.\n");
					return;
				}
			}
			else
			{
				cl->nodeltaframes = 0;
			}

			//memset (&nullcmd, 0, sizeof(nullcmd));

			//r1: check there are actually enough usercmds in the message!
			MSG_ReadDeltaUsercmd (&net_message, &null_usercmd, &oldest, cl->protocol_version);
			if (net_message.readcount > net_message.cursize)
			{
				SV_KickClient (cl, "bad clc_move usercmd read (oldest)", NULL);
				return;
			}

			MSG_ReadDeltaUsercmd (&net_message, &oldest, &oldcmd, cl->protocol_version);
			if (net_message.readcount > net_message.cursize)
			{
				SV_KickClient (cl, "bad clc_move usercmd read (oldcmd)", NULL);
				return;
			}

			MSG_ReadDeltaUsercmd (&net_message, &oldcmd, &newcmd, cl->protocol_version);
			if (net_message.readcount > net_message.cursize)
			{
				SV_KickClient (cl, "bad clc_move usercmd read (newcmd)", NULL);
				return;
			}

			//r1: normal q2 client caps at 250 internally so this is a nice hack check
			if (cl->state == cs_spawned)
			{
				if (newcmd.msec > 250)
				{
					Com_Printf ("EXPLOIT: Client %s[%s] tried to use illegal msec value: %d\n", LOG_EXPLOIT|LOG_SERVER, cl->name, NET_AdrToString (&cl->netchan.remote_address), newcmd.msec);
					Blackhole (&cl->netchan.remote_address, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "illegal msec value (%d)", newcmd.msec);
					SV_KickClient (cl, "illegal pmove msec detected", NULL);
					return;
				}
				else if (newcmd.msec == 0)
				{
					Com_DPrintf ("Hmm, 0 msec move from %s[%s]. Should this ever happen?\n", cl->name, NET_AdrToString (&cl->netchan.remote_address));
				}
			}

			if ( cl->state != cs_spawned )
			{
				cl->lastframe = -1;
				break;
			}

			// if the checksum fails, ignore the rest of the packet (#14: use net_message.data for fragmented KPX buffers!)
			calculatedChecksum = COM_BlockSequenceCheckByte (
				net_message.data + checksumIndex + 1,
				net_message.readcount - checksumIndex - 1,
				cl->netchan.incoming_sequence,
				cl->challenge);

			if (calculatedChecksum != checksum)
			{
				Com_DPrintf ("Failed command checksum for %s (%d != %d)/%d\n", 
					cl->name, calculatedChecksum, checksum, 
					cl->netchan.incoming_sequence);
				return;
			}

			// MH: get the known command duration (not including unknown dropped packets)
			cmd_msec = newcmd.msec;
			if (cl->netchan.dropped)
			{
				cmd_msec += oldcmd.msec;
				if (cl->netchan.dropped > 1)
					cmd_msec += oldest.msec;
			}

			// MH: add elapsed time to command allowance
			if (cl->lastcmd_time)
			{
				int burst_cap = (sv_enforcetime_burst && sv_enforcetime_burst->intvalue > 100)
					? sv_enforcetime_burst->intvalue : 100;
				if (burst_cap > 400)
					burst_cap = 400;

				cl->commandMsec += curtime - cl->lastcmd_time;
				// MH + Wave 2 A4 Tier 3: allow burst up to sv_enforcetime_burst (220ms) bounded by 2s sustained cap
				if (cl->commandMsec > burst_cap && !(cl->edict->svflags & SVF_NOCLIENT))
					cl->commandMsec = burst_cap;

				// MH: use the difference between time elapsed and command duration as a connection quality measure
				if (cl->netchan.dropped < 3 && newcmd.msec < 100)
				{
					int d = curtime - cl->lastcmd_time - cmd_msec;
					if (d > 1)
						cl->quality_acc += d;
					else
					{
						if (cl->quality_acc)
						{
							d = cl->quality_acc;
							cl->quality_acc = 0;
						}
						if (d >= -1)
						{
							d += (d >> 1) - 1;
							if (d < 0)
								d = 0;
							if (d > 100)
								d = 100;
							if (d > cl->quality)
								cl->quality += (d - cl->quality) * 0.075f;
							else
							{
								cl->quality += (d - cl->quality) * 0.00004f * (newcmd.msec + oldcmd.msec + oldest.msec);
								if (cl->quality < 0.1)
									cl->quality = 0;
							}
						}
					}
				}
			}
			else
			{
				cl->quality_acc = cl->antilag_time = 0;
				cl->commandMsec = cmd_msec;
			}
			cl->lastcmd_time = curtime;

			// MH + Wave 2 A3.4: latency, ring64, antilag_time, and framediv promotion
			SV_HandleClientLastFrame (cl, lastframe, cmd_msec);

			//r1: reset idle time on activity
			if (newcmd.buttons != oldcmd.buttons ||
				newcmd.forwardmove != oldcmd.forwardmove ||
				newcmd.sidemove != oldcmd.sidemove || // MH: check sidemove too
				newcmd.upmove != oldcmd.upmove)
				cl->idletime = 0;

			//flag to see if this is actually a player or what (used in givemsec)
			cl->moved = true;

			// MH: enable using acks to measure packet loss
			cl->netchan.countacks = true;

			// MH: check for an instant packet
			if (newcmd.msec < oldcmd.msec && ((newcmd.buttons & ~oldcmd.buttons) & (BUTTON_ATTACK | BUTTON_USE)))
			{
				cl->instantpackets++;
				cl->cmd_lastinstant = cl->netchan.incoming_sequence;
			}
			// MH: measure client delays (when not idle)
			else if (newcmd.forwardmove | newcmd.sidemove | newcmd.upmove
				&& oldcmd.forwardmove | oldcmd.sidemove | oldcmd.upmove
				&& cl->netchan.incoming_sequence > cl->cmd_lastinstant + 2) // ignore instant packets
			{
				int d = newcmd.msec - (oldcmd.msec <= oldest.msec ? oldcmd.msec : oldest.msec);
				int i = sv.time / 1000;
				if ((unsigned)(i - cl->cmd_delayindex) >= 20)
				{
					memset(cl->cmd_delays, 0, sizeof(cl->cmd_delays));
					cl->cmd_delayindex = i;
				}
				else
				{
					while (cl->cmd_delayindex != i)
					{
						cl->cmd_delayindex++;
						cl->cmd_delays[cl->cmd_delayindex % 20] = 0;
					}
				}
				if (abs(cl->cmd_delays[i % 20]) < d)
					cl->cmd_delays[i % 20] = newcmd.msec < 100 ? d : -d; // msec>=100 may be capped and delay may actually be longer (mark as negative)

				// MH: retain shortest duration for minimum PPS checks
				if (!cl->minpacket || cl->minpacket > newcmd.msec)
					cl->minpacket = newcmd.msec;
			}

			if (!sv_paused->intvalue)
			{
				net_drop = cl->netchan.dropped;

				// MH: sv_max_netdrop removed

				if (net_drop)
				{
					// MH: limit unknown command filling to available command time
					if (net_drop > 2 && cl->commandMsec > cmd_msec)
					{
						int msec = (net_drop - 2) * cl->lastcmd.msec;
						if (msec > cl->commandMsec - cmd_msec)
							msec = cl->commandMsec - cmd_msec;
						if (msec > 100)
							msec = 100;
						cl->lastcmd.msec = msec;
						SV_EnqueueOrRunCmd (cl, &cl->lastcmd, false);
					}

					if (net_drop > 1)
						SV_EnqueueOrRunCmd (cl, &oldest, false);

					if (net_drop > 0)
						SV_EnqueueOrRunCmd (cl, &oldcmd, false);
				}
				SV_EnqueueOrRunCmd (cl, &newcmd, false);
			}

			cl->lastcmd = newcmd;
			break;

#if KINGPIN
		case clc_move_ext:
		{
			/* Wave 2 WC-2: clc_move_ext (opcode 7) with 4-arg checksum, 1..5 new / <=8 total cmds, inline interp_bias & subtick */
			int			start_ofs, end_ofs;
			int			ext_flags, counts, new_count, total_count;
			uint32		newest_cmd_seq;
			int			opt_interp_bias = -1;
			qboolean	opt_has_subtick = false;
			int			opt_render_frame = 0;
			int			opt_render_offset_ms = 0;
			float		opt_fire_pitch = 0.0f;
			float		opt_fire_yaw = 0.0f;
			usercmd_t	ext_cmds[8];
			int			k, fresh_count, subtick_idx;

			if (move_issued)
			{
				SV_KickClient (cl, "client issued clc_move_ext when move_issued", "SV_ExecuteClientMessage: clc_move_ext when move_issued\n");
				return;
			}
			if (!(cl->kpxnet_offered & KPXNET_MCMD))
			{
				SV_KickClient (cl, "unnegotiated clc_move_ext", "SV_ExecuteClientMessage: clc_move_ext not negotiated\n");
				return;
			}
			move_issued = true;

			checksum = MSG_ReadByte (&net_message);
			start_ofs = net_message.readcount;

			ext_flags = MSG_ReadByte (&net_message);
			if (ext_flags < 0 || (ext_flags & ~0x07) != 0)
			{
				SV_KickClient (cl, "invalid clc_move_ext flags", NULL);
				return;
			}

			lastframe = MSG_ReadLong (&net_message);
			counts = MSG_ReadByte (&net_message);
			if (counts < 0)
			{
				SV_KickClient (cl, "bad clc_move_ext header", NULL);
				return;
			}
			new_count = counts & 0x0F;
			total_count = (counts >> 4) & 0x0F;
			if (new_count < 1 || new_count > 5 || total_count < new_count || total_count > 8)
			{
				SV_KickClient (cl, "invalid clc_move_ext counts", NULL);
				return;
			}

			newest_cmd_seq = (uint32)MSG_ReadLong (&net_message);

			if (ext_flags & 0x01)
			{
				opt_interp_bias = MSG_ReadByte (&net_message);
				if (opt_interp_bias < 0)
				{
					SV_KickClient (cl, "bad clc_move_ext interp_bias", NULL);
					return;
				}
				if (opt_interp_bias > 75)
					opt_interp_bias = 75;
			}

			if (ext_flags & 0x02)
			{
				uint16 opt_subtick_frac;
				uint32 pitch_bits = 0, yaw_bits = 0;
				if (!(cl->kpxnet_offered & KPXNET_SUBTICK))
				{
					SV_KickClient (cl, "unnegotiated clc_move_ext subtick", NULL);
					return;
				}
				opt_render_frame = MSG_ReadLong (&net_message);
				opt_render_offset_ms = MSG_ReadShort (&net_message);
				opt_subtick_frac = (uint16)MSG_ReadShort (&net_message);
				(void)opt_subtick_frac;
				opt_fire_pitch = MSG_ReadFloat (&net_message);
				opt_fire_yaw = MSG_ReadFloat (&net_message);
				if (net_message.readcount > net_message.cursize)
				{
					SV_KickClient (cl, "bad clc_move_ext subtick read", NULL);
					return;
				}
				/* Reject NaN/Inf via IEEE-754 exponent bits (safe even under GCC -ffast-math / -ffinite-math-only!) */
				memcpy (&pitch_bits, &opt_fire_pitch, sizeof(pitch_bits));
				memcpy (&yaw_bits, &opt_fire_yaw, sizeof(yaw_bits));
				if (((pitch_bits & 0x7F800000u) != 0x7F800000u)
					&& ((yaw_bits & 0x7F800000u) != 0x7F800000u)
					&& opt_fire_pitch > -720.0f && opt_fire_pitch < 720.0f
					&& opt_fire_yaw > -720.0f && opt_fire_yaw < 720.0f)
				{
					opt_has_subtick = true;
				}
			}

			for (k = 0; k < total_count; k++)
			{
				usercmd_t *base = (k == 0) ? (usercmd_t *)&null_usercmd : &ext_cmds[k - 1];
				MSG_ReadDeltaUsercmd (&net_message, base, &ext_cmds[k], cl->protocol_version);
				if (net_message.readcount > net_message.cursize)
				{
					SV_KickClient (cl, "bad clc_move_ext usercmd read", NULL);
					return;
				}
				if (cl->state == cs_spawned && ext_cmds[k].msec > 250)
				{
					Com_Printf ("EXPLOIT: Client %s[%s] tried to use illegal msec value: %d\n", LOG_EXPLOIT|LOG_SERVER, cl->name, NET_AdrToString (&cl->netchan.remote_address), ext_cmds[k].msec);
					Blackhole (&cl->netchan.remote_address, true, sv_blackhole_mask->intvalue, BLACKHOLE_SILENT, "illegal msec value (%d)", ext_cmds[k].msec);
					SV_KickClient (cl, "illegal pmove msec detected", NULL);
					return;
				}
			}

			end_ofs = net_message.readcount;
			if (end_ofs > net_message.cursize)
			{
				SV_KickClient (cl, "bad clc_move_ext read", NULL);
				return;
			}

			if (lastframe == -1 && cl->lastframe == -1)
			{
				if (++cl->nodeltaframes >= 100 && !sv_allownodelta->intvalue)
				{
					SV_KickClient (cl, "too many nodelta packets", "ERROR: You may not use cl_nodelta on this server as it consumes excessive bandwidth. Please set cl_nodelta 0. This error may also be caused by a very laggy connection.\n");
					return;
				}
			}
			else
			{
				cl->nodeltaframes = 0;
			}

			if (cl->state != cs_spawned)
			{
				cl->lastframe = -1;
				break;
			}

			/* WC-2: verify 4-arg checksum BEFORE any state mutation */
			calculatedChecksum = COM_BlockSequenceCheckByte (
				net_message.data + start_ofs,
				end_ofs - start_ofs,
				cl->netchan.incoming_sequence,
				cl->challenge);

			if (calculatedChecksum != checksum)
			{
				Com_DPrintf ("Failed clc_move_ext checksum for %s (%d != %d)/%d\n",
					cl->name, calculatedChecksum, checksum, cl->netchan.incoming_sequence);
				return;
			}

			/* WC-1 fallback activation on first valid clc_move_ext */
			if (!cl->kpxnet_active)
			{
				cl->kpxnet_active = cl->kpxnet_offered;
				if (cl->kpxnet_active & KPXNET_RING64)
					SV_EnsureClientBuffers (cl);
			}

			if (opt_interp_bias >= 0)
				cl->interp_bias_ms = opt_interp_bias;

			if (!cl->has_cmd_seq)
			{
				cl->last_executed_cmd_seq = newest_cmd_seq - (uint32)new_count;
				cl->has_cmd_seq = true;
			}

			cmd_msec = 0;
			fresh_count = 0;
			subtick_idx = -1;
			for (k = 0; k < total_count; k++)
			{
				uint32 seq_k = newest_cmd_seq - (uint32)(total_count - 1 - k);
				if ((int32)(seq_k - cl->last_executed_cmd_seq) > 0)
				{
					cmd_msec += ext_cmds[k].msec;
					fresh_count++;
					if (opt_has_subtick && (ext_cmds[k].buttons & BUTTON_ATTACK))
						subtick_idx = k;
				}
			}
			if (opt_has_subtick && subtick_idx < 0 && fresh_count > 0)
				subtick_idx = total_count - 1;

			if (cl->lastcmd_time)
			{
				int burst_cap = (sv_enforcetime_burst && sv_enforcetime_burst->intvalue > 100)
					? sv_enforcetime_burst->intvalue : 100;
				if (burst_cap > 400)
					burst_cap = 400;

				cl->commandMsec += curtime - cl->lastcmd_time;
				if (cl->commandMsec > burst_cap && !(cl->edict->svflags & SVF_NOCLIENT))
					cl->commandMsec = burst_cap;
			}
			else
			{
				cl->quality_acc = cl->antilag_time = 0;
				cl->commandMsec = cmd_msec;
			}
			cl->lastcmd_time = curtime;

			SV_HandleClientLastFrame (cl, lastframe, cmd_msec);

			if (ext_cmds[total_count - 1].buttons != cl->lastcmd.buttons
				|| ext_cmds[total_count - 1].forwardmove != cl->lastcmd.forwardmove
				|| ext_cmds[total_count - 1].sidemove != cl->lastcmd.sidemove
				|| ext_cmds[total_count - 1].upmove != cl->lastcmd.upmove)
				cl->idletime = 0;

			cl->moved = true;
			cl->netchan.countacks = true;

			if (ext_cmds[total_count - 1].msec > 0
				&& (!cl->minpacket || cl->minpacket > ext_cmds[total_count - 1].msec))
				cl->minpacket = ext_cmds[total_count - 1].msec;

			if (!sv_paused->intvalue && fresh_count > 0)
			{
				for (k = 0; k < total_count; k++)
				{
					uint32 seq_k = newest_cmd_seq - (uint32)(total_count - 1 - k);
					if ((int32)(seq_k - cl->last_executed_cmd_seq) > 0)
					{
						qboolean attach_st = (k == subtick_idx && opt_has_subtick) ? true : false;
						if (attach_st)
						{
							cl->has_subtick_fire = true;
							cl->subtick_render_frame = opt_render_frame;
							cl->subtick_render_offset_ms = opt_render_offset_ms;
							cl->subtick_pitch = opt_fire_pitch;
							cl->subtick_yaw = opt_fire_yaw;
						}
						SV_EnqueueOrRunCmd (cl, &ext_cmds[k], attach_st);
					}
				}
			}

			if ((int32)(newest_cmd_seq - cl->last_executed_cmd_seq) > 0)
			{
				cl->last_executed_cmd_seq = newest_cmd_seq;
				cl->lastcmd = ext_cmds[total_count - 1];
			}
			break;
		}
#endif

		case clc_stringcmd:
			c = net_message.readcount;
			s = MSG_ReadString (&net_message);

			// Enforce hard max stringcmd length (512B for chat, 256B other) and discard oversized commands.
			c = net_message.readcount - c;
			{
				int maxlen = (!Q_strncasecmp(s, "say ", 4) || !Q_strncasecmp(s, "say_team ", 9) ||
					!Q_stricmp(s, "say") || !Q_stricmp(s, "say_team")) ? 512 : 256;
				if (c > maxlen)
				{
					Com_Printf ("WARNING: Discarded %d byte stringcmd from %s: '%.32s...'\n", LOG_SERVER|LOG_WARNING, c, cl->name, s);
					break;
				}
			}

			if (move_issued)
				Com_Printf ("WARNING: Out-of-order stringcmd '%.32s...' from %s\n", LOG_SERVER|LOG_WARNING, s, cl->name);

			interpolating = false;

#if !KINGPIN
			if (sv_interpolated_pmove->intvalue && cl->current_move.elapsed < cl->current_move.msec)
			{
				FastVectorCopy (cl->edict->s.origin, oldorigin);
				FastVectorCopy (cl->current_move.origin_end, cl->edict->s.origin);
				interpolating = true;
			}
#endif

			// Bound normal commands (MAX_STRINGCMDS), \177 control commands (MAX_CTRL_STRINGCMDS + 32/s bucket),
			// and download chunk commands (MAX_DL_STRINGCMDS per packet; governed by download rate bucket)
			if (s[0] == '\177')
			{
				if (++ctrlCmdCount <= MAX_CTRL_STRINGCMDS &&
					(NET_IsLocalHost (&cl->netchan.remote_address) ||
					SV_Sec_TokenConsume (&cl->ctrl_cmd_tokens, &cl->ctrl_cmd_last_ms, 32000u, 32000u, 1000u)))
					SV_ExecuteUserCommand (s);
			}
			else if (!strncmp (s, "nextdl2", 7) || !strncmp (s, "nextdl", 6))
			{
				if (++dlCmdCount <= MAX_DL_STRINGCMDS)
					SV_ExecuteUserCommand (s);
			}
			else if (++stringCmdCount <= MAX_STRINGCMDS)
			{
				/* Wave 2 A4: preserve strict causal ordering between queued usercmds and game stringcmds (e.g. weapon switch) */
				if (cl->cmdqueue_count > 0)
					SV_DrainClientCmdQueue (cl, NULL);
				SV_ExecuteUserCommand (s);
			}

#if !KINGPIN
			//a stringcmd messed with the origin, cancel the interpolation and let
			//it continue as normal for this move
			if (interpolating)
			{
				if (Vec_RoughCompare (cl->edict->s.origin, cl->current_move.origin_end))
				{
					FastVectorCopy (oldorigin, cl->edict->s.origin);
				}
				else
				{
					cl->current_move.elapsed = cl->current_move.msec;
				}
			}
#endif


			if (cl->state == cs_zombie)
				return;	// disconnect command
			break;

		case clc_userinfo:
			// Coalesce multiple userinfo updates within the same packet; apply latest below (never kick).
			Q_strncpy (packet_userinfo, MSG_ReadString (&net_message), sizeof(packet_userinfo) - 1);
			packet_userinfo[sizeof(packet_userinfo) - 1] = 0;
			packet_has_userinfo = true;

			if (move_issued)
				Com_Printf ("WARNING: Out-of-order userinfo from %s\n", LOG_SERVER|LOG_WARNING, cl->name);

			break;

			//FIXME: remove this?
		case clc_nop:
			break;

#if !KINGPIN
		//r1ch ************* BEGIN R1Q2 SPECIFIC ****************************
		case clc_setting:
			SV_SetClientSetting (cl);
			break;

//#ifdef _DEBUG
		case clc_multimoves:
			SV_RunMultiMoves (cl);
			break;
//#endif
		//r1ch ************* END R1Q2 SPECIFIC ****************************
#endif

		default:
			Com_Printf ("SV_ExecuteClientMessage: unknown command byte %d from %s\n", LOG_SERVER|LOG_WARNING, c, cl->name);
			SV_KickClient (cl, "unknown command byte", va("unknown command byte %d\n", c));
			return;
		}
	}

	// Apply coalesced clc_userinfo using per-client burst-8 / refill-2/s bucket (defer excess, never kick).
	if (packet_has_userinfo && cl->state > cs_zombie)
	{
		if (SV_Sec_TokenConsume (&cl->userinfo_tokens, &cl->userinfo_last_ms, 8000u, 2000u, 1000u))
		{
			cl->has_pending_userinfo = false;
			Q_strncpy (cl->userinfo, packet_userinfo, sizeof(cl->userinfo) - 1);
			cl->userinfo[sizeof(cl->userinfo) - 1] = 0;
			SV_UserinfoChanged (cl);
		}
		else
		{
			Q_strncpy (cl->pending_userinfo, packet_userinfo, sizeof(cl->pending_userinfo) - 1);
			cl->pending_userinfo[sizeof(cl->pending_userinfo) - 1] = 0;
			cl->has_pending_userinfo = true;
		}
	}
}
