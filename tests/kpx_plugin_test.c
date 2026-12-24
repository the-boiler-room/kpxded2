/*
 * kpx_plugin_test.c: Offline verification of kpded2 (kpx) Metamod-style server
 * plugin shim (sv_plugin.c), FS_ModDirSafe / FS_AddPackDirs (files.c),
 * and the real standalone ragdoll server plugin (ragdoll/sv_plugin.dll).
 */
#if defined(TEST_PLUGIN_A) || defined(TEST_PLUGIN_B)

#include <string.h>
#include "game/kp_plugin_api.h"

static const kp_plugin_host_t *g_host;

static kp_mres_t KP_PLUGIN_CALL test_pre_RunFrame (void)
{
	if (g_host && g_host->gi && g_host->gi->AddCommandString)
#ifdef TEST_PLUGIN_A
		g_host->gi->AddCommandString("A.pre");
#else
		g_host->gi->AddCommandString("B.pre");
#endif
	return KP_MRES_HANDLED;
}

static kp_mres_t KP_PLUGIN_CALL test_post_RunFrame (void)
{
	if (g_host && g_host->gi && g_host->gi->AddCommandString)
#ifdef TEST_PLUGIN_A
		g_host->gi->AddCommandString("A.post");
#else
		g_host->gi->AddCommandString("B.post");
#endif
	return KP_MRES_IGNORED;
}

static kp_mres_t KP_PLUGIN_CALL test_pre_ClientConnect (edict_t *ent, char *userinfo, qboolean *ret)
{
	(void)ent;
	if (userinfo && strstr(userinfo, "supercede"))
	{
		*ret = false;
		return KP_MRES_SUPERCEDE;
	}
#ifdef TEST_PLUGIN_B
	if (userinfo && strstr(userinfo, "override"))
	{
		*ret = true;
		return KP_MRES_OVERRIDE;
	}
#endif
	return KP_MRES_IGNORED;
}

static kp_mres_t KP_PLUGIN_CALL test_pre_linkentity (edict_t *ent)
{
	(void)ent;
#ifdef TEST_PLUGIN_A
	if (g_host && g_host->gi && g_host->gi->AddCommandString)
		g_host->gi->AddCommandString("A.link_pre");
#else
	if (g_host && g_host->gi && g_host->gi->AddCommandString)
		g_host->gi->AddCommandString("B.link_pre");
	if (ent && ent->inuse && ent->s.number == 99)
		return KP_MRES_SUPERCEDE;
#endif
	return KP_MRES_IGNORED;
}

static kp_mres_t KP_PLUGIN_CALL test_post_linkentity (edict_t *ent)
{
	(void)ent;
	if (g_host && g_host->gi && g_host->gi->AddCommandString)
#ifdef TEST_PLUGIN_A
		g_host->gi->AddCommandString("A.link_post");
#else
		g_host->gi->AddCommandString("B.link_post");
#endif
	return KP_MRES_IGNORED;
}

static void KP_PLUGIN_CALL test_on_unload (void)
{
	g_host = NULL;
}

static kp_plugin_export_t g_exp = {
	{
		KP_PLUGIN_API_VERSION,
#ifdef TEST_PLUGIN_A
		"test_plug_a",
#else
		"test_plug_b",
#endif
		"1.0",
		"Test",
		"Serial hook test plugin"
	},
	{ 0 },
	{ 0 },
	test_on_unload
};

KP_PLUGIN_EXPORT kp_plugin_export_t *KP_PLUGIN_CALL KP_PluginAPI (const kp_plugin_host_t *host)
{
	g_host = host;
	memset(&g_exp.pre, 0, sizeof(g_exp.pre));
	memset(&g_exp.post, 0, sizeof(g_exp.post));
	g_exp.pre.RunFrame = test_pre_RunFrame;
	g_exp.post.RunFrame = test_post_RunFrame;
	g_exp.pre.ClientConnect = test_pre_ClientConnect;
	g_exp.pre.linkentity = test_pre_linkentity;
	g_exp.post.linkentity = test_post_linkentity;
	return &g_exp;
}

