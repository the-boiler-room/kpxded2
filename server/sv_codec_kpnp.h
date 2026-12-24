/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_codec_kpnp.h -- Phase D libkpnp (KPNP v1) server-side protocol adapter
 * for kpxded2.
 *
 * Design guarantees:
 *   1. Zero-cost fast-path bypass when active_kpnp_clients == 0 (never calls
 *      kpnp_server_tick() or kpnp_server_datagram() when no KPNP clients exist).
 *   2. SV_CodecKPNP_OnIdle() tears down the kpnp_server instance cleanly on
 *      g_idle 1 (live_bytes == 0 across idle VPS fleet) and lazily re-creates
 *      and replays level declarations on the first incoming kpnp=1 connect.
 *   3. Same-UDP-port coexistence demux:
 *        - 0xFFFFFFFF OOB -> SV_KPNP_DEMUX_OOB (unified rate-limit/challenge/RCON)
 *        - Active/pending KPNP addr/CID -> SV_KPNP_DEMUX_CONSUMED / DISCARDED
 *        - Anything else -> SV_KPNP_DEMUX_LEGACY (Vanilla P32 / KPX P33)
 *      NOTE: SV_CodecKPNP_HandleConnect MUST run inside SVC_DirectConnect AFTER
 *      SV_Sec_VerifyChallenge, IP ban/GeoIP, and sv_iplimit checks so unverified
 *      spoofed packets can never trigger lazy arena allocation or slot churn.
 *   4. 100% stock kp-community/Kingpin KPNP v1 interoperability (RFC Sec 16
 *      classes & tables) + optional KPX named extensions (KPX_PRED_V1,
 *      KPX_SUBTICK_V1, KPX_SIDEBAND_V1) negotiated cleanly per-client.
 *   5. Translates real kpxded2 "\x7Fp ..." sideband directives (opts/optsend,
 *      itm/itmc, rgt, sndofs, autobal, vcfg/vbots/vst) into native KPNP
 *      TABLEDEF/EVENT/CEVENT messages while strictly honoring RFC 0003 Sec 9.4
 *      (zero "\x7Fp" stuffed text).
 */

#ifndef SV_CODEC_KPNP_H
#define SV_CODEC_KPNP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kpnp/kpnp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Protocol & extension identifiers (RFC 0003 Sec 4.7 final-name grammar) */
#define PROTOCOL_KPNP                34
#define SV_KPNP_EXT_PRED             "KPX_PRED_V1"
#define SV_KPNP_EXT_SUBTICK          "KPX_SUBTICK_V1"
#define SV_KPNP_EXT_SIDEBAND         "KPX_SIDEBAND_V1"

/* Class IDs declared per level */
enum {
	SV_KPNP_CLS_ENTITY       = 1u,  /* RFC Sec 16: kp.entity (KPNP_KIND_ENTITY) */
	SV_KPNP_CLS_PLAYER       = 2u,  /* RFC Sec 16: kp.player (KPNP_KIND_PLAYER, stock KPNP clients) */
	SV_KPNP_CLS_SOUND        = 3u,  /* RFC Sec 16: kp.sound  (KPNP_KIND_EVENT, includes native offset) */
	SV_KPNP_CLS_USERCMD      = 4u,  /* RFC Sec 16: kp.usercmd (KPNP_KIND_INPUT, shared stock + KPX) */
	SV_KPNP_CLS_KPX_PLAYER   = 5u,  /* KPX_PRED_V1: KPX_player (KPNP_KIND_PLAYER, exact binary32 pmove) */
	SV_KPNP_CLS_SUBTICK_FIRE = 10u, /* KPX_SUBTICK_V1: KPX_subtick_fire (KPNP_KIND_CLIENT_EVENT) */
	SV_KPNP_CLS_RAGDOLL      = 11u, /* KPX_SIDEBAND_V1: KPX_ragdoll (KPNP_KIND_EVENT, numeric rgt impulse) */
	SV_KPNP_CLS_VOTE_STATE   = 12u, /* KPX_SIDEBAND_V1: KPX_vote_state (KPNP_KIND_EVENT, vcfg/vst/vbots) */
	SV_KPNP_CLS_VOTE_CMD     = 13u, /* KPX_SIDEBAND_V1: KPX_vote_cmd (KPNP_KIND_CLIENT_EVENT, vmaps/vcall/vcast) */
	SV_KPNP_CLS_AUTOBAL      = 14u, /* KPX_SIDEBAND_V1: KPX_autobal (KPNP_KIND_EVENT, replaces \x7Fp autobal) */
	SV_KPNP_CLS_HUD_ITEM     = 15u  /* KPX_SIDEBAND_V1: KPX_hud_item (KPNP_KIND_EVENT, replaces \x7Fp itm/itmc) */
};

