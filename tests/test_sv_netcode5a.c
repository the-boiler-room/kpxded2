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
 * tests/test_sv_netcode5a.c -- standalone C unit test for Step 5a modules:
 *   1. GMF_KPX_ANTILAG_SCOPE MDX pose rewind + restore-before-damage (sv_antilag_ext.c)
 *   2. Moving SOLID_BSP bmodel 128-frame virtual rewind (sv_antilag_ext.c)
 *   3. sv_antilag_cover_grace_ms default-off & opt-in MASK_SHOT/alpha behavior
 *   4. sv_httpdl URL, anti-SSRF, path, SHA-256 & \x7Fp httpdl framing (sv_httpdl.c)
 *   5. pm_rules_mask bit-exact pmove.c parity (qcommon/pmove.c + pmove_rules.h)
 *
 * Build (Win32 MSVC x86):
 *   cl /nologo /W3 /WX /O2 /I. /Izlib /DKINGPIN /DDEDICATED_ONLY /DWIN32 /DNDEBUG \
 *      /D_CRT_SECURE_NO_WARNINGS tests/test_sv_netcode5a.c server/sv_antilag.c \
 *      server/sv_antilag_ext.c server/sv_httpdl.c qcommon/pmove.c /Fe:test_sv_netcode5a.exe
 *
 * Build (Linux GCC -m32):
 *   gcc -m32 -std=gnu99 -O2 -Wall -Wextra -Werror -I. -DKINGPIN -DDEDICATED_ONLY -DLINUX -DNDEBUG \
 *      tests/test_sv_netcode5a.c server/sv_antilag.c server/sv_antilag_ext.c \
 *      server/sv_httpdl.c qcommon/pmove.c -o test_sv_netcode5a -lm
 */

#include "../server/server.h"
#include "../server/sv_antilag_ext.h"
#include "../server/sv_httpdl.h"
#include "../qcommon/pmove_rules.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
==============================================================================
MINIMAL ENGINE STUBS FOR STANDALONE LINKING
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
static cvar_t	cvar_developer_val;
static cvar_t	cvar_pool[16];
static int		cvar_pool_used = 0;

cvar_t	*maxclients = &cvar_maxclients_val;
cvar_t	*sv_fps = &cvar_sv_fps_val;
cvar_t	*sv_antilag = &cvar_sv_antilag_val;
cvar_t	*developer = &cvar_developer_val;

int64 Sys_Microseconds (void) { return (int64)svs.realtime * 1000LL; }

static void InitStubCvars (void)
{
	cvar_pool_used = 0;
	memset (cvar_pool, 0, sizeof(cvar_pool));

	memset (&cvar_maxclients_val, 0, sizeof(cvar_maxclients_val));
	cvar_maxclients_val.name = "maxclients";
	cvar_maxclients_val.string = "4";
	cvar_maxclients_val.intvalue = 4;
	cvar_maxclients_val.value = 4.0f;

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

	memset (&cvar_developer_val, 0, sizeof(cvar_developer_val));
	cvar_developer_val.name = "developer";
	cvar_developer_val.string = "0";
}

cvar_t *Cvar_Get (const char *var_name, const char *var_value, int flags)
{
	int i;
	cvar_t *v;
	(void)flags;

	for (i = 0; i < cvar_pool_used; i++)
	{
		if (!strcmp (cvar_pool[i].name, var_name))
			return &cvar_pool[i];
	}
	v = &cvar_pool[cvar_pool_used++];
	v->name = (char *)var_name;
	v->string = (char *)var_value;
	v->value = (float)atof (var_value);
	v->intvalue = atoi (var_value);
	return v;
}