#else /* main test executable */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif
#include <sys/stat.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcommon/qcommon.h"
#include "server/server.h"
#include "server/sv_plugin.h"

static int g_fails = 0;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

/* Engine stubs for files.c + sv_plugin.c */
typedef struct cvar_slot_s {
	cvar_t cv;
	char name[64];
	char val[512];
} cvar_slot_t;

static cvar_slot_t g_cvars[32];
static int g_num_cvars = 0;
static cvar_t s_dev = { "developer", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
extern cvar_t *fs_basedir;
cvar_t *developer = &s_dev;
cvar_t *maxclients = NULL;
server_t sv;

static cvar_t *find_or_alloc_cvar (const char *name, const char *val, int flags)
{
	int i;
	for (i = 0; i < g_num_cvars; i++)
	{
		if (!strcmp(g_cvars[i].name, name))
			return &g_cvars[i].cv;
	}
	if (g_num_cvars >= 32)
		return &g_cvars[0].cv;
	{
		cvar_slot_t *s = &g_cvars[g_num_cvars++];
		memset(s, 0, sizeof(*s));
		Q_strncpy(s->name, name, sizeof(s->name) - 1);
		Q_strncpy(s->val, val ? val : "", sizeof(s->val) - 1);
		s->cv.name = s->name;
		s->cv.string = s->val;
		s->cv.flags = flags;
		s->cv.value = (float)atof(s->val);
		s->cv.intvalue = atoi(s->val);
		return &s->cv;
	}
}

cvar_t * EXPORT Cvar_Get (const char *var_name, const char *value, int flags)
{
	return find_or_alloc_cvar(var_name, value, flags);
}

cvar_t * EXPORT Cvar_FullSet (const char *var_name, const char *value, int flags)
{
	cvar_t *cv = find_or_alloc_cvar(var_name, value, flags);
	cvar_slot_t *s = (cvar_slot_t *)cv;
	Q_strncpy(s->val, value ? value : "", sizeof(s->val) - 1);
	s->val[sizeof(s->val) - 1] = 0;
	cv->flags |= flags;
	cv->value = (float)atof(s->val);
	cv->intvalue = atoi(s->val);
	return cv;
}

cvar_t * EXPORT Cvar_Set (const char *var_name, const char *value)
{
	return Cvar_FullSet(var_name, value, 0);
}

cvar_t * EXPORT Cvar_ForceSet (const char *var_name, const char *value)
{
	return Cvar_FullSet(var_name, value, 0);
}

const char *Cvar_VariableString (const char *var_name)
{
	int i;
	for (i = 0; i < g_num_cvars; i++)
	{
		if (!strcmp(g_cvars[i].name, var_name))
			return g_cvars[i].cv.string;
	}
	return "";
}

void Cmd_AddCommand (const char *cmd_name, xcommand_t function) { (void)cmd_name; (void)function; }
int EXPORT Cmd_Argc (void) { return 0; }
char * EXPORT Cmd_Argv (int arg) { (void)arg; return ""; }
void Cbuf_AddText (const char *text) { (void)text; }
void Cmd_ExecuteString (char *text) { (void)text; }

static void * EXPORT z_tagmalloc_stub (int size, int tag) { (void)tag; return calloc(1, (size_t)size); }
static void EXPORT z_free_stub (const void *ptr) { free((void *)ptr); }
void (EXPORT *Z_Free)(const void *buf) = z_free_stub;
void *(EXPORT *Z_TagMalloc)(int size, int tag) = z_tagmalloc_stub;

void Sys_DebugBreak (void) {}
void Com_Error (int code, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	exit(code ? code : 2);
}
void Com_Printf (const char *fmt, int level, ...) { (void)fmt; (void)level; }
void _Com_DPrintf (const char *fmt, ...) { (void)fmt; }

qboolean q2_initialized = false;
void Sys_Mkdir (char *path) { (void)path; }
char *CopyString (const char *in, int tag)
{
	const char *s = in ? in : "";
	size_t len = strlen(s) + 1;
	char *out = (char *)malloc(len);
	(void)tag;
	if (out)
		memcpy(out, s, len);
	return out;
}
const char *MakePrintable (const void *s, size_t len) { (void)s; (void)len; return ""; }
#ifdef _WIN32
void __fastcall fast_strlwr (char *s) { if (s) { while (*s) { if (*s >= 'A' && *s <= 'Z') *s += 'a' - 'A'; s++; } } }

int Sys_FileLength (const char *path)
{
	struct _stat st;
	if (!path || _stat(path, &st) != 0)
		return -1;
	return (int)st.st_size;
}

static struct _finddata_t g_finddata;
static intptr_t g_findhandle = -1;
static char g_finddir[MAX_OSPATH];
static char g_findout[MAX_OSPATH];

static qboolean match_attr (unsigned attrib, unsigned musthave, unsigned canthave)
{
	if ((attrib & musthave) != musthave)
		return false;
	if (attrib & canthave)
		return false;
	return true;
}

char *Sys_FindFirst (char *path, unsigned musthave, unsigned canthave)
{
	const char *sl = strrchr(path, '/');
	if (sl)
	{
		size_t n = (size_t)(sl - path);
		memcpy(g_finddir, path, n);
		g_finddir[n] = 0;
	}
	else
		g_finddir[0] = 0;
	g_findhandle = _findfirst(path, &g_finddata);
	while (g_findhandle != -1)
	{
		if (match_attr(g_finddata.attrib, musthave, canthave))
		{
			if (g_finddir[0])
				Com_sprintf(g_findout, sizeof(g_findout), "%s/%s", g_finddir, g_finddata.name);
			else
				Q_strncpy(g_findout, g_finddata.name, sizeof(g_findout) - 1);
			return g_findout;
		}
		if (_findnext(g_findhandle, &g_finddata) != 0)
			break;
	}
	return NULL;
}

char *Sys_FindNext (unsigned musthave, unsigned canthave)
{
	if (g_findhandle == -1)
		return NULL;
	while (_findnext(g_findhandle, &g_finddata) == 0)
	{
		if (match_attr(g_finddata.attrib, musthave, canthave))
		{
			if (g_finddir[0])
				Com_sprintf(g_findout, sizeof(g_findout), "%s/%s", g_finddir, g_finddata.name);
			else
				Q_strncpy(g_findout, g_finddata.name, sizeof(g_findout) - 1);
			return g_findout;
		}
	}
	return NULL;
}

void Sys_FindClose (void)
{
	if (g_findhandle != -1)
	{
		_findclose(g_findhandle);
		g_findhandle = -1;
	}
}
#else
int Sys_FileLength (const char *path)
{
	struct stat st;
	if (!path || stat(path, &st) != 0)
		return -1;
	return (int)st.st_size;
}

char *Sys_FindFirst (char *path, unsigned musthave, unsigned canthave)
{
	(void)path; (void)musthave; (void)canthave;
	return NULL;
}

char *Sys_FindNext (unsigned musthave, unsigned canthave)
{
	(void)musthave; (void)canthave;
	return NULL;
}

void Sys_FindClose (void) {}
#endif

/* Trace log & mock game DLL state */
static char g_trace_log[2048];
static void trace_append (const char *s)
{
	if (g_trace_log[0])
		strcat(g_trace_log, "|");
	strcat(g_trace_log, s);
}

static edict_t g_mock_edicts[128];
static int g_raw_links = 0;
static int g_base_connects = 0;
static game_export_t g_real_ge;

static void EXPORT mock_gi_linkentity (edict_t *ent) { (void)ent; g_raw_links++; trace_append("raw.link"); }
static void EXPORT mock_gi_unlinkentity (edict_t *ent) { (void)ent; }
static void EXPORT mock_gi_setmodel (edict_t *ent, const char *name) { (void)ent; (void)name; }
static void EXPORT mock_gi_configstring (int num, char *string) { (void)num; (void)string; }
static trace_t EXPORT mock_gi_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, edict_t *passent, int contentmask)
{
	trace_t tr;
	(void)start; (void)mins; (void)maxs; (void)end; (void)passent; (void)contentmask;
	memset(&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	return tr;
}
static void EXPORT mock_gi_AddCommandString (const char *text) { trace_append(text); }

static void IMPORT mock_ge_Init (void)
{
	g_real_ge.edicts = g_mock_edicts;
	g_real_ge.edict_size = sizeof(edict_t);
	g_real_ge.num_edicts = 12;
	g_real_ge.max_edicts = 128;
}
static void IMPORT mock_ge_Shutdown (void) {}
static void IMPORT mock_ge_SpawnEntities (const char *m, const char *e, const char *s) { (void)m; (void)e; (void)s; }
static void IMPORT mock_ge_WriteGame (const char *f, qboolean a) { (void)f; (void)a; }
static void IMPORT mock_ge_ReadGame (const char *f) { (void)f; }
static void IMPORT mock_ge_WriteLevel (const char *f) { (void)f; }
static void IMPORT mock_ge_ReadLevel (const char *f) { (void)f; }
static qboolean IMPORT mock_ge_ClientConnect (edict_t *ent, char *userinfo) { (void)ent; (void)userinfo; g_base_connects++; return false; }
static void IMPORT mock_ge_ClientBegin (edict_t *ent) { (void)ent; }
static void IMPORT mock_ge_ClientUserinfoChanged (edict_t *ent, char *userinfo) { (void)ent; (void)userinfo; }
static void IMPORT mock_ge_ClientDisconnect (edict_t *ent) { (void)ent; }
static void IMPORT mock_ge_ClientCommand (edict_t *ent) { (void)ent; }
static void IMPORT mock_ge_ClientThink (edict_t *ent, usercmd_t *cmd) { (void)ent; (void)cmd; }
static void IMPORT mock_ge_RunFrame (void)
{
	trace_append("base.RunFrame");
	g_real_ge.num_edicts = 27;
}
static void IMPORT mock_ge_ServerCommand (void) {}

static void test_moddir_safety (void)
{
	CHECK(FS_ModDirSafe("kpx") == true, "kpx valid");
	CHECK(FS_ModDirSafe("ragdoll") == true, "ragdoll valid");
	CHECK(FS_ModDirSafe("packs/hd") == true, "packs/hd valid");
	CHECK(FS_ModDirSafe("packs/hd_pack-2") == true, "packs/hd_pack-2 valid");
	CHECK(FS_ModDirSafe("main") == false, "main rejected");
	CHECK(FS_ModDirSafe("MAIN") == false, "MAIN rejected");
	CHECK(FS_ModDirSafe("packs") == false, "packs alone rejected");
	CHECK(FS_ModDirSafe("..") == false, ".. rejected");
	CHECK(FS_ModDirSafe("a/b/c") == false, "a/b/c rejected");
	CHECK(FS_ModDirSafe("other/sub") == false, "non-packs subdir rejected");
	CHECK(FS_ModDirSafe("bad:dir") == false, "bad:dir rejected");
	CHECK(FS_ModDirSafe("bad\\dir") == false, "bad\\dir rejected");
	CHECK(FS_ModDirSafe("") == false, "empty rejected");
}

static void test_plugin_stack_and_ragdoll (void)
{
	game_import_t raw_gi, wrapped_gi;
	game_export_t *ge;
	edict_t e_link, e_sup;
	struct gclient_s cl_dead, cl_live;
	char buf_norm[64] = "\\name\\p1";
	char buf_over[64] = "\\name\\override";
	char buf_sup[64]  = "\\name\\supercede";
	qboolean ok;

	memset(&raw_gi, 0, sizeof(raw_gi));
	raw_gi.linkentity = mock_gi_linkentity;
	raw_gi.unlinkentity = mock_gi_unlinkentity;
	raw_gi.setmodel = mock_gi_setmodel;
	raw_gi.configstring = mock_gi_configstring;
	raw_gi.trace = mock_gi_trace;
	raw_gi.AddCommandString = mock_gi_AddCommandString;
	raw_gi.cvar = Cvar_Get;
	raw_gi.cvar_set = Cvar_Set;
	raw_gi.cvar_forceset = Cvar_ForceSet;

	memset(&g_real_ge, 0, sizeof(g_real_ge));
	g_real_ge.apiversion = GAME_API_VERSION;
	g_real_ge.Init = mock_ge_Init;
	g_real_ge.Shutdown = mock_ge_Shutdown;
	g_real_ge.SpawnEntities = mock_ge_SpawnEntities;
	g_real_ge.WriteGame = mock_ge_WriteGame;
	g_real_ge.ReadGame = mock_ge_ReadGame;
	g_real_ge.WriteLevel = mock_ge_WriteLevel;
	g_real_ge.ReadLevel = mock_ge_ReadLevel;
	g_real_ge.ClientConnect = mock_ge_ClientConnect;
	g_real_ge.ClientBegin = mock_ge_ClientBegin;
	g_real_ge.ClientUserinfoChanged = mock_ge_ClientUserinfoChanged;
	g_real_ge.ClientDisconnect = mock_ge_ClientDisconnect;
	g_real_ge.ClientCommand = mock_ge_ClientCommand;
	g_real_ge.ClientThink = mock_ge_ClientThink;
	g_real_ge.RunFrame = mock_ge_RunFrame;
	g_real_ge.ServerCommand = mock_ge_ServerCommand;

	maxclients = Cvar_Get("maxclients", "16", 0);
	fs_basedir = Cvar_Get("basedir", ".", CVAR_NOSET);
	Cvar_FullSet("sv_plugins_autoload", "0", CVAR_LATCH);
	{
		const char *pdir = getenv("KPX_TEST_PLUGIN_DIR");
		char plist[512];
#ifdef _WIN32
		if (!pdir || !pdir[0]) pdir = "build-kpx";
		Com_sprintf(plist, sizeof(plist), "%s/test_plug_a.dll;%s/test_plug_b.dll;%s/ragdoll/sv_plugin.dll", pdir, pdir, pdir);
#else
		if (!pdir || !pdir[0]) pdir = "plugins";
		Com_sprintf(plist, sizeof(plist), "%s/test_plug_a.so;%s/test_plug_b.so;plugins/ragdoll_srv/sv_plugin.so", pdir, pdir);
#endif
		Cvar_FullSet("sv_plugins", plist, CVAR_LATCH);
	}

	SV_PluginWrapImports(&raw_gi, &wrapped_gi);
	ge = SV_PluginLoadAll(&g_real_ge);
	CHECK(ge != NULL && ge != &g_real_ge, "proxy ge returned");

	ge->Init();
	CHECK(ge->edicts == g_mock_edicts && ge->num_edicts == 12, "proxy syncs edicts after Init");

	/* Test 1: Serial hook invocation order + num_edicts sync */
	g_trace_log[0] = 0;
	ge->RunFrame();
	CHECK(strcmp(g_trace_log, "A.pre|B.pre|base.RunFrame|A.post|B.post") == 0, "serial RunFrame order A.pre -> B.pre -> base -> A.post -> B.post");
	CHECK(ge->num_edicts == 27, "proxy syncs num_edicts after RunFrame");

	/* Test 2: OVERRIDE and SUPERCEDE on ClientConnect */
	g_base_connects = 0;
	ok = ge->ClientConnect(&g_mock_edicts[1], buf_norm);
	CHECK(ok == false && g_base_connects == 1, "base ClientConnect runs normally");

	ok = ge->ClientConnect(&g_mock_edicts[1], buf_over);
	CHECK(ok == true && g_base_connects == 2, "OVERRIDE runs base but returns plugin value");

	ok = ge->ClientConnect(&g_mock_edicts[1], buf_sup);
	CHECK(ok == false && g_base_connects == 2, "SUPERCEDE skips base ClientConnect");

	/* Test 3: linkentity pre/post + SUPERCEDE */
	memset(&e_link, 0, sizeof(e_link));
	e_link.inuse = true;
	e_link.s.number = 5;
	g_trace_log[0] = 0;
	g_raw_links = 0;
	wrapped_gi.linkentity(&e_link);
	CHECK(g_raw_links == 1 && strcmp(g_trace_log, "A.link_pre|B.link_pre|raw.link|A.link_post|B.link_post") == 0,
		"serial linkentity pre/post order");

	memset(&e_sup, 0, sizeof(e_sup));
	e_sup.inuse = true;
	e_sup.s.number = 99;
	g_trace_log[0] = 0;
	wrapped_gi.linkentity(&e_sup);
	CHECK(g_raw_links == 1, "linkentity SUPERCEDE skips raw_gi.linkentity");

	/* Test 4: Real ragdoll/sv_plugin.dll filtering */
	memset(&cl_dead, 0, sizeof(cl_dead));
	cl_dead.ps.pmove.pm_type = PM_DEAD;
	memset(&cl_live, 0, sizeof(cl_live));
	cl_live.ps.pmove.pm_type = PM_NORMAL;

	/* Dead player -> SOLID_NOT + SVF_DEADMONSTER */
	memset(&e_link, 0, sizeof(e_link));
	e_link.inuse = true;
	e_link.s.number = 1;
	e_link.solid = SOLID_BBOX;
	e_link.client = &cl_dead;
	wrapped_gi.linkentity(&e_link);
	CHECK(e_link.solid == SOLID_NOT && (e_link.svflags & SVF_DEADMONSTER), "ragdoll plugin makes dead player non-blocking");

	/* BodyQue corpse -> SOLID_NOT + SVF_DEADMONSTER */
	memset(&e_link, 0, sizeof(e_link));
	e_link.inuse = true;
	e_link.s.number = 40;
	e_link.solid = SOLID_BBOX;
	e_link.svflags = SVF_DEADMONSTER;
	e_link.s.num_parts = 3;
	e_link.maxs[2] = -8.0f;
	wrapped_gi.linkentity(&e_link);
	CHECK(e_link.solid == SOLID_NOT && (e_link.svflags & SVF_DEADMONSTER), "ragdoll plugin makes BodyQue corpse non-blocking");

	/* Live player -> remains SOLID_BBOX */
	memset(&e_link, 0, sizeof(e_link));
	e_link.inuse = true;
	e_link.s.number = 2;
	e_link.solid = SOLID_BBOX;
	e_link.client = &cl_live;
	wrapped_gi.linkentity(&e_link);
	CHECK(e_link.solid == SOLID_BBOX, "ragdoll plugin preserves live player SOLID_BBOX");

	/* Test 5: SV_PluginSyncExports propagates reallocated real_ge->edicts immediately (SetLevelMode 2048 <-> 16384) */
	{
		edict_t *p33_edicts = (edict_t *)calloc(256, sizeof(edict_t));
		CHECK(p33_edicts != NULL, "allocated mock P33 edicts array");
		g_real_ge.edicts = p33_edicts;
		g_real_ge.max_edicts = 16384;
		g_real_ge.num_edicts = 33;
		SV_PluginSyncExports();
		CHECK(ge->edicts == p33_edicts && ge->max_edicts == 16384 && ge->num_edicts == 33,
			"SV_PluginSyncExports immediately updates proxy ge->edicts/max_edicts/num_edicts");

		g_real_ge.edicts = g_mock_edicts;
		g_real_ge.max_edicts = 2048;
		g_real_ge.num_edicts = 12;
		SV_PluginSyncExports();
		CHECK(ge->edicts == g_mock_edicts && ge->max_edicts == 2048 && ge->num_edicts == 12,
			"SV_PluginSyncExports immediately restores proxy ge->edicts on P33->P32 downgrade");
		free(p33_edicts);
	}

	ge->Shutdown();
	SV_PluginUnloadAll();
}

int main (void)
{
	test_moddir_safety();
	test_plugin_stack_and_ragdoll();

	if (g_fails == 0)
	{
		printf("kpx_plugin_test: ALL PASSED\n");
		return 0;
	}
	fprintf(stderr, "kpx_plugin_test: %d FAILURE(S)\n", g_fails);
	return 1;
}

#endif
