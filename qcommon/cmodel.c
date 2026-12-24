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
// cmodel.c -- model loading

#include "qcommon.h"

typedef struct
{
	cplane_t	*plane;
	fplane_t	*fastplane;
	int			children[2];		// negative numbers are leafs
} cnode_t;

typedef struct
{
	cplane_t	*plane;
	mapsurface_t	*surface;
} cbrushside_t;

typedef struct
{
	int			contents;
	int			numsides;
	int			firstbrushside;
	int			checkcount;		// to avoid repeated testings
} cbrush_t;

typedef struct
{
	int		numareaportals;
	int		firstareaportal;
	int		floodnum;			// if two areas have equal floodnums, they are connected
	int		floodvalid;
} carea_t;

static int			checkcount;

static char		map_name[MAX_QPATH];

static int			numbrushsides;
static cbrushside_t *map_brushsides;
static int			cap_brushsides;

int			numtexinfo;
mapsurface_t	*map_surfaces;
static int			cap_surfaces;

static int			numplanes;
static cplane_t		*map_planes;		// extra +12 for box hull
static fplane_t		*map_fastplanes;	// extra +12 for box hull
static int			cap_planes;

static int			numnodes;
static cnode_t		*map_nodes;			// extra +12 for box hull
static int			cap_nodes;

static int			numleafs = 1;	// allow leaf funcs to be called without a map
cleaf_t				*map_leafs;
static int			cap_leafs;
static int			emptyleaf, solidleaf;

static int			numleafbrushes;
static uint32		*map_leafbrushes;
static int			cap_leafbrushes;

int					numcmodels;
static cmodel_t		*map_cmodels;
static int			cap_cmodels;

static int			numbrushes;
static cbrush_t		*map_brushes;
static int			cap_brushes;

static int			numvisibility;
static byte			*map_visibility;
static int			cap_visibility;
static dvis_t		*map_vis;

static int			numentitychars;
static char			*map_entitystring;
static int			cap_entitystring;
static char			cm_empty_entstring[1] = {0};

static int			numareas = 1;
static carea_t		*map_areas;
static int			cap_areas;

static int			numareaportals;
static dareaportal_t *map_areaportals;
static int			cap_areaportals;

int			numclusters = 1;

static mapsurface_t	nullsurface;

static int			floodvalid;

static qboolean		*portalopen;
static int			cap_portalopen;

static byte			*pvsrow;
static byte			*phsrow;
static byte			*vis_emptyrow;
static int			visrow_cap;

static qboolean		cmod_is_qbsp;
static qboolean		cmod_has_bspx;
static bspx_lump_t	*cmod_bspx_lumps;
static int			cmod_bspx_numlumps;
static int			cmod_lump_lighting_len;
static int			cmod_num_faces;
static int			cmod_num_verts;


static	cvar_t		*map_noareas;

void	CM_InitBoxHull (void);
void	FloodAreaConnections (void);
void	CM_PurgeVisCache (void);
static void CM_InitVisCache (void);

static qboolean CM_ExtEnabled (void)
{
	return kp_extlimits_world && kp_extlimits_world->intvalue != 0;
}

static void *CM_Calloc (int count, size_t elemsize, const char *label)
{
	void	*p;
	size_t	bytes = (size_t)(count > 0 ? count : 1) * elemsize;

	p = calloc (1, bytes);
	if (!p)
		Com_Error (ERR_FATAL, "cmodel: out of memory allocating %s (%u bytes)", label, (unsigned)bytes);
	return p;
}

static void CM_EnsureVisRows (int clusters)
{
	int	need;

	if (clusters < 1)
		clusters = 1;
	need = ((clusters + 31) >> 5) * 4;
	if (need < 4)
		need = 4;
	if (need <= visrow_cap && pvsrow && phsrow && vis_emptyrow)
		return;
	free (pvsrow);
	free (phsrow);
	free (vis_emptyrow);
	pvsrow = (byte *)CM_Calloc (need, 1, "pvsrow");
	phsrow = (byte *)CM_Calloc (need, 1, "phsrow");
	vis_emptyrow = (byte *)CM_Calloc (need, 1, "vis_emptyrow");
	visrow_cap = need;
}

static void CM_FreeMapData (void)
{
	CM_PurgeVisCache ();
	free (map_brushsides);	map_brushsides = NULL;	cap_brushsides = 0;
	free (map_surfaces);	map_surfaces = NULL;	cap_surfaces = 0;
	free (map_planes);		map_planes = NULL;		cap_planes = 0;
	free (map_fastplanes);	map_fastplanes = NULL;
	free (map_nodes);		map_nodes = NULL;		cap_nodes = 0;
	free (map_leafs);		map_leafs = NULL;		cap_leafs = 0;
	free (map_leafbrushes);	map_leafbrushes = NULL;	cap_leafbrushes = 0;
	free (map_cmodels);		map_cmodels = NULL;		cap_cmodels = 0;
	free (map_brushes);		map_brushes = NULL;		cap_brushes = 0;
	free (map_visibility);	map_visibility = NULL;	cap_visibility = 0;
	map_vis = NULL;
	free (map_entitystring); map_entitystring = NULL; cap_entitystring = 0;
	free (map_areas);		map_areas = NULL;		cap_areas = 0;
	free (map_areaportals);	map_areaportals = NULL;	cap_areaportals = 0;
	free (portalopen);		portalopen = NULL;		cap_portalopen = 0;
	free (cmod_bspx_lumps);	cmod_bspx_lumps = NULL;	cmod_bspx_numlumps = 0;
	cmod_has_bspx = false;
	cmod_is_qbsp = false;
	cmod_lump_lighting_len = 0;
	cmod_num_faces = 0;
	cmod_num_verts = 0;
}

static void CM_EnsureNullMap (void)
{
	if (!map_cmodels)
	{
		cap_cmodels = 1;
		map_cmodels = (cmodel_t *)CM_Calloc (cap_cmodels, sizeof(*map_cmodels), "map_cmodels");
	}
	if (!map_leafs)
	{
		cap_leafs = 1;
		map_leafs = (cleaf_t *)CM_Calloc (cap_leafs, sizeof(*map_leafs), "map_leafs");
	}
	if (!map_areas)
	{
		cap_areas = 1;
		map_areas = (carea_t *)CM_Calloc (cap_areas, sizeof(*map_areas), "map_areas");
	}
	if (!portalopen)
	{
		cap_portalopen = MAX_MAP_AREAPORTALS;
		portalopen = (qboolean *)CM_Calloc (cap_portalopen, sizeof(*portalopen), "portalopen");
	}
	CM_EnsureVisRows (numclusters);
}

byte	*cmod_base;
int		cmod_size;

static void CMod_ParseBSPX (const dheader_t *header)
{
	int		i;
	int		max_end = (int)sizeof(dheader_t);
	int		bspx_ofs;
	bspx_header_t	bh;
	int		numlumps;
	size_t	dir_bytes;

	cmod_has_bspx = false;
	cmod_bspx_numlumps = 0;
	free (cmod_bspx_lumps);
	cmod_bspx_lumps = NULL;

	for (i = 0; i < MAX_LUMPS; i++)
	{
		int end;
		if (i == LUMP_POP)
			continue;
		if (header->lumps[i].filelen <= 0)
			continue;
		end = header->lumps[i].fileofs + header->lumps[i].filelen;
		if (end > max_end)
			max_end = end;
	}

	bspx_ofs = (max_end + 3) & ~3;
	if (bspx_ofs < 0 || bspx_ofs + (int)sizeof(bspx_header_t) > cmod_size)
		return;

	memcpy (&bh, cmod_base + bspx_ofs, sizeof(bh));
	bh.ident = LittleLong (bh.ident);
	bh.numlumps = LittleLong (bh.numlumps);
	if (bh.ident != IDBSPXHEADER)
		return;

	numlumps = bh.numlumps;
	if (numlumps <= 0 || numlumps > KPX_MAX_BSPX_LUMPS)
		return;

	dir_bytes = (size_t)numlumps * sizeof(bspx_lump_t);
	if ((size_t)bspx_ofs + sizeof(bspx_header_t) + dir_bytes > (size_t)cmod_size)
		return;

	cmod_bspx_lumps = (bspx_lump_t *)CM_Calloc (numlumps, sizeof(bspx_lump_t), "bspx_lumps");
	for (i = 0; i < numlumps; i++)
	{
		bspx_lump_t in_lump;
		memcpy (&in_lump, cmod_base + bspx_ofs + sizeof(bspx_header_t) + (size_t)i * sizeof(bspx_lump_t), sizeof(in_lump));
		in_lump.lumpname[sizeof(in_lump.lumpname) - 1] = 0;
		in_lump.fileofs = LittleLong (in_lump.fileofs);
		in_lump.filelen = LittleLong (in_lump.filelen);
		if (in_lump.fileofs < 0 || in_lump.filelen < 0 || in_lump.fileofs > cmod_size || in_lump.filelen > cmod_size - in_lump.fileofs)
		{
			free (cmod_bspx_lumps);
			cmod_bspx_lumps = NULL;
			return;
		}
		cmod_bspx_lumps[i] = in_lump;
	}
	cmod_bspx_numlumps = numlumps;
	cmod_has_bspx = true;
}

#ifndef DEDICATED_ONLY
int		c_pointcontents;
int		c_traces, c_brush_traces;
#endif

