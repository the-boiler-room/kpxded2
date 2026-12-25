/*
 * server/sv_antilag_ext.h -- Step 5a Transport-Independent Extended Antilag:
 *   - GMF_KPX_ANTILAG_SCOPE explicit weapon-fire rewind scope (fixes MDX_HitCheck
 *     end-to-end by holding rewound origin/angles/frame and restoring before T_Damage)
 *   - Moving-bmodel (SOLID_BSP doors/lifts/trains) 128-frame virtual history ring
 *   - Fair sv_antilag_maxms (default 250) and opt-in sv_antilag_cover_grace_ms (default 0)
 */
#ifndef _SV_ANTILAG_EXT_H
#define _SV_ANTILAG_EXT_H

/* Extended game-feature bit negotiated via sv_features / g_features */
#ifndef GMF_KPX_ANTILAG_SCOPE
#define GMF_KPX_ANTILAG_SCOPE		0x1000
#endif

#define ANTILAG_BMODEL_HISTORY		128
#define ANTILAG_MAX_MOVING_BMODELS	64

typedef struct
{
	uint32	time;
	vec3_t	origin;
	vec3_t	angles;
	vec3_t	mins;
	vec3_t	maxs;
	int		frame;
} antilag_pose_t;

typedef struct
{
	qboolean	active;
	qboolean	hidden;
	int			entnum;
	edict_t		*edict;
	vec3_t		origin;
	vec3_t		angles;
	vec3_t		absmin;
	vec3_t		absmax;
} antilag_bmodel_virtual_t;

typedef trace_t (*antilag_world_trace_fn) (vec3_t start, vec3_t end, edict_t *pass);

extern cvar_t *sv_antilag_maxms;
extern cvar_t *sv_antilag_cover_grace_ms;

void AntiLagExt_Init (void);
void AntiLagExt_ResetAll (void);
void AntiLagExt_PurgeTransient (void);
void AntiLagExt_Update (void);

/* Fair rewind ceiling in ms (default 300 RTT-above-interp; honors sv_antilag_maxms) */
int AntiLagExt_EffectiveLimitMs (void);
int AntiLagExt_EffectiveLimitForClient (const client_t *cl);

/* Explicit weapon-fire scope for GMF_KPX_ANTILAG_SCOPE (holds rewound pose for MDX_HitCheck,
 * restores exact live pose before T_Damage / death linkentity). */
qboolean AntiLagExt_BeginFireScope (edict_t *attacker, qboolean useping);
void AntiLagExt_EndFireScope (void);
qboolean AntiLagExt_InFireScope (void);
int AntiLagExt_ScopeRewindMs (void);
const antilag_virtual_t *AntiLagExt_GetScopeClient (int clientnum);
void AntiLagExt_RecordScopeHit (const trace_t *tr, const edict_t *passedict);

/* Moving SOLID_BSP bmodel virtual rewind (doors/lifts/trains, 128-frame ring) */
void AntiLagExt_RewindBmodels (uint32 target_time, uint32 live_time);
void AntiLagExt_ClearVirtualBmodels (void);
int AntiLagExt_GetVirtualBmodelCount (void);
const antilag_bmodel_virtual_t *AntiLagExt_GetVirtualBmodelAt (int idx);
const antilag_bmodel_virtual_t *AntiLagExt_FindVirtualBmodel (int entnum);

/* Opt-in cover-grace check (sv_antilag_cover_grace_ms, default 0 = disabled).
 * Returns true if the hit is allowed; false if rejected because victim's live pose
 * is behind solid cover and rewind_ms > sv_antilag_cover_grace_ms. */
qboolean AntiLagExt_CheckCoverGrace (const vec3_t shooter_eye, const edict_t *victim,
	int rewind_ms, antilag_world_trace_fn trace_fn);

#endif /* _SV_ANTILAG_EXT_H */
