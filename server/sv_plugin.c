/*
 * sv_plugin.c: Cross-platform (Win32 + POSIX) Metamod-style server plugin shim for kpxded2.
 * Loads server plugins in serial mod-stack / sv_plugins order and wraps both
 * game_import_t (engine callbacks) and game_export_t (game DLL/SO callbacks).
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HMODULE sv_plug_lib_t;
#define KP_PLUGIN_EXT ".dll"
#else
#include <dlfcn.h>
typedef void *sv_plug_lib_t;
#define KP_PLUGIN_EXT ".so"
#endif

#include <stdarg.h>

#include "server.h"
#include "sv_plugin.h"

#define KP_MAX_PLUGINS 32

typedef struct {
	sv_plug_lib_t		handle;
	kp_plugin_export_t	*exp;
	char				relpath[MAX_OSPATH];
} sv_plugin_slot_t;

static cvar_t			*sv_plugins;
static cvar_t			*sv_plugins_autoload;

static sv_plugin_slot_t	sv_plugin_slots[KP_MAX_PLUGINS];
static int				sv_plugin_count;

static game_import_t	sv_plugin_raw_gi;
static game_export_t	*sv_plugin_real_ge;
static game_export_t	sv_plugin_ge_proxy;
static kp_plugin_host_t	sv_plugin_host;

static void SV_PluginSyncGE (void)
{
	if (!sv_plugin_real_ge)
		return;
	sv_plugin_ge_proxy.edicts     = sv_plugin_real_ge->edicts;
	sv_plugin_ge_proxy.edict_size = sv_plugin_real_ge->edict_size;
	sv_plugin_ge_proxy.num_edicts = sv_plugin_real_ge->num_edicts;
	sv_plugin_ge_proxy.max_edicts = sv_plugin_real_ge->max_edicts;
}

void SV_PluginSyncExports (void)
{
	SV_PluginSyncGE ();
}

static qboolean SV_PluginPathSafe (const char *rel)
{
	size_t len;
	const char *p;

	if (!rel || !rel[0])
		return false;
	if (rel[0] == '/' || rel[0] == '\\')
		return false;
	if (strstr(rel, "..") || strchr(rel, ':') || strchr(rel, '"'))
		return false;
	len = strlen(rel);
	if (len < 4 || len >= MAX_OSPATH - 16)
		return false;
#ifdef _WIN32
	if (len < 5 || Q_stricmp(rel + len - 4, ".dll") != 0)
		return false;
#else
	if (!((len >= 4 && Q_stricmp(rel + len - 3, ".so") == 0) ||
		  (len >= 5 && Q_stricmp(rel + len - 4, ".dll") == 0)))
		return false;
#endif
	for (p = rel; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c < 32 || c == '*' || c == '?' || c == ';' || c == '|' || c == '<' || c == '>')
			return false;
	}
	return true;
}

static game_export_t *KP_PLUGIN_CALL host_get_game (void)
{
	return sv_plugin_real_ge;
}

static const char *KP_PLUGIN_CALL host_get_gamedir (void)
{
	return FS_Gamedir();
}

static const char *KP_PLUGIN_CALL host_get_modstack (void)
{
	return FS_GetModStackString();
}

static int KP_PLUGIN_CALL host_get_maxclients (void)
{
	return maxclients ? maxclients->intvalue : 0;
}

static int KP_PLUGIN_CALL host_get_server_time (void)
{
	return (int)sv.time;
}

static void KP_PLUGIN_CALL host_log_printf (const char *fmt, ...)
{
	char msg[1024];
	va_list argptr;

	if (!fmt)
		return;
	va_start(argptr, fmt);
	Q_vsnprintf(msg, sizeof(msg) - 1, fmt, argptr);
	va_end(argptr);
	msg[sizeof(msg) - 1] = 0;
	Com_Printf("%s", LOG_SERVER, msg);
}

/* ======================== game_export_t wrappers ======================== */