/* Configuration Table IDs (RFC Sec 16 core 1..11 + KPX extension tables 12..14) */
enum {
	SV_KPNP_TBL_MODELS       = 1u,
	SV_KPNP_TBL_SOUNDS       = 2u,
	SV_KPNP_TBL_LEVEL        = 3u,  /* length = 1024 (status bar / HUD layouts) */
	SV_KPNP_TBL_IMAGES       = 4u,
	SV_KPNP_TBL_MODELSKINS   = 5u,
	SV_KPNP_TBL_LIGHTSTYLES  = 6u,
	SV_KPNP_TBL_ITEMS        = 7u,
	SV_KPNP_TBL_PLAYERSKINS  = 8u,
	SV_KPNP_TBL_LIGHTFLARES  = 9u,
	SV_KPNP_TBL_JUNIORS      = 10u,
	SV_KPNP_TBL_GENERAL      = 11u,
	SV_KPNP_TBL_KPX_OPTS     = 12u, /* KPX_opts: replaces \x7Fp opts & \x7Fp rgt <preset.rgt> */
	SV_KPNP_TBL_KPX_ITEMS    = 13u, /* KPX_items_ext: static item metadata */
	SV_KPNP_TBL_KPX_VMAPS    = 14u  /* KPX_vmaps: replaces \x7Fp vml0/vmlb/vmp/vml1 */
};

/* Vote state message kinds (KPX_vote_state.kind) */
enum {
	SV_KPNP_VOTE_KIND_VCFG  = 1u,
	SV_KPNP_VOTE_KIND_VST   = 2u,
	SV_KPNP_VOTE_KIND_VBOTS = 3u
};

/* HUD item timer opcodes (KPX_hud_item.op) */
enum {
	SV_KPNP_ITM_SET       = 1u, /* \x7Fp itm <edict> <x> <y> <z> <rem_ms> <cat> [icon] */
	SV_KPNP_ITM_CLEAR_ONE = 2u, /* \x7Fp itmc <edict> */
	SV_KPNP_ITM_CLEAR_ALL = 3u  /* \x7Fp itmc */
};

#define SV_KPNP_BYTES_CAP            64u
#define SV_KPNP_TEXT_CAP             128u
#define SV_KPNP_MAX_CLIENTS          64u
#define SV_KPNP_MAX_CACHED_OPTS      64u
#define SV_KPNP_MAX_CACHED_BASELINES 16384u

/* ---- Row Structs Bound Directly by libkpnp ---- */

typedef struct sv_kpnp_bytes_s {
	uint32_t len;
	uint8_t  data[SV_KPNP_BYTES_CAP];
} sv_kpnp_bytes_t;

typedef struct sv_kpnp_text_s {
	uint32_t len;
	uint8_t  data[SV_KPNP_TEXT_CAP];
} sv_kpnp_text_t;

/* Class 1: kp.entity (RFC Sec 16) */
typedef struct sv_kpnp_entity_s {
	float           origin[3];
	float           old_origin[3];
	float           angles[3];
	float           scale;
	int32_t         modelindex;
	int32_t         frame;
	int32_t         skinnum;
	uint32_t        effects;
	uint32_t        renderfx;
	uint32_t        renderfx2;
	int32_t         solid;
	int32_t         sound;
	int32_t         event;
	sv_kpnp_bytes_t parts;
	sv_kpnp_bytes_t lighting;
} sv_kpnp_entity_t;

