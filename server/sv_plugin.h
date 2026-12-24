/*
 * sv_plugin.h: Server-side Metamod-style plugin shim declarations for kpxded2.
 */
#ifndef SV_PLUGIN_H
#define SV_PLUGIN_H

#include "../game/kp_plugin_api.h"

void SV_PluginInitCvars (void);
void SV_PluginWrapImports (const game_import_t *raw, game_import_t *wrapped);
game_export_t *SV_PluginLoadAll (game_export_t *real_ge);
void SV_PluginSyncExports (void);
void SV_PluginUnloadAll (void);

#endif /* SV_PLUGIN_H */
