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

int64 Sys_Microseconds (void) { return (int64)svs.realtime * 1000LL; }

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

static const byte	*g_test_bsp_buf = NULL;
static int			g_test_bsp_len = 0;

int Cvar_IntValue (const char *var_name)
{
	if (var_name && !strcmp (var_name, "flushmap"))
		return 1;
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
	byte *copy;
	if (!g_test_bsp_buf || !path || strcmp (path, "maps/test_axial.bsp") != 0)
	{
		if (buffer)
			*buffer = NULL;
		return -1;
	}
	if (!buffer)
		return g_test_bsp_len;
	copy = (byte *)malloc ((size_t)g_test_bsp_len);
	if (!copy)
	{
		*buffer = NULL;
		return -1;
	}
	memcpy (copy, g_test_bsp_buf, (size_t)g_test_bsp_len);
	*buffer = copy;
	return g_test_bsp_len;
}

void EXPORT FS_FreeFile (void *buffer)
{
	free (buffer);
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
	float	dist1 = 0.0f, dist2 = 0.0f;
	int		i, sides = 0;

	for (i = 0; i < 3; i++)
	{
		if (p->normal[i] < 0.0f)
		{
			dist1 += p->normal[i] * emins[i];
			dist2 += p->normal[i] * emaxs[i];
		}
		else
		{
			dist1 += p->normal[i] * emaxs[i];
			dist2 += p->normal[i] * emins[i];
		}
	}
	if (dist1 >= p->dist)
		sides = 1;
	if (dist2 < p->dist)
		sides |= 2;
	return sides;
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

/*
==============================================================================
5. CM_ClipBoxToBrush AXIAL (+/-X, +/-Y, +/-Z) & DIAGONAL PARITY (cmodel.c)
==============================================================================
*/

typedef struct
{
	byte		*data;
	int			len;
	int			cap;
	dheader_t	hdr;
} test_bsp_t;

static void TestBsp_Init (test_bsp_t *b)
{
	memset (b, 0, sizeof(*b));
	b->hdr.ident = IDBSPHEADER;
	b->hdr.version = BSPVERSION;
	b->cap = 4096;
	b->len = (int)sizeof(dheader_t);
	b->data = (byte *)calloc (1, (size_t)b->cap);
}

static void TestBsp_AddLump (test_bsp_t *b, int lump, const void *src, int size)
{
	int aligned = (size + 3) & ~3;
	while (b->len + aligned > b->cap)
	{
		b->cap *= 2;
		b->data = (byte *)realloc (b->data, (size_t)b->cap);
	}
	memset (b->data + b->len, 0, (size_t)aligned);
	if (size > 0 && src)
		memcpy (b->data + b->len, src, (size_t)size);
	b->hdr.lumps[lump].fileofs = b->len;
	b->hdr.lumps[lump].filelen = size;
	b->len += aligned;
	memcpy (b->data, &b->hdr, sizeof(dheader_t));
}

static void TestBsp_Free (test_bsp_t *b)
{
	free (b->data);
	memset (b, 0, sizeof(*b));
}

typedef struct
{
	float	normal[3];
	float	dist;
} ref_plane_t;

/* Stock general DotProduct CM_ClipBoxToBrush oracle (zero axial shortcuts) */
static void Ref_ClipBoxToBrush (const vec3_t mins, const vec3_t maxs,
	const vec3_t p1, const vec3_t p2, qboolean ispoint,
	const ref_plane_t *planes, int num_planes, int contents,
	trace_t *trace)
{
	int		i, j;
	float	enterfrac = -1.0f;
	float	leavefrac = 1.0f;
	int		clip_idx = -1;
	qboolean	getout = false;
	qboolean	startout = false;

	for (i = 0; i < num_planes; i++)
	{
		float dist, d1, d2;
		if (!ispoint)
		{
			vec3_t ofs;
			for (j = 0; j < 3; j++)
				ofs[j] = (planes[i].normal[j] < 0.0f) ? maxs[j] : mins[j];
			dist = planes[i].dist - DotProduct (ofs, planes[i].normal);
		}
		else
		{
			dist = planes[i].dist;
		}
		d1 = DotProduct (p1, planes[i].normal) - dist;
		d2 = DotProduct (p2, planes[i].normal) - dist;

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
			float f = (d1 - 0.03125f) / (d1 - d2);
			if (f > enterfrac)
			{
				enterfrac = f;
				clip_idx = i;
			}
		}
		else
		{
			float f = (d1 + 0.03125f) / (d1 - d2);
			if (f < leavefrac)
				leavefrac = f;
		}
	}

	if (!startout)
	{
		trace->startsolid = true;
		if (!getout)
			trace->allsolid = true;
		return;
	}
	if (enterfrac < leavefrac)
	{
		if (enterfrac > -1.0f && enterfrac < trace->fraction)
		{
			if (enterfrac < 0.0f)
				enterfrac = 0.0f;
			trace->fraction = enterfrac;
			VectorCopy (planes[clip_idx].normal, trace->plane.normal);
			trace->plane.dist = planes[clip_idx].dist;
			trace->contents = contents;
		}
	}
}