/* Class 2: kp.player (RFC Sec 16 stock KPNP) */
typedef struct sv_kpnp_player_s {
	int16_t         pm_origin[3];
	int16_t         pm_velocity[3];
	uint8_t         pm_type;
	uint8_t         pm_flags;
	uint8_t         pm_time;
	int16_t         pm_gravity;
	int16_t         pm_delta_angles[3];
	float           viewangles[3];
	float           viewoffset[3];
	float           kick_angles[3];
	float           gunangles[3];
	float           gunoffset[3];
	float           blend[4];
	float           fov;
	int32_t         gunindex;
	int32_t         gunframe;
	uint32_t        rdflags;
	int16_t         stats[32];
	sv_kpnp_bytes_t parts;
} sv_kpnp_player_t;

/* Class 5: KPX_player (RFC Sec 16 base + KPX_PRED_V1 exact binary32 pmove) */
typedef struct sv_kpnp_kpx_player_s {
	sv_kpnp_player_t base;
	float            kpx_pm_origin[3];   /* form=1 binary32, KPNP_FIELD_EXACT */
	float            kpx_pm_velocity[3]; /* form=1 binary32, KPNP_FIELD_EXACT */
	uint32_t         kpx_pm_rules;       /* pm_rules_mask (0x00..0x1F) */
	uint32_t         kpx_ground_ent;     /* E_ENTITY for moving-bmodel standing */
	float            kpx_base_vel[3];    /* form=1 binary32 conveyor/plat velocity */
} sv_kpnp_kpx_player_t;

/* Class 3: kp.sound (RFC Sec 16, includes native offset for stealth doors!) */
typedef struct sv_kpnp_sound_s {
	uint32_t index;
	uint32_t entity;
	uint8_t  channel;
	uint8_t  flags;
	float    origin[3];
	float    volume;
	float    attenuation;
	float    offset;
} sv_kpnp_sound_t;

/* Class 4: kp.usercmd (RFC Sec 16) */
typedef struct sv_kpnp_usercmd_s {
	uint8_t msec;
	uint8_t buttons;
	uint8_t impulse;
	uint8_t lightlevel;
	int16_t angles[3];
	int16_t forwardmove;
	int16_t sidemove;
	int16_t upmove;
} sv_kpnp_usercmd_t;

/* Class 10: KPX_subtick_fire (CEVENT, KPX_SUBTICK_V1) */
typedef struct sv_kpnp_subtick_fire_s {
	uint32_t render_frame;
	uint16_t render_lerp;  /* q12 [0..4095] */
	uint16_t subtick_frac; /* u16 [0..65535] */
	float    fire_pitch;   /* form=1 binary32, validated finite */
	float    fire_yaw;     /* form=1 binary32, validated finite */
} sv_kpnp_subtick_fire_t;

/* Class 11: KPX_ragdoll (EVENT, numeric ragdoll impulse) */
typedef struct sv_kpnp_ragdoll_s {
	uint32_t entity;
	float    dir[3];
	uint32_t force;
	uint32_t hitloc;
	uint32_t weapon;
} sv_kpnp_ragdoll_t;

/* Class 12: KPX_vote_state (EVENT, matches kpxded2 vcfg / 10-int vst / vbots) */
typedef struct sv_kpnp_vote_state_s {
	uint8_t        kind;           /* SV_KPNP_VOTE_KIND_{VCFG,VST,VBOTS} */
	int32_t        status;         /* vst[0]: vote status */
	uint32_t       allow_mask;     /* vcfg[0] */
	uint32_t       allow_srv_mask; /* vcfg[1] */
	uint32_t       map_hash;       /* vcfg[2] */
	int32_t        yes_count;      /* vst[1] */
	int32_t        no_count;       /* vst[2] */
	int32_t        abstain_count;  /* vst[3] */
	int32_t        needed_count;   /* vst[4] */
	int32_t        score;          /* vst[5] */
	int32_t        unvoted_count;  /* vst[6] */
	int32_t        msec_left;      /* vst[7] */
	int32_t        total_ms;       /* vst[8] */
	int32_t        my_choice;      /* vst[9] */
	int32_t        bot_mode;       /* vbots[0] */
	float          bot_skill;      /* vbots[1] */
	uint8_t        bot_chat;       /* vbots[2] */
	sv_kpnp_text_t desc;           /* vst trailing desc */
} sv_kpnp_vote_state_t;