/*
===============================================================================

					MAP LOADING

===============================================================================
*/

/*
=================
CMod_LoadSubmodels
=================
*/
void CMod_LoadSubmodels (lump_t *l)
{
	dmodel_t	*in;
	cmodel_t	*out;
	int			i, j, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : (MAX_MAP_MODELS - 1);

	in = (void *)(cmod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Com_Error (ERR_DROP, "CMod_LoadSubmodels: funny lump size");

	count = l->filelen / sizeof(*in);

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no models");

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many models");

	cap_cmodels = count;
	map_cmodels = (cmodel_t *)CM_Calloc (cap_cmodels, sizeof(*map_cmodels), "map_cmodels");
	numcmodels = count;

	for ( i=0 ; i<count ; i++, in++)
	{
		out = &map_cmodels[i];

		for (j=0 ; j<3 ; j++)
		{	// spread the mins / maxs by a pixel
			out->mins[j] = LittleFloat (in->mins[j]) - 1;
			out->maxs[j] = LittleFloat (in->maxs[j]) + 1;
			out->origin[j] = LittleFloat (in->origin[j]);
		}
		out->headnode = LittleLong (in->headnode);
	}
}


/*
=================
CMod_LoadSurfaces
=================
*/
void CMod_LoadSurfaces (lump_t *l)
{
	texinfo_t	*in;
	mapsurface_t	*out;
	int			i, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_TEXINFO;

	in = (void *)(cmod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Com_Error (ERR_DROP, "CMod_LoadSurfaces: funny lump size");
	count = l->filelen / sizeof(*in);
	if (count < 1)
		Com_Error (ERR_DROP, "CMod_LoadSurfaces: Map with no surfaces");
	if (count > limit)
		Com_Error (ERR_DROP, "CMod_LoadSurfaces: Map has too many surfaces");

	cap_surfaces = count;
	map_surfaces = (mapsurface_t *)CM_Calloc (cap_surfaces, sizeof(*map_surfaces), "map_surfaces");
	numtexinfo = count;
	out = map_surfaces;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		strncpy (out->c.name, in->texture, sizeof(out->c.name)-1);
		strncpy (out->rname, in->texture, sizeof(out->rname)-1);
		out->c.flags = LittleLong (in->flags);
		out->c.value = LittleLong (in->value);
	}
}


/*
=================
CMod_LoadNodes

=================
*/
void CMod_LoadNodes (lump_t *l)
{
	int			child, pnum;
	cnode_t		*out;
	int			i, j, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_NODES;

	if (cmod_is_qbsp)
	{
		dnode_q_t	*in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadNodes: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count < 1)
			Com_Error (ERR_DROP, "Map has no nodes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many nodes");

		cap_nodes = count + 12;
		map_nodes = (cnode_t *)CM_Calloc (cap_nodes, sizeof(*map_nodes), "map_nodes");
		out = map_nodes;
		numnodes = count;

		for (i=0 ; i<count ; i++, out++, in++)
		{
			pnum = LittleLong (in->planenum);
			if (pnum < 0 || pnum >= numplanes)
				Com_Error (ERR_DROP, "CMod_LoadNodes: bad planenum");
			out->plane = map_planes + pnum;
			out->fastplane = map_fastplanes + pnum;
			for (j=0 ; j<2 ; j++)
			{
				child = LittleLong (in->children[j]);
				out->children[j] = child;
			}
		}
	}
	else
	{
		dnode_t		*in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadNodes: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count < 1)
			Com_Error (ERR_DROP, "Map has no nodes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many nodes");

		cap_nodes = count + 12;
		map_nodes = (cnode_t *)CM_Calloc (cap_nodes, sizeof(*map_nodes), "map_nodes");
		out = map_nodes;
		numnodes = count;

		for (i=0 ; i<count ; i++, out++, in++)
		{
			pnum = LittleLong (in->planenum);
			if (pnum < 0 || pnum >= numplanes)
				Com_Error (ERR_DROP, "CMod_LoadNodes: bad planenum");
			out->plane = map_planes + pnum;
			out->fastplane = map_fastplanes + pnum;
			for (j=0 ; j<2 ; j++)
			{
				child = LittleLong (in->children[j]);
				out->children[j] = child;
			}
		}
	}
}

/*
=================
CMod_LoadBrushes

=================
*/
void CMod_LoadBrushes (lump_t *l)
{
	dbrush_t	*in;
	cbrush_t	*out;
	int			i, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_BRUSHES;

	in = (void *)(cmod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Com_Error (ERR_DROP, "CMod_LoadBrushes: funny lump size");
	count = l->filelen / sizeof(*in);

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many brushes");

	cap_brushes = count + 1;
	map_brushes = (cbrush_t *)CM_Calloc (cap_brushes, sizeof(*map_brushes), "map_brushes");
	out = map_brushes;
	numbrushes = count;

	for (i=0 ; i<count ; i++, out++, in++)
	{
		out->firstbrushside = LittleLong(in->firstside);
		out->numsides = LittleLong(in->numsides);
		out->contents = LittleLong(in->contents);
	}
}

/*
=================
CMod_LoadLeafs
=================
*/
void CMod_LoadLeafs (lump_t *l)
{
	int			i;
	cleaf_t		*out;
	int			count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_LEAFS;

	if (cmod_is_qbsp)
	{
		dleaf_q_t	*in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadLeafs: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count < 1)
			Com_Error (ERR_DROP, "Map with no leafs");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafs");

		cap_leafs = count + 1;
		map_leafs = (cleaf_t *)CM_Calloc (cap_leafs, sizeof(*map_leafs), "map_leafs");
		out = map_leafs;
		numleafs = count;
		numclusters = 0;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			out->contents = LittleLong (in->contents);
			out->cluster = LittleLong (in->cluster);
			out->area = LittleLong (in->area);
			out->firstleafbrush = (uint32)LittleLong (in->firstleafbrush);
			out->numleafbrushes = (uint32)LittleLong (in->numleafbrushes);

			if (out->cluster >= numclusters)
				numclusters = out->cluster + 1;
		}
	}
	else
	{
		dleaf_t		*in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadLeafs: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count < 1)
			Com_Error (ERR_DROP, "Map with no leafs");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafs");

		cap_leafs = count + 1;
		map_leafs = (cleaf_t *)CM_Calloc (cap_leafs, sizeof(*map_leafs), "map_leafs");
		out = map_leafs;
		numleafs = count;
		numclusters = 0;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			out->contents = LittleLong (in->contents);
			out->cluster = LittleShort (in->cluster);
			out->area = LittleShort (in->area);
			out->firstleafbrush = (uint16)LittleShort (in->firstleafbrush);
			out->numleafbrushes = (uint16)LittleShort (in->numleafbrushes);

			if (out->cluster >= numclusters)
				numclusters = out->cluster + 1;
		}
	}

	if (map_leafs[0].contents != CONTENTS_SOLID)
		Com_Error (ERR_DROP, "Map leaf 0 is not CONTENTS_SOLID");

	solidleaf = 0;
	emptyleaf = -1;
	for (i=1 ; i<numleafs ; i++)
	{
		if (!map_leafs[i].contents)
		{
			emptyleaf = i;
			break;
		}
	}
	if (emptyleaf == -1)
		Com_Error (ERR_DROP, "Map does not have an empty leaf");
}

/*
=================
CMod_LoadPlanes
=================
*/
void CMod_LoadPlanes (lump_t *l)
{
	int			i, j;
	cplane_t	*out;
	fplane_t	*fout;
	dplane_t 	*in;
	int			count;
	int			bits;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_PLANES;

	in = (void *)(cmod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Com_Error (ERR_DROP, "CMod_LoadPlanes: funny lump size");
	count = l->filelen / sizeof(*in);

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no planes");
	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many planes");

	cap_planes = count + 12;
	map_planes = (cplane_t *)CM_Calloc (cap_planes, sizeof(*map_planes), "map_planes");
	map_fastplanes = (fplane_t *)CM_Calloc (cap_planes, sizeof(*map_fastplanes), "map_fastplanes");
	out = map_planes;
	fout = map_fastplanes;
	numplanes = count;

	for ( i=0 ; i<count ; i++, in++, out++, fout++)
	{
		bits = 0;
		for (j=0 ; j<3 ; j++)
		{
			out->normal[j] = LittleFloat (in->normal[j]);
			if (FLOAT_LT_ZERO(out->normal[j]))
				bits |= 1<<j;
		}

		out->dist = LittleFloat (in->dist);
		if (LittleLong (in->type) > 5)
			Com_Error (ERR_DROP, "CMod_LoadPlanes: bad plane type %u (expected 0-5)", LittleLong (in->type));
		out->type = (byte)LittleLong (in->type);
		out->signbits = (byte)bits;

		//r1ch: "fast" planes, less byte->int work needed
		fout->dist = out->dist;
		fout->type = LittleLong (in->type);
		fout->signbits = bits;
		FastVectorCopy (out->normal, fout->normal);
	}
}

/*
=================
CMod_LoadLeafBrushes
=================
*/
void CMod_LoadLeafBrushes (lump_t *l)
{
	int			i;
	uint32		*out;
	int			count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : (MAX_MAP_LEAFBRUSHES - 1);

	if (cmod_is_qbsp)
	{
		uint32 *in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadLeafBrushes: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count < 1)
			Com_Error (ERR_DROP, "Map with no leafbrushes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafbrushes");

		cap_leafbrushes = count + 1;
		map_leafbrushes = (uint32 *)CM_Calloc (cap_leafbrushes, sizeof(*map_leafbrushes), "map_leafbrushes");
		out = map_leafbrushes;
		numleafbrushes = count;

		for ( i=0 ; i<count ; i++, in++, out++)
			*out = (uint32)LittleLong (*in);
	}
	else
	{
		uint16 *in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadLeafBrushes: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count < 1)
			Com_Error (ERR_DROP, "Map with no planes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafbrushes");

		cap_leafbrushes = count + 1;
		map_leafbrushes = (uint32 *)CM_Calloc (cap_leafbrushes, sizeof(*map_leafbrushes), "map_leafbrushes");
		out = map_leafbrushes;
		numleafbrushes = count;

		for ( i=0 ; i<count ; i++, in++, out++)
			*out = (uint16)LittleShort (*in);
	}
}

