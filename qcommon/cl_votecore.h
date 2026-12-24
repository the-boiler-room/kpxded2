/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_votecore.h: Pure, engine-independent core logic for on-demand voting:
 *   - Net-score majority tallying (+1 Yes, -1 No, 0 Abstain, spec exclusion from threshold,
 *     immediate pass and mathematical-impossibility termination)
 *   - Map list filtering by BSP name or map title (case-insensitive substring)
 *   - BSP entity lump worldspawn "message" & gamemode flag parsing
 *   - Legacy MonkeyMod vote message parsing
 */
#ifndef CL_VOTECORE_H
#define CL_VOTECORE_H

#ifdef __cplusplus
extern "C" {
#endif

#define KP_VOTE_MAX_VOTERS		256
#define KP_VOTE_MAX_MAPS		4096
#define KP_VOTE_MAX_SERVERS		256
#define KP_VOTE_MAX_BOTS		128
#define KP_VOTE_BSP_LEN			64
#define KP_VOTE_TITLE_LEN		96
#define KP_VOTE_ADDR_LEN		64
#define KP_VOTE_SERVER_NAME_LEN	64
#define KP_VOTE_BOT_NAME_LEN	32
#define KP_VOTE_BOT_INFO_LEN	48
#define KP_VOTE_DESC_LEN		160
#define KP_VOTE_MOVE_DELAY_MS	3000
#define KP_VOTE_CLICK_DEBOUNCE_MS	250

/* Per-voter choice */
#define KP_VOTE_NONE			0
#define KP_VOTE_YES				1
#define KP_VOTE_NO				2
#define KP_VOTE_ABSTAIN			3

/* Vote lifecycle status */
#define KP_VSTAT_IDLE			0
#define KP_VSTAT_ACTIVE			1
#define KP_VSTAT_PASSED			2
#define KP_VSTAT_FAILED			3
#define KP_VSTAT_TIMEOUT		4

/* Vote action kinds */
#define KP_VKIND_NONE			0
#define KP_VKIND_MAP			1
#define KP_VKIND_KICK			2
#define KP_VKIND_RESTART		3
#define KP_VKIND_SERVER			4
#define KP_VKIND_CVAR			5

/* BSP gamemode hint flags */
#define KP_MAPFLAG_SP			1
#define KP_MAPFLAG_DM			2
#define KP_MAPFLAG_BAGMAN		4
#define KP_MAPFLAG_CRASH		8

typedef struct
{
	int		connected;		/* non-zero if player slot is an eligible voter */
	int		is_spec;		/* non-zero if spectator (can vote, excluded from majority threshold) */
	int		choice;			/* KP_VOTE_NONE / YES / NO / ABSTAIN */
} kp_vote_voter_t;

typedef struct
{
	int		active_players;		/* connected non-spectator players */
	int		spec_players;		/* connected spectators */
	int		yes_count;			/* +1 each */
	int		no_count;			/* -1 each */
	int		abstain_count;		/*  0 each */
	int		unvoted_count;		/* connected voters (active + spec) with KP_VOTE_NONE */
	int		needed;				/* majority of active_players: (active_players / 2) + 1 (min 1) */
	int		score;				/* yes_count - no_count */
	int		yes_more_needed;	/* max(0, needed - score) */
	int		yes_total_needed;	/* needed + no_count */
	int		status;				/* KP_VSTAT_ACTIVE, KP_VSTAT_PASSED, or KP_VSTAT_FAILED */
} kp_vote_tally_t;

/* Evaluates current voter states under exact KPX net-score voting rules. */
void KP_Vote_ComputeTally (const kp_vote_voter_t *voters, int max_voters, kp_vote_tally_t *out);

/* Map voting list sort modes (cycles A - Z -> Popular -> Date -> A - Z) */
#define KP_MAPSORT_ALPHA		0
#define KP_MAPSORT_POPULAR		1
#define KP_MAPSORT_DATE			2
#define KP_MAPSORT_COUNT		3

typedef struct
{
	char			bsp[KP_VOTE_BSP_LEN];
	char			title[KP_VOTE_TITLE_LEN];
	int				flags;			/* KP_MAPFLAG_* */
	int				plays;			/* recorded play count (server-authoritative when available, else baseline + local) */
	unsigned int	mtime;			/* map release/file timestamp (Unix epoch seconds, 0 = unknown) */
} kp_vote_map_t;

/* Sorts maps in-place: KP_MAPSORT_ALPHA (0) A-Z by bsp; KP_MAPSORT_POPULAR (1) plays desc, ties A-Z;
   KP_MAPSORT_DATE (2) mtime desc (unknown last), ties A-Z. */
void KP_Vote_SortMaps (kp_vote_map_t *maps, int count, int sort_mode);

/* Display label ("A - Z", "Popular", "Date") and next-mode cycler for the map sort button. */
const char *KP_Vote_MapSortLabel (int sort_mode);
int KP_Vote_NextMapSortMode (int sort_mode);

/* Read-only map metadata catalog entry (baked from tools/data/kpx_map_catalog.csv). */
typedef struct
{
	const char		*bsp;
	const char		*title;
	int				flags;			/* KP_MAPFLAG_* */
	int				base_plays;		/* demo-derived baseline play count */
	unsigned int	base_mtime;		/* canonical earliest BSP timestamp (Unix epoch seconds, 0 = unknown) */
} kp_vote_catalog_info_t;

/* Looks up bsp in the strictly read-only baked map catalog (O(log N) binary search).
   Returns 1 and fills *out if found, 0 otherwise. */
int KP_Vote_LookupCatalog (const char *bsp, kp_vote_catalog_info_t *out);

/* Total number of maps baked into the read-only catalog. */
int KP_Vote_CatalogCount (void);

/* Demo-derived baseline play count for bsp (case-insensitive binary search; 0 if unknown). */
int KP_Vote_BaselineMapPlays (const char *bsp);

/* Computes deterministic non-zero IEEE CRC32 over sorted map names, titles, play totals, and mtimes.
   Returns 0 only when maps is NULL or count <= 0. */
unsigned int KP_Vote_HashMapList (const kp_vote_map_t *maps, int count);

/* Server-side disk scan cache CSV helpers (<gamedir>/kpx_mapcache.csv: bsp,filesize,mtime,flags,title). */
int KP_Vote_ParseMapCacheLine (const char *line, char *out_bsp, int bsp_size,
	unsigned int *out_filesize, unsigned int *out_mtime, int *out_flags,
	char *out_title, int title_size);
int KP_Vote_FormatMapCacheLine (const char *bsp, unsigned int filesize, unsigned int mtime,
	int flags, const char *title, char *out_line, int out_size);

/* Rejects bogus timestamps (< 1997-01-01 or > now + 24h) as 0 (unknown date). */
unsigned int KP_Vote_SanitizeMtime (unsigned int mtime);

/* Formats a Unix epoch timestamp into UTC "YYYY-MM-DD" (writes "" when mtime == 0 or invalid). */
void KP_Vote_FormatMapDate (unsigned int mtime, char *out, int out_size);

/* Applies a "\x7fp vmp bsp=plays[,mtime]|..." payload to matching maps[]. Returns number of maps updated. */
int KP_Vote_ApplyMapPlaysBatch (kp_vote_map_t *maps, int count, const char *payload);

/* Returns 1 if filter is empty or matches substring of m->bsp or m->title (case-insensitive). */
int KP_Vote_MapMatchesFilter (const kp_vote_map_t *m, const char *filter);

/* Populates out_indices with indices into maps[] matching filter. Returns count written. */
int KP_Vote_FilterMaps (const kp_vote_map_t *maps, int count, const char *filter, int *out_indices, int max_out);

typedef struct
{
	char	addr[KP_VOTE_ADDR_LEN];			/* "host:port" or "ip:port" */
	char	name[KP_VOTE_SERVER_NAME_LEN];	/* display hostname */
	char	map[32];						/* current map */
	char	gametype[32];					/* gametype label if reported */
	int		players;						/* current players (-1 if unknown) */
	int		maxplayers;						/* max players (-1 if unknown) */
	int		ping;							/* round-trip ms (-1 if unknown) */
} kp_vote_server_t;

/* Strict validator for vote-to-move server addresses (host[:port] or IPv4[:port], max 60 chars, zero stufftext injection). */
int KP_Vote_ServerAddrSafe (const char *addr);

/* Strict security validator for server-setting voting ("vote set <cvar> <value>"):
   blocks sensitive/admin/path/network/engine cvars and rejects command-injection characters. */
int KP_Vote_IsSafeServerCvar (const char *name, const char *value);

/* Parses "\x7fp vbotdbg <allowed> <mask_hex> <hud_on>" sideband state message.
   Returns 1 on valid vbotdbg command, 0 otherwise. */
int KP_Vote_ParseBotDbgCmd (const char *s, int *out_allowed, unsigned int *out_mask, int *out_hud);

/* Copies src into dst stripping control chars, quotes, semicolons, and collapsing whitespace. */
void KP_Vote_SanitizeText (const char *src, char *dst, int dst_size);

/* Returns 1 if filter is empty or matches substring of server name, addr, map, or gametype (case-insensitive). */
int KP_Vote_ServerMatchesFilter (const kp_vote_server_t *s, const char *filter);

/* Populates out_indices with indices into servers[] matching filter. Returns count written. */
int KP_Vote_FilterServers (const kp_vote_server_t *servers, int count, const char *filter, int *out_indices, int max_out);

typedef struct
{
	char	slug[KP_VOTE_BOT_NAME_LEN];		/* canonical persona slug passed to "vote addbot <slug>" */
	char	name[KP_VOTE_BOT_NAME_LEN];		/* display name */
	char	info[KP_VOTE_BOT_INFO_LEN];		/* optional server metadata (e.g. "Skill 1.43 (Manual)") */
} kp_vote_bot_t;

/* Returns 1 if filter is empty or matches substring of bot slug, name, or info (case-insensitive). */
int KP_Vote_BotMatchesFilter (const kp_vote_bot_t *b, const char *filter);

/* Populates out_indices with indices into bots[] matching filter. Returns count written. */
int KP_Vote_FilterBots (const kp_vote_bot_t *bots, int count, const char *filter, int *out_indices, int max_out);

/* Returns 1 if a mouse click at now_ms should be ignored because it arrived within debounce_ms of last_click_ms. */
int KP_Vote_ShouldIgnoreClick (int now_ms, int last_click_ms, int debounce_ms);

/* Parses a BSP entity lump string to extract worldspawn's "message" and gamemode spawn flags. */
void KP_Vote_ParseEntLump (const char *ents, int len, char *out_title, int title_size, int *out_flags);

/* Returns 1 if gdir refers to a Crash mod gamedir (last path segment is "crash", "crash_*", or "*_crash"). */
int KP_Vote_IsCrashGamedir (const char *gdir);

/* Returns 1 if gdir refers to a KPQ2 mod gamedir (last path segment contains "kpq2", case-insensitive). */
int KP_Vote_IsKpq2Gamedir (const char *gdir);

/* Returns 1 if bsp refers to a KPQ2 map (contains "kpq2", case-insensitive). */
int KP_Vote_IsKpq2Map (const char *bsp);

/* Returns 1 if map m is allowed for the server's active gamemode (deathmatch, teamplay, gamedir). */
int KP_Vote_MapMatchesMode (const kp_vote_map_t *m, int dm, int tp, const char *gdir);

/* Legacy MonkeyMod print events for fallback HUD support */
#define KP_VLEG_NONE			0
#define KP_VLEG_START_MAP		1
#define KP_VLEG_START_ADMIN		2
#define KP_VLEG_PROGRESS		3
#define KP_VLEG_PASSED			4
#define KP_VLEG_FAILED			5

int KP_Vote_ParseLegacyPrint (const char *msg, char *out_desc, int desc_size, int *out_yes, int *out_total);

/* Parsed bot-mode / skill / chat / target-count updates from server print broadcasts (supports multi-line coalesced svc_print). */
typedef struct
{
	int		has_mode;
	int		mode;			/* 0=enabled, 1=removed/off, 2=level teams */
	int		has_skill;
	float	skill;
	int		has_chat;
	int		chat;			/* 0=off, 1=on */
	int		has_target;
	int		target_count;	/* 0=auto, >0=target player count */
} kp_vote_bot_print_t;

int KP_Vote_ParseBotPrint (const char *msg, kp_vote_bot_print_t *out);

/* Safety grace period (ms) past 0s left before even an authoritative KPX server vote
   auto-expires locally so a lost final vst packet can never permanently wedge the F4 menu. */
#define KP_VOTE_KPX_EXPIRE_GRACE_MS	5000

/* Returns 1 if an active vote should transition locally to KP_VSTAT_TIMEOUT given remaining ms. */
int KP_Vote_ShouldExpireActive (int status, int rem_ms, int local_sim, int legacy_vote, int server_kpx);

/* Parses an indented MonkeyMod/CompBots "maplist" response line (e.g. "   team_fucked_2018   team_japan")
   into 0..4 map BSP tokens. Returns number of tokens parsed (0 if line is not a maplist entry). */
int KP_Vote_ParseLegacyMapLine (const char *line, char out_maps[4][KP_VOTE_BSP_LEN]);

/* Parses a possibly multi-line MonkeyMod/CompBots "maplist" svc_print chunk while tolerating
   interleaved non-maplist PRINT_HIGH game messages (deposits, steals, joins).
   in_out_state: 1 = waiting for header, 2 = collecting rows.
   Returns number of map tokens appended to out_maps (up to max_out).
   Sets *out_consume = 1 when the chunk belonged to the maplist response (suppress console spam). */
int KP_Vote_ParseLegacyMapChunk (const char *msg, int *in_out_state,
	char (*out_maps)[KP_VOTE_BSP_LEN], int max_out,
	int *out_saw_header, int *out_saw_anymap, int *out_consume);

/* Returns 1 if the local player called the legacy MonkeyMod vote announced by msg. */
int KP_Vote_IsLegacyCaller (const char *msg, const char *local_name);

/* Returns 1 if F1/F2/F3 should be intercepted for quick-voting outside the F4 menu:
   only while a vote is active AND the local player has not voted yet (unlocking F1 scoreboard immediately once voted). */
int KP_Vote_ShouldInterceptVoteKey (int status, int my_vote);

/* Smooth ease-out curve in [0, 1] for lower-left panel slide animation. */
float KP_Vote_SlideEase (float t);

/* Converts raw captured-mouse counts into virtual vote-menu cursor pixels scaled by sensitivity. */
float KP_Vote_MouseSpeedScale (float sensitivity);

/* Whole seconds remaining (ceiling of remaining ms / 1000, clamped >= 0). */
int KP_Vote_RemainingSeconds (int msec_left, int elapsed_ms);

/* Returns 1 if the lower-left vote HUD panel should be slid IN, 0 to slide OUT:
   - Active + unvoted: visible (1)
   - Active + already voted: visible briefly for cast_hold_ms confirmation, then slides out (0)
   - Passed / Failed / Timeout: slides back in for result_hold_ms, then slides out (0) */
int KP_Vote_HudWantVisible (int status, int my_vote, int now_ms, int cast_ms, int cast_hold_ms,
	int end_ms, int result_hold_ms);

/* Toggle vote helper: returns the opposite cvar value ("0" when currently on, "1" when off). */
const char *KP_Vote_ToggleOppositeValue (int cur_on);

/* Validates user-typed integer numeric vote input against [min_v, max_v] (with optional 0 for Unlimited/Auto).
   Returns 1 and writes *out_val when valid, 0 otherwise. */
int KP_Vote_ValidateNumericInput (const char *buf, int min_v, int max_v, int allow_zero, int *out_val);

/* Bot difficulty tiers matching Kingpin (soft=0.65, easy=0.85, medium=1.00, hard=1.25, real=1.50). */
#define KP_VOTE_BOTSKILL_COUNT	5
int KP_Vote_BotSkillTierFromFloat (float skill);
const char *KP_Vote_BotSkillTierLabel (int tier);
const char *KP_Vote_BotSkillTierArg (int tier);

/* Auto-balance modes: 0=Off, 1=Per Map (default), 2=Per Round. */
#define KP_VOTE_AUTOBAL_COUNT	3
int KP_Vote_AutoBalModeFromInt (int raw_val);
const char *KP_Vote_AutoBalModeLabel (int mode);
const char *KP_Vote_AutoBalModeArg (int mode);
int KP_Vote_ParseAutoBalValue (const char *s);

/* Crash 2x point-blank damage modes: 0=Off, 1=Shotgun (default), 2=All. */
#define KP_VOTE_POINTBLANK_COUNT	3
int KP_Vote_PointBlankModeFromInt (int raw_val);
const char *KP_Vote_PointBlankModeLabel (int mode);
const char *KP_Vote_PointBlankModeArg (int mode);
int KP_Vote_ParsePointBlankValue (const char *s);

/* Parses "\x7fp vbots <mode> [skill] [chat]" sideband bot state message.
   Returns 1 on valid vbots command, 0 otherwise. */
int KP_Vote_ParseBotStateCmd (const char *s, int *out_mode,
	float *out_skill, int *out_has_skill, int *out_chat, int *out_has_chat);

/* Computes the F4 vote menu 2D scale multiplier matching Kingpin's active UI scale
   (menusize when >= 1, else hudsize 0..10 linear scale, else height/600), clamped to keep
   virtual screen >= 640x480 and >= 1.0. */
float KP_Vote_ComputeMenuScale (int vid_w, int vid_h, float menusize_val, float hudsize_val, int can_scale_2d);

/* Computes the lower-left active vote HUD panel 2D scale from the active GUI scale so its
   text scales to the same degree as chat messages, clamped so panel_w x panel_h stays within
   44% of screen width and 22% of screen height. */
float KP_Vote_ComputeHudPanelScale (int vid_w, int vid_h, float gui_scale, int panel_w, int panel_h, int can_scale_2d);

/* Vote-O-Matic 3D Pawn-O-Matic split-flap animation & twin-cabinet routing helpers */
#define KP_VOTE_FLAP_DURATION_MS		420
#define KP_VOTE_FLAP_STAGGER_MS			45
#define KP_VOTE_FLAP_SCROLL_MS			300
#define KP_VOTE_FLAP_SFX_INTERVAL_MS	95

#define KP_VOTE_FLAP_WAIT			0
#define KP_VOTE_FLAP_FOLD_TOP		1
#define KP_VOTE_FLAP_UNFOLD_BOT		2
#define KP_VOTE_FLAP_REST			3

/* Canonical right-cabinet screen IDs for twin-cabinet category routing */
#define KP_VSCR_MAP					1
#define KP_VSCR_KICK				2
#define KP_VSCR_SERVER				3
#define KP_VSCR_BOTS				4
#define KP_VSCR_SETTINGS			5
#define KP_VSCR_BOTDBG				6
#define KP_VSCR_ADDBOT				7
#define KP_VSCR_RESTART				8

/* 6 top-level left-cabinet categories (+ solid metal spacer + EXIT) */
#define KP_VCAT_MAP					0
#define KP_VCAT_SERVER				1
#define KP_VCAT_KICK				2
#define KP_VCAT_RESTART				3
#define KP_VCAT_BOTS				4
#define KP_VCAT_SETTINGS			5
#define KP_VCAT_MAIN_COUNT			6

typedef struct
{
	int		active;			/* 1 while animating, 0 when settled at rest */
	int		phase;			/* KP_VOTE_FLAP_* */
	float	local_t;		/* 0..1 progress for this row */
	float	top_shade;		/* static upper-half shade (always 1.0 at rest) */
	float	bot_shade;		/* static lower-half shade (always 1.0 at rest — identical to top!) */
	float	flap_scale;		/* 0..1 vertical scale of moving half-flap */
	float	flap_flare;		/* 0..1 subtle 3D perspective width flare toward camera */
	float	flap_shade;		/* angle lighting of moving flap ONLY during phases 1 & 2 */
} kp_vote_flap_t;

void KP_Vote_EvalSplitFlap (int elapsed_ms, int row_idx, kp_vote_flap_t *out);
void KP_Vote_EvalSplitFlapEx (int elapsed_ms, int delay_ms, int duration_ms, kp_vote_flap_t *out);
int KP_Vote_ShouldPlayFlapTick (int now_ms, int last_sfx_ms, int any_moving, int min_interval_ms);
int KP_Vote_LeftCategoryForScreen (int screen_id);
int KP_Vote_BotOptionCount (int botdbg_allowed);
void KP_Vote_FormatOdometer (int count, char out_digits[4]);
int KP_Vote_FormatOdometerEx (int count, char *out_digits, int max_digits);

#ifdef __cplusplus
}
#endif

#endif /* CL_VOTECORE_H */