/* Class 13: KPX_vote_cmd (CEVENT, replaces \x7Fp vmaps/vcall/vcast) */
typedef struct sv_kpnp_vote_cmd_s {
	uint8_t        op;   /* 1=vmaps, 2=vcall, 3=vcast */
	uint8_t        kind; /* 0=none, 1=map, 2=server, 3=kick, 4=restart, 5=cvar */
	sv_kpnp_text_t arg;  /* validated safe ASCII, NUL-terminated before callback */
} sv_kpnp_vote_cmd_t;

/* Class 14: KPX_autobal (EVENT, replaces \x7Fp autobal) */
typedef struct sv_kpnp_autobal_s {
	uint8_t         team;
	sv_kpnp_bytes_t team_name;
} sv_kpnp_autobal_t;

/* Class 15: KPX_hud_item (EVENT, matches kpxded2 \x7Fp itm / itmc wire format) */
typedef struct sv_kpnp_hud_item_s {
	uint8_t         op;        /* SV_KPNP_ITM_{SET,CLEAR_ONE,CLEAR_ALL} */
	uint32_t        entity;    /* edict number (0 for CLEAR_ALL) */
	float           origin[3]; /* world origin (div 8) */
	int32_t         rem_ms;    /* remaining respawn ms */
	uint32_t        category;  /* item category */
	sv_kpnp_bytes_t icon;      /* optional icon path/name */
} sv_kpnp_hud_item_t;

/* ---- Demux, Connect & Allocator Telemetry Types ---- */

typedef enum {
	SV_KPNP_DEMUX_OOB = 0,       /* 0xFFFFFFFF connectionless packet -> SV_ConnectionlessPacket */
	SV_KPNP_DEMUX_LEGACY,        /* Not a KPNP peer -> pass to P32 / KPX P33 Netchan_Process */
	SV_KPNP_DEMUX_CONSUMED,      /* Valid KPNP datagram processed by libkpnp */
	SV_KPNP_DEMUX_DISCARDED      /* Quarantined / malformed KPNP datagram dropped */
} sv_kpnp_demux_t;

typedef struct sv_kpnp_alloc_stats_s {
	size_t live_bytes;
	size_t peak_bytes;
	size_t live_blocks;
	size_t alloc_calls;
	size_t free_calls;
} sv_kpnp_alloc_stats_t;

typedef struct sv_kpnp_client_info_s {
	bool         inuse;
	bool         connected;
	bool         entered;
	kpnp_conn_id conn;
	uint32_t     player_ent;
	bool         has_kpx_pred;
	bool         has_kpx_subtick;
	bool         has_kpx_sideband;
	kpnp_cmd_num last_cmd_num;
	uint32_t     max_entities;
} sv_kpnp_client_info_t;

typedef struct sv_kpnp_callbacks_s {
	void *user;
	void (*on_connected)(void *user, int slot, const sv_kpnp_client_info_t *info);
	void (*on_entered)(void *user, int slot, kpnp_level_serial serial);
	void (*on_closed)(void *user, int slot, uint32_t cause, kpnp_close_reason reason);
	void (*on_input)(void *user, int slot, kpnp_cmd_num cmd_num, const sv_kpnp_usercmd_t *cmd);
	void (*on_subtick_fire)(void *user, int slot, kpnp_cmd_num after_cmd, const sv_kpnp_subtick_fire_t *fire);
	void (*on_vote_cmd)(void *user, int slot, const sv_kpnp_vote_cmd_t *vcmd);
	void (*on_command)(void *user, int slot, const char *text, size_t len);
	void (*on_userinfo)(void *user, int slot, const char *text, size_t len);
} sv_kpnp_callbacks_t;