/*
=================
CMod_LoadBrushSides
=================
*/
void CMod_LoadBrushSides (lump_t *l)
{
	int			i, j;
	cbrushside_t *out;
	int			count;
	int			num;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_BRUSHSIDES;

	if (cmod_is_qbsp)
	{
		dbrushside_q_t *in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadBrushSides: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many brushsides (%d)", count);

		cap_brushsides = count + 6;
		map_brushsides = (cbrushside_t *)CM_Calloc (cap_brushsides, sizeof(*map_brushsides), "map_brushsides");
		out = map_brushsides;
		numbrushsides = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			num = LittleLong (in->planenum);
			if (num < 0 || num >= numplanes)
				Com_Error (ERR_DROP, "Bad brushside planenum");
			out->plane = &map_planes[num];
			j = LittleLong (in->texinfo);
			if (j >= numtexinfo)
				Com_Error (ERR_DROP, "Bad brushside texinfo (%d > %d)", j, numtexinfo);
			else if (j < 0)
				out->surface = &nullsurface;
			else
				out->surface = &map_surfaces[j];
		}
	}
	else
	{
		dbrushside_t *in = (void *)(cmod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Com_Error (ERR_DROP, "CMod_LoadBrushSides: funny lump size");
		count = l->filelen / sizeof(*in);
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many planes (%d > 65536)", count);

		cap_brushsides = count + 6;
		map_brushsides = (cbrushside_t *)CM_Calloc (cap_brushsides, sizeof(*map_brushsides), "map_brushsides");
		out = map_brushsides;
		numbrushsides = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			num = (uint16)LittleShort (in->planenum);
			if (num < 0 || num >= numplanes)
				Com_Error (ERR_DROP, "Bad brushside planenum");
			out->plane = &map_planes[num];
			j = LittleShort (in->texinfo);
			if (j >= numtexinfo)
				Com_Error (ERR_DROP, "Bad brushside texinfo (%d > %d)", j, numtexinfo);
			else if (j < 0)
				out->surface = &nullsurface;
			else
				out->surface = &map_surfaces[j];
		}
	}
}

/*
=================
CMod_LoadAreas
=================
*/
void CMod_LoadAreas (lump_t *l)
{
	int			i;
	carea_t		*out;
	darea_t 	*in;
	int			count;
	int			limit = (CM_ExtEnabled () && kp_extlimits_game && kp_extlimits_game->intvalue) ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_AREAS;

	in = (void *)(cmod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Com_Error (ERR_DROP, "CMod_LoadAreas: funny lump size");
	count = l->filelen / sizeof(*in);

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many areas");

	cap_areas = count > 0 ? count : 1;
	map_areas = (carea_t *)CM_Calloc (cap_areas, sizeof(*map_areas), "map_areas");
	out = map_areas;
	numareas = count > 0 ? count : 1;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		out->numareaportals = LittleLong (in->numareaportals);
		out->firstareaportal = LittleLong (in->firstareaportal);
		out->floodvalid = 0;
		out->floodnum = 0;
	}
}

/*
=================
CMod_LoadAreaPortals
=================
*/
void CMod_LoadAreaPortals (lump_t *l)
{
	int			i;
	dareaportal_t		*out;
	dareaportal_t 	*in;
	int			count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_AREAPORTALS;

	in = (void *)(cmod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Com_Error (ERR_DROP, "CMod_LoadAreaPortals: funny lump size");

	count = l->filelen / sizeof(*in);

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many areaportals");

	cap_areaportals = count > 0 ? count : 1;
	map_areaportals = (dareaportal_t *)CM_Calloc (cap_areaportals, sizeof(*map_areaportals), "map_areaportals");
	out = map_areaportals;
	numareaportals = count;

	cap_portalopen = (count + 1 > MAX_MAP_AREAPORTALS) ? (count + 1) : MAX_MAP_AREAPORTALS;
	portalopen = (qboolean *)CM_Calloc (cap_portalopen, sizeof(*portalopen), "portalopen");

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		out->portalnum = LittleLong (in->portalnum);
		out->otherarea = LittleLong (in->otherarea);
	}
}

/*
=================
CMod_LoadVisibility
=================
*/
void CMod_LoadVisibility (lump_t *l)
{
	int		i;
	int		limit = CM_ExtEnabled () ? KPX_MAX_MAP_VISIBILITY : MAX_MAP_VISIBILITY;

	CM_PurgeVisCache ();
	free (map_visibility);
	map_visibility = NULL;
	cap_visibility = 0;
	map_vis = NULL;

	numvisibility = l->filelen;
	if (l->filelen > limit)
		Com_Error (ERR_DROP, "Map has too large visibility lump");

	cap_visibility = l->filelen > (int)sizeof(dvis_t) ? l->filelen : (int)sizeof(dvis_t);
	map_visibility = (byte *)CM_Calloc (cap_visibility, 1, "map_visibility");
	map_vis = (dvis_t *)map_visibility;

	if (l->filelen > 0)
	{
		memcpy (map_visibility, cmod_base + l->fileofs, l->filelen);

		map_vis->numclusters = LittleLong (map_vis->numclusters);
		for (i=0 ; i<map_vis->numclusters ; i++)
		{
			map_vis->bitofs[i][0] = LittleLong (map_vis->bitofs[i][0]);
			map_vis->bitofs[i][1] = LittleLong (map_vis->bitofs[i][1]);
		}
		if (map_vis->numclusters > numclusters)
			numclusters = map_vis->numclusters;
	}
}


/*
=================
CMod_LoadEntityString
=================
*/
void CMod_LoadEntityString (lump_t *l)
{
	int	limit = CM_ExtEnabled () ? KPX_MAX_MAP_ENTSTRING : MAX_MAP_ENTSTRING;

	numentitychars = l->filelen;
	if (l->filelen > limit)
		Com_Error (ERR_DROP, "Map has too large entity lump (%d > %d)", l->filelen, limit);

	cap_entitystring = l->filelen + 1;
	map_entitystring = (char *)CM_Calloc (cap_entitystring, 1, "map_entitystring");
	if (l->filelen > 0)
		memcpy (map_entitystring, cmod_base + l->fileofs, l->filelen);
	map_entitystring[l->filelen] = 0;
}

qboolean CM_MapWillLoad (const char *name)
{
	char			csname[MAX_QPATH];

	if (!name || !name[0])
		return true;

	Com_sprintf (csname, sizeof(csname), "%s.override", name);

	if (FS_LoadFile (csname, NULL) != -1)
		return true;

	if (FS_LoadFile (name, NULL) != -1)
		return true;

	return false;
}