static void IMPORT wrap_ge_Init (void)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.Init)
		{
			if (sv_plugin_slots[i].exp->pre.Init() == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->Init)
		sv_plugin_real_ge->Init();
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.Init)
			sv_plugin_slots[i].exp->post.Init();
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_Shutdown (void)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.Shutdown)
		{
			if (sv_plugin_slots[i].exp->pre.Shutdown() == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->Shutdown)
		sv_plugin_real_ge->Shutdown();
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.Shutdown)
			sv_plugin_slots[i].exp->post.Shutdown();
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_SpawnEntities (const char *mapname, const char *entstring, const char *spawnpoint)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.SpawnEntities)
		{
			if (sv_plugin_slots[i].exp->pre.SpawnEntities(mapname, entstring, spawnpoint) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->SpawnEntities)
		sv_plugin_real_ge->SpawnEntities(mapname, entstring, spawnpoint);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.SpawnEntities)
			sv_plugin_slots[i].exp->post.SpawnEntities(mapname, entstring, spawnpoint);
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_WriteGame (const char *filename, qboolean autosave)
{
	SV_PluginSyncGE();
	if (sv_plugin_real_ge->WriteGame)
		sv_plugin_real_ge->WriteGame(filename, autosave);
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ReadGame (const char *filename)
{
	SV_PluginSyncGE();
	if (sv_plugin_real_ge->ReadGame)
		sv_plugin_real_ge->ReadGame(filename);
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_WriteLevel (const char *filename)
{
	SV_PluginSyncGE();
	if (sv_plugin_real_ge->WriteLevel)
		sv_plugin_real_ge->WriteLevel(filename);
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ReadLevel (const char *filename)
{
	SV_PluginSyncGE();
	if (sv_plugin_real_ge->ReadLevel)
		sv_plugin_real_ge->ReadLevel(filename);
	SV_PluginSyncGE();
}

static qboolean IMPORT wrap_ge_ClientConnect (edict_t *ent, char *userinfo)
{
	int i;
	qboolean superceded = false, overridden = false;
	qboolean result = true, over_ret = true;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ClientConnect)
		{
			qboolean p_ret = over_ret;
			kp_mres_t r = sv_plugin_slots[i].exp->pre.ClientConnect(ent, userinfo, &p_ret);
			if (r == KP_MRES_SUPERCEDE)
			{
				superceded = true;
				overridden = true;
				over_ret = p_ret;
			}
			else if (r == KP_MRES_OVERRIDE)
			{
				overridden = true;
				over_ret = p_ret;
			}
		}
	}
	if (!superceded && sv_plugin_real_ge->ClientConnect)
		result = sv_plugin_real_ge->ClientConnect(ent, userinfo);
	if (overridden)
		result = over_ret;
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ClientConnect)
		{
			qboolean p_ret = result;
			kp_mres_t r = sv_plugin_slots[i].exp->post.ClientConnect(ent, userinfo, &p_ret);
			if (r == KP_MRES_OVERRIDE || r == KP_MRES_SUPERCEDE)
				result = p_ret;
		}
	}
	SV_PluginSyncGE();
	return result;
}

static void IMPORT wrap_ge_ClientBegin (edict_t *ent)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ClientBegin)
		{
			if (sv_plugin_slots[i].exp->pre.ClientBegin(ent) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->ClientBegin)
		sv_plugin_real_ge->ClientBegin(ent);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ClientBegin)
			sv_plugin_slots[i].exp->post.ClientBegin(ent);
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ClientUserinfoChanged (edict_t *ent, char *userinfo)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ClientUserinfoChanged)
		{
			if (sv_plugin_slots[i].exp->pre.ClientUserinfoChanged(ent, userinfo) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->ClientUserinfoChanged)
		sv_plugin_real_ge->ClientUserinfoChanged(ent, userinfo);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ClientUserinfoChanged)
			sv_plugin_slots[i].exp->post.ClientUserinfoChanged(ent, userinfo);
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ClientDisconnect (edict_t *ent)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ClientDisconnect)
		{
			if (sv_plugin_slots[i].exp->pre.ClientDisconnect(ent) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->ClientDisconnect)
		sv_plugin_real_ge->ClientDisconnect(ent);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ClientDisconnect)
			sv_plugin_slots[i].exp->post.ClientDisconnect(ent);
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ClientCommand (edict_t *ent)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ClientCommand)
		{
			if (sv_plugin_slots[i].exp->pre.ClientCommand(ent) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->ClientCommand)
		sv_plugin_real_ge->ClientCommand(ent);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ClientCommand)
			sv_plugin_slots[i].exp->post.ClientCommand(ent);
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ClientThink (edict_t *ent, usercmd_t *cmd)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ClientThink)
		{
			if (sv_plugin_slots[i].exp->pre.ClientThink(ent, cmd) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->ClientThink)
		sv_plugin_real_ge->ClientThink(ent, cmd);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ClientThink)
			sv_plugin_slots[i].exp->post.ClientThink(ent, cmd);
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_RunFrame (void)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.RunFrame)
		{
			if (sv_plugin_slots[i].exp->pre.RunFrame() == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->RunFrame)
		sv_plugin_real_ge->RunFrame();
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.RunFrame)
			sv_plugin_slots[i].exp->post.RunFrame();
	}
	SV_PluginSyncGE();
}

