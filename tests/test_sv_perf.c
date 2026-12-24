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
 * tests/test_sv_perf.c -- standalone C unit test for kpded2-optimized
 *                         performance, timing, virtual antilag, rate limiter,
 *                         and <=512KB adaptive PVS/PHS cache invariants.
 *
 * Build (Win32 MSVC x86):
 *   cl /nologo /W3 /WX /O2 /I. /Izlib /DKINGPIN /DDEDICATED_ONLY /DWIN32 /DNDEBUG \
 *      tests/test_sv_perf.c server/sv_antilag.c qcommon/cmodel.c /Fe:test_sv_perf.exe
 *
 * Build (Linux GCC -m32):
 *   gcc -m32 -std=gnu99 -O2 -Wall -Wextra -Werror -I. -DKINGPIN -DDEDICATED_ONLY -DLINUX -DNDEBUG \
 *      tests/test_sv_perf.c server/sv_antilag.c qcommon/cmodel.c -o test_sv_perf -lm
 */

#include "../server/server.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
==============================================================================
MINIMAL ENGINE STUBS FOR STANDALONE LINKING (sv_antilag.c + cmodel.c)
==============================================================================
*/

server_static_t	svs;
server_t		sv;
client_t		*sv_thinking_client = NULL;
unsigned int	curtime = 1000u;
vec3_t			vec3_origin = { 0.0f, 0.0f, 0.0f };

static cvar_t	cvar_maxclients_val;
static cvar_t	cvar_sv_fps_val;
static cvar_t	cvar_sv_antilag_val;
static cvar_t	cvar_map_noareas_val;
static cvar_t	cvar_developer_val;

cvar_t	*maxclients = &cvar_maxclients_val;
cvar_t	*sv_fps = &cvar_sv_fps_val;
cvar_t	*sv_antilag = &cvar_sv_antilag_val;
cvar_t	*developer = &cvar_developer_val;

static void EXPORT Stub_Z_Free (const void *buf)
{
	free ((void *)buf);
}

void (EXPORT *Z_Free)(const void *buf) = Stub_Z_Free;

extern byte	*cmod_base;
extern int	numclusters;
void CMod_LoadSurfaces (lump_t *l);
void CMod_LoadPlanes (lump_t *l);
void CMod_LoadBrushSides (lump_t *l);
void CMod_LoadBrushes (lump_t *l);
void CMod_LoadLeafBrushes (lump_t *l);
void CMod_LoadLeafs (lump_t *l);
void CMod_LoadNodes (lump_t *l);
void CMod_LoadVisibility (lump_t *l);

static void InitStubCvars (void)
{
	memset (&cvar_maxclients_val, 0, sizeof(cvar_maxclients_val));
	cvar_maxclients_val.name = "maxclients";
	cvar_maxclients_val.string = "16";
	cvar_maxclients_val.intvalue = 16;
	cvar_maxclients_val.value = 16.0f;

	memset (&cvar_sv_fps_val, 0, sizeof(cvar_sv_fps_val));
	cvar_sv_fps_val.name = "sv_fps";
	cvar_sv_fps_val.string = "40";
	cvar_sv_fps_val.intvalue = 40;
	cvar_sv_fps_val.value = 40.0f;

	memset (&cvar_sv_antilag_val, 0, sizeof(cvar_sv_antilag_val));
	cvar_sv_antilag_val.name = "sv_antilag";
	cvar_sv_antilag_val.string = "500";
	cvar_sv_antilag_val.intvalue = 500;
	cvar_sv_antilag_val.value = 500.0f;

	memset (&cvar_map_noareas_val, 0, sizeof(cvar_map_noareas_val));
	cvar_map_noareas_val.name = "map_noareas";
	cvar_map_noareas_val.string = "0";
	cvar_map_noareas_val.intvalue = 0;
	cvar_map_noareas_val.value = 0.0f;
}

cvar_t *Cvar_Get (const char *var_name, const char *var_value, int flags)
{
	(void)var_name;
	(void)var_value;
	(void)flags;
	return &cvar_map_noareas_val;
}

NORETURN void EXPORT Com_Error (int code, const char *fmt, ...)
{
	va_list ap;
	va_start (ap, fmt);
	fprintf (stderr, "Com_Error(%d): ", code);
	vfprintf (stderr, fmt, ap);
	fprintf (stderr, "\n");
	va_end (ap);
	exit (2);
}

void Com_Printf (const char *fmt, int level, ...)
{
	(void)fmt;
	(void)level;
}

void _Com_DPrintf (const char *fmt, ...)
{
	(void)fmt;
}

int Cvar_IntValue (const char *var_name)
{
	(void)var_name;
	return 0;
}

void FS_FlushCache (void)
{
}

int Com_sprintf (char *dest, int size, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start (ap, fmt);
	n = vsnprintf (dest, (size_t)size, fmt, ap);
	va_end (ap);
	return n;
}

int EXPORT FS_LoadFile (const char *path, void **buffer)
{
	(void)path;
	if (buffer)
		*buffer = NULL;
	return -1;
}

void EXPORT FS_FreeFile (void *buffer)
{
	(void)buffer;
}

void EXPORT FS_Read (void *buffer, int len, FILE *f)
{
	(void)buffer;
	(void)len;
	(void)f;
}

int EXPORT FS_FOpenFile (const char *filename, FILE **file, handlestyle_t openHandle, qboolean *closeHandle)
{
	(void)filename;
	(void)openHandle;
	if (file)
		*file = NULL;
	if (closeHandle)
		*closeHandle = false;
	return -1;
}

void EXPORT FS_FCloseFile (FILE *f)
{
	(void)f;
}

uint32 Com_BlockChecksum (void *buffer, int length)
{
	(void)buffer;
	(void)length;
	return 0;
}