/*
==================
CM_LoadMap

Loads in the map and all submodels
==================
*/
cmodel_t *CM_LoadMap (const char *name, qboolean clientload, uint32 *checksum)
{
	char			newname[MAX_QPATH];
	byte			*buf;
	int				i;
	dheader_t		header;
	uint32			length;
	uint32			override_bits;
	static uint32	last_checksum;
	map_noareas = Cvar_Get ("map_noareas", "0", 0);

	if (name && !strcmp (map_name, name) && (clientload || !Cvar_IntValue ("flushmap")) )
	{
		CM_EnsureNullMap ();
		*checksum = last_checksum;
		if (!clientload)
		{
			memset (portalopen, 0, cap_portalopen * sizeof(*portalopen));
			FloodAreaConnections ();
		}
		CM_InitVisCache ();
		return &map_cmodels[0];		// still have the right version
	}

	// free old stuff
	CM_FreeMapData ();
	numbrushsides = 0;
	numtexinfo = 0;
	numplanes = 0;
	numnodes = 0;
	numleafs = 0;
	numleafbrushes = 0;
	numcmodels = 0;
	numbrushes = 0;
	numvisibility = 0;
	numentitychars = 0;
	numareas = 0;
	numareaportals = 0;
	map_name[0] = 0; // MH: put back

	if (!name || !name[0])
	{
		numleafs = 1;
		numclusters = 1;
		numareas = 1;
		CM_EnsureNullMap ();
		last_checksum = 0;
		*checksum = 0;
		return &map_cmodels[0];			// cinematic servers won't have anything at all
	}

	//
	// load the file
	//

	override_bits = 0;

	//r1: allow transparent server-side map entity replacement
	if (!clientload)
	{
		char			csname[MAX_QPATH];
		char			*script;

		Com_sprintf (csname, sizeof(csname), "%s.override", name);

		// MH: Kingpin override files include the source map name in a first line comment
		length = FS_LoadFile(csname, (void**)&script);
		if (script)
		{
			char *p;
			uint32 maxent = CM_ExtEnabled () ? KPX_MAX_MAP_ENTSTRING : MAX_MAP_ENTSTRING;
			if (script[0] != '/' || script[1] != '/' || !(p = strpbrk(script, "\r\n")))
				Com_Error (ERR_DROP, "CM_LoadMap: %s is missing source map name in first line", csname);
			*p++ = 0;
			length -= (uint32)(p - script);
			if (!length || length >= maxent)
				Com_Error (ERR_DROP, "CM_LoadMap: bad entity string size %u in %s", length, csname);
			Com_sprintf (newname, sizeof(newname), "maps/%s.bsp", script + 2);
			name = newname;
			cap_entitystring = (int)length + 1;
			map_entitystring = (char *)CM_Calloc (cap_entitystring, 1, "map_entitystring");
			memcpy(map_entitystring, p, length);
			map_entitystring[length] = 0;
			numentitychars = (int)length;
			FS_FreeFile(script);
			override_bits = 5;
		}
	}

	length = FS_LoadFile (name, (void **)&buf);

	if (!buf)
	{
		if (!developer->intvalue || !clientload)
		{
			//r1: ugly, but flush fs cache in case they install it (now with right place!)
			FS_FlushCache ();
			Com_Error (ERR_DROP, "Couldn't load %s", name);
		}
		else
		{
			Com_Printf ("WARNING: Map not found, connecting in null map mode!\n", LOG_GENERAL);
			numleafs = 1;
			numclusters = 1;
			numareas = 1;
			CM_EnsureNullMap ();
			last_checksum = 0;
			*checksum = 0;
			return &map_cmodels[0];
		}
	}

	if (length < sizeof(dheader_t))
	{
		FS_FreeFile (buf);
		Com_Error (ERR_DROP, "CM_LoadMap: %s is truncated", name);
	}

	if (!(override_bits & 2))
		last_checksum = LittleLong (Com_BlockChecksum (buf, length));

	*checksum = last_checksum;

	header = *(dheader_t *)buf;

	cmod_base = (byte *)buf;
	cmod_size = (int)length;

	//r1: check header pointers point within allocated data
	for (i = 0; i < MAX_LUMPS; i++)
	{
		//for some reason there are unused lumps with invalid values
		if (i == LUMP_POP)
			continue;

		if (header.lumps[i].fileofs < 0 || header.lumps[i].filelen < 0 ||
			header.lumps[i].fileofs + header.lumps[i].filelen > cmod_size)
		{
			FS_FreeFile (buf);
			Com_Error (ERR_DROP, "CM_LoadMap: lump %d offset %d of size %d is out of bounds\n%s is probably truncated or otherwise corrupted", i, header.lumps[i].fileofs, header.lumps[i].filelen, name);
		}
	}

#if Q_BIGENDIAN
	for (i=0 ; i<sizeof(dheader_t)/4 ; i++)
		((int *)&header)[i] = LittleLong ( ((int *)&header)[i]);
#endif

	if (header.ident == IDQBSPHEADER)
	{
		if (!CM_ExtEnabled ())
		{
			FS_FreeFile (buf);
			Com_Error (ERR_DROP, "CM_LoadMap: %s uses QBSP extended format (enable kp_extlimits_world 1)", name);
		}
		cmod_is_qbsp = true;
	}
	else if (header.ident == IDBSPHEADER)
	{
		cmod_is_qbsp = false;
	}
	else
	{
		FS_FreeFile (buf);
		Com_Error (ERR_DROP, "CM_LoadMap: %s has unknown ident %i", name, header.ident);
	}

	if (header.version != BSPVERSION)
	{
		//r1: free
		FS_FreeFile (buf);
		Com_Error (ERR_DROP, "CM_LoadMap: %s has wrong version number (%i should be %i)"
		, name, header.version, BSPVERSION);
	}

	cmod_lump_lighting_len = header.lumps[LUMP_LIGHTING].filelen;
	cmod_num_faces = header.lumps[LUMP_FACES].filelen / (int)(cmod_is_qbsp ? sizeof(dface_q_t) : sizeof(dface_t));
	cmod_num_verts = header.lumps[LUMP_VERTEXES].filelen / (int)sizeof(dvertex_t);
	CMod_ParseBSPX (&header);

	// load into heap
	CMod_LoadSurfaces (&header.lumps[LUMP_TEXINFO]);
	CMod_LoadLeafs (&header.lumps[LUMP_LEAFS]);
	CMod_LoadLeafBrushes (&header.lumps[LUMP_LEAFBRUSHES]);
	CMod_LoadPlanes (&header.lumps[LUMP_PLANES]);
	CMod_LoadBrushes (&header.lumps[LUMP_BRUSHES]);
	CMod_LoadBrushSides (&header.lumps[LUMP_BRUSHSIDES]);
	CMod_LoadSubmodels (&header.lumps[LUMP_MODELS]);
	CMod_LoadNodes (&header.lumps[LUMP_NODES]);
	CMod_LoadAreas (&header.lumps[LUMP_AREAS]);
	CMod_LoadAreaPortals (&header.lumps[LUMP_AREAPORTALS]);
	CMod_LoadVisibility (&header.lumps[LUMP_VISIBILITY]);

	if (!(override_bits & 4))
		CMod_LoadEntityString (&header.lumps[LUMP_ENTITIES]);

	Z_Free (buf);

	CM_EnsureNullMap ();
	CM_InitBoxHull ();
	CM_InitVisCache ();

	memset (portalopen, 0, cap_portalopen * sizeof(*portalopen));
	FloodAreaConnections ();

	strcpy (map_name, name);

	return &map_cmodels[0];
}

const char *CM_MapName (void)
{
	return map_name;
}

qboolean CM_IsQBSP (void)
{
	return cmod_is_qbsp;
}

int CM_NumAreas (void)
{
	return numareas;
}

void CM_WorldBounds (vec3_t mins, vec3_t maxs)
{
	if (numcmodels > 0 && map_cmodels)
	{
		VectorCopy (map_cmodels[0].mins, mins);
		VectorCopy (map_cmodels[0].maxs, maxs);
	}
	else
	{
		VectorClear (mins);
		VectorClear (maxs);
	}
}

qboolean CM_HasBSPX (void)
{
	return cmod_has_bspx;
}

int CM_BSPXNumLumps (void)
{
	return cmod_bspx_numlumps;
}

qboolean CM_FindBSPXLump (const char *name, int *out_ofs, int *out_len)
{
	int i;
	if (!cmod_has_bspx || !cmod_bspx_lumps || !name || !name[0])
		return false;
	for (i = 0; i < cmod_bspx_numlumps; i++)
	{
		if (!Q_stricmp (cmod_bspx_lumps[i].lumpname, name))
		{
			if (out_ofs) *out_ofs = cmod_bspx_lumps[i].fileofs;
			if (out_len) *out_len = cmod_bspx_lumps[i].filelen;
			return true;
		}
	}
	return false;
}

void CM_GetRenderLimits (int *out_lighting_bytes, int *out_faces, int *out_verts)
{
	if (out_lighting_bytes) *out_lighting_bytes = cmod_lump_lighting_len;
	if (out_faces) *out_faces = cmod_num_faces;
	if (out_verts) *out_verts = cmod_num_verts;
}

/*
==================
CM_InlineModel
==================
*/
cmodel_t	*CM_InlineModel (const char *name)
{
	int		num;

	if (!name || name[0] != '*')
		Com_Error (ERR_DROP, "CM_InlineModel: bad name: %s", name);
	num = atoi (name+1);
	if (num < 1 || num >= numcmodels)
		Com_Error (ERR_DROP, "CM_InlineModel: bad number: %d (%d total cmodels)", num, numcmodels);

	return &map_cmodels[num];
}

/*__inline int	CM_NumClusters (void)
{
	return numclusters;
}

__inline int	CM_NumInlineModels (void)
{
	return numcmodels;
}*/

char	*CM_EntityString (void)
{
	return map_entitystring ? map_entitystring : cm_empty_entstring;
}

/*int		CM_LeafContents (int leafnum)
{
	if (leafnum < 0 || leafnum >= numleafs)
		Com_Error (ERR_DROP, "CM_LeafContents: bad number");
	return map_leafs[leafnum].contents;
}*/

/*
__inline int	CM_LeafCluster (int leafnum)
{
#ifndef DEDICATED_ONLY
	if (leafnum < 0 || leafnum >= numleafs)
		Com_Error (ERR_DROP, "CM_LeafCluster: bad number");
#endif
	return map_leafs[leafnum].cluster;
}

__inline int	 CM_LeafArea (int leafnum)
{
#ifndef DEDICATED_ONLY
	if (leafnum < 0 || leafnum >= numleafs)
		Com_Error (ERR_DROP, "CM_LeafArea: bad number");
#endif
	return map_leafs[leafnum].area;
}*/

//=======================================================================


fplane_t	*fbox_planes;
cplane_t	*box_planes;
int			box_headnode;
cbrush_t	*box_brush;
cleaf_t		*box_leaf;

