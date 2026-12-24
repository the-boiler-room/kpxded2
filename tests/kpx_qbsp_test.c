/*
 * kpx_qbsp_test.c: Offline collision test for kpded2 (kpx) QBSP v38 and IBSP >32k fixes.
 */
#include "qcommon/qcommon.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#define _vsnprintf vsnprintf
#endif

static int g_fails = 0;
static jmp_buf g_err_jmp;
static char g_err_msg[512];

static byte *g_bsp_buf = NULL;
static int g_bsp_len = 0;
static const char *g_bsp_name = NULL;

static cvar_t s_extlimits_world = { "kp_extlimits_world", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t s_extlimits_game = { "kp_extlimits_game", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t s_map_noareas = { "map_noareas", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t s_flushmap = { "flushmap", "1", NULL, 0, false, 1.0f, NULL, NULL, 1, NULL };

cvar_t *kp_extlimits_world = &s_extlimits_world;
cvar_t *kp_extlimits_game = &s_extlimits_game;
cvar_t *developer = NULL;

void Sys_DebugBreak (void) {}

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

void Com_Error (int code, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	_vsnprintf(g_err_msg, sizeof(g_err_msg), fmt, ap);
	va_end(ap);
	g_err_msg[sizeof(g_err_msg) - 1] = 0;
	longjmp(g_err_jmp, code ? code : 1);
}

void Com_Printf (const char *fmt, int level, ...) { (void)fmt; (void)level; }
void _Com_DPrintf (const char *fmt, ...) { (void)fmt; }

void Sys_Error (const char *error, ...)
{
	va_list ap;
	va_start(ap, error);
	vfprintf(stderr, error, ap);
	va_end(ap);
	exit(2);
}

cvar_t *Cvar_Get (const char *var_name, const char *value, int flags)
{
	(void)value; (void)flags;
	if (!strcmp(var_name, "map_noareas"))
		return &s_map_noareas;
	if (!strcmp(var_name, "kp_extlimits_world"))
		return &s_extlimits_world;
	return &s_flushmap;
}

int Cvar_IntValue (const char *var_name)
{
	if (!strcmp(var_name, "flushmap"))
		return 1;
	if (!strcmp(var_name, "kp_extlimits_world"))
		return (int)s_extlimits_world.value;
	return 0;
}

int EXPORT FS_LoadFile (const char *path, void **buffer)
{
	byte *copy;
	if (!g_bsp_buf || !g_bsp_name || strcmp(path, g_bsp_name) != 0)
	{
		if (buffer)
			*buffer = NULL;
		return -1;
	}
	if (!buffer)
		return g_bsp_len;
	copy = (byte *)malloc((size_t)g_bsp_len);
	memcpy(copy, g_bsp_buf, (size_t)g_bsp_len);
	*buffer = copy;
	return g_bsp_len;
}

void EXPORT FS_FreeFile (void *buffer)
{
	free(buffer);
}

int EXPORT FS_FOpenFile (const char *filename, FILE **file, handlestyle_t openHandle, qboolean *closeHandle)
{
	(void)filename; (void)openHandle;
	if (file) *file = NULL;
	if (closeHandle) *closeHandle = false;
	return -1;
}

void EXPORT FS_FCloseFile (FILE *f) { (void)f; }
void FS_FlushCache (void) {}

void EXPORT FS_Read (void *buffer, int len, FILE *f)
{
	if (len > 0)
	{
		size_t n = fread(buffer, 1, (size_t)len, f);
		(void)n;
	}
}

static void EXPORT Stub_Z_Free (const void *ptr)
{
	free((void *)ptr);
}

void (EXPORT *Z_Free)(const void *buf) = Stub_Z_Free;

typedef struct
{
	byte *data;
	int len;
	int cap;
	dheader_t hdr;
} bsp_builder_t;

static void bsp_init (bsp_builder_t *b, int ident)
{
	memset(b, 0, sizeof(*b));
	b->hdr.ident = ident;
	b->hdr.version = BSPVERSION;
	b->cap = (int)sizeof(dheader_t);
	b->len = (int)sizeof(dheader_t);
	b->data = (byte *)calloc(1, (size_t)b->cap);
}

static void bsp_add_lump (bsp_builder_t *b, int lump, const void *src, int size)
{
	int aligned = (size + 3) & ~3;
	if (b->len + aligned > b->cap)
	{
		while (b->len + aligned > b->cap)
			b->cap = b->cap < 4096 ? 4096 : b->cap * 2;
		b->data = (byte *)realloc(b->data, (size_t)b->cap);
	}
	memset(b->data + b->len, 0, (size_t)aligned);
	if (size > 0 && src)
		memcpy(b->data + b->len, src, (size_t)size);
	b->hdr.lumps[lump].fileofs = b->len;
	b->hdr.lumps[lump].filelen = size;
	b->len += aligned;
	memcpy(b->data, &b->hdr, sizeof(dheader_t));
}

static void bsp_free (bsp_builder_t *b)
{
	free(b->data);
	memset(b, 0, sizeof(*b));
}

static void set_box_planes (dplane_t *planes, int nplanes, int box_base)
{
	int i;
	for (i = 0; i < nplanes; i++)
	{
		planes[i].normal[0] = 0.0f;
		planes[i].normal[1] = 0.0f;
		planes[i].normal[2] = 1.0f;
		planes[i].dist = 1000.0f;
		planes[i].type = PLANE_Z;
	}
	planes[0].normal[0] = 1.0f; planes[0].normal[1] = 0.0f; planes[0].normal[2] = 0.0f;
	planes[0].dist = 128.0f; planes[0].type = PLANE_X;

	planes[box_base + 0].normal[0] =  1.0f; planes[box_base + 0].normal[1] = 0.0f; planes[box_base + 0].normal[2] = 0.0f; planes[box_base + 0].dist = 64.0f; planes[box_base + 0].type = PLANE_X;
	planes[box_base + 1].normal[0] = -1.0f; planes[box_base + 1].normal[1] = 0.0f; planes[box_base + 1].normal[2] = 0.0f; planes[box_base + 1].dist = 64.0f; planes[box_base + 1].type = PLANE_ANYX;
	planes[box_base + 2].normal[0] =  0.0f; planes[box_base + 2].normal[1] = 1.0f; planes[box_base + 2].normal[2] = 0.0f; planes[box_base + 2].dist = 64.0f; planes[box_base + 2].type = PLANE_Y;
	planes[box_base + 3].normal[0] =  0.0f; planes[box_base + 3].normal[1] = -1.0f; planes[box_base + 3].normal[2] = 0.0f; planes[box_base + 3].dist = 64.0f; planes[box_base + 3].type = PLANE_ANYY;
	planes[box_base + 4].normal[0] =  0.0f; planes[box_base + 4].normal[1] = 0.0f; planes[box_base + 4].normal[2] =  1.0f; planes[box_base + 4].dist = 64.0f; planes[box_base + 4].type = PLANE_Z;
	planes[box_base + 5].normal[0] =  0.0f; planes[box_base + 5].normal[1] = 0.0f; planes[box_base + 5].normal[2] = -1.0f; planes[box_base + 5].dist = 64.0f; planes[box_base + 5].type = PLANE_ANYZ;
}

static void build_synthetic_ibsp (bsp_builder_t *b, int nplanes, int nbsides, int nlb)
{
	dplane_t *planes = (dplane_t *)calloc((size_t)nplanes, sizeof(dplane_t));
	dbrushside_t *bsides = (dbrushside_t *)calloc((size_t)nbsides, sizeof(dbrushside_t));
	unsigned short *lb = (unsigned short *)calloc((size_t)nlb, sizeof(unsigned short));
	dnode_t node;
	dleaf_t leafs[3];
	dbrush_t brush;
	dmodel_t mod;
	texinfo_t tex;
	darea_t areas[2];
	dareaportal_t ap;
	struct { dvis_t v; byte pad[4]; } vis;
	const char ent[] = "{\"classname\" \"worldspawn\"}\n";
	int i;

	set_box_planes(planes, nplanes, nplanes - 6);
	for (i = 0; i < nbsides; i++)
	{
		bsides[i].planenum = (unsigned short)(i >= nbsides - 6 ? (nplanes - 6 + (i - (nbsides - 6))) : 0);
		bsides[i].texinfo = 0;
	}
	lb[nlb - 1] = 0;

	memset(&node, 0, sizeof(node));
	node.planenum = 0;
	node.children[0] = -3;
	node.children[1] = -2;

	memset(leafs, 0, sizeof(leafs));
	leafs[0].contents = CONTENTS_SOLID;
	leafs[0].cluster = -1;
	leafs[1].contents = CONTENTS_SOLID;
	leafs[1].cluster = 0;
	leafs[1].area = 1;
	leafs[1].firstleafbrush = (unsigned short)(nlb - 1);
	leafs[1].numleafbrushes = 1;
	leafs[2].contents = 0;
	leafs[2].cluster = 0;
	leafs[2].area = 1;

	memset(&brush, 0, sizeof(brush));
	brush.firstside = nbsides - 6;
	brush.numsides = 6;
	brush.contents = CONTENTS_SOLID;

	memset(&mod, 0, sizeof(mod));
	VectorSet(mod.mins, -256, -256, -256);
	VectorSet(mod.maxs,  256,  256,  256);
	mod.headnode = 0;

	memset(&tex, 0, sizeof(tex));
	strcpy(tex.texture, "base");

	memset(areas, 0, sizeof(areas));
	memset(&ap, 0, sizeof(ap));
	memset(&vis, 0, sizeof(vis));
	vis.v.numclusters = 1;
	vis.v.bitofs[0][0] = sizeof(dvis_t);
	vis.v.bitofs[0][1] = sizeof(dvis_t);
	vis.pad[0] = 0xff;

	bsp_init(b, IDBSPHEADER);
	bsp_add_lump(b, LUMP_ENTITIES, ent, sizeof(ent));
	bsp_add_lump(b, LUMP_PLANES, planes, nplanes * (int)sizeof(dplane_t));
	bsp_add_lump(b, LUMP_TEXINFO, &tex, sizeof(texinfo_t));
	bsp_add_lump(b, LUMP_NODES, &node, sizeof(dnode_t));
	bsp_add_lump(b, LUMP_LEAFS, leafs, sizeof(leafs));
	bsp_add_lump(b, LUMP_LEAFBRUSHES, lb, nlb * (int)sizeof(unsigned short));
	bsp_add_lump(b, LUMP_MODELS, &mod, sizeof(dmodel_t));
	bsp_add_lump(b, LUMP_BRUSHES, &brush, sizeof(dbrush_t));
	bsp_add_lump(b, LUMP_BRUSHSIDES, bsides, nbsides * (int)sizeof(dbrushside_t));
	bsp_add_lump(b, LUMP_VISIBILITY, &vis, sizeof(vis));
	bsp_add_lump(b, LUMP_AREAS, areas, sizeof(areas));
	bsp_add_lump(b, LUMP_AREAPORTALS, &ap, sizeof(dareaportal_t));

	free(planes);
	free(bsides);
	free(lb);
}

static void build_synthetic_qbsp (bsp_builder_t *b, int nplanes, int nbsides, int nlb)
{
	dplane_t *planes = (dplane_t *)calloc((size_t)nplanes, sizeof(dplane_t));
	dbrushside_q_t *bsides = (dbrushside_q_t *)calloc((size_t)nbsides, sizeof(dbrushside_q_t));
	int *lb = (int *)calloc((size_t)nlb, sizeof(int));
	dnode_q_t node;
	dleaf_q_t leafs[3];
	dbrush_t brush;
	dmodel_t mod;
	texinfo_t tex;
	darea_t areas[2];
	dareaportal_t ap;
	struct { dvis_t v; byte pad[4]; } vis;
	const char ent[] = "{\"classname\" \"worldspawn\"}\n";
	int i;

	set_box_planes(planes, nplanes, nplanes - 6);
	for (i = 0; i < nbsides; i++)
	{
		bsides[i].planenum = (i >= nbsides - 6) ? (nplanes - 6 + (i - (nbsides - 6))) : 0;
		bsides[i].texinfo = 0;
	}
	lb[nlb - 1] = 0;

	memset(&node, 0, sizeof(node));
	node.planenum = 0;
	node.children[0] = -3;
	node.children[1] = -2;

	memset(leafs, 0, sizeof(leafs));
	leafs[0].contents = CONTENTS_SOLID;
	leafs[0].cluster = -1;
	leafs[1].contents = CONTENTS_SOLID;
	leafs[1].cluster = 0;
	leafs[1].area = 1;
	leafs[1].firstleafbrush = nlb - 1;
	leafs[1].numleafbrushes = 1;
	leafs[2].contents = 0;
	leafs[2].cluster = 0;
	leafs[2].area = 1;

	memset(&brush, 0, sizeof(brush));
	brush.firstside = nbsides - 6;
	brush.numsides = 6;
	brush.contents = CONTENTS_SOLID;

	memset(&mod, 0, sizeof(mod));
	VectorSet(mod.mins, -256, -256, -256);
	VectorSet(mod.maxs,  256,  256,  256);
	mod.headnode = 0;

	memset(&tex, 0, sizeof(tex));
	strcpy(tex.texture, "base");

	memset(areas, 0, sizeof(areas));
	memset(&ap, 0, sizeof(ap));
	memset(&vis, 0, sizeof(vis));
	vis.v.numclusters = 1;
	vis.v.bitofs[0][0] = sizeof(dvis_t);
	vis.v.bitofs[0][1] = sizeof(dvis_t);
	vis.pad[0] = 0xff;

	bsp_init(b, IDQBSPHEADER);
	bsp_add_lump(b, LUMP_ENTITIES, ent, sizeof(ent));
	bsp_add_lump(b, LUMP_PLANES, planes, nplanes * (int)sizeof(dplane_t));
	bsp_add_lump(b, LUMP_TEXINFO, &tex, sizeof(texinfo_t));
	bsp_add_lump(b, LUMP_NODES, &node, sizeof(dnode_q_t));
	bsp_add_lump(b, LUMP_LEAFS, leafs, sizeof(leafs));
	bsp_add_lump(b, LUMP_LEAFBRUSHES, lb, nlb * (int)sizeof(int));
	bsp_add_lump(b, LUMP_MODELS, &mod, sizeof(dmodel_t));
	bsp_add_lump(b, LUMP_BRUSHES, &brush, sizeof(dbrush_t));
	bsp_add_lump(b, LUMP_BRUSHSIDES, bsides, nbsides * (int)sizeof(dbrushside_q_t));
	bsp_add_lump(b, LUMP_VISIBILITY, &vis, sizeof(vis));
	bsp_add_lump(b, LUMP_AREAS, areas, sizeof(areas));
	bsp_add_lump(b, LUMP_AREAPORTALS, &ap, sizeof(dareaportal_t));

	free(planes);
	free(bsides);
	free(lb);
}

static int load_buf (const char *name, byte *buf, int len, unsigned *csum_out)
{
	g_bsp_buf = buf;
	g_bsp_len = len;
	g_bsp_name = name;
	g_err_msg[0] = 0;
	if (setjmp(g_err_jmp) != 0)
		return 0;
	CM_LoadMap(name, false, csum_out);
	return 1;
}

int main (void)
{
	bsp_builder_t ibsp, qbsp;
	unsigned csum = 0;
	vec3_t start, end, mins, maxs, pt;
	trace_t tr;
	FILE *tf;
	long fsz;

	Swap_Init();
	VectorSet(mins, -1.0f, -1.0f, -1.0f);
	VectorSet(maxs,  1.0f,  1.0f,  1.0f);
	VectorSet(pt,    0.0f,  0.0f,  0.0f);
	VectorSet(start, 0.0f, 120.0f, 0.0f);
	VectorSet(end,   0.0f,   0.0f, 0.0f);

	build_synthetic_ibsp(&ibsp, 40000, 40000, 40000);
	s_extlimits_world.value = 0.0f; s_extlimits_world.intvalue = 0;
	CHECK(load_buf("maps/ibsp40k_0.bsp", ibsp.data, ibsp.len, &csum), "IBSP 40k loads with kp_extlimits_world=0");
	CHECK(CM_PointLeafnum(pt) == 1, "IBSP 40k point in leaf 1");
	tr = CM_BoxTrace(start, end, mins, maxs, 0, MASK_SOLID);
	CHECK(!tr.startsolid && tr.fraction > 0.1f && tr.fraction < 1.0f, "IBSP 40k trace hits high-index brush");

	s_extlimits_world.value = 1.0f; s_extlimits_world.intvalue = 1;
	CHECK(load_buf("maps/ibsp40k_1.bsp", ibsp.data, ibsp.len, &csum), "IBSP 40k loads with kp_extlimits_world=1");
	tr = CM_BoxTrace(start, end, mins, maxs, 0, MASK_SOLID);
	CHECK(!tr.startsolid && tr.fraction < 1.0f, "IBSP 40k trace hits with kp_extlimits_world=1");

	build_synthetic_qbsp(&qbsp, 70000, 70000, 70000);
	s_extlimits_world.value = 0.0f; s_extlimits_world.intvalue = 0;
	CHECK(!load_buf("maps/qbsp70k_off.bsp", qbsp.data, qbsp.len, &csum), "QBSP rejected when kp_extlimits_world=0");

	s_extlimits_world.value = 1.0f; s_extlimits_world.intvalue = 1;
	CHECK(load_buf("maps/qbsp70k_on.bsp", qbsp.data, qbsp.len, &csum), "QBSP 70k loads when kp_extlimits_world=1");
	CHECK(CM_PointLeafnum(pt) == 1, "QBSP 70k CM_PointLeafnum == 1");
	tr = CM_BoxTrace(start, end, mins, maxs, 0, MASK_SOLID);
	CHECK(!tr.startsolid && tr.fraction > 0.4f && tr.fraction < 0.5f && tr.contents == CONTENTS_SOLID, "QBSP 70k trace hits brush at >65535 indices");

	tf = tmpfile();
	CHECK(tf != NULL, "open temp portal state file");
	if (tf)
	{
		CM_WritePortalState(tf);
		fsz = ftell(tf);
		fclose(tf);
		CHECK(fsz == 4096, "CM_WritePortalState writes exactly 4096 bytes");
	}

	bsp_free(&ibsp);
	bsp_free(&qbsp);
	if (g_fails)
	{
		fprintf(stderr, "kpx_qbsp_test: %d FAILED\n", g_fails);
		return 1;
	}
	printf("kpx_qbsp_test: all assertions passed\n");
	return 0;
}
