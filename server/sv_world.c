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
// world.c -- world query functions
#include "server.h"
#include "sv_antilag_ext.h"

extern int AntiLag_LastRewindMs (void);

/*
===============================================================================

ENTITY AREA CHECKING

FIXME: this use of "area" is different from the bsp file use
===============================================================================
*/

// (type *)STRUCT_FROM_LINK(link_t *link, type, member)
// ent = STRUCT_FROM_LINK(link,entity_t,order)
// FIXME: remove this mess!
#define	STRUCT_FROM_LINK(l,t,m) ((t *)((byte *)(l) - offsetof(t, m)))

#define	EDICT_FROM_AREA(l) STRUCT_FROM_LINK(l,edict_t,area)

typedef struct areanode_s
{
	int		axis;		// -1 = leaf node
	float	dist;
	struct	areanode_s *children[2];
	link_t	trigger_edicts;
	link_t	solid_edicts;
} areanode_t;

#define	AREA_DEPTH_STOCK	4
#define	AREA_DEPTH_EXT		7
#define	MAX_AREA_NODES		256

#if !KINGPIN
unsigned int		sv_tracecount;
#endif

static areanode_t	sv_areanodes[MAX_AREA_NODES];
static int			sv_numareanodes;
static int			sv_area_depth = AREA_DEPTH_STOCK;
static edict_t		**sv_pc_touch = NULL;
static int			sv_pc_touch_cap = 0;
static edict_t		**sv_clip_touch = NULL;
static int			sv_clip_touch_cap = 0;
static edict_t		**sv_cover_touch = NULL;
static int			sv_cover_touch_cap = 0;

void SV_World_PurgeTransient (void)
{
	free (sv_pc_touch);
	sv_pc_touch = NULL;
	sv_pc_touch_cap = 0;
	free (sv_clip_touch);
	sv_clip_touch = NULL;
	sv_clip_touch_cap = 0;
	free (sv_cover_touch);
	sv_cover_touch = NULL;
	sv_cover_touch_cap = 0;
}

static const float		*area_mins, *area_maxs;
static edict_t	**area_list;
static int		area_count, area_maxcount;
static int		area_type;

static int SV_HullForEntity (const edict_t *ent);


// ClearLink is used for new headnodes
__inline void ClearLink (link_t *l)
{
	l->prev = l->next = l;
}

__inline void RemoveLink (link_t *l)
{
	l->next->prev = l->prev;
	l->prev->next = l->next;
}

__inline void InsertLinkBefore (link_t *l, link_t *before)
{
	l->next = before;
	l->prev = before->prev;
	l->prev->next = l;
	l->next->prev = l;
}

/*
===============
SV_CreateAreaNode

Builds a uniformly subdivided tree for the given world size
===============
*/
static areanode_t *SV_CreateAreaNode (int depth, const vec3_t mins, const vec3_t maxs)
{
	areanode_t	*anode;
	vec3_t		size;
	vec3_t		mins1, maxs1, mins2, maxs2;

	anode = &sv_areanodes[sv_numareanodes];
	sv_numareanodes++;

	ClearLink (&anode->trigger_edicts);
	ClearLink (&anode->solid_edicts);
	
	if (depth == sv_area_depth)
	{
		anode->axis = -1;
		anode->children[0] = anode->children[1] = NULL;
		return anode;
	}
	
	VectorSubtract (maxs, mins, size);
	if (size[0] > size[1])
		anode->axis = 0;
	else
		anode->axis = 1;
	
	anode->dist = 0.5f * (maxs[anode->axis] + mins[anode->axis]);

	FastVectorCopy (mins, mins1);	
	FastVectorCopy (mins, mins2);	
	FastVectorCopy (maxs, maxs1);	
	FastVectorCopy (maxs, maxs2);	
	
	maxs1[anode->axis] = mins2[anode->axis] = anode->dist;
	
	anode->children[0] = SV_CreateAreaNode (depth+1, mins2, maxs2);
	anode->children[1] = SV_CreateAreaNode (depth+1, mins1, maxs1);

	return anode;
}

/*
===============
SV_ClearWorld

===============
*/
void SV_ClearWorld (void)
{
	memset (sv_areanodes, 0, sizeof(sv_areanodes));
	sv_numareanodes = 0;
	sv_area_depth = (kp_extlimits_world && kp_extlimits_world->intvalue) ? AREA_DEPTH_EXT : AREA_DEPTH_STOCK;
	SV_CreateAreaNode (0, sv.models[1]->mins, sv.models[1]->maxs);
}