/*
===================
CM_InitBoxHull

Set up the planes and nodes so that the six floats of a bounding box
can just be stored out and get a proper clipping hull structure.
===================
*/
void CM_InitBoxHull (void)
{
	int			i;
	int			side;
	cnode_t		*c;
	cplane_t	*p;
	fplane_t	*f;
	cbrushside_t	*s;

	box_headnode = numnodes;
	box_planes = &map_planes[numplanes];
	fbox_planes = &map_fastplanes[numplanes];

	if (numnodes+6 > cap_nodes
		|| numbrushes+1 > cap_brushes
		|| numleafbrushes+1 > cap_leafbrushes
		|| numbrushsides+6 > cap_brushsides
		|| numplanes+12 > cap_planes)
		Com_Error (ERR_DROP, "Not enough room for box tree");

	box_brush = &map_brushes[numbrushes];
	box_brush->numsides = 6;
	box_brush->firstbrushside = numbrushsides;
	box_brush->contents = CONTENTS_MONSTER;

	box_leaf = &map_leafs[numleafs];
	box_leaf->contents = CONTENTS_MONSTER;
	box_leaf->firstleafbrush = numleafbrushes;
	box_leaf->numleafbrushes = 1;

	map_leafbrushes[numleafbrushes] = numbrushes;

	for (i=0 ; i<6 ; i++)
	{
		side = i&1;

		// brush sides
		s = &map_brushsides[numbrushsides+i];
		s->plane = 	map_planes + (numplanes+i*2+side);
		s->surface = &nullsurface;

		// nodes
		c = &map_nodes[box_headnode+i];
		c->plane = map_planes + (numplanes+i*2);
		c->fastplane = map_fastplanes + (numplanes+i*2);
		c->children[side] = -1 - emptyleaf;

		if (i != 5)
			c->children[side^1] = box_headnode+i + 1;
		else
			c->children[side^1] = -1 - numleafs;

		// planes
		p = &box_planes[i*2];
		p->type = i>>1;
		p->signbits = 0;
		VectorClear (p->normal);
		p->normal[i>>1] = 1;

		p = &box_planes[i*2+1];
		p->type = 3 + (i>>1);
		p->signbits = 0;
		VectorClear (p->normal);
		p->normal[i>>1] = -1;

		f = &fbox_planes[i*2];
		f->type = i>>1;
		f->signbits = 0;
		VectorClear (f->normal);
		f->normal[i>>1] = 1;

		f = &fbox_planes[i*2+1];
		f->type = 3 + (i>>1);
		f->signbits = 0;
		VectorClear (f->normal);
		f->normal[i>>1] = -1;
	}	
}


/*
===================
CM_HeadnodeForBox

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
===================
*/
int	CM_HeadnodeForBox (const vec3_t mins, const vec3_t maxs)
{
	box_planes[0].dist = fbox_planes[0].dist = maxs[0];
	box_planes[1].dist = fbox_planes[1].dist = -maxs[0];
	box_planes[2].dist = fbox_planes[2].dist = mins[0];
	box_planes[3].dist = fbox_planes[3].dist = -mins[0];
	box_planes[4].dist = fbox_planes[4].dist = maxs[1];
	box_planes[5].dist = fbox_planes[5].dist = -maxs[1];
	box_planes[6].dist = fbox_planes[6].dist = mins[1];
	box_planes[7].dist = fbox_planes[7].dist = -mins[1];
	box_planes[8].dist = fbox_planes[8].dist = maxs[2];
	box_planes[9].dist = fbox_planes[9].dist = -maxs[2];
	box_planes[10].dist = fbox_planes[10].dist = mins[2];
	box_planes[11].dist = fbox_planes[11].dist = -mins[2];

	return box_headnode;
}


/*
==================
CM_PointLeafnum_r

==================
*/
int CM_PointLeafnum_r (const vec3_t p, int num)
{
	float		d;
	cnode_t		*node;
	fplane_t	*plane;

	while (num >= 0)
	{
		node = &map_nodes[num];
		plane = node->fastplane;
		
		if (plane->type < 3)
			d = p[plane->type] - plane->dist;
		else
			d = DotProduct (plane->normal, p) - plane->dist;
		if (d < 0)
			num = node->children[1];
		else
			num = node->children[0];
	}

#ifndef DEDICATED_ONLY
	c_pointcontents++;		// optimize counter
#endif

	return -1 - num;
}

int CM_PointLeafnum (const vec3_t p)
{
	if (!numplanes)
		return 0;		// sound may call this without map loaded
	return CM_PointLeafnum_r (p, 0);
}



/*
=============
CM_BoxLeafnums

Fills in a list of all the leafs touched
=============
*/
int		leaf_count, leaf_maxcount;
int		*leaf_list;
float	*leaf_mins, *leaf_maxs;
int		leaf_topnode;

void CM_BoxLeafnums_r (int nodenum)
{
	cplane_t	*plane;
	cnode_t		*node;
	int			s;

	for (;;)
	{
		if (nodenum < 0)
		{
			if (leaf_count >= leaf_maxcount)
			{
				return;
			}
			leaf_list[leaf_count++] = -1 - nodenum;
			return;
		}
	
		node = &map_nodes[nodenum];
		plane = node->plane;
//		s = BoxOnPlaneSide (leaf_mins, leaf_maxs, plane);
		s = BOX_ON_PLANE_SIDE(leaf_mins, leaf_maxs, plane);
		if (s == 1)
			nodenum = node->children[0];
		else if (s == 2)
			nodenum = node->children[1];
		else
		{	// go down both
			if (leaf_topnode == -1)
				leaf_topnode = nodenum;
			CM_BoxLeafnums_r (node->children[0]);
			nodenum = node->children[1];
		}

	}
}

int	CM_BoxLeafnums_headnode (vec3_t mins, vec3_t maxs, int *list, int listsize, int headnode, int /*@null@*/*topnode)
{
	leaf_list = list;
	leaf_count = 0;
	leaf_maxcount = listsize;
	leaf_mins = mins;
	leaf_maxs = maxs;

	leaf_topnode = -1;

	CM_BoxLeafnums_r (headnode);

	if (topnode)
		*topnode = leaf_topnode;

	return leaf_count;
}

int	CM_BoxLeafnums (vec3_t mins, vec3_t maxs, int *list, int listsize, int /*@null@*/*topnode)
{
	CM_EnsureNullMap ();
	return CM_BoxLeafnums_headnode (mins, maxs, list,
		listsize, map_cmodels[0].headnode, topnode);
}



/*
==================
CM_PointContents

==================
*/
int CM_PointContents (const vec3_t p, int headnode)
{
	if (!numnodes)	// map not loaded
		return 0;

	return map_leafs[CM_PointLeafnum_r (p, headnode)].contents;
}

/*
==================
CM_TransformedPointContents

Handles offseting and rotation of the end points for moving and
rotating entities
==================
*/
int	CM_TransformedPointContents (vec3_t p, int headnode, vec3_t origin, vec3_t angles)
{
	vec3_t		p_l;
	vec3_t		temp;
	vec3_t		forward, right, up;
	int			l;

	// subtract origin offset
	VectorSubtract (p, origin, p_l);

	// rotate start and end into the models frame of reference
	if (headnode != box_headnode && 
	(FLOAT_NE_ZERO(angles[0]) || FLOAT_NE_ZERO(angles[1]) || FLOAT_NE_ZERO(angles[2])) )
	{
		AngleVectors (angles, forward, right, up);

		FastVectorCopy (p_l, temp);
		p_l[0] = DotProduct (temp, forward);
		p_l[1] = -DotProduct (temp, right);
		p_l[2] = DotProduct (temp, up);
	}

	l = CM_PointLeafnum_r (p_l, headnode);

	return map_leafs[l].contents;
}


/*
===============================================================================

BOX TRACING

===============================================================================
*/

// 1/32 epsilon to keep floating point happy
#define	DIST_EPSILON	(0.03125f)

vec3_t	trace_start, trace_end;
vec3_t	trace_mins, trace_maxs;
vec3_t	trace_extents;

trace_t	trace_trace;
int		trace_contents;
qboolean	trace_ispoint;		// optimized case