static void IMPORT wrap_ge_ServerCommand (void)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.ServerCommand)
		{
			if (sv_plugin_slots[i].exp->pre.ServerCommand() == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_real_ge->ServerCommand)
		sv_plugin_real_ge->ServerCommand();
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.ServerCommand)
			sv_plugin_slots[i].exp->post.ServerCommand();
	}
	SV_PluginSyncGE();
}

static int *IMPORT wrap_ge_GetNumObjectBounds (void)
{
	return sv_plugin_real_ge->GetNumObjectBounds ? sv_plugin_real_ge->GetNumObjectBounds() : NULL;
}

static void *IMPORT wrap_ge_GetObjectBoundsPointer (void)
{
	return sv_plugin_real_ge->GetObjectBoundsPointer ? sv_plugin_real_ge->GetObjectBoundsPointer() : NULL;
}

static int IMPORT wrap_ge_GetNumJuniors (void)
{
	return sv_plugin_real_ge->GetNumJuniors ? sv_plugin_real_ge->GetNumJuniors() : 0;
}

/* ======================== game_import_t wrappers ======================== */

static void EXPORT wrap_gi_linkentity (edict_t *ent)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.linkentity)
		{
			if (sv_plugin_slots[i].exp->pre.linkentity(ent) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_raw_gi.linkentity)
		sv_plugin_raw_gi.linkentity(ent);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.linkentity)
			sv_plugin_slots[i].exp->post.linkentity(ent);
	}
}

static void EXPORT wrap_gi_unlinkentity (edict_t *ent)
{
	int i;
	qboolean superceded = false;

	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.unlinkentity)
		{
			if (sv_plugin_slots[i].exp->pre.unlinkentity(ent) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_raw_gi.unlinkentity)
		sv_plugin_raw_gi.unlinkentity(ent);
	SV_PluginSyncGE();
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.unlinkentity)
			sv_plugin_slots[i].exp->post.unlinkentity(ent);
	}
}

static void EXPORT wrap_gi_setmodel (edict_t *ent, const char *name)
{
	int i;
	qboolean superceded = false;

	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.setmodel)
		{
			if (sv_plugin_slots[i].exp->pre.setmodel(ent, name) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_raw_gi.setmodel)
		sv_plugin_raw_gi.setmodel(ent, name);
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.setmodel)
			sv_plugin_slots[i].exp->post.setmodel(ent, name);
	}
}

static void EXPORT wrap_gi_configstring (int num, char *string)
{
	int i;
	qboolean superceded = false;

	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.configstring)
		{
			if (sv_plugin_slots[i].exp->pre.configstring(num, string) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_raw_gi.configstring)
		sv_plugin_raw_gi.configstring(num, string);
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.configstring)
			sv_plugin_slots[i].exp->post.configstring(num, string);
	}
}

static trace_t EXPORT wrap_gi_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, edict_t *passent, int contentmask)
{
	int i;
	qboolean superceded = false, overridden = false;
	trace_t tr, over_tr;

	memset(&tr, 0, sizeof(tr));
	memset(&over_tr, 0, sizeof(over_tr));

	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.trace)
		{
			trace_t p_tr = over_tr;
			kp_mres_t r = sv_plugin_slots[i].exp->pre.trace(start, mins, maxs, end, passent, contentmask, &p_tr);
			if (r == KP_MRES_SUPERCEDE)
			{
				superceded = true;
				overridden = true;
				over_tr = p_tr;
			}
			else if (r == KP_MRES_OVERRIDE)
			{
				overridden = true;
				over_tr = p_tr;
			}
		}
	}
	if (!superceded && sv_plugin_raw_gi.trace)
		tr = sv_plugin_raw_gi.trace(start, mins, maxs, end, passent, contentmask);
	if (overridden)
		tr = over_tr;
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.trace)
		{
			trace_t p_tr = tr;
			kp_mres_t r = sv_plugin_slots[i].exp->post.trace(start, mins, maxs, end, passent, contentmask, &p_tr);
			if (r == KP_MRES_OVERRIDE || r == KP_MRES_SUPERCEDE)
				tr = p_tr;
		}
	}
	return tr;
}

