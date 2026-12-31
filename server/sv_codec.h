/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_codec.h: Boundary adapter between canonical per-tick server state and
 * per-client wire protocols (Vanilla 1.21, MH Patch / SilentDuck, KPX P32/P33).
 *
 * Isolates all protocol-specific encoding, filtering, and Step 7 vanilla
 * fallback logic cleanly behind a read-only sv_codec_t vtable so future
 * transports (e.g. KPNP v1) plug in without branching through sv_ents/sv_send.
 */
#ifndef SV_CODEC_H
#define SV_CODEC_H

#include "../game/q_shared.h"
#include "../qcommon/kpx_proto.h"

struct client_s;

#define KPX_SPLASH_ARMOR			8
#define SV_IBSP_STOCK_MAX_LIGHTMAP	0x800000	/* 8 MiB stock 1.21 renderer lightmap headroom (16 MiB BSP hunk) */
#define SV_IBSP_STOCK_MAX_FACES		65536
#define SV_IBSP_STOCK_MAX_VERTS		65536

/* Power-of-2 P33 per-client entity ring cap: 16 * 512 = 8192 (delta-safe with KPX 32768 ring) */
#define KPX_P33_CLIENT_ENTITIES		8192
#define KPX_P33_MAX_VISIBLE_ENTS	512
#define KPX_LEGACY_MAX_VISIBLE_ENTS	128
#define KPX_P32_MAX_VISIBLE_ENTS	192

#ifndef RF2_ARMOR_MASK
#define RF2_ARMOR_MASK				7
#define RF2_ARMOR_HEAD_SHIFT		17
#define RF2_ARMOR_HEAD_MASK			(RF2_ARMOR_MASK << RF2_ARMOR_HEAD_SHIFT)
#define RF2_ARMOR_BODY_SHIFT		20
#define RF2_ARMOR_BODY_MASK			(RF2_ARMOR_MASK << RF2_ARMOR_BODY_SHIFT)
#define RF2_ARMOR_LEGS_SHIFT		23
#define RF2_ARMOR_LEGS_MASK			(RF2_ARMOR_MASK << RF2_ARMOR_LEGS_SHIFT)
#endif
#ifndef RF2_TEAM1
#define RF2_TEAM1					(1u << 26)
#define RF2_TEAM2					(1u << 27)
#endif

#ifndef PROTOCOL_KPNP
#define PROTOCOL_KPNP				34
#endif

typedef enum
{
	SV_CODEC_LEGACY_STOCK = 0,	/* Unpatched Kingpin 1.21 */
	SV_CODEC_LEGACY_MH,			/* MH Patch (patched >= 4) or SilentDuck (has_xdownload) without KPX */
	SV_CODEC_KPX1_P32,			/* KPX client connected on Protocol 32 */
	SV_CODEC_KPX1_P33,			/* KPX client connected on Protocol 33 */
	SV_CODEC_KPNP,				/* KPNP v1 (libkpnp) client coexisting on same UDP port */
	SV_CODEC_COUNT
} sv_codec_id_t;

/*
 * Canonical per-tick entity prep entry computed ONCE before the client snapshot
 * loop (~32 bytes/entity, ~32 KB for 1024 active edicts; purged on idle).
 */
typedef struct sv_tick_ent_s
{
	byte		skip_all;		/* 1 if !inuse, SVF_NOCLIENT, or empty model/sound/effects/parts */
	byte		is_player;		/* 1 if player slot [1..maxclients] with valid gclient */
	byte		alive_player;	/* 1 if is_player && STAT_HEALTH > 0 */
	byte		team;			/* resolved team 0/1/2 (from RF2, GMF_CLIENTTEAM, or skin fallback) */
	uint32		rf2_fallback;	/* precomputed RF2_TEAM* | RF2_ARMOR_* fallback bits for KPX clients */
	uint32		team_bit;		/* RF2_TEAM1 or RF2_TEAM2 (from ent->s.renderfx2 or resolved team) */
	vec3_t		absmin;
	vec3_t		absmax;
} sv_tick_ent_t;