typedef struct sv_kpnp_level_cfg_s {
	uint64_t tick_len_us; /* e.g. 25000 for 40 Hz */
	bool     open_level;
	bool     kpx_extended; /* true on extended P33 maps (4096 models/sounds/images/modelskins/lightflares, 16384 juniors) */
	char     game[64];
	char     map[64];
	char     title[128];
	char     movement[64];
} sv_kpnp_level_cfg_t;

typedef struct sv_kpnp_config_s {
	uint32_t max_connections;
	uint32_t mtu;
	uint64_t server_rate_cap;
	const char *software;
	/* Optional RNG port; if NULL, uses OS CSPRNG (BCryptGenRandom/RtlGenRandom on Win32,
	 * /dev/urandom on POSIX). Pass an explicit kpnp_random only for deterministic tests. */
	const kpnp_random *random;
	sv_kpnp_callbacks_t cb;
} sv_kpnp_config_t;

typedef struct sv_kpnp_ctx_s sv_kpnp_ctx_t;

/* ---- Public Lifecycle & Coexistence API ---- */

/* Allocates adapter state (does NOT allocate kpnp_server until first valid kpnp= connect). */
sv_kpnp_ctx_t *SV_CodecKPNP_Create (const sv_kpnp_config_t *cfg);
void           SV_CodecKPNP_Destroy (sv_kpnp_ctx_t *ctx);

/* Level lifecycle (caches level metadata, tables up to declared length, and static baselines
 * up to SV_KPNP_MAX_CACHED_BASELINES for transparent idle teardown/re-init replay).
 * Call SV_CodecKPNP_BeginLevel, populate tables/baselines, then call SV_CodecKPNP_CommitLevel
 * so already-connected KPNP clients receive all tables & baselines BEFORE READY! */
bool SV_CodecKPNP_BeginLevel (sv_kpnp_ctx_t *ctx, const sv_kpnp_level_cfg_t *lvl);
bool SV_CodecKPNP_CommitLevel (sv_kpnp_ctx_t *ctx);
bool SV_CodecKPNP_SetTableEntry (sv_kpnp_ctx_t *ctx, uint32_t table_id, uint32_t index, const char *value);
bool SV_CodecKPNP_SetStaticBaseline (sv_kpnp_ctx_t *ctx, uint32_t entnum, const sv_kpnp_entity_t *ent);

/* Zero-cost fast-path counters & idle memory release. */
uint32_t SV_CodecKPNP_ActiveClients (const sv_kpnp_ctx_t *ctx);
uint32_t SV_CodecKPNP_PendingClients (const sv_kpnp_ctx_t *ctx);
bool     SV_CodecKPNP_IsAllocated (const sv_kpnp_ctx_t *ctx);

/* Tears down kpnp_server cleanly on g_idle 1 when active+pending == 0 (live_bytes -> 0). */
bool SV_CodecKPNP_OnIdle (sv_kpnp_ctx_t *ctx);

/* Same-UDP-port coexistence handshake & packet demux.
 * MUST be called in SVC_DirectConnect AFTER SV_Sec_VerifyChallenge.
 * player_ent is the engine edict index assigned to this client (e.g. (cl - svs.clients) + 1);
 * pass 0 to default to slot + 1. */
kpnp_result     SV_CodecKPNP_HandleConnect (sv_kpnp_ctx_t *ctx, const kpnp_addr *from,
                                            const uint8_t *req_bytes, size_t req_len,
                                            uint32_t player_ent, uint64_t now_us,
                                            kpnp_connect_ans *out_ans, int *out_slot);