static void EXPORT wrap_gi_AddCommandString (const char *text)
{
	int i;
	qboolean superceded = false;

	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->pre.AddCommandString)
		{
			if (sv_plugin_slots[i].exp->pre.AddCommandString(text) == KP_MRES_SUPERCEDE)
				superceded = true;
		}
	}
	if (!superceded && sv_plugin_raw_gi.AddCommandString)
		sv_plugin_raw_gi.AddCommandString(text);
	for (i = 0; i < sv_plugin_count; i++)
	{
		if (sv_plugin_slots[i].exp->post.AddCommandString)
			sv_plugin_slots[i].exp->post.AddCommandString(text);
	}
}

/* ======================== Cross-Platform Loader Helpers ======================== */

static sv_plug_lib_t SV_PluginOpenLib (const char *fullpath, char *errbuf, size_t errsize)
{
#ifdef _WIN32
	sv_plug_lib_t h = LoadLibraryA(fullpath);
	if (!h && errbuf && errsize > 0)
		Com_sprintf(errbuf, (int)errsize, "error %lu", GetLastError());
	return h;
#else
	sv_plug_lib_t h = dlopen(fullpath, RTLD_NOW);
	if (!h && errbuf && errsize > 0)
	{
		const char *e = dlerror();
		Q_strncpy(errbuf, e ? e : "unknown dlopen error", errsize - 1);
		errbuf[errsize - 1] = 0;
	}
	return h;
#endif
}

static kp_plugin_api_fn SV_PluginResolveAPI (sv_plug_lib_t h)
{
#ifdef _WIN32
	union {
		FARPROC ptr;
		kp_plugin_api_fn fn;
	} u;
	u.ptr = GetProcAddress(h, "KP_PluginAPI");
	return u.fn;
#else
	union {
		void *ptr;
		kp_plugin_api_fn fn;
	} u;
	u.ptr = dlsym(h, "KP_PluginAPI");
	return u.fn;
#endif
}

static void SV_PluginCloseLib (sv_plug_lib_t h)
{
	if (!h)
		return;
#ifdef _WIN32
	FreeLibrary(h);
#else
	dlclose(h);
#endif
}

/* ======================== Loader & Console Command ======================== */