typedef struct sv_codec_s
{
	sv_codec_id_t	id;
	const char		*name;
	int				wire_protocol;			/* PROTOCOL_ORIGINAL (32) or PROTOCOL_KPX (33) */
	int				max_visible_entities;	/* 128 legacy, 192 KPX P32, 512 KPX P33 */
	int				max_layout_bytes;		/* 1024 legacy, 1350 KPX P32, KPX_MAX_LAYOUT P33 */
	qboolean		accepts_kpx_patch;		/* true if client parses "\x7Fp ..." stufftext sideband */
	qboolean		allow_team_outline_pvs;	/* true if client renders RF2_TEAM* through walls */
	qboolean		keep_rf2_high_bits;		/* false strips renderfx2 bits 16..31 for vanilla/MH */
	qboolean		allow_modern_audio_dl;	/* false hides .ogg/.mp3 from dlconfigstrings */
	qboolean		allow_modstack_dl;		/* true if client supports @moddir/ downloads */

	qboolean		(*check_map_compat)(const struct client_s *cl,
										qboolean kpx_active,
										const char *kpx_reason,
										const char *mapname,
										int lightmap_bytes,
										int num_faces,
										int num_verts,
										char *reject_msg,
										size_t reject_size);

	void			(*sanitize_entity_state)(const struct client_s *cl, entity_state_t *state);

	qboolean		(*format_killer_stats)(const struct client_s *cl,
										   int print_level,
										   const char *in_msg,
										   int armor_head_raw,
										   int armor_body_raw,
										   int armor_legs_raw,
										   qboolean has_killer_armor_stats,
										   qboolean sv_killer_armor_on,
										   char *out_msg,
										   size_t out_size);

	void			(*translate_temp_entity)(const struct client_s *cl, byte *data, int len);

	qboolean		(*handle_filtered_kpx_patch)(struct client_s *cl, const char *patch_str);

	qboolean		(*filter_dl_configstring)(const struct client_s *cl, const char *dl_path);

	qboolean		(*translate_playerskin)(const struct client_s *cl,
											qboolean is_crash_game,
											const char *in_skin,
											char *out_skin,
											size_t out_size);

	int				(*clamp_layout)(const struct client_s *cl, int netchan_buffsize);
} sv_codec_t;

const sv_codec_t	*SV_Codec_Get (sv_codec_id_t id);
const sv_codec_t	*SV_Codec_SelectForClient (const struct client_s *cl);
const sv_codec_t	*SV_Codec_ForClient (const struct client_s *cl);

/* Per-map connected-client protocol/codec/buffer transition helpers (implemented in sv_codec_kpx1.c) */
qboolean	SV_TransitionClientProtocol (struct client_s *cl,
										 qboolean kpx_active,
										 const char *kpx_reason,
										 const char *mapname,
										 int lightmap_bytes,
										 int num_faces,
										 int num_verts,
										 char *reject_msg,
										 size_t reject_size);
void		SV_RebindClientEdicts (void);

/* Shared helpers exposed for codec implementations and contract tests */
void		SV_Codec_DecodeArmorStat (int raw, const char *light_tag, const char *heavy_tag, const char **out_tag, int *out_val);
qboolean	SV_Codec_ParseKillerPlainMsg (const char *msg, char *killer_out, size_t killer_size, int *hp_out, qboolean *had_nl_out);
qboolean	SV_Codec_TranslateKPXKillerToPlain (const char *msg, char *out, size_t out_size);
qboolean	SV_Legacy_ParseStealthDoorPatch (const char *patch_str, int *entnum, int *channel, int *sound_idx, float *volume, float *attenuation, int *offset_ms);
qboolean	SV_Legacy_ParseAutoBalPatch (const char *patch_str, int *team_num, char *team_name, size_t team_name_size);
qboolean	SV_Legacy_TranslateCrashPlayerSkin (const char *in_skin, char *out_skin, size_t out_size);
qboolean	SV_Legacy_IsCrashUniqueSkinDlPath (const char *dl_path);

/* KPX v1 synced server-option registry (owned by sv_codec_kpx1.c) */
#define KPX_SYNC_OPT_MAX			128
int			SV_KPXSyncOptCount (void);
const char	*SV_KPXSyncOptName (int index);
const char	*SV_KPXSyncOptDefault (int index);

/* Per-tick canonical entity prep cache (implemented in sv_ents.c) */
void		SV_PrepareTickEntities (void);
void		SV_PurgeTickEntities (void);
const sv_tick_ent_t *SV_GetTickEntities (int *out_count);
const byte	*SV_ComputeFatPVS (vec3_t org);

#endif /* SV_CODEC_H */
