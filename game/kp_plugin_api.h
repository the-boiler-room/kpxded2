/*
 * kp_plugin_api.h: Metamod-style server plugin ABI for kpxded2.
 * Allows stacking multiple server gameplay plugins in serial load order
 * over any base gamex86.dll / gamei386.so (API v3 or KPX API v4).
 */
#ifndef KP_PLUGIN_API_H
#define KP_PLUGIN_API_H

#ifndef GAME_API_VERSION
#include "q_shared.h"
#include "game.h"
#endif

#define KP_PLUGIN_API_VERSION 1

#if defined(_WIN32)
#define KP_PLUGIN_CALL __cdecl
#define KP_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define KP_PLUGIN_CALL
#define KP_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define KP_PLUGIN_CALL
#define KP_PLUGIN_EXPORT
#endif

typedef enum {
	KP_MRES_IGNORED   = 0, /* plugin did not act; continue normal dispatch */
	KP_MRES_HANDLED   = 1, /* plugin mutated state/args; still call base and remaining hooks */
	KP_MRES_OVERRIDE  = 2, /* call base, but use plugin-supplied *ret override */
	KP_MRES_SUPERCEDE = 3  /* skip base call (remaining Pre/Post hooks may still run) and use plugin *ret */
} kp_mres_t;

typedef struct {
	int         api_version;
	const char  *name;
	const char  *version;
	const char  *author;
	const char  *description;
} kp_plugin_info_t;

typedef struct {
	int         api_version;
	int         struct_size;
	const game_import_t *gi; /* unhooked engine imports so plugins never recurse */
	game_export_t *(KP_PLUGIN_CALL *get_game) (void);
	const char  *(KP_PLUGIN_CALL *get_gamedir) (void);
	const char  *(KP_PLUGIN_CALL *get_modstack) (void);
	int          (KP_PLUGIN_CALL *get_maxclients) (void);
	int          (KP_PLUGIN_CALL *get_server_time) (void);
	void         (KP_PLUGIN_CALL *log_printf) (const char *fmt, ...);
} kp_plugin_host_t;

typedef struct {
	/* Base game_export_t hooks */
	kp_mres_t (KP_PLUGIN_CALL *Init) (void);
	kp_mres_t (KP_PLUGIN_CALL *Shutdown) (void);
	kp_mres_t (KP_PLUGIN_CALL *SpawnEntities) (const char *mapname, const char *entstring, const char *spawnpoint);
	kp_mres_t (KP_PLUGIN_CALL *ClientConnect) (edict_t *ent, char *userinfo, qboolean *ret);
	kp_mres_t (KP_PLUGIN_CALL *ClientBegin) (edict_t *ent);
	kp_mres_t (KP_PLUGIN_CALL *ClientUserinfoChanged) (edict_t *ent, char *userinfo);
	kp_mres_t (KP_PLUGIN_CALL *ClientDisconnect) (edict_t *ent);
	kp_mres_t (KP_PLUGIN_CALL *ClientCommand) (edict_t *ent);
	kp_mres_t (KP_PLUGIN_CALL *ClientThink) (edict_t *ent, usercmd_t *cmd);
	kp_mres_t (KP_PLUGIN_CALL *RunFrame) (void);
	kp_mres_t (KP_PLUGIN_CALL *ServerCommand) (void);

	/* Engine game_import_t hooks */
	kp_mres_t (KP_PLUGIN_CALL *linkentity) (edict_t *ent);
	kp_mres_t (KP_PLUGIN_CALL *unlinkentity) (edict_t *ent);
	kp_mres_t (KP_PLUGIN_CALL *setmodel) (edict_t *ent, const char *name);
	kp_mres_t (KP_PLUGIN_CALL *configstring) (int num, char *string);
	kp_mres_t (KP_PLUGIN_CALL *trace) (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, edict_t *passent, int contentmask, trace_t *ret);
	kp_mres_t (KP_PLUGIN_CALL *AddCommandString) (const char *text);
} kp_plugin_hooks_t;

typedef struct {
	kp_plugin_info_t    info;
	kp_plugin_hooks_t   pre;
	kp_plugin_hooks_t   post;
	void (KP_PLUGIN_CALL *on_unload) (void);
} kp_plugin_export_t;

typedef kp_plugin_export_t *(KP_PLUGIN_CALL *kp_plugin_api_fn) (const kp_plugin_host_t *host);

#endif /* KP_PLUGIN_API_H */