static void SV_PluginTryLoad (const char *relpath)
{
	char normrel[MAX_OSPATH];
	char fullpath[MAX_OSPATH];
	char errbuf[256];
	const char *basedir;
	sv_plug_lib_t h;
	kp_plugin_api_fn api;
	kp_plugin_export_t *exp;
	int i;

	if (!SV_PluginPathSafe(relpath))
	{
		Com_Printf("WARNING: ignoring unsafe server plugin path \"%s\"\n", LOG_SERVER | LOG_WARNING, relpath ? relpath : "");
		return;
	}

	Q_strncpy(normrel, relpath, sizeof(normrel) - 1);
	normrel[sizeof(normrel) - 1] = 0;
#ifndef _WIN32
	/* Allow shared server.cfg using .dll names to resolve matching .so on Linux */
	{
		size_t nlen = strlen(normrel);
		if (nlen >= 5 && Q_stricmp(normrel + nlen - 4, ".dll") == 0)
			strcpy(normrel + nlen - 4, ".so");
	}
#endif

	for (i = 0; i < sv_plugin_count; i++)
	{
		if (!Q_stricmp(sv_plugin_slots[i].relpath, normrel))
			return;
	}
	if (sv_plugin_count >= KP_MAX_PLUGINS)
	{
		Com_Printf("WARNING: KP_MAX_PLUGINS (%d) reached; cannot load \"%s\"\n", LOG_SERVER | LOG_WARNING, KP_MAX_PLUGINS, normrel);
		return;
	}

	basedir = FS_Basedir();
	Com_sprintf(fullpath, sizeof(fullpath), "%s/%s", basedir, normrel);

	if (Sys_FileLength(fullpath) <= 0)
		return;

	errbuf[0] = 0;
	h = SV_PluginOpenLib(fullpath, errbuf, sizeof(errbuf));
	if (!h)
	{
		Com_Printf("WARNING: failed to load server plugin \"%s\" (%s)\n", LOG_SERVER | LOG_WARNING, fullpath, errbuf);
		return;
	}

	api = SV_PluginResolveAPI(h);
	if (!api)
	{
		Com_Printf("WARNING: plugin \"%s\" missing KP_PluginAPI export\n", LOG_SERVER | LOG_WARNING, normrel);
		SV_PluginCloseLib(h);
		return;
	}

	exp = api(&sv_plugin_host);
	if (!exp || exp->info.api_version != KP_PLUGIN_API_VERSION)
	{
		Com_Printf("WARNING: plugin \"%s\" returned invalid ABI version %d (expected %d)\n",
			LOG_SERVER | LOG_WARNING, normrel, exp ? exp->info.api_version : -1, KP_PLUGIN_API_VERSION);
		if (exp && exp->on_unload)
			exp->on_unload();
		SV_PluginCloseLib(h);
		return;
	}

	sv_plugin_slots[sv_plugin_count].handle = h;
	sv_plugin_slots[sv_plugin_count].exp = exp;
	Q_strncpy(sv_plugin_slots[sv_plugin_count].relpath, normrel, sizeof(sv_plugin_slots[0].relpath) - 1);
	sv_plugin_slots[sv_plugin_count].relpath[sizeof(sv_plugin_slots[0].relpath) - 1] = 0;
	sv_plugin_count++;

	Com_Printf("Loaded server plugin [%d]: %s %s by %s (%s)\n",
		LOG_SERVER, sv_plugin_count - 1,
		exp->info.name ? exp->info.name : normrel,
		exp->info.version ? exp->info.version : "?",
		exp->info.author ? exp->info.author : "unknown",
		normrel);
}

static void SV_Plugins_f (void)
{
	int i;

	Com_Printf("Loaded server plugins (%d):\n", LOG_SERVER, sv_plugin_count);
	for (i = 0; i < sv_plugin_count; i++)
	{
		const kp_plugin_export_t *e = sv_plugin_slots[i].exp;
		Com_Printf("  [%d] %s v%s (%s) - %s [%s]\n", LOG_SERVER, i,
			e->info.name ? e->info.name : "?",
			e->info.version ? e->info.version : "?",
			e->info.author ? e->info.author : "?",
			e->info.description ? e->info.description : "",
			sv_plugin_slots[i].relpath);
	}
}

void SV_PluginInitCvars (void)
{
	sv_plugins = Cvar_Get("sv_plugins", "", CVAR_LATCH);
	sv_plugins_autoload = Cvar_Get("sv_plugins_autoload", "1", CVAR_LATCH);
	Cmd_AddCommand("kp_plugins", SV_Plugins_f);
}

void SV_PluginWrapImports (const game_import_t *raw, game_import_t *wrapped)
{
	sv_plugin_raw_gi = *raw;
	*wrapped = *raw;
	wrapped->linkentity = wrap_gi_linkentity;
	wrapped->unlinkentity = wrap_gi_unlinkentity;
	wrapped->setmodel = wrap_gi_setmodel;
	wrapped->configstring = wrap_gi_configstring;
	wrapped->trace = wrap_gi_trace;
	wrapped->AddCommandString = wrap_gi_AddCommandString;
}