/*
================
CM_ClipBoxToBrush
================
*/
void CM_ClipBoxToBrush (vec3_t mins, vec3_t maxs, vec3_t p1, vec3_t p2,
					  trace_t *trace, cbrush_t *brush)
{
	int			i, j;
	cplane_t	*plane, *clipplane;
	float		dist;
	float		enterfrac, leavefrac;
	vec3_t		ofs;
	float		d1, d2;
	qboolean	getout, startout;
	float		f;
	cbrushside_t	*side, *leadside;

	enterfrac = -1;
	leavefrac = 1;
	clipplane = NULL;

	if (!brush->numsides)
		return;

#ifndef DEDICATED_ONLY
	c_brush_traces++;
#endif

	getout = false;
	startout = false;
	leadside = NULL;

	for (i=0 ; i<brush->numsides ; i++)
	{
		side = &map_brushsides[brush->firstbrushside+i];
		plane = side->plane;

		if (plane->type < 3 && !plane->signbits)
		{	// fast axial positive plane case (normal[type] == +1)
			dist = trace_ispoint ? plane->dist : (plane->dist - mins[plane->type]);
			d1 = p1[plane->type] - dist;
			d2 = p2[plane->type] - dist;
		}
		else if (plane->type < 3 && plane->signbits == (1 << plane->type))
		{	// fast axial negative plane case (normal[type] == -1)
			dist = trace_ispoint ? plane->dist : (plane->dist + maxs[plane->type]);
			d1 = -p1[plane->type] - dist;
			d2 = -p2[plane->type] - dist;
		}
		else
		{
			if (!trace_ispoint)
			{	// general box case

				// push the plane out apropriately for mins/maxs

				// FIXME: use signbits into 8 way lookup for each mins/maxs
				for (j=0 ; j<3 ; j++)
				{
					if (FLOAT_LT_ZERO(plane->normal[j]))
						ofs[j] = maxs[j];
					else
						ofs[j] = mins[j];
				}
				dist = DotProduct (ofs, plane->normal);
				dist = plane->dist - dist;
			}
			else
			{	// special point case
				dist = plane->dist;
			}

			d1 = DotProduct (p1, plane->normal) - dist;
			d2 = DotProduct (p2, plane->normal) - dist;
		}

		if (d2 > 0)
			getout = true;	// endpoint is not in solid

		if (d1 > 0)
			startout = true;

		// if completely in front of face, no intersection
		if (d1 > 0 && d2 >= d1)
			return;

		if (d1 <= 0 && d2 <= 0)
			continue;

		// crosses face
		if (d1 > d2)
		{	// enter
			f = (d1-DIST_EPSILON) / (d1-d2);
			if (f > enterfrac)
			{
				enterfrac = f;
				clipplane = plane;
				leadside = side;
			}
		}
		else
		{	// leave
			f = (d1+DIST_EPSILON) / (d1-d2);
			if (f < leavefrac)
				leavefrac = f;
		}
	}

	if (!startout)
	{	// original point was inside brush
		trace->startsolid = true;
		if (!getout)
			trace->allsolid = true;
		return;
	}
	if (enterfrac < leavefrac)
	{
		if (enterfrac > -1 && enterfrac < trace->fraction)
		{
			if (enterfrac < 0)
				enterfrac = 0;
			
			if (!leadside)
				Com_Error (ERR_DROP, "CM_ClipBoxToBrush: missing leadside");

			trace->fraction = enterfrac;
			trace->plane = *clipplane;
			trace->surface = &(leadside->surface->c);
			trace->contents = brush->contents;
		}
	}
}

/*
================
CM_TestBoxInBrush
================
*/
void CM_TestBoxInBrush (vec3_t mins, vec3_t maxs, vec3_t p1,
					  trace_t *trace, cbrush_t *brush)
{
	int			i, j;
	cplane_t	*plane;
	float		dist;
	vec3_t		ofs;
	float		d1;
	cbrushside_t	*side;

	if (!brush->numsides)
		return;

	for (i=0 ; i<brush->numsides ; i++)
	{
		side = &map_brushsides[brush->firstbrushside+i];
		plane = side->plane;

		// FIXME: special case for axial

		// general box case

		// push the plane out apropriately for mins/maxs

		// FIXME: use signbits into 8 way lookup for each mins/maxs
		for (j=0 ; j<3 ; j++)
		{
			if (FLOAT_LT_ZERO(plane->normal[j]))
				ofs[j] = maxs[j];
			else
				ofs[j] = mins[j];
		}
		dist = DotProduct (ofs, plane->normal);
		dist = plane->dist - dist;

		d1 = DotProduct (p1, plane->normal) - dist;

		// if completely in front of face, no intersection
		if (d1 > 0)
			return;

	}

	// inside this brush
	trace->startsolid = trace->allsolid = true;
	trace->fraction = 0;
	trace->contents = brush->contents;
}


/*
================
CM_TraceToLeaf
================
*/
void CM_TraceToLeaf (int leafnum)
{
	uint32		k;
	int			brushnum;
	cleaf_t		*leaf;
	cbrush_t	*b;

	leaf = &map_leafs[leafnum];
	if ( !(leaf->contents & trace_contents))
		return;
	// trace line against all brushes in the leaf
	for (k=0 ; k<leaf->numleafbrushes ; k++)
	{
		brushnum = map_leafbrushes[leaf->firstleafbrush+k];
		b = &map_brushes[brushnum];
		if (b->checkcount == checkcount)
			continue;	// already checked this brush in another leaf
		b->checkcount = checkcount;

		if ( !(b->contents & trace_contents))
			continue;
		CM_ClipBoxToBrush (trace_mins, trace_maxs, trace_start, trace_end, &trace_trace, b);
		if (FLOAT_EQ_ZERO (trace_trace.fraction))
			return;
	}

}


/*
================
CM_TestInLeaf
================
*/
void CM_TestInLeaf (int leafnum)
{
	uint32		k;
	int			brushnum;
	cleaf_t		*leaf;
	cbrush_t	*b;

	leaf = &map_leafs[leafnum];
	if ( !(leaf->contents & trace_contents))
		return;
	// trace line against all brushes in the leaf
	for (k=0 ; k<leaf->numleafbrushes ; k++)
	{
		brushnum = map_leafbrushes[leaf->firstleafbrush+k];
		b = &map_brushes[brushnum];
		if (b->checkcount == checkcount)
			continue;	// already checked this brush in another leaf
		b->checkcount = checkcount;

		if ( !(b->contents & trace_contents))
			continue;
		CM_TestBoxInBrush (trace_mins, trace_maxs, trace_start, &trace_trace, b);
		if (FLOAT_EQ_ZERO(trace_trace.fraction))
			return;
	}

}

//int recursions = 0;
/*
==================
CM_RecursiveHullCheck

==================
*/
void CM_RecursiveHullCheck (int num, float p1f, float p2f, vec3_t p1, vec3_t p2)
{
	cnode_t		*node;
	fplane_t	*plane;
	float		t1, t2, offset;
	float		frac, frac2;
	float		idist;
	vec3_t		mid;
	int			side;
	float		midf;

	if (trace_trace.fraction <= p1f)
		return;		// already hit something nearer

	//if (++recursions == 512)
	//	Com_Error (ERR_DROP, "CM_RecursiveHullCheck: too many recursions!!");

	// if < 0, we are in a leaf node
	if (num < 0)
	{
		CM_TraceToLeaf (-1-num);
		return;
	}

	//
	// find the point distances to the seperating plane
	// and the offset for the size of the box
	//
	node = &map_nodes[num];
	plane = node->fastplane;

	//if (node->plane->type != plane->type || node->plane->dist != plane->dist || !VectorCompare (node->plane->normal, plane->normal))
	//	Sys_DebugBreak ();

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
		offset = trace_extents[plane->type];
	}
	else
	{
		t1 = DotProduct (plane->normal, p1) - plane->dist;
		t2 = DotProduct (plane->normal, p2) - plane->dist;
		if (trace_ispoint)
			offset = 0;
		else
			offset = (float)fabs(trace_extents[0]*plane->normal[0]) +
				(float)fabs(trace_extents[1]*plane->normal[1]) +
				(float)fabs(trace_extents[2]*plane->normal[2]);
	}


#if 0
CM_RecursiveHullCheck (node->children[0], p1f, p2f, p1, p2);
CM_RecursiveHullCheck (node->children[1], p1f, p2f, p1, p2);
return;
#endif

	// see which sides we need to consider
	if (t1 >= offset && t2 >= offset)
	{
		CM_RecursiveHullCheck (node->children[0], p1f, p2f, p1, p2);
		return;
	}
	if (t1 < -offset && t2 < -offset)
	{
		CM_RecursiveHullCheck (node->children[1], p1f, p2f, p1, p2);
		return;
	}

	// put the crosspoint DIST_EPSILON pixels on the near side
	if (t1 < t2)
	{
		idist = 1.0f/(t1-t2);
		side = 1;
		frac2 = (t1 + offset + DIST_EPSILON)*idist;
		frac = (t1 - offset + DIST_EPSILON)*idist;
	}
	else if (t1 > t2)
	{
		idist = 1.0f/(t1-t2);
		side = 0;
		frac2 = (t1 - offset - DIST_EPSILON)*idist;
		frac = (t1 + offset + DIST_EPSILON)*idist;
	}
	else
	{
		side = 0;
		frac = 1;
		frac2 = 0;
	}

	// move up to the node
	if (frac < 0)
		frac = 0;
	if (frac > 1)
		frac = 1;
		
	midf = p1f + (p2f - p1f)*frac;

	mid[0] = p1[0] + frac*(p2[0] - p1[0]);
	mid[1] = p1[1] + frac*(p2[1] - p1[1]);
	mid[2] = p1[2] + frac*(p2[2] - p1[2]);

	CM_RecursiveHullCheck (node->children[side], p1f, midf, p1, mid);


	// go past the node
	if (frac2 < 0)
		frac2 = 0;
	if (frac2 > 1)
		frac2 = 1;
		
	midf = p1f + (p2f - p1f)*frac2;
	mid[0] = p1[0] + frac2*(p2[0] - p1[0]);
	mid[1] = p1[1] + frac2*(p2[1] - p1[1]);
	mid[2] = p1[2] + frac2*(p2[2] - p1[2]);

	//if (trace_trace.fraction > midf)
		CM_RecursiveHullCheck (node->children[side^1], midf, p2f, mid, p2);
}



//======================================================================

