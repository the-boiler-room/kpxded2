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

/*
 * Adaptive <= 512 KB PVS/PHS cache cleanup hook (implemented in qcommon/cmodel.c).
 */
void CM_PurgeVisCache (void);

/*
 * World-first solid line trace for antiwallhack fast-reject (implemented in server/sv_world.c).
 */
trace_t SV_TraceSolidLine (vec3_t start, vec3_t end, edict_t *passedict);

/*
 * Cached client (leafnum, cluster, area) invalidated on SV_LinkEdict & origin change.
 */
Q_INLINE void SV_GetClientVis (client_t *cl, int *cluster, int *area)
{
	edict_t *e = cl->edict;

	if (cl->vis_leafnum <= 0 || cl->vis_linkcount != e->linkcount || !Vec_RoughCompare (cl->vis_origin, e->s.origin))
	{
		int leaf = CM_PointLeafnum (e->s.origin);
		cl->vis_leafnum = leaf;
		cl->vis_cluster = CM_LeafCluster (leaf);
		cl->vis_area = CM_LeafArea (leaf);
		cl->vis_linkcount = e->linkcount;
		FastVectorCopy (e->s.origin, cl->vis_origin);
	}
	*cluster = cl->vis_cluster;
	*area = cl->vis_area;
}

/*
 * Dirty-list tracking for client->entity_state[].{muzzleflash,event} so
 * SV_BuildClientFrame avoids sweeping all 2048 edicts per client per tick.
 */
#define SV_DIRTY_ENT_LIST_MAX	64

Q_INLINE void SV_MarkDirtyEntityState (client_t *cl, int entnum)
{
	if (cl->num_dirty_ents < SV_DIRTY_ENT_LIST_MAX)
		cl->dirty_ents[cl->num_dirty_ents++] = (uint16)entnum;
	else
		cl->num_dirty_ents = SV_DIRTY_ENT_LIST_MAX + 1;
}

#endif /* _SV_PERF_H */