game_export_t *SV_PluginLoadAll (game_export_t *real_ge)
{
	int i, npacks;

	sv_plugin_real_ge = real_ge;
	sv_plugin_count = 0;

	memset(&sv_plugin_host, 0, sizeof(sv_plugin_host));
	sv_plugin_host.api_version = KP_PLUGIN_API_VERSION;
	sv_plugin_host.struct_size = (int)sizeof(sv_plugin_host);
	sv_plugin_host.gi = &sv_plugin_raw_gi;
	sv_plugin_host.get_game = host_get_game;
	sv_plugin_host.get_gamedir = host_get_gamedir;
	sv_plugin_host.get_modstack = host_get_modstack;
	sv_plugin_host.get_maxclients = host_get_maxclients;
	sv_plugin_host.get_server_time = host_get_server_time;
	sv_plugin_host.log_printf = host_log_printf;

	if (!sv_plugins)
		sv_plugins = Cvar_Get("sv_plugins", "", CVAR_LATCH);
	if (!sv_plugins_autoload)
		sv_plugins_autoload = Cvar_Get("sv_plugins_autoload", "1", CVAR_LATCH);

	if (sv_plugins_autoload && sv_plugins_autoload->intvalue)
	{
		npacks = FS_GetPackDirCount();
		for (i = 0; i < npacks; i++)
		{
			const char *dir = FS_GetPackDir(i);
			if (dir && dir[0])
			{
				char rel[MAX_OSPATH];
				Com_sprintf(rel, sizeof(rel), "%s/sv_plugin" KP_PLUGIN_EXT, dir);
				SV_PluginTryLoad(rel);
			}
		}
	}

	if (sv_plugins && sv_plugins->string[0])
	{
		char list[512];
		char *p, *semi;

		Q_strncpy(list, sv_plugins->string, sizeof(list) - 1);
		list[sizeof(list) - 1] = 0;
		p = list;
		while (p && *p)
		{
			char *end;
			semi = strchr(p, ';');
			if (semi)
				*semi++ = 0;
			while (*p == ' ' || *p == '\t')
				p++;
			end = p + strlen(p);
			while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
				*--end = 0;
			if (*p)
				SV_PluginTryLoad(p);
			p = semi;
		}
	}

	memset(&sv_plugin_ge_proxy, 0, sizeof(sv_plugin_ge_proxy));
	sv_plugin_ge_proxy.apiversion = real_ge->apiversion;
	sv_plugin_ge_proxy.Init = wrap_ge_Init;
	sv_plugin_ge_proxy.Shutdown = wrap_ge_Shutdown;
	sv_plugin_ge_proxy.SpawnEntities = wrap_ge_SpawnEntities;
	sv_plugin_ge_proxy.WriteGame = wrap_ge_WriteGame;
	sv_plugin_ge_proxy.ReadGame = wrap_ge_ReadGame;
	sv_plugin_ge_proxy.WriteLevel = wrap_ge_WriteLevel;
	sv_plugin_ge_proxy.ReadLevel = wrap_ge_ReadLevel;
	sv_plugin_ge_proxy.ClientConnect = wrap_ge_ClientConnect;
	sv_plugin_ge_proxy.ClientBegin = wrap_ge_ClientBegin;
	sv_plugin_ge_proxy.ClientUserinfoChanged = wrap_ge_ClientUserinfoChanged;
	sv_plugin_ge_proxy.ClientDisconnect = wrap_ge_ClientDisconnect;
	sv_plugin_ge_proxy.ClientCommand = wrap_ge_ClientCommand;
	sv_plugin_ge_proxy.ClientThink = wrap_ge_ClientThink;
	sv_plugin_ge_proxy.RunFrame = wrap_ge_RunFrame;
	sv_plugin_ge_proxy.ServerCommand = wrap_ge_ServerCommand;
	sv_plugin_ge_proxy.GetNumObjectBounds = wrap_ge_GetNumObjectBounds;
	sv_plugin_ge_proxy.GetObjectBoundsPointer = wrap_ge_GetObjectBoundsPointer;
	sv_plugin_ge_proxy.GetNumJuniors = wrap_ge_GetNumJuniors;
	SV_PluginSyncGE();

	return &sv_plugin_ge_proxy;
}

void SV_PluginUnloadAll (void)
{
	int i;

	for (i = sv_plugin_count - 1; i >= 0; i--)
	{
		if (sv_plugin_slots[i].exp && sv_plugin_slots[i].exp->on_unload)
			sv_plugin_slots[i].exp->on_unload();
		if (sv_plugin_slots[i].handle)
			SV_PluginCloseLib(sv_plugin_slots[i].handle);
	}
	memset(sv_plugin_slots, 0, sizeof(sv_plugin_slots));
	sv_plugin_count = 0;
	sv_plugin_real_ge = NULL;
	memset(&sv_plugin_ge_proxy, 0, sizeof(sv_plugin_ge_proxy));
}