bool            SV_CodecKPNP_SetPlayerEntity (sv_kpnp_ctx_t *ctx, int slot, uint32_t player_ent);
sv_kpnp_demux_t SV_CodecKPNP_RouteDatagram (sv_kpnp_ctx_t *ctx, const kpnp_addr *from,
                                            const uint8_t *data, size_t len, uint64_t now_us);

/* Per-tick state push & snapshot transmission.
 * PushTick is a strict O(1) no-op (never calls kpnp_server_tick) when active_clients == 0! */
bool SV_CodecKPNP_PushTick (sv_kpnp_ctx_t *ctx, uint64_t tick_num,
                            const sv_kpnp_entity_t *ents, const kpnp_class_id *class_of,
                            size_t ent_count);
bool SV_CodecKPNP_SendSnapshot (sv_kpnp_ctx_t *ctx, int slot, uint64_t now_us,
                                const sv_kpnp_kpx_player_t *kpx_player,
                                const uint8_t *vis_bytes, size_t vis_len,
                                const kpnp_entity *visible, size_t visible_count);

/* Native KPX sideband translator: parses real kpxded2 "\x7Fp ..." patch strings
 * (opts/optsend, itm/itmc, rgt preset & impulse, sndofs, autobal, vcfg/vst/vbots)
 * into native KPNP TABLESET / EVENT frames (NEVER emits stuffed "\x7Fp" text!). */
bool SV_CodecKPNP_TranslatePatch (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                                  const char *patch_str);

/* Explicit typed event & RFC Sec 9.2 legacy game-bytes senders. */
bool SV_CodecKPNP_SendSound (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                             const sv_kpnp_sound_t *snd, bool reliable);
bool SV_CodecKPNP_SendRagdoll (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                               const sv_kpnp_ragdoll_t *rgt);
bool SV_CodecKPNP_SendVoteState (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                                 const sv_kpnp_vote_state_t *vst);
bool SV_CodecKPNP_SendLegacyBytes (sv_kpnp_ctx_t *ctx, int slot,
                                   const uint8_t *data, size_t len, bool reliable);

/* RFC Sec 9.4 stufftext filter (suppresses P32 sign-on/level-change/patch stufftext). */
bool SV_CodecKPNP_ShouldSuppressStufftext (const char *text);

/* Formats a validated KPX_vote_cmd into kpxded2's "\x7fp vmaps|vcall <kind>|vcast" syntax. */
bool SV_CodecKPNP_FormatVoteCmd (const sv_kpnp_vote_cmd_t *vcmd, char *out, size_t out_size);

/* Polling, event draining, closing & telemetry. */
void        SV_CodecKPNP_DrainEvents (sv_kpnp_ctx_t *ctx);
kpnp_result SV_CodecKPNP_Poll (sv_kpnp_ctx_t *ctx, int slot, uint64_t now_us,
                               uint8_t *out_buf, size_t out_cap, size_t *out_len, kpnp_addr *out_to);
uint64_t    SV_CodecKPNP_NextWakeUs (const sv_kpnp_ctx_t *ctx);
bool        SV_CodecKPNP_CloseClient (sv_kpnp_ctx_t *ctx, int slot, kpnp_close_reason reason, const char *text);

const sv_kpnp_client_info_t *SV_CodecKPNP_GetClient (const sv_kpnp_ctx_t *ctx, int slot);
bool     SV_CodecKPNP_GetConnStats (const sv_kpnp_ctx_t *ctx, int slot, kpnp_conn_stats *out);
void     SV_CodecKPNP_GetAllocStats (const sv_kpnp_ctx_t *ctx, sv_kpnp_alloc_stats_t *out);
uint64_t SV_CodecKPNP_TicksPushedCount (const sv_kpnp_ctx_t *ctx);

/* Shared schema helper so KPX clients and tests bind identical class layouts. */
void SV_CodecKPNP_FillClientBindings (bool include_kpx_extensions,
                                      kpnp_class_bind *out_binds, size_t *out_count,
                                      kpnp_field_bind *field_pool, size_t pool_cap);

#ifdef __cplusplus
}
#endif

#endif /* SV_CODEC_KPNP_H */
