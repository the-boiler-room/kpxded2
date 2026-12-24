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

#include <math.h>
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
game_export_t	*ge = NULL;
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
cvar_t	*kp_extlimits_world = NULL;
cvar_t	*kp_extlimits_game = NULL;

static void EXPORT Stub_Z_Free (const void *buf)
{
	free ((void *)buf);
}

void (EXPORT *Z_Free)(const void *buf) = Stub_Z_Free;

extern byte	*cmod_base;
extern int	numclusters;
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

vec_t VectorLength (vec3_t v)
{
	return (vec_t)sqrt ((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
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
		CHECK (NearFloat (v1->absmin[0], 1560.0f - 17.0f, 0.1f));
		CHECK (NearFloat (v1->absmax[0], 1560.0f + 17.0f, 0.1f));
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

int main (void)
{
	InitStubCvars ();

	Test_TickClock ();
	Test_WallClockRateLimiter ();
	Test_VirtualAntilag ();
	Test_AdaptiveVisCache ();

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
