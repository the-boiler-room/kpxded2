/*
 * sv_perf.h -- Performance, timing, virtual antilag, and visibility helpers
 *              for kpded2-optimized (Tier 1).
 */
#ifndef _SV_PERF_H
#define _SV_PERF_H

/*
 * Active client inside ge->ClientThink (defined in sv_user.c on sec-wd;
 * defined in sv_init.c for standalone core-perf builds until merge).
 * Used to prevent bogus victim-ping antilag rewinds during MDX_HitCheck.
 */
extern client_t *sv_thinking_client;

/*
 * Zero-relink virtual antilag state (implemented in server/sv_antilag.c).
 */
typedef struct
{
	qboolean	active;		/* true when this client slot is virtually rewound/hidden */
	qboolean	hidden;		/* true when history[j].time == 0 (unspawned/teleported) */
	vec3_t		origin;
	vec3_t		mins;
	vec3_t		maxs;
	vec3_t		absmin;
	vec3_t		absmax;
} antilag_virtual_t;

qboolean AntiLag_IsActive (void);
const antilag_virtual_t *AntiLag_GetVirtualClient (int clientnum);
void AntiLag_ResetAll (void);

#endif /* _SV_PERF_H */