/*
==================
CM_BoxTrace
==================
*/
trace_t		CM_BoxTrace (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask)
{
	checkcount++;		// for multi-check avoidance

#ifndef DEDICATED_ONLY
	c_traces++;			// for statistics, may be zeroed
#endif

	// fill in a default trace
	memset (&trace_trace, 0, sizeof(trace_trace));

	trace_trace.fraction = 1;
	trace_trace.surface = &(nullsurface.c);

	/*trace_trace.allsolid = false;
	trace_trace.startsolid = false;
	trace_trace.fraction = 1;
	VectorClear (trace_trace.endpos);

	memset (&trace_trace.plane, 0, sizeof(trace_trace.plane));
	trace_trace.surface = &(nullsurface.c);
	trace_trace.contents = 0;
	trace_trace.ent = NULL;*/


	if (!numnodes)	// map not loaded
		return trace_trace;

	trace_contents = brushmask;
	FastVectorCopy (start, trace_start);
	FastVectorCopy (end, trace_end);
	FastVectorCopy (mins, trace_mins);
	FastVectorCopy (maxs, trace_maxs);

	//
	// check for position test special case
	//
	if (start[0] == end[0] && start[1] == end[1] && start[2] == end[2])
	{
		int		leafs[2048];
		int		i, numleafs;
		vec3_t	c1, c2;
		int		topnode;

		VectorAdd (start, mins, c1);
		VectorAdd (start, maxs, c2);

		c1[0] -= 1;
		c2[0] += 1;
		c1[1] -= 1;
		c2[1] += 1;
		c1[2] -= 1;
		c2[2] += 1;

		numleafs = CM_BoxLeafnums_headnode (c1, c2, leafs, 2048, headnode, &topnode);
		for (i=0 ; i<numleafs ; i++)
		{
			CM_TestInLeaf (leafs[i]);
			if (trace_trace.allsolid)
				break;
		}
		FastVectorCopy (start, trace_trace.endpos);
		return trace_trace;
	}

	//
	// check for point special case
	//
	if (FLOAT_EQ_ZERO(mins[0]) && FLOAT_EQ_ZERO(mins[1]) && FLOAT_EQ_ZERO(mins[2])
		&& FLOAT_EQ_ZERO(maxs[0]) && FLOAT_EQ_ZERO(maxs[1]) && FLOAT_EQ_ZERO(maxs[2]))
	{
		trace_ispoint = true;
		VectorClear (trace_extents);
	}
	else
	{
		trace_ispoint = false;
		trace_extents[0] = -mins[0] > maxs[0] ? -mins[0] : maxs[0];
		trace_extents[1] = -mins[1] > maxs[1] ? -mins[1] : maxs[1];
		trace_extents[2] = -mins[2] > maxs[2] ? -mins[2] : maxs[2];
	}

	//
	// general sweeping through world
	//
	//recursions = 0;
	CM_RecursiveHullCheck (headnode, 0, 1, start, end);

	if (trace_trace.fraction == 1.0f)
	{
		FastVectorCopy (end, trace_trace.endpos);
	}
	else
	{
		trace_trace.endpos[0] = start[0] + trace_trace.fraction * (end[0] - start[0]);
		trace_trace.endpos[1] = start[1] + trace_trace.fraction * (end[1] - start[1]);
		trace_trace.endpos[2] = start[2] + trace_trace.fraction * (end[2] - start[2]);
	}
	return trace_trace;
}


/*
==================
CM_TransformedBoxTrace

Handles offseting and rotation of the end points for moving and
rotating entities
==================
*/
//#ifdef _WIN32
//#pragma optimize( "", off )
//#endif


trace_t		CM_TransformedBoxTrace (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask,
						  vec3_t origin, vec3_t angles)
{
	trace_t		trace;
	vec3_t		start_l, end_l;
	vec3_t		a;
	vec3_t		forward, right, up;
	vec3_t		temp;
	qboolean	rotated;

	// subtract origin offset
	VectorSubtract (start, origin, start_l);
	VectorSubtract (end, origin, end_l);

	// rotate start and end into the models frame of reference
	if (headnode != box_headnode && 
	(angles[0] || angles[1] || angles[2]) )
		rotated = true;
	else
		rotated = false;

	if (rotated)
	{
		AngleVectors (angles, forward, right, up);

		FastVectorCopy (start_l, temp);
		start_l[0] = DotProduct (temp, forward);
		start_l[1] = -DotProduct (temp, right);
		start_l[2] = DotProduct (temp, up);

		FastVectorCopy (end_l, temp);
		end_l[0] = DotProduct (temp, forward);
		end_l[1] = -DotProduct (temp, right);
		end_l[2] = DotProduct (temp, up);
	}

	// sweep the box through the model
	trace = CM_BoxTrace (start_l, end_l, mins, maxs, headnode, brushmask);

	if (rotated && trace.fraction != 1.0f)
	{
		// FIXME: figure out how to do this with existing angles
		VectorNegate (angles, a);
		AngleVectors (a, forward, right, up);

		FastVectorCopy (trace.plane.normal, temp);
		trace.plane.normal[0] = DotProduct (temp, forward);
		trace.plane.normal[1] = -DotProduct (temp, right);
		trace.plane.normal[2] = DotProduct (temp, up);
	}

	trace.endpos[0] = start[0] + trace.fraction * (end[0] - start[0]);
	trace.endpos[1] = start[1] + trace.fraction * (end[1] - start[1]);
	trace.endpos[2] = start[2] + trace.fraction * (end[2] - start[2]);

	return trace;
}

//#ifdef _WIN32
//#pragma optimize( "", on )
//#endif


/*
===============================================================================

PVS / PHS

===============================================================================
*/

/*
===================
CM_DecompressVis
===================
*/
void CM_DecompressVis (byte *in, byte *out)
{
	int		c;
	byte	*out_p;
	int		row;

	row = (numclusters+7)>>3;	
	out_p = out;

	if (!in || !numvisibility)
	{	// no vis info, so make all visible
		while (row)
		{
			*out_p++ = 0xff;
			row--;
		}
		return;		
	}

	do
	{
		if (*in)
		{
			*out_p++ = *in++;
			continue;
		}
	
		c = in[1];
		in += 2;
		if ((out_p - out) + c > row)
		{
			c = row - (int)(out_p - out);
			Com_DPrintf ("warning: Vis decompression overrun\n");
		}
		while (c)
		{
			*out_p++ = 0;
			c--;
		}
	} while (out_p - out < row);
}

/*
 * Adaptive <= 512 KB PVS/PHS decompression cache:
 * - Classic maps (numclusters <= 1536 and both tables <= 512 KB): flat pre-decompressed
 *   arrays built once at CM_LoadMap (zero runtime RLE decompression).
 * - Larger maps (including QBSP): direct-mapped slot cache capped strictly at <= 512 KB total.
 * - CM_PurgeVisCache() frees transient memory on idle or map change; rebuilt lazily if needed.
 */
#define CM_VIS_CACHE_BUDGET_BYTES	(512 * 1024)
#define CM_VIS_FLAT_MAX_CLUSTERS	1536
#define CM_VIS_DM_DEFAULT_SLOTS		128

static byte		*vis_pvs_cache = NULL;
static byte		*vis_phs_cache = NULL;
static int		*vis_pvs_tags = NULL;
static int		*vis_phs_tags = NULL;
static int		vis_cache_slots = 0;
static int		vis_cache_mask = 0;
static int		vis_rowbytes = 0;
static int		vis_rowstride = 0;
static qboolean	vis_cache_flat = false;
static qboolean	vis_cache_ready = false;

void CM_PurgeVisCache (void)
{
	if (vis_pvs_cache)
	{
		free (vis_pvs_cache);
		vis_pvs_cache = NULL;
	}
	if (vis_phs_cache)
	{
		free (vis_phs_cache);
		vis_phs_cache = NULL;
	}
	if (vis_pvs_tags)
	{
		free (vis_pvs_tags);
		vis_pvs_tags = NULL;
	}
	if (vis_phs_tags)
	{
		free (vis_phs_tags);
		vis_phs_tags = NULL;
	}
	vis_cache_slots = 0;
	vis_cache_mask = 0;
	vis_rowbytes = 0;
	vis_rowstride = 0;
	vis_cache_flat = false;
	vis_cache_ready = false;
}

size_t CM_VisCacheBytes (void)
{
	if (!vis_cache_ready || vis_cache_slots <= 0 || vis_rowstride <= 0)
		return 0;
	if (vis_cache_flat)
		return (size_t)vis_cache_slots * (size_t)vis_rowstride * 2;
	return (size_t)vis_cache_slots * ((size_t)vis_rowstride + sizeof(int)) * 2;
}

static void CM_DecompressClusterRow (int cluster, int which, byte *dst)
{
	if (vis_rowstride > vis_rowbytes)
		memset (dst + vis_rowbytes, 0, (size_t)(vis_rowstride - vis_rowbytes));

	if (!numvisibility || !map_vis || cluster < 0 || cluster >= map_vis->numclusters)
	{
		CM_DecompressVis (NULL, dst);
		return;
	}

	{
		int ofs = map_vis->bitofs[cluster][which];
		if (ofs < 0 || ofs >= numvisibility)
			CM_DecompressVis (NULL, dst);
		else
			CM_DecompressVis (map_visibility + ofs, dst);
	}
}