void _Com_DPrintf (const char *fmt, ...)
{
	(void)fmt;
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

vec_t VectorLength (vec3_t v)
{
	return (vec_t)sqrt ((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
}

vec_t VectorNormalize (vec3_t v)
{
	float length = (float)sqrt ((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
	if (length > 0.0f)
	{
		float ilength = 1.0f / length;
		v[0] *= ilength;
		v[1] *= ilength;
		v[2] *= ilength;
	}
	return length;
}

vec_t VectorNormalize2 (vec3_t v, vec3_t out)
{
	float length = (float)sqrt ((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
	if (length > 0.0f)
	{
		float ilength = 1.0f / length;
		out[0] = v[0] * ilength;
		out[1] = v[1] * ilength;
		out[2] = v[2] * ilength;
	}
	else
	{
		out[0] = out[1] = out[2] = 0.0f;
	}
	return length;
}

void AngleVectors (vec3_t angles, vec3_t forward, vec3_t right, vec3_t up)
{
	double angle;
	double sr, sp, sy, cr, cp, cy;

	angle = (double)angles[YAW] * (3.14159265358979323846 * 2.0 / 360.0);
	sy = sin (angle);
	cy = cos (angle);
	angle = (double)angles[PITCH] * (3.14159265358979323846 * 2.0 / 360.0);
	sp = sin (angle);
	cp = cos (angle);
	angle = (double)angles[ROLL] * (3.14159265358979323846 * 2.0 / 360.0);
	sr = sin (angle);
	cr = cos (angle);

	if (forward)
	{
		forward[0] = (float)(cp * cy);
		forward[1] = (float)(cp * sy);
		forward[2] = (float)(-sp);
	}
	if (right)
	{
		right[0] = (float)(-1.0 * sr * sp * cy + -1.0 * cr * -sy);
		right[1] = (float)(-1.0 * sr * sp * sy + -1.0 * cr * cy);
		right[2] = (float)(-1.0 * sr * cp);
	}
	if (up)
	{
		up[0] = (float)(cr * sp * cy + -sr * -sy);
		up[1] = (float)(cr * sp * sy + -sr * cy);
		up[2] = (float)(cr * cp);
	}
}

/*
==============================================================================
TEST MACROS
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

static qboolean NearF (float a, float b, float eps)
{
	float d = a - b;
	if (d < 0.0f) d = -d;
	return d <= eps;
}

static float AngleDiffDeg (float a, float b)
{
	float d = a - b;
	while (d > 180.0f) d -= 360.0f;
	while (d < -180.0f) d += 360.0f;
	return d < 0.0f ? -d : d;
}

/*
==============================================================================
1 & 2. MDX POSE REWIND SCOPE + MOVING BMODEL REWIND + RESTORE BEFORE DAMAGE
==============================================================================
*/

static void Test_MdxScopeAndMovingBmodels (void)
{
	client_t clients[4];
	static edict_t edicts[96];
	struct gclient_s gclients[4];
	game_export_t gexp;
	int i;

	memset (clients, 0, sizeof(clients));
	memset (edicts, 0, sizeof(edicts));
	memset (gclients, 0, sizeof(gclients));
	memset (&gexp, 0, sizeof(gexp));
	memset (&sv, 0, sizeof(sv));
	memset (&svs, 0, sizeof(svs));

	cvar_maxclients_val.intvalue = 4;
	cvar_sv_fps_val.intvalue = 40;
	cvar_sv_antilag_val.intvalue = 500;
	svs.clients = clients;
	gexp.edicts = edicts;
	gexp.edict_size = (int)sizeof(edict_t);
	gexp.num_edicts = 96;
	gexp.max_edicts = 96;
	ge = &gexp;

	AntiLagExt_Init ();
	CHECK (sv_antilag_maxms != NULL && sv_antilag_maxms->intvalue == 300);
	CHECK (sv_antilag_cover_grace_ms != NULL && sv_antilag_cover_grace_ms->intvalue == 0);
	CHECK (AntiLagExt_EffectiveLimitMs () == 300);

	for (i = 0; i < 4; i++)
	{
		edicts[i + 1].s.number = i + 1;
		edicts[i + 1].inuse = true;
		edicts[i + 1].solid = SOLID_BBOX;
		edicts[i + 1].client = &gclients[i];
		edicts[i + 1].area.prev = &edicts[i + 1].area;
		edicts[i + 1].area.next = &edicts[i + 1].area;
		edicts[i + 1].mins[0] = -16.0f; edicts[i + 1].mins[1] = -16.0f; edicts[i + 1].mins[2] = -24.0f;
		edicts[i + 1].maxs[0] =  16.0f; edicts[i + 1].maxs[1] =  16.0f; edicts[i + 1].maxs[2] =  48.0f;
		clients[i].edict = &edicts[i + 1];
	}

	/* Edicts 5..84: 80 STATIC SOLID_BSP brushes (func_wall / closed doors with NON-ZERO origin brushes!)
	 * Must consume 0 of the 64 moving-bmodel slots and never starve higher-index moving bmodels! */
	for (i = 5; i <= 84; i++)
	{
		edicts[i].s.number = i;
		edicts[i].inuse = true;
		edicts[i].solid = SOLID_BSP;
		edicts[i].s.origin[0] = (float)(100 + i);
		edicts[i].s.origin[1] = 200.0f;
		edicts[i].s.origin[2] = 32.0f;
		edicts[i].s.angles[YAW] = 45.0f;
		edicts[i].area.prev = &edicts[i].area;
		edicts[i].area.next = &edicts[i].area;
	}

	/* Edict 85: real moving SOLID_BSP door/lift above the 80 static brushes! */
	edicts[85].s.number = 85;
	edicts[85].inuse = true;
	edicts[85].solid = SOLID_BSP;
	edicts[85].area.prev = &edicts[85].area;
	edicts[85].area.next = &edicts[85].area;

	/* Edict 90: non-player MDX bbox dummy entity for TE_BLOOD scope-hit preservation check */
	edicts[90].s.number = 90;
	edicts[90].inuse = true;

	AntiLag_ResetAll ();

	/* Run 160 ticks at 40 Hz (25ms/tick -> 4000ms total, wrapping 128-frame rings) */
	for (i = 1; i <= 160; i++)
	{
		sv.time = (unsigned)(i * 25);
		svs.realtime = (int)sv.time;

		/* Victim 1 (edict 2): moves +10u/tick on X, rotates yaw across 350 -> 10 deg, frame = i */
		edicts[2].s.origin[0] = (float)(i * 10);
		edicts[2].s.origin[1] = 200.0f;
		edicts[2].s.origin[2] = 0.0f;
		edicts[2].s.angles[YAW] = (float)((340 + (i - 150) * 4) % 360);
		if (edicts[2].s.angles[YAW] < 0.0f)
			edicts[2].s.angles[YAW] += 360.0f;
		edicts[2].s.frame = i;

		/* Victim 2 (edict 3): teleports at tick 156 (t=3900ms) */
		edicts[3].s.origin[0] = 500.0f;
		edicts[3].s.event = (i == 156) ? EV_PLAYER_TELEPORT : 0;

		/* Moving door (edict 85): rises +2u/tick on Z and rotates yaw across 355 -> 15 deg */
		edicts[85].s.origin[2] = (float)(i * 2);
		edicts[85].s.angles[YAW] = (float)((350 + (i - 155) * 4) % 360);
		if (edicts[85].s.angles[YAW] < 0.0f)
			edicts[85].s.angles[YAW] += 360.0f;
		edicts[85].absmin[2] = edicts[85].s.origin[2] - 32.0f;
		edicts[85].absmax[2] = edicts[85].s.origin[2] + 32.0f;

		AntiLag_Update ();
	}

	/* Verify sv_thinking_client guard rejects victim-initiated fire scope */
	sv_thinking_client = &clients[0];
	clients[1].antilag_time = 3900;
	CHECK (!AntiLagExt_BeginFireScope (&edicts[2], false));
	CHECK (!AntiLagExt_InFireScope ());

	/* Begin attacker fire scope rewinding 100ms (t=4000 -> 3900 = tick 156):
	 * Victim 1 live was x=1600, yaw=20, frame=160; tick 156 was x=1560, yaw=4, frame=156.
	 * Door 85 live was z=320, yaw=10; tick 156 was z=312, yaw=354. */
	clients[0].antilag_time = 3900;
	CHECK (AntiLagExt_BeginFireScope (&edicts[1], false));
	CHECK (AntiLagExt_InFireScope ());
	CHECK (AntiLagExt_ScopeRewindMs () == 100);

	/* Inside scope: victim edict's origin, angles, and frame are rewound for MDX_HitCheck! */
	CHECK (NearF (edicts[2].s.origin[0], 1560.0f, 0.1f));
	CHECK (AngleDiffDeg (edicts[2].s.angles[YAW], 4.0f) < 0.2f);
	CHECK (edicts[2].s.frame == 156);

	/* Verify TE_BLOOD scope-hit delta recording & preservation across MDX_HitCheck trace + EndFireScope */
	{
		trace_t tr_hit, tr_mdx, tr_miss;
		memset (&tr_hit, 0, sizeof(tr_hit));
		memset (&tr_mdx, 0, sizeof(tr_mdx));
		memset (&tr_miss, 0, sizeof(tr_miss));
		tr_hit.ent = &edicts[2];
		AntiLagExt_RecordScopeHit (&tr_hit, &edicts[1]);
		CHECK (sv.antilag_lastclient == 1);
		/* live (1600) - virtual (1560) = +40.0 on X */
		CHECK (NearF (sv.antilag_lastdelta[0], 40.0f, 0.1f));
		CHECK (NearF (sv.antilag_lastdelta[1], 0.0f, 0.1f));

		/* Subsequent MDX_HitCheck trace against non-player bbox edict 90 preserves lastdelta */
		tr_mdx.ent = &edicts[90];
		AntiLagExt_RecordScopeHit (&tr_mdx, &edicts[2]);
		CHECK (sv.antilag_lastclient == 1);
		CHECK (NearF (sv.antilag_lastdelta[0], 40.0f, 0.1f));

		/* Direct attacker shot missing into world (ent 0) clears lastclient/lastdelta */
		tr_miss.ent = &edicts[0];
		AntiLagExt_RecordScopeHit (&tr_miss, &edicts[1]);
		CHECK (sv.antilag_lastclient == 0);
		CHECK (NearF (sv.antilag_lastdelta[0], 0.0f, 0.01f));

		/* Re-record hit so we verify EndFireScope keeps it intact for T_Damage TE_BLOOD */
		AntiLagExt_RecordScopeHit (&tr_hit, &edicts[1]);
	}

	/* Inside scope: virtual bounds match rewound victim across ALL 3 axes (absmin & absmax!),
	 * catching any compiler SLP miscompilation of origin + maxs + 1.0f (e.g. absmax[1] == 1.0f). */
	{
		const antilag_virtual_t *sv1 = AntiLagExt_GetScopeClient (1);
		CHECK (sv1 != NULL && sv1->active && !sv1->hidden);
		CHECK (NearF (sv1->origin[0], 1560.0f, 0.1f));
		CHECK (NearF (sv1->origin[1], 200.0f, 0.1f));
		CHECK (NearF (sv1->origin[2], 0.0f, 0.1f));
		CHECK (NearF (sv1->absmin[0], 1560.0f - 16.0f - 1.0f, 0.1f));
		CHECK (NearF (sv1->absmin[1], 200.0f - 16.0f - 1.0f, 0.1f));
		CHECK (NearF (sv1->absmin[2], 0.0f - 24.0f - 1.0f, 0.1f));
		CHECK (NearF (sv1->absmax[0], 1560.0f + 16.0f + 1.0f, 0.1f));
		CHECK (NearF (sv1->absmax[1], 200.0f + 16.0f + 1.0f, 0.1f));
		CHECK (NearF (sv1->absmax[2], 0.0f + 48.0f + 1.0f, 0.1f));
	}

	/* Inside scope: ONLY moving bmodel 85 is virtually rewound; 80 static brushes (incl. non-zero origin!) consume 0 slots */
	CHECK (AntiLagExt_GetVirtualBmodelCount () == 1);
	CHECK (AntiLagExt_FindVirtualBmodel (5) == NULL);
	CHECK (AntiLagExt_FindVirtualBmodel (84) == NULL);
	{
		const antilag_bmodel_virtual_t *bv = AntiLagExt_FindVirtualBmodel (85);
		CHECK (bv != NULL && bv->active && !bv->hidden);
		CHECK (NearF (bv->origin[2], 312.0f, 0.1f));
		CHECK (AngleDiffDeg (bv->angles[YAW], 354.0f) < 0.2f);
		/* Live bmodel edict origin was NOT mutated! */
		CHECK (NearF (edicts[85].s.origin[2], 320.0f, 0.01f));
	}

	/* End scope BEFORE T_Damage: victim's exact live origin, angles, and frame MUST be restored,
	 * while sv.antilag_lastclient & sv.antilag_lastdelta stay populated for T_Damage's TE_BLOOD! */
	AntiLagExt_EndFireScope ();
	CHECK (!AntiLagExt_InFireScope ());
	CHECK (AntiLagExt_GetVirtualBmodelCount () == 0);
	CHECK (NearF (edicts[2].s.origin[0], 1600.0f, 0.01f));
	CHECK (AngleDiffDeg (edicts[2].s.angles[YAW], 20.0f) < 0.1f);
	CHECK (edicts[2].s.frame == 160);
	CHECK (sv.antilag_lastclient == 1);
	CHECK (NearF (sv.antilag_lastdelta[0], 40.0f, 0.1f));

	/* Verify Wave 2 A1 sv_antilag_maxms=300 + 25ms (1-tick interp) = 325ms fair ceiling clamps a 400ms rewind request to 325ms (t=3675 -> tick 147) */
	clients[0].antilag_time = 3600;
	CHECK (AntiLagExt_BeginFireScope (&edicts[1], false));
	CHECK (AntiLagExt_ScopeRewindMs () == 325);
	CHECK (NearF (edicts[2].s.origin[0], 1470.0f, 0.1f));
	/* Victim 2 teleported at tick 156 -> hidden at t=3750! */
	{
		const antilag_virtual_t *sv2 = AntiLagExt_GetScopeClient (2);
		CHECK (sv2 != NULL && sv2->active && sv2->hidden);
	}
	/* Moving door halfway interpolation between ticks: check bmodel interpolation at t=3987 (halfway 159..160) */
	AntiLagExt_EndFireScope ();

	AntiLagExt_RewindBmodels (3987);
	{
		const antilag_bmodel_virtual_t *bv = AntiLagExt_FindVirtualBmodel (85);
		/* tick 159: z=318, yaw=6; tick 160: z=320, yaw=10; t=3987.5 => z~319, yaw~8 */
		CHECK (bv != NULL && bv->active && !bv->hidden);
		CHECK (NearF (bv->origin[2], 319.0f, 0.15f));
		CHECK (AngleDiffDeg (bv->angles[YAW], 7.92f) < 0.25f);
	}
	AntiLagExt_ClearVirtualBmodels ();

	/* Verify neither client pose nor bmodel rewind extends into unsent live state past head snapshot (t=4000) */
	edicts[2].s.origin[0] = 1650.0f;
	edicts[85].s.origin[2] = 350.0f;
	clients[0].antilag_time = 4015;
	CHECK (AntiLagExt_BeginFireScope (&edicts[1], false));
	CHECK (NearF (edicts[2].s.origin[0], 1600.0f, 0.01f));
	{
		const antilag_bmodel_virtual_t *bv = AntiLagExt_FindVirtualBmodel (85);
		CHECK (bv != NULL && bv->active && !bv->hidden);
		CHECK (NearF (bv->origin[2], 320.0f, 0.01f));
	}
	AntiLagExt_EndFireScope ();
	edicts[2].s.origin[0] = 1600.0f;
	edicts[85].s.origin[2] = 320.0f;
	sv_thinking_client = NULL;
}

/*
==============================================================================
3. OPT-IN sv_antilag_cover_grace_ms (DEFAULT 0 OFF, MASK_SHOT + ALPHA RESPECTED)
==============================================================================
*/

static int g_mock_trace_mode = 0; /* 0=clear, 1=solid wall, 2=alpha grate then clear, 3=waist cover (torso blocked, head clear) */
static int g_mock_trace_calls = 0;

static trace_t MockCoverTrace (vec3_t start, vec3_t end, edict_t *pass)
{
	trace_t tr;
	(void)pass;
	memset (&tr, 0, sizeof(tr));
	g_mock_trace_calls++;

	if (g_mock_trace_mode == 0)
	{
		tr.fraction = 1.0f;
		VectorCopy (end, tr.endpos);
	}
	else if (g_mock_trace_mode == 1)
	{
		tr.fraction = 0.5f;
		tr.contents = CONTENTS_SOLID;
		tr.endpos[0] = (start[0] + end[0]) * 0.5f;
		tr.endpos[1] = (start[1] + end[1]) * 0.5f;
		tr.endpos[2] = (start[2] + end[2]) * 0.5f;
	}
	else if (g_mock_trace_mode == 2)
	{
		if (g_mock_trace_calls == 1)
		{
			tr.fraction = 0.4f;
#if KINGPIN
			tr.contents = CONTENTS_SOLID | CONTENTS_ALPHA;
#else
			tr.contents = CONTENTS_SOLID;
#endif
			tr.endpos[0] = start[0] + 0.4f * (end[0] - start[0]);
			tr.endpos[1] = start[1] + 0.4f * (end[1] - start[1]);
			tr.endpos[2] = start[2] + 0.4f * (end[2] - start[2]);
		}
		else
		{
			tr.fraction = 1.0f;
			VectorCopy (end, tr.endpos);
		}
	}
	else if (g_mock_trace_mode == 3)
	{
		/* Waist-high cover: z <= 30 blocked, head at z > 30 clear */
		if (end[2] <= 30.0f)
		{
			tr.fraction = 0.5f;
			tr.contents = CONTENTS_SOLID;
		}
		else
		{
			tr.fraction = 1.0f;
		}
		VectorCopy (end, tr.endpos);
	}
	return tr;
}

static void Test_CoverGrace (void)
{
	edict_t victim;
	vec3_t eye = { 0.0f, 0.0f, 36.0f };

	memset (&victim, 0, sizeof(victim));
	victim.s.number = 2;
	victim.s.origin[0] = 200.0f;
	victim.mins[0] = -16.0f; victim.mins[1] = -16.0f; victim.mins[2] = -24.0f;
	victim.maxs[0] =  16.0f; victim.maxs[1] =  16.0f; victim.maxs[2] =  48.0f;

	/* Default 0 (disabled): solid wall never triggers trace or rejects hit */
	sv_antilag_cover_grace_ms->intvalue = 0;
	g_mock_trace_mode = 1;
	g_mock_trace_calls = 0;
	CHECK (AntiLagExt_CheckCoverGrace (eye, &victim, 240, MockCoverTrace));
	CHECK (g_mock_trace_calls == 0);

	/* Opt-in 120ms: rewind 100ms <= 120ms still allowed with 0 traces */
	sv_antilag_cover_grace_ms->intvalue = 120;
	g_mock_trace_calls = 0;
	CHECK (AntiLagExt_CheckCoverGrace (eye, &victim, 100, MockCoverTrace));
	CHECK (g_mock_trace_calls == 0);

	/* Opt-in 120ms: rewind 200ms behind solid cover -> REJECTED */
	g_mock_trace_mode = 1;
	g_mock_trace_calls = 0;
	CHECK (!AntiLagExt_CheckCoverGrace (eye, &victim, 200, MockCoverTrace));
	CHECK (g_mock_trace_calls == 2); /* torso + head both checked */

	/* Opt-in 120ms: rewind 200ms through CONTENTS_ALPHA grate -> ALLOWED on Kingpin */
#if KINGPIN
	g_mock_trace_mode = 2;
	g_mock_trace_calls = 0;
	CHECK (AntiLagExt_CheckCoverGrace (eye, &victim, 200, MockCoverTrace));
	CHECK (g_mock_trace_calls == 2);
#endif

	/* Opt-in 120ms: waist-high cover (torso blocked, head peeking at z=44 clear) -> ALLOWED */
	g_mock_trace_mode = 3;
	g_mock_trace_calls = 0;
	CHECK (AntiLagExt_CheckCoverGrace (eye, &victim, 200, MockCoverTrace));

	sv_antilag_cover_grace_ms->intvalue = 0;
}

/*
==============================================================================
4. sv_httpdl STRICT URL, ANTI-SSRF, PATH & \x7Fp httpdl VALIDATION
==============================================================================
*/

static void Test_HttpDL (void)
{
	char norm[512];
	char full[512];
	char cmd[512];
	const char *good_sha = "0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef";

	SV_HttpDL_Init ();
	CHECK (sv_downloadurl != NULL && sv_downloadurl->string[0] == '\0');
	CHECK (sv_downloadurl_allow_private != NULL && sv_downloadurl_allow_private->intvalue == 0);

	/* Valid public URLs & normalization */
	CHECK (SV_HttpDL_ValidateBaseUrl ("HTTPS://dl.example.com/kingpin", false, norm, sizeof(norm)) == HTTPDL_OK);
	CHECK (strcmp (norm, "https://dl.example.com/kingpin/") == 0);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://cdn.example.org:8080/files/", false, norm, sizeof(norm)) == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://93.184.216.34/kp", false, norm, sizeof(norm)) == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://[2606:2800:220:1::1]/kp", false, norm, sizeof(norm)) == HTTPDL_OK);

	/* Disallowed schemes, credentials, queries, fragments, control chars, bad ports */
	CHECK (SV_HttpDL_ValidateBaseUrl ("", false, norm, sizeof(norm)) == HTTPDL_ERR_EMPTY);
	CHECK (SV_HttpDL_ValidateBaseUrl ("ftp://dl.example.com/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_SCHEME);
	CHECK (SV_HttpDL_ValidateBaseUrl ("file:///etc/passwd", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_SCHEME);
	CHECK (SV_HttpDL_ValidateBaseUrl ("javascript:alert(1)", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_SCHEME);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://user:pass@dl.example.com/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_USERINFO);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp/?a=1", false, norm, sizeof(norm)) == HTTPDL_ERR_QUERY_OR_FRAG);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp/#top", false, norm, sizeof(norm)) == HTTPDL_ERR_QUERY_OR_FRAG);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp;quit\n", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_CHAR);
	/* Reject '$' (Quake 2 / Kingpin Cbuf_Execute $cvar macro exfiltration prevention) */
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://evil.example/$rcon_password/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_CHAR);
	CHECK (!SV_HttpDL_FormatBaseDirective ("https://evil.example/$rcon_password/", false, cmd, sizeof(cmd)));
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://dl.example.com:0/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_PORT);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://dl.example.com:70000/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_PORT);
	CHECK (SV_HttpDL_ValidateBaseUrl ("https://dl.example.com/kp/../etc/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_PATH);

	/* Anti-SSRF blocks loopback, RFC1918, link-local/metadata, CGNAT, IPv6 local, obfuscated IPs */
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://localhost/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://sub.localhost/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://nas.local/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://metadata.google.internal/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://127.0.0.1/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://10.0.0.5/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://172.16.0.1/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://192.168.1.10/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://169.254.169.254/latest/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://100.64.0.1/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://0.0.0.0/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[::1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[fe80::1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[fc00::1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[::ffff:127.0.0.1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[::ffff:169.254.169.254]/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	/* IPv4-compatible IPv6 (::/96), RFC 6052/8215 NAT64 (64:ff9b::/96 & 64:ff9b:1::/48), and RFC 3056 6to4 (2002::/16) */
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[::127.0.0.1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[::169.254.169.254]/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[64:ff9b::127.0.0.1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[64:ff9b::169.254.169.254]/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[64:ff9b:1::93.184.216.34]/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[2002:7f00:0001::1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[2002:a9fe:a9fe::1]/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_PRIVATE_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[2002:5db8:d822::1]/kp/", false, norm, sizeof(norm)) == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://[64:ff9b::93.184.216.34]/kp/", false, norm, sizeof(norm)) == HTTPDL_OK);
	/* Obfuscated decimal / octal / hex IPv4 bypass attempts */
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://2130706433/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://0177.0.0.1/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_HOST);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://0x7f000001/kp/", false, norm, sizeof(norm)) == HTTPDL_ERR_BAD_HOST);

	/* Explicit allow_private=true permits LAN/loopback while still blocking bad schemes/traversal */
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://192.168.1.50:8080/kp", true, norm, sizeof(norm)) == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateBaseUrl ("http://127.0.0.1:8000/kp", true, norm, sizeof(norm)) == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateBaseUrl ("file:///C:/Windows/win.ini", true, norm, sizeof(norm)) == HTTPDL_ERR_BAD_SCHEME);

	/* Relative path safety */
	CHECK (SV_HttpDL_ValidateRelPath ("maps/kpdm1.bsp") == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateRelPath ("textures/e1u1/brick.tga") == HTTPDL_OK);
	CHECK (SV_HttpDL_ValidateRelPath ("textures/$password.tga") == HTTPDL_ERR_BAD_PATH);
	CHECK (!SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "textures/$password.tga", NULL, 1234ULL, false, cmd, sizeof(cmd)));
	CHECK (SV_HttpDL_ValidateRelPath ("../main/pak0.pak") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("/etc/passwd") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("maps\\kpdm1.bsp") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("maps/con.bsp") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("maps/nul") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("maps/com1.tga") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("maps/kpdm1.bsp::$DATA") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("main/gamex86.dll") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("main/gamei386.so") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("evil.exe") == HTTPDL_ERR_BAD_PATH);
	CHECK (SV_HttpDL_ValidateRelPath ("run.sh") == HTTPDL_ERR_BAD_PATH);

	/* Build URL + \x7Fp httpdl directive formatting + clean UDP fallback on invalid input */
	CHECK (SV_HttpDL_BuildFileUrl ("https://dl.example.com/kp", "maps/kpdm1.bsp", false, full, sizeof(full)) == HTTPDL_OK);
	CHECK (strcmp (full, "https://dl.example.com/kp/maps/kpdm1.bsp") == 0);

	CHECK (SV_HttpDL_FormatBaseDirective ("https://dl.example.com/kp", false, cmd, sizeof(cmd)));
	CHECK (strcmp (cmd, "\177p httpdl base https://dl.example.com/kp/\n") == 0);
	CHECK (!SV_HttpDL_FormatBaseDirective ("http://169.254.169.254/", false, cmd, sizeof(cmd)));

	CHECK (SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "maps/kpdm1.bsp", good_sha, 123456ULL, false, cmd, sizeof(cmd)));
	CHECK (strstr (cmd, "\177p httpdl get maps/kpdm1.bsp 123456 0123456789abcdef0123456789abcdef") != NULL);
	CHECK (SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "maps/kpdm1.bsp", NULL, 123456ULL, false, cmd, sizeof(cmd)));
	CHECK (strcmp (cmd, "\177p httpdl get maps/kpdm1.bsp 123456\n") == 0);
	CHECK (SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "@modpack/maps/custom.bsp", NULL, 98765ULL, false, cmd, sizeof(cmd)));
	CHECK (strcmp (cmd, "\177p httpdl get @modpack/maps/custom.bsp 98765\n") == 0);
	CHECK (!SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "@modpack/../evil.bsp", NULL, 98765ULL, false, cmd, sizeof(cmd)));
	CHECK (!SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "maps/kpdm1.bsp", "not-a-sha", 123456ULL, false, cmd, sizeof(cmd)));
	CHECK (!SV_HttpDL_FormatFileDirective ("https://dl.example.com/kp", "../evil.bsp", NULL, 123456ULL, false, cmd, sizeof(cmd)));
}

/*
==============================================================================
5. pm_rules_mask BIT-EXACT PARITY (qcommon/pmove.c + qcommon/pmove_rules.h)
==============================================================================
*/

static csurface_t	g_pm_surf;
static edict_t		g_pm_world;
static float		g_pm_water_z = 0.0f;
static int			g_pm_snap_test = 0;
static int			g_pm_ladder_test = 0;

static trace_t EXPORT PM_TestTrace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t tr;
	(void)mins;
	(void)maxs;
	memset (&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	tr.surface = &g_pm_surf;
	VectorCopy (end, tr.endpos);

	if (g_pm_snap_test)
	{
		/* Center (0,0,0) is solid; (0,0,-0.125) and (0,0,+0.125) are both open!
		 * PMR_SNAP_ORDER_FIX {0,-1,1} picks z=-1; stock {1,0,-1} picks z=+1. */
		if (NearF (start[0], 0.0f, 0.01f) && NearF (start[1], 0.0f, 0.01f) && NearF (start[2], 0.0f, 0.01f))
		{
			tr.allsolid = true;
			tr.startsolid = true;
			tr.fraction = 0.0f;
		}
		return tr;
	}

	if (g_pm_ladder_test)
	{
		/* Vertical ladder wall just ahead at +X with face normal (-1, 0, 0). */
		if (end[0] > start[0] + 0.01f)
		{
			tr.fraction = 0.5f;
			tr.contents = CONTENTS_LADDER;
			tr.plane.normal[0] = -1.0f;
			tr.plane.normal[1] = 0.0f;
			tr.plane.normal[2] = 0.0f;
			tr.endpos[0] = start[0] + 0.5f * (end[0] - start[0]);
			tr.endpos[1] = start[1];
			tr.endpos[2] = start[2];
		}
		return tr;
	}

	/* Simple flat floor at z = 0 */
	if (end[2] < 0.0f)
	{
		tr.fraction = 0.0f;
		tr.ent = &g_pm_world;
		tr.plane.normal[2] = 1.0f;
		tr.endpos[0] = start[0];
		tr.endpos[1] = start[1];
		tr.endpos[2] = 0.0f;
	}
	return tr;
}

static int EXPORT PM_TestPointContents (vec3_t point)
{
	if (point[2] < g_pm_water_z)
		return CONTENTS_WATER;
	return 0;
}

static void Test_PmoveRulesParity (void)
{
	pmove_new_t pm;
	uint32 saved_mask = PM_GetRulesMask ();

	memset (&g_pm_surf, 0, sizeof(g_pm_surf));
	memset (&g_pm_world, 0, sizeof(g_pm_world));
	svs.clients = NULL;
	sv_thinking_client = NULL;

	/* 5a. PMR_WATERLEVEL_FIX: mins=-24, viewheight=36 (KP) or 22 (Q2).
	 * sample2 = viewheight - (-24) = 60 (KP) / 46 (Q2).
	 * Set water surface between 0.5*sample2 and 0.6*sample2:
	 * KP: 0.5*60=30 -> z=6, 0.6*60=36 -> z=12 => pick water_z = 9.0!
	 * Q2: 0.5*46=23 -> z=-1, 0.6*46=27.6 -> z=3.6 => pick water_z = 1.0! */
	g_pm_snap_test = 0;
#if KINGPIN
	g_pm_water_z = 9.0f;
#else
	g_pm_water_z = 1.0f;
#endif
	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_NORMAL;
	pm.cmd.msec = 10;

	PM_SetRulesMask (PM_RULES_STOCK_121);
	Pmove (&pm);
	CHECK (pm.waterlevel == 2);

	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_NORMAL;
	pm.cmd.msec = 10;

	PM_SetRulesMask (PMR_WATERLEVEL_FIX);
	Pmove (&pm);
	CHECK (pm.waterlevel == 1);
	g_pm_water_z = -1000.0f;

	/* 5b. PMR_DEADHEIGHT_FIX */
	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_DEAD;
	pm.cmd.msec = 10;

	PM_SetRulesMask (PM_RULES_STOCK_121);
	Pmove (&pm);
	CHECK ((pm.s.pm_flags & PMF_DUCKED) != 0);
#if KINGPIN
	CHECK (NearF (pm.maxs[2], 24.0f, 0.01f));
	CHECK (NearF (pm.viewheight, 18.0f, 0.01f));
#else
	CHECK (NearF (pm.maxs[2], 4.0f, 0.01f));
	CHECK (NearF (pm.viewheight, -2.0f, 0.01f));
#endif

	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_DEAD;
	pm.cmd.msec = 10;

	PM_SetRulesMask (PMR_DEADHEIGHT_FIX);
	Pmove (&pm);
	CHECK (NearF (pm.maxs[2], -4.0f, 0.01f));
	CHECK (NearF (pm.viewheight, -8.0f, 0.01f));

	/* 5c. PMR_FLYVIEW_36 (Kingpin spectator/fly viewheight 36 vs stock 40) */
#if KINGPIN
	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_SPECTATOR;
	pm.cmd.msec = 10;
	PM_SetRulesMask (PM_RULES_STOCK_121);
	Pmove (&pm);
	CHECK (NearF (pm.viewheight, 40.0f, 0.01f));

	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_SPECTATOR;
	pm.cmd.msec = 10;
	PM_SetRulesMask (PMR_FLYVIEW_36);
	Pmove (&pm);
	CHECK (NearF (pm.viewheight, 36.0f, 0.01f));
#endif

	/* 5d. PMR_SNAP_ORDER_FIX: {0,-1,1} vs stock {1,0,-1} */
	g_pm_snap_test = 1;
	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_NORMAL;
	pm.snapinitial = true;
	pm.cmd.msec = 0;
	PM_SetRulesMask (PMR_SNAP_ORDER_FIX);
	Pmove (&pm);
	/* First open offset in {0,-1,1} with z=0, y=0, x=-1 is x=-1, y=0, z=0 */
	CHECK (pm.s.origin[0] == -1 && pm.s.origin[1] == 0 && pm.s.origin[2] == 0);

	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_NORMAL;
	pm.snapinitial = true;
	pm.cmd.msec = 0;
	PM_SetRulesMask (PM_RULES_STOCK_121);
	Pmove (&pm);
	/* First open offset in {1,0,-1} is x=+1, y=+1, z=+1 */
	CHECK (pm.s.origin[0] == 1 && pm.s.origin[1] == 1 && pm.s.origin[2] == 1);
	g_pm_snap_test = 0;

	/* 5e. PMR_ROUND_VELOCITY: symmetric rounding vs truncation toward zero under gravity */
	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_NORMAL;
	pm.s.origin[2] = 800; /* airborne at z=100 */
	pm.s.velocity[2] = 0;
	pm.s.gravity = 800;
	pm.cmd.msec = 12; /* dv = -9.6 u/s => -76.8 eighths -> trunc=-76, round=-77! */
	PM_SetRulesMask (PM_RULES_KPDED2_DEFAULT);
	Pmove (&pm);
	CHECK (pm.s.velocity[2] == -76);

	memset (&pm, 0, sizeof(pm));
	pm.trace = PM_TestTrace;
	pm.pointcontents = PM_TestPointContents;
	pm.s.pm_type = PM_NORMAL;
	pm.s.origin[2] = 800;
	pm.s.velocity[2] = 0;
	pm.s.gravity = 800;
	pm.cmd.msec = 12;
	PM_SetRulesMask (PM_RULES_KPX_5A);
	Pmove (&pm);
	CHECK (pm.s.velocity[2] == -77);

#if KINGPIN
	/* 5f. sv_easy_ladders KPX-only gating: pitch=-10 climbs under easy ladders (<= -5)
	 *     but stays stationary under stock ladders (<= -15). Non-KPX clients must get
	 *     stock ladders; KPX clients (has_kpxopts / kpx_capable) and bots (NULL) get easy ladders. */
	{
		client_t cl_legacy, cl_kpx_opts, cl_kpx_cap;
		memset (&cl_legacy, 0, sizeof(cl_legacy));
		cl_legacy.protocol = PROTOCOL_ORIGINAL;
		memset (&cl_kpx_opts, 0, sizeof(cl_kpx_opts));
		cl_kpx_opts.protocol = PROTOCOL_ORIGINAL;
		cl_kpx_opts.has_kpxopts = true;
		memset (&cl_kpx_cap, 0, sizeof(cl_kpx_cap));
		cl_kpx_cap.protocol = PROTOCOL_ORIGINAL;
		cl_kpx_cap.kpx_capable = true;

		g_pm_ladder_test = 1;
		PM_SetRulesMask (PM_RULES_KPDED2_DEFAULT);

		/* Non-KPX client: pitch=-10 does NOT climb */
		memset (&pm, 0, sizeof(pm));
		pm.trace = PM_TestTrace;
		pm.pointcontents = PM_TestPointContents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.origin[2] = 800; /* airborne at z=100 */
		pm.s.gravity = 0;
		pm.cmd.msec = 100;
		pm.cmd.forwardmove = 300;
		pm.cmd.angles[PITCH] = ANGLE2SHORT (-10.0f);
		sv_thinking_client = &cl_legacy;
		Pmove (&pm);
		CHECK (pm.s.velocity[2] == 0);

		/* KPX client (has_kpxopts): pitch=-10 climbs upward toward 200 u/s */
		memset (&pm, 0, sizeof(pm));
		pm.trace = PM_TestTrace;
		pm.pointcontents = PM_TestPointContents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.origin[2] = 800;
		pm.s.gravity = 0;
		pm.cmd.msec = 100;
		pm.cmd.forwardmove = 300;
		pm.cmd.angles[PITCH] = ANGLE2SHORT (-10.0f);
		sv_thinking_client = &cl_kpx_opts;
		Pmove (&pm);
		CHECK (pm.s.velocity[2] > 800);

		/* KPX client (kpx_capable): pitch=-10 climbs upward */
		memset (&pm, 0, sizeof(pm));
		pm.trace = PM_TestTrace;
		pm.pointcontents = PM_TestPointContents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.origin[2] = 800;
		pm.s.gravity = 0;
		pm.cmd.msec = 100;
		pm.cmd.forwardmove = 300;
		pm.cmd.angles[PITCH] = ANGLE2SHORT (-10.0f);
		sv_thinking_client = &cl_kpx_cap;
		Pmove (&pm);
		CHECK (pm.s.velocity[2] > 800);

		/* Bot / NULL thinking client: keeps easy ladders */
		memset (&pm, 0, sizeof(pm));
		pm.trace = PM_TestTrace;
		pm.pointcontents = PM_TestPointContents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.origin[2] = 800;
		pm.s.gravity = 0;
		pm.cmd.msec = 100;
		pm.cmd.forwardmove = 300;
		pm.cmd.angles[PITCH] = ANGLE2SHORT (-10.0f);
		sv_thinking_client = NULL;
		Pmove (&pm);
		CHECK (pm.s.velocity[2] > 800);

		g_pm_ladder_test = 0;
		sv_thinking_client = NULL;
	}
#endif

	PM_SetRulesMask (saved_mask);
}

/*
==============================================================================
6. ALL-OCTANT VIRTUAL AABB PARITY (AntiLagExt_BeginFireScope + AntiLag_Start)
   Regression for MSVC 19.51 /O2 /arch:SSE2 SLP vectorizer miscompiling
   scope_virtual[i].absmax[1] to 1.0f, breaking all y>=0, dy>=0 hitreg.
==============================================================================
*/
static void Test_VirtualBoundsAllOctants (void)
{
	static edict_t		edicts[16];
	static client_t		clients[16];
	static game_export_t gexp;
	static const float	coords[8][3] = {
		{  380.5f,  1451.2f,  280.1f }, /* +X +Y +Z (kpdm1 street) */
		{ -1325.0f, 2321.5f,   24.1f }, /* -X +Y +Z (kpdm1 e12 miss) */
		{   -12.0f,   43.2f,   24.1f }, /* -X +Y +Z (tf2018 sf=5698 point-blank) */
		{   229.8f,  389.0f,  -64.0f }, /* +X +Y -Z */
		{   159.2f, -379.4f,   24.1f }, /* +X -Y +Z */
		{  -240.0f, -512.5f,   24.1f }, /* -X -Y +Z */
		{   310.0f, -120.0f, -180.0f }, /* +X -Y -Z */
		{  -450.5f, -980.25f,-210.5f }  /* -X -Y -Z */
	};
	int o, axis, dir, tick;

	memset (edicts, 0, sizeof(edicts));
	memset (clients, 0, sizeof(clients));
	memset (&gexp, 0, sizeof(gexp));
	gexp.edicts = edicts;
	gexp.edict_size = (int)sizeof(edict_t);
	gexp.num_edicts = 16;
	ge = &gexp;

	svs.clients = clients;
	cvar_maxclients_val.intvalue = 16;
	cvar_sv_fps_val.intvalue = 40;
	cvar_sv_antilag_val.intvalue = 1;
	AntiLag_ResetAll ();

	for (o = 0; o < 10; o++)
	{
		edicts[o + 1].inuse = true;
		edicts[o + 1].s.number = o + 1;
		edicts[o + 1].solid = SOLID_BBOX;
		edicts[o + 1].area.prev = &edicts[o + 1].area;
		edicts[o + 1].mins[0] = -16.0f; edicts[o + 1].mins[1] = -16.0f; edicts[o + 1].mins[2] = -24.0f;
		edicts[o + 1].maxs[0] =  16.0f; edicts[o + 1].maxs[1] =  16.0f; edicts[o + 1].maxs[2] =  48.0f;
		clients[o].edict = &edicts[o + 1];
	}

	for (o = 0; o < 8; o++)
	{
		edicts[o + 2].s.origin[0] = coords[o][0];
		edicts[o + 2].s.origin[1] = coords[o][1];
		edicts[o + 2].s.origin[2] = coords[o][2];
	}

	for (tick = 1; tick <= 12; tick++)
	{
		sv.time = (unsigned)(tick * 25);
		svs.realtime = (int)sv.time;
		AntiLag_Update ();
	}

	clients[0].antilag_time = 200; /* 100ms rewind from t=300 */
	sv_thinking_client = &clients[0];

	/* 1. Fire-scope virtual bounds (AntiLagExt_BeginFireScope) */
	CHECK (AntiLagExt_BeginFireScope (&edicts[1], false));
	for (o = 0; o < 8; o++)
	{
		const antilag_virtual_t *v = AntiLagExt_GetScopeClient (o + 1);
		CHECK (v != NULL && v->active && !v->hidden);
		for (axis = 0; axis < 3; axis++)
		{
			CHECK (NearF (v->origin[axis], coords[o][axis], 0.01f));
			CHECK (NearF (v->absmin[axis], coords[o][axis] + edicts[o + 2].mins[axis] - 1.0f, 0.01f));
			CHECK (NearF (v->absmax[axis], coords[o][axis] + edicts[o + 2].maxs[axis] + 1.0f, 0.01f));
		}
		/* Simulate SV_ClipMoveToEntities broadphase ray AABB test from all 6 directions (+/-X, +/-Y, +/-Z) */
		for (axis = 0; axis < 3; axis++)
		{
			for (dir = -1; dir <= 1; dir += 2)
			{
				vec3_t st, en, bmin, bmax;
				int k;
				VectorCopy (coords[o], st);
				VectorCopy (coords[o], en);
				st[axis] -= (float)dir * 120.0f;
				en[axis] += (float)dir * 4096.0f;
				for (k = 0; k < 3; k++)
				{
					bmin[k] = (en[k] > st[k] ? st[k] : en[k]) - 1.0f;
					bmax[k] = (en[k] > st[k] ? en[k] : st[k]) + 1.0f;
				}
				CHECK (!(v->absmin[0] > bmax[0] || v->absmin[1] > bmax[1] || v->absmin[2] > bmax[2]
					|| v->absmax[0] < bmin[0] || v->absmax[1] < bmin[1] || v->absmax[2] < bmin[2]));
			}
		}
	}
	AntiLagExt_EndFireScope ();

	/* 2. Legacy non-scoped virtual bounds (AntiLag_Start) */
	AntiLag_Start (&edicts[1], false);
	CHECK (AntiLag_IsActive ());
	for (o = 0; o < 8; o++)
	{
		const antilag_virtual_t *v = AntiLag_GetVirtualClient (o + 1);
		CHECK (v != NULL && v->active && !v->hidden);
		for (axis = 0; axis < 3; axis++)
		{
			CHECK (NearF (v->absmin[axis], coords[o][axis] + edicts[o + 2].mins[axis] - 1.0f, 0.01f));
			CHECK (NearF (v->absmax[axis], coords[o][axis] + edicts[o + 2].maxs[axis] + 1.0f, 0.01f));
		}
	}
	AntiLag_Finish (NULL);
	sv_thinking_client = NULL;
}

int main (void)
{
	InitStubCvars ();

	Test_MdxScopeAndMovingBmodels ();
	Test_VirtualBoundsAllOctants ();
	Test_CoverGrace ();
	Test_HttpDL ();
	Test_PmoveRulesParity ();

	if (g_failures == 0)
	{
		printf ("test_sv_netcode5a (%s): ALL %d checks PASSED\n",
#if KINGPIN
			"KINGPIN",
#else
			"Q2",
#endif
			g_checks);
		return 0;
	}

	fprintf (stderr, "test_sv_netcode5a: %d/%d checks FAILED\n", g_failures, g_checks);
	return 1;
}