/*
===============
SV_UnlinkEdict

===============
*/
void EXPORT SV_UnlinkEdict (edict_t *ent)
{
	if (!ent)
	{
		Com_Printf ("GAME ERROR: SV_UnlinkEdict: NULL pointer\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG);
		if (sv_gamedebug->intvalue > 1)
			Sys_DebugBreak ();
		return;
	}

	if (!ent->area.prev)
	{
		if (ent->solid != SOLID_NOT)
		{
			if (sv_gamedebug->intvalue)
			{
				Com_Printf ("GAME WARNING: SV_UnlinkEdict: unlinking entity %d that isn't linked\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, NUM_FOR_EDICT(ent));

				if (sv_gamedebug->intvalue >= 4)
					Sys_DebugBreak ();
			}
		}
		return;		// not linked in anywhere
	}
	RemoveLink (&ent->area);
	ent->area.prev = ent->area.next = NULL;
}


/*
===============
SV_LinkEdict

===============
*/
#define MAX_TOTAL_ENT_LEAFS		128

void EXPORT SV_LinkEdict (edict_t *ent)
{
	areanode_t	*node;
	int			leafs[MAX_TOTAL_ENT_LEAFS];
	int			clusters[MAX_TOTAL_ENT_LEAFS];
	int			num_leafs;
	int			i, j, k;
	int			area;
	int			topnode;
	int			edict_number;

	if (!ent)
	{
		Com_Printf ("GAME ERROR: SV_LinkEdict: NULL pointer\n", LOG_SERVER|LOG_ERROR|LOG_GAMEDEBUG);
		if (sv_gamedebug->intvalue > 1)
			Sys_DebugBreak ();
		return;
	}

	if (ent->area.prev)
		SV_UnlinkEdict (ent);	// unlink from old position
		
	if (ent == ge->edicts)
		return;		// don't add the world

	if (!ent->inuse)
	{
		if (sv_gamedebug->intvalue)
		{
			Com_Printf ("GAME WARNING: SV_LinkEdict: linking entity %d that isn't in use\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, NUM_FOR_EDICT(ent));

			if (sv_gamedebug->intvalue >= 4)
				Sys_DebugBreak ();
		}
		return;
	}

	// set the size
	VectorSubtract (ent->maxs, ent->mins, ent->size);

	edict_number = NUM_FOR_EDICT(ent);

	//check the game dll didn't mix up s.solid / solid
	if (sv_gamedebug->intvalue)
	{
		if (ent->s.solid == SOLID_BBOX || ent->s.solid == SOLID_BSP || ent->s.solid == SOLID_TRIGGER)
		{
			Com_Printf ("GAME WARNING: SV_LinkEdict: entity %d has unusual s.solid value, did you mean to assign to solid?\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, edict_number);

			if (sv_gamedebug->intvalue >= 4)
				Sys_DebugBreak ();
		}
	}

#if KINGPIN
	// MH: check num_parts and modelindex aren't both used
	if (ent->s.num_parts && ent->s.modelindex && ent->s.modelindex != 255)
	{
		if (sv_gamedebug->intvalue)
		{
			Com_Printf ("GAME WARNING: Entity %d has s.num_parts and s.modelindex set, clearing modelindex\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, edict_number);
			if (sv_gamedebug->intvalue >= 4)
				Sys_DebugBreak ();
		}
		ent->s.modelindex = 0;
	}
#endif

	// encode the size into the entity_state for client prediction
#if KINGPIN
	if (ent->solid == SOLID_BBOX && !((ent->svflags & SVF_DEADMONSTER)))
#else
	if (ent->solid == SOLID_BBOX && !((ent->svflags & SVF_DEADMONSTER) || (sv_new_entflags->intvalue && (ent->svflags & SVF_NOPREDICTION))))
#endif
	{	
		//special case projectile hack
		if (VectorCompare (ent->mins, vec3_origin) && VectorCompare (ent->maxs, vec3_origin))
		{
			ent->s.solid = 0;
#if !KINGPIN
			svs.entities[edict_number].solid2 = 0;
#endif
		}
		else
		{
			// assume that x/y are equal and symetric
			i = (int)(ent->maxs[0]/8);
			if (i<1)
				i = 1;
			if (i>31)
				i = 31;

			if (sv_gamedebug->intvalue)			
			{
				if ((float)i != (ent->maxs[0]/8))
				{
					Com_Printf ("GAME WARNING: Entity %d x/y bounding box mins/maxs (%.2f) does not lie on a quantization boundary (%.2f != %.2f)\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, edict_number, ent->maxs[0], (ent->maxs[0]/8), (float)i);
					if (sv_gamedebug->intvalue >= 5)
						Sys_DebugBreak ();
				}

				if (fabs (ent->maxs[0]) != fabs(ent->maxs[1]) || fabs(ent->mins[0]) != fabs(ent->mins[1]) || fabs (ent->maxs[0]) != fabs(ent->mins[0]))
				{
					Com_Printf ("GAME WARNING: Entity %d x/y bounding box mins/maxs are not equal and symmetric\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, edict_number);
					if (sv_gamedebug->intvalue >= 5)
						Sys_DebugBreak ();
				}
			}

			// z is not symetric
			j = (int)((-ent->mins[2])/8);
			if (j<1)
				j = 1;
			if (j>31)
				j = 31;

			if (sv_gamedebug->intvalue && (float)j != (-ent->mins[2])/8)
			{
				Com_Printf ("GAME WARNING: Entity %d z bounding box mins (%.2f) does not lie on a quantization boundary (%.2f != %.2f)\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, edict_number, ent->mins[2], (-ent->mins[2])/8, (float)j);
				if (sv_gamedebug->intvalue >= 5)
					Sys_DebugBreak ();
			}

			// and z maxs can be negative...
			k = (int)((ent->maxs[2]+32)/8);
			if (k<1)
				k = 1;
			if (k>63)
				k = 63;

			if (sv_gamedebug->intvalue && (float)k != ((ent->maxs[2]+32)/8))
			{
				//special hack to avoid spamming about crouched players
				if (!(edict_number - 1 < maxclients->intvalue && ent->maxs[2] == 4.0f))
				{
					Com_Printf ("GAME WARNING: Entity %d z bounding box maxs (%.2f) does not lie on a quantization boundary (%.2f != %.2f)\n", LOG_SERVER|LOG_WARNING|LOG_GAMEDEBUG, edict_number, ent->maxs[2], ((ent->maxs[2]+32)/8), (float)k);
					if (sv_gamedebug->intvalue >= 5)
						Sys_DebugBreak ();
				}
			}

			ent->s.solid = (k<<10) | (j<<5) | i;

#if !KINGPIN
			//now calculate our special value for R1Q2 protocol for full precision bboxes. NASTY HACK! since we can't
			//alter edict_t, there is a new private entity struct for the server :(.

			// assume that x/y are equal and symetric
			i = (int)(ent->maxs[0]);
			if (i<1)
				i = 1;
			if (i>255)
				i = 255;

			// z is not symetric
			j = (int)((-ent->mins[2]));
			if (j<1)
				j = 1;
			if (j>255)
				j = 255;

			// and z maxs can be negative...
			k = (int)((ent->maxs[2]+32768));
			if (k<1)
				k = 1;
			if (k>65535)	//2 bytes enough precision? :D
				k = 65535;

			svs.entities[edict_number].solid2 = (k<<16) | (j<<8) | i;
#endif
		}
	}
	else if (ent->solid == SOLID_BSP)
	{
		ent->s.solid = 31;		// a solid_bbox will never create this value
#if !KINGPIN
		svs.entities[edict_number].solid2 = 31;
#endif
	}
	else
	{
		ent->s.solid = 0;
#if !KINGPIN
		svs.entities[edict_number].solid2 = 0;
#endif
	}

	// set the abs box
	if (ent->solid == SOLID_BSP && 
	(ent->s.angles[0] || ent->s.angles[1] || ent->s.angles[2]) )
	{	// expand for rotation
		float		max, v;
		int			i;

		max = 0;
		for (i=0 ; i<3 ; i++)
		{
			v = (float)fabs( ent->mins[i]);
			if (v > max)
				max = v;
			v = (float)fabs( ent->maxs[i]);
			if (v > max)
				max = v;
		}
		for (i=0 ; i<3 ; i++)
		{
			ent->absmin[i] = ent->s.origin[i] - max;
			ent->absmax[i] = ent->s.origin[i] + max;
		}
	}
	else
	{	// normal
		VectorAdd (ent->s.origin, ent->mins, ent->absmin);	
		VectorAdd (ent->s.origin, ent->maxs, ent->absmax);
	}

	// because movement is clipped an epsilon away from an actual edge,
	// we must fully check even when bounding boxes don't quite touch
	ent->absmin[0] -= 1;
	ent->absmin[1] -= 1;
	ent->absmin[2] -= 1;
	ent->absmax[0] += 1;
	ent->absmax[1] += 1;
	ent->absmax[2] += 1;

// link to PVS leafs
	ent->num_clusters = 0;
	ent->areanum = 0;
	ent->areanum2 = 0;

	//get all leafs, including solids
	num_leafs = CM_BoxLeafnums (ent->absmin, ent->absmax,
		leafs, MAX_TOTAL_ENT_LEAFS, &topnode);

	// set areas
	for (i=0 ; i<num_leafs ; i++)
	{
		clusters[i] = CM_LeafCluster (leafs[i]);
		area = CM_LeafArea (leafs[i]);
		if (area)
		{	// doors may legally straggle two areas,
			// but nothing should evern need more than that
			if (ent->areanum && ent->areanum != area)
			{
				if (ent->areanum2 && ent->areanum2 != area && sv.state == ss_loading)
					Com_DPrintf ("Object touching 3 areas at %f %f %f\n",
					ent->absmin[0], ent->absmin[1], ent->absmin[2]);
				ent->areanum2 = area;
			}
			else
				ent->areanum = area;
		}
	}

	if (num_leafs >= MAX_TOTAL_ENT_LEAFS)
	{	// assume we missed some leafs, and mark by headnode
		ent->num_clusters = -1;
		ent->headnode = topnode;
	}
	else
	{
		ent->num_clusters = 0;
		for (i=0 ; i<num_leafs ; i++)
		{
			if (clusters[i] == -1)
				continue;		// not a visible leaf
			for (j=0 ; j<i ; j++)
				if (clusters[j] == clusters[i])
					break;
			if (j == i)
			{
				if (ent->num_clusters == MAX_ENT_CLUSTERS)
				{	// assume we missed some leafs, and mark by headnode
					ent->num_clusters = -1;
					ent->headnode = topnode;
					break;
				}

				ent->clusternums[ent->num_clusters++] = clusters[i];
			}
		}
	}

	// if first time, make sure old_origin is valid
	if (!ent->linkcount)
	{
		FastVectorCopy (ent->s.origin, ent->s.old_origin);
	}
	ent->linkcount++;

	// invalidate cached client (leafnum, cluster, area)
	if (edict_number >= 1 && edict_number <= maxclients->intvalue && svs.clients)
		svs.clients[edict_number - 1].vis_leafnum = -1;

	if (ent->solid == SOLID_NOT)
		return;

// find the first node that the ent's box crosses
	node = sv_areanodes;
	for (;;)
	{
		if (node->axis == -1)
			break;
		if (ent->absmin[node->axis] > node->dist)
			node = node->children[0];
		else if (ent->absmax[node->axis] < node->dist)
			node = node->children[1];
		else
			break;		// crosses the node
	}
	
	// link it in	
	if (ent->solid == SOLID_TRIGGER)
		InsertLinkBefore (&ent->area, &node->trigger_edicts);
	else
		InsertLinkBefore (&ent->area, &node->solid_edicts);

}

//int area_recursions = 0;

/*
====================
SV_AreaEdicts_r

====================
*/
static void SV_AreaEdicts_r (const areanode_t *node)
{
	link_t			*l, *next;
	const link_t	*start;
	edict_t			*check;

	// touch linked edicts
	if (area_type == AREA_SOLID)
		start = &node->solid_edicts;
	else
		start = &node->trigger_edicts;

	for (l=start->next  ; l != start ; l = next)
	{
		next = l->next;
		check = EDICT_FROM_AREA(l);

		if (check->solid == SOLID_NOT)
			continue;		// deactivated
		if (check->absmin[0] > area_maxs[0]
		|| check->absmin[1] > area_maxs[1]
		|| check->absmin[2] > area_maxs[2]
		|| check->absmax[0] < area_mins[0]
		|| check->absmax[1] < area_mins[1]
		|| check->absmax[2] < area_mins[2])
			continue;		// not touching

		if (area_count == area_maxcount)
		{
			Com_Printf ("SV_AreaEdicts: MAXCOUNT\n", LOG_SERVER|LOG_WARNING);
			return;
		}

		area_list[area_count] = check;
		area_count++;
	}
	
	if (node->axis == -1)
		return;		// terminal node

	// recurse down both sides
	if ( area_maxs[node->axis] > node->dist )
		SV_AreaEdicts_r ( node->children[0] );
	if ( area_mins[node->axis] < node->dist )
		SV_AreaEdicts_r ( node->children[1] );
}

/*
================
SV_AreaEdicts
================
*/
int EXPORT SV_AreaEdicts (vec3_t mins, vec3_t maxs, edict_t **list,
	int maxcount, int areatype)
{
	area_mins = mins;
	area_maxs = maxs;
	area_list = list;
	area_count = 0;
	area_maxcount = maxcount;
	area_type = areatype;

	//area_recursions = 0;
	SV_AreaEdicts_r (sv_areanodes);

	return area_count;
}


//===========================================================================

/*
=============
SV_PointContents
=============
*/
int EXPORT SV_PointContents (vec3_t p)
{
	edict_t		*hit;
	int			i, num, max_edicts;
	int			contents, c2;
	int			headnode;

	max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	if (max_edicts > sv_pc_touch_cap)
	{
		edict_t **grown = (edict_t **)realloc (sv_pc_touch, (size_t)max_edicts * sizeof(edict_t *));
		if (!grown)
			Com_Error (ERR_FATAL, "SV_PointContents: out of memory (%i)", max_edicts);
		sv_pc_touch = grown;
		sv_pc_touch_cap = max_edicts;
	}

	// get base contents from world
	contents = CM_PointContents (p, sv.models[1]->headnode);

	// or in contents from all the other entities
	num = SV_AreaEdicts (p, p, sv_pc_touch, max_edicts, AREA_SOLID);

	for (i=0 ; i<num ; i++)
	{
		hit = sv_pc_touch[i];

		// might intersect, so do an exact clip
		headnode = SV_HullForEntity (hit);
		//angles = hit->s.angles;
		//if (hit->solid != SOLID_BSP)
		//	angles = vec3_origin;	// boxes don't rotate

		c2 = CM_TransformedPointContents (p, headnode, hit->s.origin, hit->s.angles);

		contents |= c2;
	}

	return contents;
}



typedef struct
{
	vec3_t		boxmins, boxmaxs;// enclose the test object along entire move
	float		*mins, *maxs;	// size of the moving object
	vec3_t		mins2, maxs2;	// size when clipping against mosnters
	float		*start, *end;
	trace_t		trace;
	edict_t		*passedict;
	edict_t		*ignore_ent;
	int			contentmask;
} moveclip_t;



/*
================
SV_HullForEntity

Returns a headnode that can be used for testing or clipping an
object of mins/maxs size.
Offset is filled in to contain the adjustment that must be added to the
testing object's origin to get a point to use with the returned hull.
================
*/
static int SV_HullForEntity (const edict_t *ent)
{
	cmodel_t	*model;

// decide which clipping hull to use, based on the size
	if (ent->solid == SOLID_BSP)
	{	// explicit hulls in the BSP model
		model = sv.models[ ent->s.modelindex ];

		if (!model)
			Com_Error (ERR_FATAL, "MOVETYPE_PUSH with a non bsp model");

		return model->headnode;
	}

	// create a temp hull from bounding box sizes

	return CM_HeadnodeForBox (ent->mins, ent->maxs);
}


//===========================================================================

/*
====================
SV_ClipMoveToEntities

====================
*/
static void SV_ClipMoveToEntities (moveclip_t *clip )
{
	int			i, num, max_edicts;
	edict_t		*touch;
	trace_t		trace;
	int			headnode;
	float		*angles;
	qboolean	in_scope = AntiLagExt_InFireScope ();
	qboolean	antilag_active = AntiLag_IsActive () || in_scope;

	max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	if (max_edicts > sv_clip_touch_cap)
	{
		edict_t **grown = (edict_t **)realloc (sv_clip_touch, (size_t)max_edicts * sizeof(edict_t *));
		if (!grown)
			Com_Error (ERR_FATAL, "SV_ClipMoveToEntities: out of memory (%i)", max_edicts);
		sv_clip_touch = grown;
		sv_clip_touch_cap = max_edicts;
	}

	num = SV_AreaEdicts (clip->boxmins, clip->boxmaxs, sv_clip_touch
		, max_edicts, AREA_SOLID);

	// be careful, it is possible to have an entity in this
	// list removed before we get to it (killtriggered)
	for (i=0 ; i<num ; i++)
	{
		touch = sv_clip_touch[i];
		if (touch->solid == SOLID_NOT)
			continue;
		if (touch == clip->passedict || touch == clip->ignore_ent)
			continue;
		if (clip->trace.allsolid)
			return;
		if (antilag_active && touch->s.number > 0 && touch->s.number <= maxclients->intvalue)
		{
			const antilag_virtual_t *v = in_scope
				? AntiLagExt_GetScopeClient (touch->s.number - 1)
				: AntiLag_GetVirtualClient (touch->s.number - 1);
			if (v && v->active)
				continue;	// tested below against virtual rewound bounds
		}
		if (antilag_active && touch->solid == SOLID_BSP && AntiLagExt_FindVirtualBmodel (touch->s.number))
			continue;		// tested below against virtual rewound bmodel pose
		if (clip->passedict)
		{
		 	if (touch->owner == clip->passedict)
				continue;	// don't clip against own missiles
			if (clip->passedict->owner == touch)
				continue;	// don't clip against owner
		}

		if ( !(clip->contentmask & CONTENTS_DEADMONSTER)
		&& (touch->svflags & SVF_DEADMONSTER) )
				continue;

		// might intersect, so do an exact clip
		headnode = SV_HullForEntity (touch);
		angles = touch->s.angles;
		if (touch->solid != SOLID_BSP)
			angles = vec3_origin;	// boxes don't rotate

		if (touch->svflags & SVF_MONSTER)
			trace = CM_TransformedBoxTrace (clip->start, clip->end,
				clip->mins2, clip->maxs2, headnode, clip->contentmask,
				touch->s.origin, angles);
		else
			trace = CM_TransformedBoxTrace (clip->start, clip->end,
				clip->mins, clip->maxs, headnode,  clip->contentmask,
				touch->s.origin, angles);

		if (trace.allsolid || trace.startsolid ||
		trace.fraction < clip->trace.fraction)
		{
			trace.ent = touch;
		 	if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}

	// test virtually rewound clients without SV_LinkEdict thrashing
	if (antilag_active)
	{
		int nbmodels;

		for (i = 0; i < maxclients->intvalue; i++)
		{
			const antilag_virtual_t *v = in_scope
				? AntiLagExt_GetScopeClient (i)
				: AntiLag_GetVirtualClient (i);
			if (!v || !v->active || v->hidden)
				continue;

			touch = svs.clients[i].edict;
			if (!touch || touch->solid == SOLID_NOT)
				continue;
			if (touch == clip->passedict || touch == clip->ignore_ent)
				continue;
			if (clip->trace.allsolid)
				return;
			if (clip->passedict)
			{
				if (touch->owner == clip->passedict)
					continue;
				if (clip->passedict->owner == touch)
					continue;
			}
			if ( !(clip->contentmask & CONTENTS_DEADMONSTER)
			&& (touch->svflags & SVF_DEADMONSTER) )
				continue;

			// broadphase AABB reject against virtual rewound bounds
			if (v->absmin[0] > clip->boxmaxs[0]
			|| v->absmin[1] > clip->boxmaxs[1]
			|| v->absmin[2] > clip->boxmaxs[2]
			|| v->absmax[0] < clip->boxmins[0]
			|| v->absmax[1] < clip->boxmins[1]
			|| v->absmax[2] < clip->boxmins[2])
				continue;

			if (touch->solid == SOLID_BSP)
			{
				headnode = SV_HullForEntity (touch);
				angles = touch->s.angles;
			}
			else
			{
				if (!(clip->contentmask & CONTENTS_MONSTER))
					continue;
				headnode = CM_HeadnodeForBox (v->mins, v->maxs);
				angles = vec3_origin;
			}

			if (touch->svflags & SVF_MONSTER)
				trace = CM_TransformedBoxTrace (clip->start, clip->end,
					clip->mins2, clip->maxs2, headnode, clip->contentmask,
					(vec_t *)v->origin, angles);
			else
				trace = CM_TransformedBoxTrace (clip->start, clip->end,
					clip->mins, clip->maxs, headnode, clip->contentmask,
					(vec_t *)v->origin, angles);

			if (trace.allsolid || trace.startsolid ||
			trace.fraction < clip->trace.fraction)
			{
				trace.ent = touch;
				if (clip->trace.startsolid)
				{
					clip->trace = trace;
					clip->trace.startsolid = true;
				}
				else
					clip->trace = trace;
			}
			else if (trace.startsolid)
				clip->trace.startsolid = true;
		}

		// test virtually rewound moving SOLID_BSP bmodels (doors/lifts/trains)
		nbmodels = AntiLagExt_GetVirtualBmodelCount ();
		for (i = 0; i < nbmodels; i++)
		{
			const antilag_bmodel_virtual_t *bv = AntiLagExt_GetVirtualBmodelAt (i);
			if (!bv || !bv->active || bv->hidden || !bv->edict)
				continue;

			touch = bv->edict;
			if (touch->solid != SOLID_BSP)
				continue;
			if (touch == clip->passedict)
				continue;
			if (clip->trace.allsolid)
				return;

			if (bv->absmin[0] > clip->boxmaxs[0]
			|| bv->absmin[1] > clip->boxmaxs[1]
			|| bv->absmin[2] > clip->boxmaxs[2]
			|| bv->absmax[0] < clip->boxmins[0]
			|| bv->absmax[1] < clip->boxmins[1]
			|| bv->absmax[2] < clip->boxmins[2])
				continue;

			headnode = SV_HullForEntity (touch);
			trace = CM_TransformedBoxTrace (clip->start, clip->end,
				clip->mins, clip->maxs, headnode, clip->contentmask,
				(vec_t *)bv->origin, (vec_t *)bv->angles);

			if (trace.allsolid || trace.startsolid ||
			trace.fraction < clip->trace.fraction)
			{
				trace.ent = touch;
				if (clip->trace.startsolid)
				{
					clip->trace = trace;
					clip->trace.startsolid = true;
				}
				else
					clip->trace = trace;
			}
			else if (trace.startsolid)
				clip->trace.startsolid = true;
		}
	}
}


/*
==================
SV_TraceBounds
==================
*/
/*static void SV_TraceBounds (const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, vec3_t boxmins, vec3_t boxmaxs)
{
	if (end[0] > start[0])
	{
		boxmins[0] = start[0] + mins[0] - 1;
		boxmaxs[0] = end[0] + maxs[0] + 1;
	}
	else
	{
		boxmins[0] = end[0] + mins[0] - 1;
		boxmaxs[0] = start[0] + maxs[0] + 1;
	}

	if (end[1] > start[1])
	{
		boxmins[1] = start[1] + mins[1] - 1;
		boxmaxs[1] = end[1] + maxs[1] + 1;
	}
	else
	{
		boxmins[1] = end[1] + mins[1] - 1;
		boxmaxs[1] = start[1] + maxs[1] + 1;
	}

	if (end[2] > start[2])
	{
		boxmins[2] = start[2] + mins[2] - 1;
		boxmaxs[2] = end[2] + maxs[2] + 1;
	}
	else
	{
		boxmins[2] = end[2] + mins[2] - 1;
		boxmaxs[2] = start[2] + maxs[2] + 1;
	}
}*/

/*
==================
SV_Trace

Moves the given mins/maxs volume through the world from start to end.

Passedict and edicts owned by passedict are explicitly not checked.

==================
*/
/*
==================
SV_TraceCoverLine

MASK_SHOT world + non-player live SOLID_BSP trace for opt-in cover-grace checks.
Uses dynamically grown sv_cover_touch for full P32/P33 edict parity and zero idle RSS.
==================
*/
static trace_t SV_TraceCoverLine (vec3_t start, vec3_t end, edict_t *pass)
{
	trace_t	best, tr;
	vec3_t	bmin, bmax;
	int		i, num, max_edicts;

	best = CM_BoxTrace (start, end, vec3_origin, vec3_origin, 0, MASK_SHOT);
	best.ent = ge->edicts;
	if (FLOAT_EQ_ZERO (best.fraction))
		return best;

	max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	if (max_edicts > sv_cover_touch_cap)
	{
		edict_t **grown = (edict_t **)realloc (sv_cover_touch, (size_t)max_edicts * sizeof(edict_t *));
		if (!grown)
			Com_Error (ERR_FATAL, "SV_TraceCoverLine: out of memory (%i)", max_edicts);
		sv_cover_touch = grown;
		sv_cover_touch_cap = max_edicts;
	}

	for (i = 0; i < 3; i++)
	{
		if (end[i] > start[i])
		{
			bmin[i] = start[i] - 1.0f;
			bmax[i] = end[i] + 1.0f;
		}
		else
		{
			bmin[i] = end[i] - 1.0f;
			bmax[i] = start[i] + 1.0f;
		}
	}

	num = SV_AreaEdicts (bmin, bmax, sv_cover_touch, max_edicts, AREA_SOLID);
	for (i = 0; i < num; i++)
	{
		edict_t *touch = sv_cover_touch[i];
		if (touch->solid != SOLID_BSP || touch == pass)
			continue;
		tr = CM_TransformedBoxTrace (start, end, vec3_origin, vec3_origin,
			SV_HullForEntity (touch), MASK_SHOT, touch->s.origin, touch->s.angles);
		if (tr.allsolid || tr.startsolid || tr.fraction < best.fraction)
		{
			tr.ent = touch;
			best = tr;
		}
	}
	return best;
}

trace_t EXPORT SV_Trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, edict_t *passedict, int contentmask)
{
	int			i;
	moveclip_t	clip;
	qboolean	antilag;
	qboolean	in_scope = AntiLagExt_InFireScope ();

	// MH: reset antilag trace info on new non-scoped shot traces only (preserve across
	// GMF_KPX_ANTILAG_SCOPE MDX_HitCheck and across non-MASK_SHOT helper traces such as
	// victim AI cover probes inside T_Damage before TE_BLOOD / TE_SPLASH is multicast).
	if (!in_scope
		&& (contentmask & MASK_SHOT) == MASK_SHOT
		&& (!sv_thinking_client || !passedict || passedict == sv_thinking_client->edict))
	{
		sv.antilag_lastclient = 0;
		VectorClear (sv.antilag_lastdelta);
	}

	if (!mins)
		mins = vec3_origin;

	if (!maxs)
		maxs = vec3_origin;

	memset ( &clip, 0, sizeof ( moveclip_t ) );

#if !KINGPIN
	//r1: server-side hax for bad looping traces
	if (++sv_tracecount >= sv_max_traces_per_frame->intvalue)
	{
		Com_Printf ("GAME ERROR: Bad SV_Trace: %u calls in a single frame, aborting!\n", LOG_SERVER|LOG_GAMEDEBUG|LOG_ERROR, sv_tracecount);
		if (sv_gamedebug->intvalue >= 2)
			Sys_DebugBreak ();

		clip.trace.fraction = 1.0;
		clip.trace.ent = ge->edicts;
		FastVectorCopy (end, clip.trace.endpos);
		//this is really nasty, attempts to overwrite source in Game DLL. may result in flying players and ents if it uses an origin
		//directly!! we may even crash here if we are given a write protected start.
		FastVectorCopy (end, start);
		sv_tracecount = 0;
		return clip.trace;
	}
#endif

	// clip to world
	clip.trace = CM_BoxTrace (start, end, mins, maxs, 0, contentmask);
	clip.trace.ent = ge->edicts;

	if (FLOAT_EQ_ZERO (clip.trace.fraction))
		return clip.trace;		// blocked by the world

	clip.contentmask = contentmask;
	clip.start = start;
	clip.end = end;
	clip.mins = mins;
	clip.maxs = maxs;
	clip.passedict = passedict;

	FastVectorCopy (mins, clip.mins2);
	FastVectorCopy (maxs, clip.maxs2);
	
	// create the bounding box of the entire move
	//SV_TraceBounds ( start, clip.mins2, clip.maxs2, end, clip.boxmins, clip.boxmaxs );
	for ( i=0 ; i<3 ; i++ )
	{
		if ( end[i] > start[i] )
		{
			clip.boxmins[i] = clip.start[i] + clip.mins[i] - 1;
			clip.boxmaxs[i] = clip.end[i] + clip.maxs[i] + 1;
		}
		else
		{
			clip.boxmins[i] = clip.end[i] + clip.mins[i] - 1;
			clip.boxmaxs[i] = clip.start[i] + clip.maxs[i] + 1;
		}
	}

	// MH: move other clients to where they were when a shot was fired with antilag enabled
	antilag = !in_scope
		&& sv_antilag->intvalue // antilag enabled
		&& (contentmask & MASK_SHOT) == MASK_SHOT // probably tracing a shot
		&& passedict && passedict->s.number > 0 && passedict->s.number <= maxclients->intvalue // for a client
		&& (!sv_thinking_client || passedict == sv_thinking_client->edict) // prevent victim-ping rewind in MDX_HitCheck
		&& !(passedict->svflags & SVF_DEADMONSTER) // they aren't dead (skip bloodpool traces)
		&& VectorCompare(maxs, vec3_origin); // no volume (skip flashlight traces)
	if (antilag)
	{
		sv.antilag_lastclient = passedict->s.number;
		AntiLag_Start(passedict, false);
	}

	// clip to other solid entities
	SV_ClipMoveToEntities ( &clip );

	// Opt-in cover-grace filter (sv_antilag_cover_grace_ms, default 0 = disabled)
	if ((antilag || in_scope)
		&& sv_antilag_cover_grace_ms && sv_antilag_cover_grace_ms->intvalue > 0
		&& clip.trace.ent && clip.trace.ent->s.number > 0 && clip.trace.ent->s.number <= maxclients->intvalue)
	{
		int r_ms = in_scope ? AntiLagExt_ScopeRewindMs () : AntiLag_LastRewindMs ();
		if (!AntiLagExt_CheckCoverGrace (start, clip.trace.ent, r_ms, SV_TraceCoverLine))
		{
			edict_t *covered_victim = clip.trace.ent;
			clip.trace = CM_BoxTrace (start, end, mins, maxs, 0, contentmask);
			clip.trace.ent = ge->edicts;
			clip.ignore_ent = covered_victim;
			SV_ClipMoveToEntities (&clip);
		}
	}

	// MH: move clients back to current positions (or record TE_BLOOD live-minus-virtual delta in fire scope)
	if (antilag)
		AntiLag_Finish(&clip.trace);
	else if (in_scope)
		AntiLagExt_RecordScopeHit(&clip.trace, passedict);

	return clip.trace;
}

/*
==================
SV_TraceSolidLine

Fast world-only-first point trace against CONTENTS_SOLID for antiwallhack.
When an opaque world brush blocks the ray, skips SV_AreaEdicts and entity clipping.
==================
*/
trace_t SV_TraceSolidLine (vec3_t start, vec3_t end, edict_t *passedict)
{
	int			i;
	moveclip_t	clip;

	memset (&clip, 0, sizeof(clip));

	// test world BSP first
	clip.trace = CM_BoxTrace (start, end, vec3_origin, vec3_origin, 0, CONTENTS_SOLID);
	clip.trace.ent = ge->edicts;

	if (clip.trace.fraction < 1.0f)
	{
#if KINGPIN
		// opaque world brush blocks line of sight even if an alpha bmodel is closer
		if (!(clip.trace.contents & CONTENTS_ALPHA))
			return clip.trace;
#else
		return clip.trace;
#endif
	}

	if (FLOAT_EQ_ZERO (clip.trace.fraction))
		return clip.trace;

	clip.contentmask = CONTENTS_SOLID;
	clip.start = start;
	clip.end = end;
	clip.mins = vec3_origin;
	clip.maxs = vec3_origin;
	clip.passedict = passedict;

	VectorClear (clip.mins2);
	VectorClear (clip.maxs2);

	for (i = 0; i < 3; i++)
	{
		if (end[i] > start[i])
		{
			clip.boxmins[i] = start[i] - 1.0f;
			clip.boxmaxs[i] = end[i] + 1.0f;
		}
		else
		{
			clip.boxmins[i] = end[i] - 1.0f;
			clip.boxmaxs[i] = start[i] + 1.0f;
		}
	}

	SV_ClipMoveToEntities (&clip);
	return clip.trace;
}