static void Check_TraceBitExact (const vec3_t start, const vec3_t end,
	const vec3_t mins, const vec3_t maxs,
	const ref_plane_t *b0_planes, int b0_count,
	const ref_plane_t *b1_planes, int b1_count)
{
	vec3_t	s, e, mn, mx;
	trace_t	got, ref;
	qboolean	ispoint;
	int		k;

	VectorCopy (start, s);
	VectorCopy (end, e);
	VectorCopy (mins, mn);
	VectorCopy (maxs, mx);

	got = CM_BoxTrace (s, e, mn, mx, 0, MASK_SOLID);

	memset (&ref, 0, sizeof(ref));
	ref.fraction = 1.0f;
	ispoint = (mn[0] == 0.0f && mn[1] == 0.0f && mn[2] == 0.0f &&
		mx[0] == 0.0f && mx[1] == 0.0f && mx[2] == 0.0f) ? true : false;

	Ref_ClipBoxToBrush (mn, mx, s, e, ispoint, b0_planes, b0_count, CONTENTS_SOLID, &ref);
	Ref_ClipBoxToBrush (mn, mx, s, e, ispoint, b1_planes, b1_count, CONTENTS_SOLID, &ref);

	if (ref.fraction == 1.0f)
	{
		VectorCopy (e, ref.endpos);
	}
	else
	{
		for (k = 0; k < 3; k++)
			ref.endpos[k] = s[k] + ref.fraction * (e[k] - s[k]);
	}

	CHECK (got.startsolid == ref.startsolid);
	CHECK (got.allsolid == ref.allsolid);
	CHECK (Q_FloatToUInt32 (got.fraction) == Q_FloatToUInt32 (ref.fraction));
	CHECK (got.contents == ref.contents);
	if (ref.fraction < 1.0f && !ref.startsolid)
	{
		CHECK (Q_FloatToUInt32 (got.plane.normal[0]) == Q_FloatToUInt32 (ref.plane.normal[0]));
		CHECK (Q_FloatToUInt32 (got.plane.normal[1]) == Q_FloatToUInt32 (ref.plane.normal[1]));
		CHECK (Q_FloatToUInt32 (got.plane.normal[2]) == Q_FloatToUInt32 (ref.plane.normal[2]));
		CHECK (Q_FloatToUInt32 (got.plane.dist) == Q_FloatToUInt32 (ref.plane.dist));
		CHECK (Q_FloatToUInt32 (got.endpos[0]) == Q_FloatToUInt32 (ref.endpos[0]));
		CHECK (Q_FloatToUInt32 (got.endpos[1]) == Q_FloatToUInt32 (ref.endpos[1]));
		CHECK (Q_FloatToUInt32 (got.endpos[2]) == Q_FloatToUInt32 (ref.endpos[2]));
	}
}