static void CM_InitVisCache (void)
{
	int rowbytes, rowstride;
	int max_clusters;
	size_t flat_bytes;

	if (vis_cache_ready)
		return;

	CM_PurgeVisCache ();

	max_clusters = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_LEAFS;
	if (numclusters <= 0 || numclusters > max_clusters)
		return;

	CM_EnsureVisRows (numclusters);

	rowbytes = (numclusters + 7) >> 3;
	/* SV_FatPVS reads 32-bit longs ((numclusters + 31) >> 5), so pad stride to 4 bytes */
	rowstride = ((numclusters + 31) >> 5) << 2;
	if (rowstride < 4)
		rowstride = 4;

	vis_rowbytes = rowbytes;
	vis_rowstride = rowstride;

	flat_bytes = (size_t)numclusters * (size_t)rowstride;
	if (numclusters <= CM_VIS_FLAT_MAX_CLUSTERS && flat_bytes * 2 <= CM_VIS_CACHE_BUDGET_BYTES)
	{
		int c;
		vis_pvs_cache = (byte *)malloc (flat_bytes);
		vis_phs_cache = (byte *)malloc (flat_bytes);
		if (!vis_pvs_cache || !vis_phs_cache)
		{
			CM_PurgeVisCache ();
			return;
		}
		for (c = 0; c < numclusters; c++)
		{
			CM_DecompressClusterRow (c, DVIS_PVS, vis_pvs_cache + (size_t)c * (size_t)rowstride);
			CM_DecompressClusterRow (c, DVIS_PHS, vis_phs_cache + (size_t)c * (size_t)rowstride);
		}
		vis_cache_slots = numclusters;
		vis_cache_flat = true;
		vis_cache_ready = true;
	}
	else
	{
		int slots = CM_VIS_DM_DEFAULT_SLOTS;
		int i;
		/* Keep total cache (PVS + PHS data + tags) strictly <= 512 KB */
		while (slots > 1 && (size_t)slots * ((size_t)rowstride + sizeof(int)) * 2 > CM_VIS_CACHE_BUDGET_BYTES)
			slots >>= 1;

		if ((size_t)slots * ((size_t)rowstride + sizeof(int)) * 2 > CM_VIS_CACHE_BUDGET_BYTES)
			return;

		vis_pvs_cache = (byte *)malloc ((size_t)slots * (size_t)rowstride);
		vis_phs_cache = (byte *)malloc ((size_t)slots * (size_t)rowstride);
		vis_pvs_tags = (int *)malloc ((size_t)slots * sizeof(int));
		vis_phs_tags = (int *)malloc ((size_t)slots * sizeof(int));
		if (!vis_pvs_cache || !vis_phs_cache || !vis_pvs_tags || !vis_phs_tags)
		{
			CM_PurgeVisCache ();
			return;
		}
		for (i = 0; i < slots; i++)
		{
			vis_pvs_tags[i] = -1;
			vis_phs_tags[i] = -1;
		}
		vis_cache_slots = slots;
		vis_cache_mask = slots - 1;
		vis_cache_flat = false;
		vis_cache_ready = true;
	}
}

byte	*CM_ClusterPVS (int cluster)
{
	CM_EnsureVisRows (numclusters);
	if (cluster < 0 || cluster >= numclusters)
		return vis_emptyrow;

	if (!vis_cache_ready)
		CM_InitVisCache ();

	if (vis_cache_ready)
	{
		if (vis_cache_flat)
			return vis_pvs_cache + (size_t)cluster * (size_t)vis_rowstride;

		{
			int slot = cluster & vis_cache_mask;
			byte *row = vis_pvs_cache + (size_t)slot * (size_t)vis_rowstride;
			if (vis_pvs_tags[slot] != cluster)
			{
				CM_DecompressClusterRow (cluster, DVIS_PVS, row);
				vis_pvs_tags[slot] = cluster;
			}
			return row;
		}
	}

	if (visrow_cap > ((numclusters+7)>>3))
		memset (pvsrow + ((numclusters+7)>>3), 0, (size_t)(visrow_cap - ((numclusters+7)>>3)));
	CM_DecompressVis ((numvisibility && map_vis && cluster < map_vis->numclusters) ? (map_visibility + map_vis->bitofs[cluster][DVIS_PVS]) : NULL, pvsrow);
	return pvsrow;
}

byte	*CM_ClusterPHS (int cluster)
{
	CM_EnsureVisRows (numclusters);
	if (cluster < 0 || cluster >= numclusters)
		return vis_emptyrow;

	if (!vis_cache_ready)
		CM_InitVisCache ();

	if (vis_cache_ready)
	{
		if (vis_cache_flat)
			return vis_phs_cache + (size_t)cluster * (size_t)vis_rowstride;

		{
			int slot = cluster & vis_cache_mask;
			byte *row = vis_phs_cache + (size_t)slot * (size_t)vis_rowstride;
			if (vis_phs_tags[slot] != cluster)
			{
				CM_DecompressClusterRow (cluster, DVIS_PHS, row);
				vis_phs_tags[slot] = cluster;
			}
			return row;
		}
	}

	if (visrow_cap > ((numclusters+7)>>3))
		memset (phsrow + ((numclusters+7)>>3), 0, (size_t)(visrow_cap - ((numclusters+7)>>3)));
	CM_DecompressVis ((numvisibility && map_vis && cluster < map_vis->numclusters) ? (map_visibility + map_vis->bitofs[cluster][DVIS_PHS]) : NULL, phsrow);
	return phsrow;
}


/*
===============================================================================

AREAPORTALS

===============================================================================
*/

void FloodArea_r (carea_t *area, int floodnum)
{
	int		i;
	dareaportal_t	*p;

	if (area->floodvalid == floodvalid)
	{
		if (area->floodnum == floodnum)
			return;
		Com_Error (ERR_DROP, "FloodArea_r: reflooded");
	}

	area->floodnum = floodnum;
	area->floodvalid = floodvalid;
	p = &map_areaportals[area->firstareaportal];
	for (i=0 ; i<area->numareaportals ; i++, p++)
	{
		if (portalopen[p->portalnum])
			FloodArea_r (&map_areas[p->otherarea], floodnum);
	}
}

/*
====================
FloodAreaConnections


====================
*/
void	FloodAreaConnections (void)
{
	int		i;
	carea_t	*area;
	int		floodnum;

	// all current floods are now invalid
	floodvalid++;
	floodnum = 0;

	// area 0 is not used
	for (i=1 ; i<numareas ; i++)
	{
		area = &map_areas[i];
		if (area->floodvalid == floodvalid)
			continue;		// already flooded into
		floodnum++;
		FloodArea_r (area, floodnum);
	}

}

void	EXPORT CM_SetAreaPortalState (int portalnum, qboolean open)
{
	CM_EnsureNullMap ();
	if (portalnum < 0 || portalnum > numareaportals || portalnum >= cap_portalopen)
		Com_Error (ERR_DROP, "areaportal > numareaportals");

	portalopen[portalnum] = open;
	FloodAreaConnections ();
}

qboolean	EXPORT CM_AreasConnected (int area1, int area2)
{
	if (map_noareas->intvalue)
		return true;

	if (area1 > numareas || area2 > numareas)
		Com_Error (ERR_DROP, "CM_AreasConnected: area > numareas");

	if (area1 < 0 || area2 < 0)
		Com_Error (ERR_DROP, "CM_AreasConnected: area < 0");

	if (map_areas[area1].floodnum == map_areas[area2].floodnum)
		return true;
	return false;
}


/*
=================
CM_WriteAreaBits

Writes a length byte followed by a bit vector of all the areas
that area in the same flood as the area parameter

This is used by the client refreshes to cull visibility
=================
*/
int CM_WriteAreaBits (byte *buffer, int area)
{
	int		i;
	int		floodnum;
	int		bytes;

	bytes = (numareas+7)>>3;

	if (map_noareas->intvalue)
	{	// for debugging, send everything
		memset (buffer, 255, bytes);
	}
	else
	{
		memset (buffer, 0, bytes);

		floodnum = map_areas[area].floodnum;
		for (i=0 ; i<numareas ; i++)
		{
			if (map_areas[i].floodnum == floodnum || !area)
				buffer[i>>3] |= 1<<(i&7);
		}
	}

	return bytes;
}


/*
===================
CM_WritePortalState

Writes the portal state to a savegame file
===================
*/
void	CM_WritePortalState (FILE *f)
{
	CM_EnsureNullMap ();
	fwrite (portalopen, sizeof(qboolean) * (size_t)cap_portalopen, 1, f);
}

/*
===================
CM_ReadPortalState

Reads the portal state from a savegame file
and recalculates the area connections
===================
*/
void	CM_ReadPortalState (FILE *f)
{
	CM_EnsureNullMap ();
	FS_Read (portalopen, sizeof(qboolean) * (size_t)cap_portalopen, f);
	FloodAreaConnections ();
}

/*
=============
CM_HeadnodeVisible

Returns true if any leaf under headnode has a cluster that
is potentially visible
=============
*/
qboolean CM_HeadnodeVisible (int nodenum, const byte *visbits)
{
	int		leafnum;
	int		cluster;
	cnode_t	*node;

	if (nodenum < 0)
	{
		leafnum = -1-nodenum;
		cluster = map_leafs[leafnum].cluster;
		if (cluster == -1)
			return false;
		if (visbits[cluster>>3] & (1<<(cluster&7)))
			return true;
		return false;
	}

	node = &map_nodes[nodenum];
	if (CM_HeadnodeVisible(node->children[0], visbits))
		return true;
	return CM_HeadnodeVisible(node->children[1], visbits);
}