void AngleVectors (vec3_t angles, vec3_t forward, vec3_t right, vec3_t up)
{
	(void)angles;
	if (forward) { forward[0] = 1.0f; forward[1] = 0.0f; forward[2] = 0.0f; }
	if (right)   { right[0]   = 0.0f; right[1]   = 1.0f; right[2]   = 0.0f; }
	if (up)      { up[0]      = 0.0f; up[1]      = 0.0f; up[2]      = 1.0f; }
}

int EXPORT BoxOnPlaneSide (vec3_t emins, vec3_t emaxs, struct cplane_s *p)
{
	(void)emins;
	(void)emaxs;
	(void)p;
	return 3;
}

/*
==============================================================================
TEST HARNESS MACROS
==============================================================================
*/

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(expr) do { \
	g_checks++; \
	if (!(expr)) { \
		fprintf (stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
		g_failures++; \
	} \
} while (0)

static qboolean IsFiniteFloat (float f)
{
	uint32 bits = Q_FloatToUInt32 (f);
	return (bits & 0x7F800000u) != 0x7F800000u;
}

static qboolean NearFloat (float a, float b, float eps)
{
	float d = a - b;
	if (d < 0.0f)
		d = -d;
	return d <= eps;
}

/*
==============================================================================
1. RATIONAL MICROSECOND TICK CLOCK (10, 20, 30, 40, 60 Hz) & PID STAGGER
==============================================================================
*/

static void Test_TickClock (void)
{
	static const int rates[] = { 10, 20, 30, 40, 60 };
	size_t r;

	for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
	{
		int fps = rates[r];
		int64 tick_us = 1000000LL / fps;
		sv_tick_clock_t clk;
		int64 start_us = 5000000LL;
		int64 prev_deadline;
		int t;
		int total_ticks = fps * 10; /* 10 full seconds */

		SV_TickClock_Reset (&clk, start_us, fps, 12345u);
		CHECK (clk.fps == fps);
		CHECK (clk.phase_us >= 0 && clk.phase_us < tick_us);
		CHECK (clk.base_us == start_us + clk.phase_us);
		CHECK (SV_TickClock_DeadlineUs (&clk) == clk.base_us);

		prev_deadline = SV_TickClock_DeadlineUs (&clk);
		for (t = 1; t <= total_ticks; t++)
		{
			int64 due = SV_TickClock_DeadlineUs (&clk);
			CHECK (SV_TickClock_RemainingUs (&clk, due - 500LL) == 500LL);
			CHECK (SV_TickClock_RemainingUs (&clk, due) == 0LL);
			CHECK (SV_TickClock_RemainingUs (&clk, due + 250LL) == 0LL);

			SV_TickClock_Advance (&clk, due);
			{
				int64 next_due = SV_TickClock_DeadlineUs (&clk);
				int64 step = next_due - prev_deadline;
				CHECK (step >= tick_us && step <= tick_us + 1LL);
				prev_deadline = next_due;
			}
		}

		/* Exact zero drift over 10 full seconds (even for 30 Hz and 60 Hz!) */
		CHECK (SV_TickClock_DeadlineUs (&clk) - clk.base_us == 10000000LL);

		/* Stall recovery (> 2 ticks late snaps base cleanly without catch-up storm) */
		{
			int64 stalled_now = SV_TickClock_DeadlineUs (&clk) + tick_us * 5;
			SV_TickClock_Advance (&clk, stalled_now);
			CHECK (clk.base_us == stalled_now);
			CHECK (clk.tick_index == 1);
			CHECK (SV_TickClock_DeadlineUs (&clk) == stalled_now + tick_us);
		}
	}

	/* Invalid fps <= 0 falls back safely to 10 Hz */
	{
		sv_tick_clock_t clk;
		SV_TickClock_Reset (&clk, 1000000LL, 0, 77u);
		CHECK (clk.fps == 10);
		CHECK (clk.phase_us >= 0 && clk.phase_us < 100000LL);
		SV_TickClock_Reset (&clk, 1000000LL, -20, 77u);
		CHECK (clk.fps == 10);
	}

	/* PID phase staggering distributes across distinct buckets for 64 PIDs */
	{
		int buckets[10];
		int used = 0;
		uint32 pid;
		memset (buckets, 0, sizeof(buckets));
		for (pid = 1000u; pid < 1064u; pid++)
		{
			int64 ph = SV_TickClock_PidPhaseUs (10, pid);
			int b = (int)(ph / 10000LL);
			CHECK (ph >= 0 && ph < 100000LL);
			CHECK (b >= 0 && b < 10);
			buckets[b]++;
		}
		for (pid = 0; pid < 10u; pid++)
		{
			if (buckets[pid] > 0)
				used++;
		}
		CHECK (used >= 7);
	}

	/* Post-idle / map-change reset preserves PID phase stagger and schedules first tick within < 1 tick */
	{
		static const int post_idle_fps[] = { 10, 20, 30, 40 };
		size_t fi;
		for (fi = 0; fi < sizeof(post_idle_fps) / sizeof(post_idle_fps[0]); fi++)
		{
			int fps = post_idle_fps[fi];
			int64 tick_us = 1000000LL / fps;
			int64 wake_us = 90000000LL;
			uint32 pid = 4242u;
			int64 expected_phase = SV_TickClock_PidPhaseUs (fps, pid);
			sv_tick_clock_t clk;
			int64 first_wait;

			SV_TickClock_Reset (&clk, wake_us, fps, pid);
			first_wait = SV_TickClock_RemainingUs (&clk, wake_us);
			CHECK (clk.phase_us == expected_phase);
			CHECK (clk.base_us == wake_us + expected_phase);
			CHECK (clk.tick_index == 0);
			/* Strictly less than 1 full tick (no 2-tick double-reset penalty on idle wakeup!) */
			CHECK (first_wait == expected_phase);
			CHECK (first_wait >= 0 && first_wait < tick_us);
			/* After firing at deadline, subsequent tick advances cleanly by 1 rational tick */
			SV_TickClock_Advance (&clk, wake_us + expected_phase);
			CHECK (SV_TickClock_DeadlineUs (&clk) == wake_us + expected_phase + tick_us);
		}
	}
}

/*
==============================================================================
2. WALL-CLOCK TOKEN-BUCKET SV_RateDrop ACROSS rate 4000..99000 & sv_fps 10..40
==============================================================================
*/

static void Test_WallClockRateLimiter (void)
{
	static const int test_rates[] = { 4000, 15000, 25000, 99000 };
	static const int test_fps[]   = { 10, 20, 30, 40 };
	size_t ri, fi;

	/* Proportional burst clamp(rate / 5, 1400, 4096) */
	CHECK (SV_RateBucket_Burst (1000) == 1400);
	CHECK (SV_RateBucket_Burst (4000) == 1400);
	CHECK (SV_RateBucket_Burst (7000) == 1400);
	CHECK (SV_RateBucket_Burst (15000) == 3000);
	CHECK (SV_RateBucket_Burst (20480) == 4096);
	CHECK (SV_RateBucket_Burst (25000) == 4096);
	CHECK (SV_RateBucket_Burst (99000) == 4096);

	/* Sustained throughput stays within budget regardless of sv_fps (10/20/30/40 Hz) */
	for (ri = 0; ri < sizeof(test_rates) / sizeof(test_rates[0]); ri++)
	{
		int rate = test_rates[ri];
		for (fi = 0; fi < sizeof(test_fps) / sizeof(test_fps[0]); fi++)
		{
			int fps = test_fps[fi];
			int total_ticks = fps * 10; /* 10 simulated seconds */
			int pkt_bytes = 500;
			int sent_bytes = 0;
			int dropped = 0;
			int t;
			client_t cl;
			int64 t0 = 1000000LL;
			int max_demand = total_ticks * pkt_bytes;
			int expected_bytes;
			int burst = SV_RateBucket_Burst (rate);

			memset (&cl, 0, sizeof(cl));
			cl.rate = rate;

			for (t = 0; t < total_ticks; t++)
			{
				int64 now_us = t0 + ((int64)t * 1000000LL) / fps;
				if (!SV_RateBucket_ShouldDrop (&cl, now_us))
				{
					SV_RateBucket_Debit (&cl, pkt_bytes, now_us);
					sent_bytes += pkt_bytes;
				}
				else
				{
					dropped++;
				}
			}

			if (max_demand <= rate * 10)
			{
				/* Demand below rate: 0 drops, all packets sent */
				CHECK (dropped == 0);
				CHECK (sent_bytes == max_demand);
			}
			else
			{
				/* Demand exceeds rate: sustained bytes match rate*10 + initial burst within 1 packet */
				expected_bytes = rate * 10 + burst;
				CHECK (dropped > 0);
				CHECK (cl.surpressCount == dropped);
				CHECK (sent_bytes >= rate * 10 - pkt_bytes);
				CHECK (sent_bytes <= expected_bytes + pkt_bytes);
			}
		}
	}

	/* Long idle gap (> 10s) resets cleanly to full burst with no NaN/overflow */
	{
		client_t cl;
		memset (&cl, 0, sizeof(cl));
		cl.rate = 15000;
		CHECK (!SV_RateBucket_ShouldDrop (&cl, 1000000LL));
		SV_RateBucket_Debit (&cl, 3500, 1000000LL);
		CHECK (SV_RateBucket_ShouldDrop (&cl, 1001000LL));
		CHECK (!SV_RateBucket_ShouldDrop (&cl, 20000000LL));
		CHECK (NearFloat ((float)cl.rate_tokens, 3000.0f, 1.0f));
	}
}

/*
==============================================================================
3. ZERO-RELINK VIRTUAL ANTILAG & 5 SAFETY/TIMING INVARIANTS (sv_antilag.c)
==============================================================================
*/

static void Test_VirtualAntilag (void)
{
	client_t clients[4];
	edict_t edicts[5];
	struct gclient_s gclients[4];
	int i;

	memset (clients, 0, sizeof(clients));
	memset (edicts, 0, sizeof(edicts));
	memset (gclients, 0, sizeof(gclients));
	memset (&sv, 0, sizeof(sv));
	memset (&svs, 0, sizeof(svs));

	cvar_maxclients_val.intvalue = 4;
	cvar_sv_fps_val.intvalue = 40;
	cvar_sv_antilag_val.intvalue = 500;
	svs.clients = clients;

	for (i = 0; i < 4; i++)
	{
		edicts[i + 1].s.number = i + 1;
		edicts[i + 1].client = &gclients[i];
		edicts[i + 1].area.prev = &edicts[i + 1].area; /* mark linked */
		edicts[i + 1].area.next = &edicts[i + 1].area;
		edicts[i + 1].mins[0] = -16.0f; edicts[i + 1].mins[1] = -16.0f; edicts[i + 1].mins[2] = -24.0f;
		edicts[i + 1].maxs[0] =  16.0f; edicts[i + 1].maxs[1] =  16.0f; edicts[i + 1].maxs[2] =  48.0f;
		clients[i].edict = &edicts[i + 1];
	}

	AntiLag_ResetAll ();
	CHECK (!AntiLag_IsActive ());
	CHECK (NUM_ANTILAG_HISTORY == 128);

	/* Populate 160 ticks at 40 Hz (25ms/tick) to verify ring wrap around NUM_ANTILAG_HISTORY=128 */
	for (i = 1; i <= 160; i++)
	{
		sv.time = (unsigned)(i * 25);
		svs.realtime = (int)sv.time;

		/* Client 0: attacker stationary at (0,0,0) */
		edicts[1].s.origin[0] = 0.0f;
		/* Client 1: victim moving at +10 units/tick along X (0..1600) */
		edicts[2].s.origin[0] = (float)(i * 10);
		edicts[2].s.origin[1] = 100.0f;
		edicts[2].s.origin[2] = 0.0f;
		/* Client 2: unlinked/teleported at tick 150 (history time == 0) */
		edicts[3].s.origin[0] = 500.0f;
		if (i == 150)
			edicts[3].s.event = EV_PLAYER_TELEPORT;
		else
			edicts[3].s.event = 0;

		AntiLag_Update ();
	}

	/* 3a. Normal rewind by 100ms (4 ticks back: t=4000 -> 3900 => victim x=1560) */
	clients[0].antilag_time = 3900;
	AntiLag_Start (&edicts[1], false);
	CHECK (AntiLag_IsActive ());
	{
		const antilag_virtual_t *v0 = AntiLag_GetVirtualClient (0);
		const antilag_virtual_t *v1 = AntiLag_GetVirtualClient (1);
		CHECK (v0 != NULL && !v0->active); /* attacker itself is never shifted */
		CHECK (v1 != NULL && v1->active && !v1->hidden);
		CHECK (NearFloat (v1->origin[0], 1560.0f, 0.1f));
		CHECK (NearFloat (v1->origin[1], 100.0f, 0.1f));
		CHECK (NearFloat (v1->origin[2], 0.0f, 0.1f));
		CHECK (NearFloat (v1->absmin[0], 1560.0f - 17.0f, 0.1f));
		CHECK (NearFloat (v1->absmin[1],  100.0f - 17.0f, 0.1f));
		CHECK (NearFloat (v1->absmin[2],    0.0f - 25.0f, 0.1f));
		CHECK (NearFloat (v1->absmax[0], 1560.0f + 17.0f, 0.1f));
		CHECK (NearFloat (v1->absmax[1],  100.0f + 17.0f, 0.1f));
		CHECK (NearFloat (v1->absmax[2],    0.0f + 49.0f, 0.1f));
		/* Live edict origin was NOT mutated (zero-relink guarantee!) */
		CHECK (NearFloat (edicts[2].s.origin[0], 1600.0f, 0.01f));

		/* AntiLag_Finish computes antilag_lastdelta = live - rewound = +40 on X */
		{
			trace_t tr;
			memset (&tr, 0, sizeof(tr));
			tr.ent = &edicts[2];
			AntiLag_Finish (&tr);
			CHECK (!AntiLag_IsActive ());
			CHECK (NearFloat (sv.antilag_lastdelta[0], 40.0f, 0.1f));
			CHECK (NearFloat (sv.antilag_lastdelta[1], 0.0f, 0.1f));
		}
	}

	/* 3b. history[j].time == 0 hide/skip when rewinding across teleport marker */
	clients[0].antilag_time = 3700; /* before tick 150 (3750ms) teleport reset */
	AntiLag_Start (&edicts[1], false);
	{
		const antilag_virtual_t *v2 = AntiLag_GetVirtualClient (2);
		CHECK (v2 != NULL && v2->active && v2->hidden);
	}
	AntiLag_Finish (NULL);

	/* 3c. CLSET_FPS == 0 div-by-zero guard under useping=true */
	clients[0].settings[CLSET_FPS] = 0;
	clients[0].ping = 100;
	clients[0].antilag_time = 3900;
	AntiLag_Start (&edicts[1], true);
	CHECK (AntiLag_IsActive ());
	{
		const antilag_virtual_t *v1 = AntiLag_GetVirtualClient (1);
		/* useping with CLSET_FPS==0 falls back to sv_fps=40 => 100 + 25 = 125ms back => t=3875 => x=1550 */
		CHECK (v1 != NULL && v1->active && !v1->hidden);
		CHECK (IsFiniteFloat (v1->origin[0]));
		CHECK (NearFloat (v1->origin[0], 1550.0f, 0.1f));
	}
	AntiLag_Finish (NULL);

	/* 3d. dt <= 0 NaN/Inf guard when two adjacent history slots share identical timestamps */
	{
		int head = clients[1].antilag_head;
		int prev = (head == 0) ? (NUM_ANTILAG_HISTORY - 1) : (head - 1);
		clients[1].antilag_history[prev].time = clients[1].antilag_history[head].time;
		clients[0].antilag_time = (int)clients[1].antilag_history[head].time;
		AntiLag_Start (&edicts[1], false);
		{
			const antilag_virtual_t *v1 = AntiLag_GetVirtualClient (1);
			CHECK (v1 != NULL && v1->active && !v1->hidden);
			CHECK (IsFiniteFloat (v1->origin[0]) && IsFiniteFloat (v1->origin[1]) && IsFiniteFloat (v1->origin[2]));
			CHECK (IsFiniteFloat (v1->mins[0]) && IsFiniteFloat (v1->maxs[2]));
		}
		AntiLag_Finish (NULL);
	}

	/* 3e. Live-head interpolation between newest history entry (t=4000, x=1600) and live edict (t=4020, x=1620) */
	{
		sv.time = 4000;
		svs.realtime = 3995; /* elapsed = 3995 - (4000 - 25) = 20ms => live_time = 4020 */
		edicts[2].s.origin[0] = 1620.0f;
		clients[0].antilag_time = 4010; /* halfway between 4000 and 4020 => x=1610 */
		AntiLag_Start (&edicts[1], false);
		{
			const antilag_virtual_t *v1 = AntiLag_GetVirtualClient (1);
			CHECK (v1 != NULL && v1->active && !v1->hidden);
			CHECK (NearFloat (v1->origin[0], 1610.0f, 0.5f));
		}
		AntiLag_Finish (NULL);
	}

	/* 3f. sv_thinking_client gate invariant (victim trace must not rewind) */
	sv_thinking_client = &clients[0];
	CHECK (sv_thinking_client->edict == &edicts[1]);
	CHECK (&edicts[2] != sv_thinking_client->edict);
	sv_thinking_client = NULL;
}

/*
==============================================================================
4. ADAPTIVE <= 512 KB PVS/PHS CACHE (qcommon/cmodel.c)
==============================================================================
*/

static int CompressVisRow (const byte *in, int rowbytes, byte *out)
{
	int i = 0, o = 0;
	while (i < rowbytes)
	{
		if (in[i] != 0)
		{
			out[o++] = in[i++];
		}
		else
		{
			int run = 1;
			while (i + run < rowbytes && in[i + run] == 0 && run < 255)
				run++;
			out[o++] = 0;
			out[o++] = (byte)run;
			i += run;
		}
	}
	return o;
}

static void FillPatternRow (byte *row, int rowbytes, int cluster, int which, int total_clusters)
{
	int b;
	memset (row, 0, (size_t)rowbytes);
	/* Sparse deterministic pattern with 3 active bits per cluster */
	for (b = 0; b < 3; b++)
	{
		int bit = (cluster * 17 + which * 53 + b * 131) % total_clusters;
		row[bit >> 3] |= (byte)(1u << (bit & 7));
	}
}

static void Test_VisCacheForSize (int nclusters, qboolean expect_flat)
{
	int rowbytes = (nclusters + 7) >> 3;
	int rowstride = ((nclusters + 31) >> 5) << 2;
	size_t header_bytes = sizeof(int) + (size_t)nclusters * 2u * sizeof(int);
	byte *lump_buf;
	byte *expected;
	dvis_t *vis;
	int cur_ofs;
	int c;
	lump_t l;
	size_t cache_bytes;

	lump_buf = (byte *)calloc (1, (size_t)MAX_MAP_VISIBILITY);
	expected = (byte *)calloc (1, (size_t)rowstride);
	CHECK (lump_buf != NULL && expected != NULL);
	if (!lump_buf || !expected)
	{
		free (lump_buf);
		free (expected);
		return;
	}

	vis = (dvis_t *)lump_buf;
	vis->numclusters = nclusters;
	cur_ofs = (int)header_bytes;

	for (c = 0; c < nclusters; c++)
	{
		int n;
		FillPatternRow (expected, rowbytes, c, DVIS_PVS, nclusters);
		vis->bitofs[c][DVIS_PVS] = cur_ofs;
		n = CompressVisRow (expected, rowbytes, lump_buf + cur_ofs);
		cur_ofs += n;

		FillPatternRow (expected, rowbytes, c, DVIS_PHS, nclusters);
		vis->bitofs[c][DVIS_PHS] = cur_ofs;
		n = CompressVisRow (expected, rowbytes, lump_buf + cur_ofs);
		cur_ofs += n;
	}

	CHECK (cur_ofs <= (int)MAX_MAP_VISIBILITY);

	CM_PurgeVisCache ();
	CHECK (CM_VisCacheBytes () == 0);

	cmod_base = lump_buf;
	numclusters = nclusters;
	l.fileofs = 0;
	l.filelen = cur_ofs;
	CMod_LoadVisibility (&l);

	/* First query lazily initializes the adaptive cache */
	{
		const byte *p0 = CM_ClusterPVS (0);
		CHECK (p0 != NULL);
	}

	cache_bytes = CM_VisCacheBytes ();
	CHECK (cache_bytes > 0);
	CHECK (cache_bytes <= 512u * 1024u);
	if (expect_flat)
		CHECK (cache_bytes == (size_t)nclusters * (size_t)rowstride * 2u);

	/* Verify bit-exact PVS & PHS output + zeroed 4-byte stride pad across sampled & colliding slots */
	for (c = 0; c < nclusters; c += (nclusters > 512 ? 31 : 1))
	{
		const byte *got_pvs;
		const byte *got_phs;
		int pad;

		FillPatternRow (expected, rowbytes, c, DVIS_PVS, nclusters);
		got_pvs = CM_ClusterPVS (c);
		CHECK (memcmp (got_pvs, expected, (size_t)rowbytes) == 0);
		for (pad = rowbytes; pad < rowstride; pad++)
			CHECK (got_pvs[pad] == 0);

		FillPatternRow (expected, rowbytes, c, DVIS_PHS, nclusters);
		got_phs = CM_ClusterPHS (c);
		CHECK (memcmp (got_phs, expected, (size_t)rowbytes) == 0);
		for (pad = rowbytes; pad < rowstride; pad++)
			CHECK (got_phs[pad] == 0);
	}

	/* Direct-mapped slot collision stress (c vs c + 128) */
	if (nclusters > 256)
	{
		int a = 5, b = 5 + 128;
		const byte *pa;
		const byte *pb;

		FillPatternRow (expected, rowbytes, a, DVIS_PVS, nclusters);
		pa = CM_ClusterPVS (a);
		CHECK (memcmp (pa, expected, (size_t)rowbytes) == 0);

		FillPatternRow (expected, rowbytes, b, DVIS_PVS, nclusters);
		pb = CM_ClusterPVS (b);
		CHECK (memcmp (pb, expected, (size_t)rowbytes) == 0);

		FillPatternRow (expected, rowbytes, a, DVIS_PVS, nclusters);
		pa = CM_ClusterPVS (a);
		CHECK (memcmp (pa, expected, (size_t)rowbytes) == 0);
	}

	/* Out-of-range clusters return clean zero row without crashing */
	{
		const byte *neg = CM_ClusterPVS (-1);
		const byte *oob = CM_ClusterPHS (nclusters);
		CHECK (neg[0] == 0 && oob[0] == 0);
	}

	/* Idle purge releases all cache memory back to 0 and re-initializes cleanly on demand */
	CM_PurgeVisCache ();
	CHECK (CM_VisCacheBytes () == 0);
	FillPatternRow (expected, rowbytes, nclusters - 1, DVIS_PVS, nclusters);
	CHECK (memcmp (CM_ClusterPVS (nclusters - 1), expected, (size_t)rowbytes) == 0);
	CHECK (CM_VisCacheBytes () > 0 && CM_VisCacheBytes () <= 512u * 1024u);
	CM_PurgeVisCache ();
	CHECK (CM_VisCacheBytes () == 0);

	free (expected);
	free (lump_buf);
}

static void Test_AdaptiveVisCache (void)
{
	/* Flat pre-decompressed mode (numclusters <= 1536 and total <= 512 KB) */
	Test_VisCacheForSize (64, true);
	Test_VisCacheForSize (512, true);
	Test_VisCacheForSize (1440, true); /* 1440 * 180 * 2 = 518,400 B <= 512 KB */
	/* Exceeds 512 KB flat budget -> direct-mapped slot cache strictly <= 512 KB */
	Test_VisCacheForSize (1536, false);
	Test_VisCacheForSize (2048, false);
	Test_VisCacheForSize (4096, false);
	Test_VisCacheForSize (8192, false);
}

/*
==============================================================================
5. CM_ClipBoxToBrush 6-FACE AXIAL (+X/-X/+Y/-Y/+Z/-Z) & DIAGONAL PARITY
==============================================================================
*/

typedef struct
{
	float	normal[3];
	float	dist;
	uint32	type;
} ref_plane_t;

static void RefClipBoxToBrush (const ref_plane_t *planes, int nplanes,
	const vec3_t mins, const vec3_t maxs, const vec3_t p1, const vec3_t p2,
	qboolean is_point, trace_t *out)
{
	int			i, j;
	float		enterfrac = -1.0f;
	float		leavefrac = 1.0f;
	qboolean	getout = false;
	qboolean	startout = false;
	const ref_plane_t *clipplane = NULL;

	memset (out, 0, sizeof(*out));
	out->fraction = 1.0f;

	for (i = 0; i < nplanes; i++)
	{
		const ref_plane_t *pl = &planes[i];
		float dist, d1, d2, f;
		vec3_t ofs;

		if (!is_point)
		{
			for (j = 0; j < 3; j++)
				ofs[j] = (pl->normal[j] < 0.0f) ? maxs[j] : mins[j];
			dist = pl->dist - DotProduct (ofs, pl->normal);
		}
		else
		{
			dist = pl->dist;
		}

		d1 = DotProduct (p1, pl->normal) - dist;
		d2 = DotProduct (p2, pl->normal) - dist;

		if (d2 > 0.0f)
			getout = true;
		if (d1 > 0.0f)
			startout = true;
		if (d1 > 0.0f && d2 >= d1)
			return;
		if (d1 <= 0.0f && d2 <= 0.0f)
			continue;

		if (d1 > d2)
		{
			f = (d1 - 0.03125f) / (d1 - d2);
			if (f > enterfrac)
			{
				enterfrac = f;
				clipplane = pl;
			}
		}
		else
		{
			f = (d1 + 0.03125f) / (d1 - d2);
			if (f < leavefrac)
				leavefrac = f;
		}
	}

	if (!startout)
	{
		out->startsolid = true;
		if (!getout)
			out->allsolid = true;
		return;
	}
	if (enterfrac < leavefrac && enterfrac > -1.0f && enterfrac < out->fraction)
	{
		if (enterfrac < 0.0f)
			enterfrac = 0.0f;
		out->fraction = enterfrac;
		out->contents = CONTENTS_SOLID;
		if (clipplane)
		{
			out->plane.normal[0] = clipplane->normal[0];
			out->plane.normal[1] = clipplane->normal[1];
			out->plane.normal[2] = clipplane->normal[2];
			out->plane.dist = clipplane->dist;
			out->plane.type = (byte)clipplane->type;
		}
	}
}

static void LoadSyntheticBrushBSP (const ref_plane_t *planes, int nplanes)
{
	static byte lump_buf[4096];
	dplane_t *dp;
	texinfo_t *ti;
	dbrushside_t *bs;
	dbrush_t *br;
	uint16 *lb;
	dleaf_t *lf;
	dnode_t *nd;
	lump_t l;
	int i, ofs = 0;

	memset (lump_buf, 0, sizeof(lump_buf));
	cmod_base = lump_buf;

	/* 1. Surfaces (1 solid surface) */
	ti = (texinfo_t *)(lump_buf + ofs);
	strcpy (ti[0].texture, "test_solid");
	l.fileofs = ofs;
	l.filelen = (int)sizeof(texinfo_t);
	CMod_LoadSurfaces (&l);
	ofs += (l.filelen + 15) & ~15;

	/* 2. Planes: nplanes brush planes + 1 positive X root split plane far away (x = 10000) */
	dp = (dplane_t *)(lump_buf + ofs);
	for (i = 0; i < nplanes; i++)
	{
		dp[i].normal[0] = planes[i].normal[0];
		dp[i].normal[1] = planes[i].normal[1];
		dp[i].normal[2] = planes[i].normal[2];
		dp[i].dist = planes[i].dist;
		dp[i].type = planes[i].type;
	}
	dp[nplanes].normal[0] = 1.0f;
	dp[nplanes].normal[1] = 0.0f;
	dp[nplanes].normal[2] = 0.0f;
	dp[nplanes].dist = 10000.0f;
	dp[nplanes].type = PLANE_X;
	l.fileofs = ofs;
	l.filelen = (int)((size_t)(nplanes + 1) * sizeof(dplane_t));
	CMod_LoadPlanes (&l);
	ofs += (l.filelen + 15) & ~15;

	/* 3. Brush sides (referencing all nplanes) */
	bs = (dbrushside_t *)(lump_buf + ofs);
	for (i = 0; i < nplanes; i++)
	{
		bs[i].planenum = (uint16)i;
		bs[i].texinfo = 0;
	}
	l.fileofs = ofs;
	l.filelen = (int)((size_t)nplanes * sizeof(dbrushside_t));
	CMod_LoadBrushSides (&l);
	ofs += (l.filelen + 15) & ~15;

	/* 4. Brush (1 solid brush) */
	br = (dbrush_t *)(lump_buf + ofs);
	br[0].firstside = 0;
	br[0].numsides = nplanes;
	br[0].contents = CONTENTS_SOLID;
	l.fileofs = ofs;
	l.filelen = (int)sizeof(dbrush_t);
	CMod_LoadBrushes (&l);
	ofs += (l.filelen + 15) & ~15;

	/* 5. Leaf brushes (brush 0) */
	lb = (uint16 *)(lump_buf + ofs);
	lb[0] = 0;
	l.fileofs = ofs;
	l.filelen = (int)sizeof(uint16);
	CMod_LoadLeafBrushes (&l);
	ofs += (l.filelen + 15) & ~15;

	/* 6. Leafs: leaf 0 = CONTENTS_SOLID (Q2 invariant), leaf 1 = empty, leaf 2 = brush 0 */
	lf = (dleaf_t *)(lump_buf + ofs);
	lf[0].contents = CONTENTS_SOLID;
	lf[0].cluster = -1;
	lf[0].area = 0;
	lf[1].contents = 0;
	lf[1].cluster = 0;
	lf[1].area = 1;
	lf[2].contents = CONTENTS_SOLID;
	lf[2].cluster = 0;
	lf[2].area = 1;
	lf[2].firstleafbrush = 0;
	lf[2].numleafbrushes = 1;
	l.fileofs = ofs;
	l.filelen = (int)(3 * sizeof(dleaf_t));
	CMod_LoadLeafs (&l);
	ofs += (l.filelen + 15) & ~15;

	/* 7. Single BSP node splitting at x=10000: front=leaf 1 (empty), back=leaf 2 (brush 0) */
	nd = (dnode_t *)(lump_buf + ofs);
	nd[0].planenum = nplanes;
	nd[0].children[0] = -2; /* leaf 1 (empty) */
	nd[0].children[1] = -3; /* leaf 2 (our brush!) */
	l.fileofs = ofs;
	l.filelen = (int)sizeof(dnode_t);
	CMod_LoadNodes (&l);
}

static void VerifyBrushTraces (const ref_plane_t *planes, int nplanes,
	const float (*rays)[6], int nrays)
{
	static const vec3_t pmins = { -16.0f, -16.0f, -24.0f };
	static const vec3_t pmaxs = {  16.0f,  16.0f,  48.0f };
	static const vec3_t zvec  = {   0.0f,   0.0f,   0.0f };
	int r, mode;

	LoadSyntheticBrushBSP (planes, nplanes);

	for (r = 0; r < nrays; r++)
	{
		for (mode = 0; mode < 2; mode++)
		{
			vec3_t start, end, mins, maxs;
			trace_t got, ref;
			qboolean is_point = (mode == 0);

			start[0] = rays[r][0]; start[1] = rays[r][1]; start[2] = rays[r][2];
			end[0]   = rays[r][3]; end[1]   = rays[r][4]; end[2]   = rays[r][5];
			if (is_point)
			{
				VectorCopy (zvec, mins);
				VectorCopy (zvec, maxs);
			}
			else
			{
				VectorCopy (pmins, mins);
				VectorCopy (pmaxs, maxs);
			}

			got = CM_BoxTrace (start, end, mins, maxs, 0, CONTENTS_SOLID);
			RefClipBoxToBrush (planes, nplanes, mins, maxs, start, end, is_point, &ref);

			CHECK (got.startsolid == ref.startsolid);
			CHECK (got.allsolid == ref.allsolid);
			CHECK (Q_FloatToUInt32 (got.fraction) == Q_FloatToUInt32 (ref.fraction));
			if (ref.fraction < 1.0f && !ref.startsolid)
			{
				CHECK (got.contents == CONTENTS_SOLID);
				CHECK (Q_FloatToUInt32 (got.plane.normal[0]) == Q_FloatToUInt32 (ref.plane.normal[0]));
				CHECK (Q_FloatToUInt32 (got.plane.normal[1]) == Q_FloatToUInt32 (ref.plane.normal[1]));
				CHECK (Q_FloatToUInt32 (got.plane.normal[2]) == Q_FloatToUInt32 (ref.plane.normal[2]));
				CHECK (Q_FloatToUInt32 (got.plane.dist) == Q_FloatToUInt32 (ref.plane.dist));
			}
		}
	}
}

static void Test_ClipBoxToBrushAxial (void)
{
	/*
	 * Brush 1: Elevated floor/block at [100..228, 100..228, 200..256].
	 * Real qbsp3 axial brush-side planes have type 0..2 on BOTH positive (signbits=0)
	 * and negative (signbits=1<<type, negative dist!) faces.
	 */
	static const ref_plane_t elevated_box[6] = {
		{ {  1.0f,  0.0f,  0.0f },  228.0f, PLANE_X }, /* +X: x <= 228 */
		{ { -1.0f,  0.0f,  0.0f }, -100.0f, PLANE_X }, /* -X: x >= 100 (signbits=1!) */
		{ {  0.0f,  1.0f,  0.0f },  228.0f, PLANE_Y }, /* +Y: y <= 228 */
		{ {  0.0f, -1.0f,  0.0f }, -100.0f, PLANE_Y }, /* -Y: y >= 100 (signbits=2!) */
		{ {  0.0f,  0.0f,  1.0f },  256.0f, PLANE_Z }, /* +Z floor top: z <= 256 */
		{ {  0.0f,  0.0f, -1.0f }, -200.0f, PLANE_Z }  /* -Z underside: z >= 200 (signbits=4!) */
	};
	static const float elevated_rays[][6] = {
		/* +Z floor landing (player falling onto elevated floor!) */
		{ 164.0f, 164.0f, 340.0f, 164.0f, 164.0f, 220.0f },
		/* -Z ceiling hit (player jumping up into underside!) */
		{ 164.0f, 164.0f, 100.0f, 164.0f, 164.0f, 220.0f },
		/* +X wall approach */
		{ 300.0f, 164.0f, 228.0f, 180.0f, 164.0f, 228.0f },
		/* -X wall approach */
		{  20.0f, 164.0f, 228.0f, 150.0f, 164.0f, 228.0f },
		/* +Y wall approach */
		{ 164.0f, 300.0f, 228.0f, 164.0f, 180.0f, 228.0f },
		/* -Y wall approach */
		{ 164.0f,  20.0f, 228.0f, 164.0f, 150.0f, 228.0f },
		/* Grazing miss outside +X */
		{ 260.0f, 164.0f, 320.0f, 260.0f, 164.0f, 120.0f },
		/* Grazing miss outside -X */
		{  60.0f, 164.0f, 320.0f,  60.0f, 164.0f, 120.0f },
		/* Diagonal corner hit */
		{  40.0f,  40.0f, 340.0f, 180.0f, 180.0f, 210.0f },
		/* Start inside -> exit (+Z) */
		{ 164.0f, 164.0f, 228.0f, 164.0f, 164.0f, 350.0f },
		/* Allsolid completely inside */
		{ 164.0f, 164.0f, 228.0f, 168.0f, 168.0f, 230.0f }
	};

	/* Brush 2: Origin-straddling axial block + 45-deg non-axial bevel plane (PLANE_ANYX=3) */
	static const ref_plane_t beveled_box[7] = {
		{ {  1.0f,  0.0f,  0.0f },   64.0f, PLANE_X },
		{ { -1.0f,  0.0f,  0.0f },   64.0f, PLANE_X },
		{ {  0.0f,  1.0f,  0.0f },   64.0f, PLANE_Y },
		{ {  0.0f, -1.0f,  0.0f },   64.0f, PLANE_Y },
		{ {  0.0f,  0.0f,  1.0f },   32.0f, PLANE_Z },
		{ {  0.0f,  0.0f, -1.0f },   32.0f, PLANE_Z },
		{ {  0.70710678f, 0.0f, 0.70710678f }, 48.0f, PLANE_ANYX }
	};
	static const float beveled_rays[][6] = {
		/* Diagonal ramp face hit */
		{ 120.0f, 0.0f, 120.0f,   0.0f, 0.0f,   0.0f },
		/* +Z top */
		{ -20.0f, 0.0f, 100.0f, -20.0f, 0.0f,   0.0f },
		/* -Z bottom */
		{   0.0f, 0.0f,-120.0f,   0.0f, 0.0f,   0.0f },
		/* -X side */
		{-120.0f, 0.0f,   0.0f,   0.0f, 0.0f,   0.0f },
		/* -Y side */
		{   0.0f,-120.0f,  0.0f,  0.0f, 0.0f,   0.0f },
		/* +Y side */
		{   0.0f, 120.0f,  0.0f,  0.0f, 0.0f,   0.0f }
	};

	VerifyBrushTraces (elevated_box, 6, elevated_rays, (int)(sizeof(elevated_rays) / sizeof(elevated_rays[0])));
	VerifyBrushTraces (beveled_box, 7, beveled_rays, (int)(sizeof(beveled_rays) / sizeof(beveled_rays[0])));

	/* Sanity check: elevated +Z floor landing MUST actually hit floor (fraction < 1, normal.z == +1) */
	{
		vec3_t s = { 164.0f, 164.0f, 340.0f };
		vec3_t e = { 164.0f, 164.0f, 220.0f };
		vec3_t pmins = { -16.0f, -16.0f, -24.0f };
		vec3_t pmaxs = {  16.0f,  16.0f,  48.0f };
		trace_t tr;

		LoadSyntheticBrushBSP (elevated_box, 6);
		tr = CM_BoxTrace (s, e, pmins, pmaxs, 0, CONTENTS_SOLID);
		CHECK (!tr.startsolid && !tr.allsolid);
		CHECK (tr.fraction < 1.0f && tr.fraction > 0.0f);
		CHECK (NearFloat (tr.plane.normal[2], 1.0f, 0.0001f));
		CHECK (NearFloat (tr.endpos[2], 280.0f, 0.1f)); /* 256 + 24 = 280 */
	}
}

int main (void)
{
	InitStubCvars ();

	Test_TickClock ();
	Test_WallClockRateLimiter ();
	Test_VirtualAntilag ();
	Test_AdaptiveVisCache ();
	Test_ClipBoxToBrushAxial ();

	if (g_failures == 0)
	{
		printf ("test_sv_perf (%s): ALL %d checks PASSED\n",
#if KINGPIN
			"KINGPIN",
#else
			"Q2",
#endif
			g_checks);
		return 0;
	}

	fprintf (stderr, "test_sv_perf: %d/%d checks FAILED\n", g_failures, g_checks);
	return 1;
}
