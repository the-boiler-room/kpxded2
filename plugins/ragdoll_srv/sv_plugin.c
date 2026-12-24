/*
 * plugins/ragdoll_srv/sv_plugin.c: Standalone cross-platform kpxded2 server plugin
 * for non-blocking Deathmatch corpses on ANY base gamex86.dll / gamei386.so.
 */
#include <string.h>
#include "../../game/kp_plugin_api.h"

static const kp_plugin_host_t *g_host;
static cvar_t *g_dm_ragdoll_corpses;
static int g_filtered_links;

static kp_mres_t KP_PLUGIN_CALL pre_linkentity (edict_t *ent)
{
	if (!g_dm_ragdoll_corpses || g_dm_ragdoll_corpses->value == 0.0f)
		return KP_MRES_IGNORED;
	if (!ent || !ent->inuse || ent->solid != SOLID_BBOX)
		return KP_MRES_IGNORED;

	/* Dead player waiting for respawn or BodyQue corpse entry */
	if ((ent->client && ent->client->ps.pmove.pm_type == PM_DEAD) ||
		((ent->svflags & SVF_DEADMONSTER) && ent->s.num_parts >= 3 && ent->maxs[2] <= 0.0f))
	{
		ent->solid = SOLID_NOT;
		ent->svflags |= SVF_DEADMONSTER;
		g_filtered_links++;
		return KP_MRES_HANDLED;
	}
	return KP_MRES_IGNORED;
}

static kp_mres_t KP_PLUGIN_CALL pre_ServerCommand (void)
{
	if (g_host && g_host->gi && g_host->gi->argc && g_host->gi->argv &&
		g_host->gi->argc() >= 2 && strcmp(g_host->gi->argv(1), "ragdoll_plugin_status") == 0)
	{
		if (g_host->log_printf)
		{
			g_host->log_printf("ragdoll_srv plugin active: dm_ragdoll_corpses=%g filtered_links=%d\n",
				g_dm_ragdoll_corpses ? g_dm_ragdoll_corpses->value : 0.0f,
				g_filtered_links);
		}
		return KP_MRES_SUPERCEDE;
	}
	return KP_MRES_IGNORED;
}

static void KP_PLUGIN_CALL on_unload (void)
{
	g_host = NULL;
	g_dm_ragdoll_corpses = NULL;
	g_filtered_links = 0;
}

static kp_plugin_export_t g_plugin_export = {
	{
		KP_PLUGIN_API_VERSION,
		"ragdoll_srv",
		"1.0",
		"Joyeuse",
		"Non-blocking DM corpses on any base gamex86.dll / gamei386.so"
	},
	{ 0 },
	{ 0 },
	on_unload
};

KP_PLUGIN_EXPORT kp_plugin_export_t *KP_PLUGIN_CALL KP_PluginAPI (const kp_plugin_host_t *host)
{
	if (!host || host->api_version != KP_PLUGIN_API_VERSION || !host->gi)
		return NULL;

	g_host = host;
	g_filtered_links = 0;
	if (host->gi->cvar)
		g_dm_ragdoll_corpses = host->gi->cvar("dm_ragdoll_corpses", "1", CVAR_SERVERINFO);

	memset(&g_plugin_export.pre, 0, sizeof(g_plugin_export.pre));
	memset(&g_plugin_export.post, 0, sizeof(g_plugin_export.post));
	g_plugin_export.pre.linkentity = pre_linkentity;
	g_plugin_export.pre.ServerCommand = pre_ServerCommand;
	return &g_plugin_export;
}