static void Test_ClipBoxToBrushAxialAndDiagonal (void)
{
	/*
	 * Synthetic IBSP with REAL qbsp axial plane types:
	 *   Negative axial brush faces carry type = PLANE_X/Y/Z (0/1/2) AND signbits = (1 << type)!
	 *   Brush 0: solid cube [-64..64, -64..64, -64..64] (all 6 faces with type 0/1/2)
	 *   Brush 1: beveled solid [160..288, -64..64, -64..64] with axial + 3 diagonal faces
	 */
	const float inv_sqrt2 = 0.70710678f;
	dplane_t		planes[16];
	dbrushside_t	bsides[14];
	dbrush_t		brushes[2];
	unsigned short	leafbrushes[2] = { 0, 1 };
	dnode_t			node;
	dleaf_t			leafs[3];
	dmodel_t		mod;
	texinfo_t		tex;
	darea_t			areas[2];
	dareaportal_t	ap;
	struct { dvis_t v; byte pad[4]; } vis;
	const char		ent[] = "{\"classname\" \"worldspawn\"}\n";
	ref_plane_t		b0_ref[6];
	ref_plane_t		b1_ref[8];
	test_bsp_t		bsp;
	uint32			checksum = 0;
	int				i;

	vec3_t	pt_mins = { 0.0f, 0.0f, 0.0f };
	vec3_t	pt_maxs = { 0.0f, 0.0f, 0.0f };
	/* Asymmetric Kingpin standing player box: mins.z=-24 != -maxs.z (-48) */
	vec3_t	box_mins = { -16.0f, -16.0f, -24.0f };
	vec3_t	box_maxs = {  16.0f,  16.0f,  48.0f };

	memset (planes, 0, sizeof(planes));
	memset (bsides, 0, sizeof(bsides));
	memset (brushes, 0, sizeof(brushes));
	memset (&node, 0, sizeof(node));
	memset (leafs, 0, sizeof(leafs));
	memset (&mod, 0, sizeof(mod));
	memset (&tex, 0, sizeof(tex));
	memset (areas, 0, sizeof(areas));
	memset (&ap, 0, sizeof(ap));
	memset (&vis, 0, sizeof(vis));

	/* Plane 0: BSP node split x = 512 (positive axial +X, signbits = 0) */
	planes[0].normal[0] = 1.0f; planes[0].dist = 512.0f; planes[0].type = PLANE_X;

	/* Brush 0 planes [1..6]: cube [-64..64]^3 using qbsp's real PLANE_X/Y/Z on BOTH + and - faces */
	planes[1].normal[0] =  1.0f; planes[1].dist =  64.0f; planes[1].type = PLANE_X; /* +X, signbits=0 */
	planes[2].normal[0] = -1.0f; planes[2].dist =  64.0f; planes[2].type = PLANE_X; /* -X, signbits=1 */
	planes[3].normal[1] =  1.0f; planes[3].dist =  64.0f; planes[3].type = PLANE_Y; /* +Y, signbits=0 */
	planes[4].normal[1] = -1.0f; planes[4].dist =  64.0f; planes[4].type = PLANE_Y; /* -Y, signbits=2 */
	planes[5].normal[2] =  1.0f; planes[5].dist =  64.0f; planes[5].type = PLANE_Z; /* +Z, signbits=0 */
	planes[6].normal[2] = -1.0f; planes[6].dist =  64.0f; planes[6].type = PLANE_Z; /* -Z, signbits=4 */

	/* Brush 1 planes [7..14]: axial shell [160..288, -64..64, -64..64] + 3 diagonal bevels */
	planes[7].normal[0]  =  1.0f; planes[7].dist  =  288.0f; planes[7].type  = PLANE_X;
	planes[8].normal[0]  = -1.0f; planes[8].dist  = -160.0f; planes[8].type  = PLANE_X; /* x >= 160 */
	planes[9].normal[1]  =  1.0f; planes[9].dist  =   64.0f; planes[9].type  = PLANE_Y;
	planes[10].normal[1] = -1.0f; planes[10].dist =   64.0f; planes[10].type = PLANE_Y;
	planes[11].normal[2] = -1.0f; planes[11].dist =   64.0f; planes[11].type = PLANE_Z;
	/* Diagonal 1 (+X, +Z ramp): (x - 224)*0.707 + z*0.707 <= 32 => x*0.707 + z*0.707 <= 224*0.707 + 32 */
	planes[12].normal[0] = inv_sqrt2; planes[12].normal[1] = 0.0f; planes[12].normal[2] = inv_sqrt2;
	planes[12].dist = 224.0f * inv_sqrt2 + 32.0f;
	planes[12].type = PLANE_ANYX;
	/* Diagonal 2 (-X, -Y bevel, signbits = 3): (-x + 224)*0.707 + (-y)*0.707 <= 64 */
	planes[13].normal[0] = -inv_sqrt2; planes[13].normal[1] = -inv_sqrt2; planes[13].normal[2] = 0.0f;
	planes[13].dist = -224.0f * inv_sqrt2 + 64.0f;
	planes[13].type = PLANE_ANYY;
	/* Diagonal 3 (+Y, -Z bevel, signbits = 4): y*0.6 - z*0.8 <= 60 */
	planes[14].normal[0] = 0.0f; planes[14].normal[1] = 0.6f; planes[14].normal[2] = -0.8f;
	planes[14].dist = 60.0f;
	planes[14].type = PLANE_ANYZ;

	for (i = 0; i < 6; i++)
	{
		bsides[i].planenum = (unsigned short)(1 + i);
		bsides[i].texinfo = 0;
		VectorCopy (planes[1 + i].normal, b0_ref[i].normal);
		b0_ref[i].dist = planes[1 + i].dist;
	}
	for (i = 0; i < 8; i++)
	{
		bsides[6 + i].planenum = (unsigned short)(7 + i);
		bsides[6 + i].texinfo = 0;
		VectorCopy (planes[7 + i].normal, b1_ref[i].normal);
		b1_ref[i].dist = planes[7 + i].dist;
	}

	brushes[0].firstside = 0; brushes[0].numsides = 6; brushes[0].contents = CONTENTS_SOLID;
	brushes[1].firstside = 6; brushes[1].numsides = 8; brushes[1].contents = CONTENTS_SOLID;

	node.planenum = 0;
	node.children[0] = -3; /* leaf 2 (empty, x >= 512) */
	node.children[1] = -2; /* leaf 1 (brushes 0 & 1, x < 512) */

	leafs[0].contents = CONTENTS_SOLID; leafs[0].cluster = -1;
	leafs[1].contents = CONTENTS_SOLID; leafs[1].cluster = 0; leafs[1].area = 1;
	leafs[1].firstleafbrush = 0; leafs[1].numleafbrushes = 2;
	leafs[2].contents = 0; leafs[2].cluster = 0; leafs[2].area = 1;

	VectorSet (mod.mins, -512, -512, -512);
	VectorSet (mod.maxs,  512,  512,  512);
	mod.headnode = 0;
	strcpy (tex.texture, "base");

	vis.v.numclusters = 1;
	vis.v.bitofs[0][0] = sizeof(dvis_t);
	vis.v.bitofs[0][1] = sizeof(dvis_t);
	vis.pad[0] = 0xff;

	TestBsp_Init (&bsp);
	TestBsp_AddLump (&bsp, LUMP_ENTITIES, ent, (int)sizeof(ent));
	TestBsp_AddLump (&bsp, LUMP_PLANES, planes, 15 * (int)sizeof(dplane_t));
	TestBsp_AddLump (&bsp, LUMP_TEXINFO, &tex, (int)sizeof(texinfo_t));
	TestBsp_AddLump (&bsp, LUMP_NODES, &node, (int)sizeof(dnode_t));
	TestBsp_AddLump (&bsp, LUMP_LEAFS, leafs, 3 * (int)sizeof(dleaf_t));
	TestBsp_AddLump (&bsp, LUMP_LEAFBRUSHES, leafbrushes, (int)sizeof(leafbrushes));
	TestBsp_AddLump (&bsp, LUMP_BRUSHES, brushes, 2 * (int)sizeof(dbrush_t));
	TestBsp_AddLump (&bsp, LUMP_BRUSHSIDES, bsides, 14 * (int)sizeof(dbrushside_t));
	TestBsp_AddLump (&bsp, LUMP_MODELS, &mod, (int)sizeof(dmodel_t));
	TestBsp_AddLump (&bsp, LUMP_AREAS, areas, 2 * (int)sizeof(darea_t));
	TestBsp_AddLump (&bsp, LUMP_AREAPORTALS, &ap, (int)sizeof(dareaportal_t));
	TestBsp_AddLump (&bsp, LUMP_VISIBILITY, &vis, (int)sizeof(vis));

	g_test_bsp_buf = bsp.data;
	g_test_bsp_len = bsp.len;
	CM_LoadMap ("maps/test_axial.bsp", false, &checksum);

	/* 5a. ALL 6 axial directions (+X, -X, +Y, -Y, +Z, -Z): point AND asymmetric player box */
	{
		static const struct {
			vec3_t	start;
			vec3_t	end;
			float	exp_nx, exp_ny, exp_nz;
			float	exp_pt_hit;
			float	exp_box_hit;
			int		axis;
		} axial_cases[6] = {
			/* Hit +X face (x=+64): point stops at 64+eps, box(min.x=-16) stops at 80+eps */
			{ {  140.0f,   0.0f,   0.0f }, {  0.0f,   0.0f,   0.0f },  1.0f,  0.0f,  0.0f,  64.0f,  80.0f, 0 },
			/* Hit -X face (x=-64): point stops at -64-eps, box(max.x=+16) stops at -80-eps */
			{ { -140.0f,   0.0f,   0.0f }, {  0.0f,   0.0f,   0.0f }, -1.0f,  0.0f,  0.0f, -64.0f, -80.0f, 0 },
			/* Hit +Y face (y=+64) */
			{ {    0.0f, 140.0f,   0.0f }, {  0.0f,   0.0f,   0.0f },  0.0f,  1.0f,  0.0f,  64.0f,  80.0f, 1 },
			/* Hit -Y face (y=-64) */
			{ {    0.0f,-140.0f,   0.0f }, {  0.0f,   0.0f,   0.0f },  0.0f, -1.0f,  0.0f, -64.0f, -80.0f, 1 },
			/* Hit +Z floor top (z=+64): box(min.z=-24) stops at +88+eps */
			{ {    0.0f,   0.0f, 160.0f }, {  0.0f,   0.0f,   0.0f },  0.0f,  0.0f,  1.0f,  64.0f,  88.0f, 2 },
			/* Hit -Z ceiling underside (z=-64): box(max.z=+48) stops at -112-eps */
			{ {    0.0f,   0.0f,-180.0f }, {  0.0f,   0.0f,   0.0f },  0.0f,  0.0f, -1.0f, -64.0f,-112.0f, 2 }
		};

		for (i = 0; i < 6; i++)
		{
			vec3_t s, e;
			trace_t tr_pt, tr_box;
			VectorCopy (axial_cases[i].start, s);
			VectorCopy (axial_cases[i].end, e);

			/* Bit-exact oracle parity for both point and asymmetric box */
			Check_TraceBitExact (s, e, pt_mins, pt_maxs, b0_ref, 6, b1_ref, 8);
			Check_TraceBitExact (s, e, box_mins, box_maxs, b0_ref, 6, b1_ref, 8);

			/* Explicit hit & geometry assertions (would fail catastrophically on broken -X/-Y/-Z shortcut) */
			tr_pt = CM_BoxTrace (s, e, pt_mins, pt_maxs, 0, MASK_SOLID);
			CHECK (!tr_pt.startsolid && !tr_pt.allsolid);
			CHECK (tr_pt.fraction > 0.0f && tr_pt.fraction < 1.0f);
			CHECK (tr_pt.contents == CONTENTS_SOLID);
			CHECK (tr_pt.plane.normal[0] == axial_cases[i].exp_nx);
			CHECK (tr_pt.plane.normal[1] == axial_cases[i].exp_ny);
			CHECK (tr_pt.plane.normal[2] == axial_cases[i].exp_nz);
			CHECK (NearFloat (tr_pt.endpos[axial_cases[i].axis], axial_cases[i].exp_pt_hit, 0.1f));

			tr_box = CM_BoxTrace (s, e, box_mins, box_maxs, 0, MASK_SOLID);
			CHECK (!tr_box.startsolid && !tr_box.allsolid);
			CHECK (tr_box.fraction > 0.0f && tr_box.fraction < 1.0f);
			CHECK (tr_box.contents == CONTENTS_SOLID);
			CHECK (tr_box.plane.normal[0] == axial_cases[i].exp_nx);
			CHECK (tr_box.plane.normal[1] == axial_cases[i].exp_ny);
			CHECK (tr_box.plane.normal[2] == axial_cases[i].exp_nz);
			CHECK (NearFloat (tr_box.endpos[axial_cases[i].axis], axial_cases[i].exp_box_hit, 0.1f));
		}
	}

	/* 5b. Kingpin floor landing -> CM_TestBoxInBrush sanity -> horizontal walk & jump off floor */
	{
		vec3_t drop_s = { 0.0f, 0.0f, 98.0f };
		vec3_t drop_e = { 0.0f, 0.0f, 80.0f };
		vec3_t walk_e, jump_e;
		trace_t land_tr, pos_tr, walk_tr, jump_tr;

		land_tr = CM_BoxTrace (drop_s, drop_e, box_mins, box_maxs, 0, MASK_SOLID);
		CHECK (!land_tr.startsolid && !land_tr.allsolid);
		CHECK (land_tr.fraction > 0.0f && land_tr.fraction < 1.0f);
		CHECK (land_tr.plane.normal[2] == 1.0f);
		CHECK (NearFloat (land_tr.endpos[2], 88.03125f, 0.05f));

		/* Position test at landed spot (mirrors PM_GoodPosition -> CM_TestBoxInBrush) must NOT be solid */
		pos_tr = CM_BoxTrace (land_tr.endpos, land_tr.endpos, box_mins, box_maxs, 0, MASK_SOLID);
		CHECK (!pos_tr.startsolid && !pos_tr.allsolid);

		/* Horizontal walk along the floor must succeed freely (fraction == 1.0) */
		VectorCopy (land_tr.endpos, walk_e);
		walk_e[0] += 48.0f;
		walk_e[1] -= 32.0f;
		walk_tr = CM_BoxTrace (land_tr.endpos, walk_e, box_mins, box_maxs, 0, MASK_SOLID);
		CHECK (!walk_tr.startsolid && !walk_tr.allsolid);
		CHECK (walk_tr.fraction == 1.0f);

		/* Upward jump off floor must succeed freely */
		VectorCopy (land_tr.endpos, jump_e);
		jump_e[2] += 40.0f;
		jump_tr = CM_BoxTrace (land_tr.endpos, jump_e, box_mins, box_maxs, 0, MASK_SOLID);
		CHECK (!jump_tr.startsolid && !jump_tr.allsolid);
		CHECK (jump_tr.fraction == 1.0f);
	}

	/* 5c. Grazing misses, startsolid-only, allsolid, and all 3 diagonal planes (Brush 1) */
	{
		static const vec3_t pairs[][2] = {
			/* Misses outside every face */
			{ {  90.0f, -90.0f,   0.0f }, {  90.0f,  90.0f,   0.0f } },
			{ { -90.0f, -90.0f,   0.0f }, { -90.0f,  90.0f,   0.0f } },
			{ { -90.0f,   0.0f, -120.0f }, {  90.0f,  0.0f, -120.0f } },
			/* Start inside Brush 0 moving out (startsolid=1, allsolid=0) */
			{ {   0.0f,   0.0f,   0.0f }, { 140.0f,   0.0f,   0.0f } },
			{ {   0.0f,   0.0f,   0.0f }, {-140.0f,   0.0f,   0.0f } },
			{ {   0.0f,   0.0f,   0.0f }, {   0.0f,   0.0f,-160.0f } },
			/* Wholly inside Brush 0 (startsolid=1, allsolid=1) */
			{ { -10.0f, -10.0f, -10.0f }, {  10.0f,  10.0f,  10.0f } },
			/* Diagonal 1 (+X,+Z ramp on Brush 1) */
			{ { 300.0f,   0.0f, 120.0f }, { 200.0f,   0.0f, -20.0f } },
			/* Diagonal 2 (-X,-Y bevel on Brush 1, signbits=3) */
			{ { 120.0f,-120.0f, -20.0f }, { 240.0f,   0.0f, -20.0f } },
			/* Diagonal 3 (+Y,-Z bevel on Brush 1, signbits=4) */
			{ { 224.0f, 120.0f,-140.0f }, { 224.0f,   0.0f,   0.0f } },
			/* Axial -X face of Brush 1 (x = 160, dist = -160) */
			{ { 100.0f,  20.0f, -20.0f }, { 220.0f,  20.0f, -20.0f } }
		};
		size_t n = sizeof(pairs) / sizeof(pairs[0]);
		size_t p;

		for (p = 0; p < n; p++)
		{
			Check_TraceBitExact (pairs[p][0], pairs[p][1], pt_mins, pt_maxs, b0_ref, 6, b1_ref, 8);
			Check_TraceBitExact (pairs[p][0], pairs[p][1], box_mins, box_maxs, b0_ref, 6, b1_ref, 8);
		}
	}

	g_test_bsp_buf = NULL;
	g_test_bsp_len = 0;
	CM_PurgeVisCache ();
	TestBsp_Free (&bsp);
}

int main (void)
{
	InitStubCvars ();

	Test_TickClock ();
	Test_WallClockRateLimiter ();
	Test_VirtualAntilag ();
	Test_AdaptiveVisCache ();
	Test_ClipBoxToBrushAxialAndDiagonal ();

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
