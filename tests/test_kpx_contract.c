/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * tests/test_kpx_contract.c -- Phase B contract verification suite for kpxded2:
 *   1. kpx_sync_opts[] lockstep with KPX client kp_features.c (all 48 KP_SYNC_SERVER_OPT + VR/Xmas/JoyBots)
 *   2. Step 7 vanilla killer health+armor strictly in PRINT_MEDIUM (0 svc_centerprint!) + KPX token translation
 *   3. Step 7 TE_SPLASH(8) -> SPLASH_SPARKS_P(7) silent sparks fallback for legacy codecs
 *   4. Step 7 RF2 high-bit (16..31) stripping, keep_team_outline gating, and U_SCALE clamp
 *   5. ABI rule: version prefix starts with "kpded "
 *   6. Per-map P32 (2048 edicts) vs P33 (16384 edicts), KPX_P33_CLIENT_ENTITIES=8192 (pow2),
 *      visible entity caps (512 vs 192 vs 128), and IBSP >2MB lightmap compat (stock vs MH/SilentDuck)
 *   7. 12-server near-free idle: SV_ShouldEnterAutoIdle 10s boot / 65s post-human-disconnect grace
 *      + uint32 wraparound + CM_PurgeVisCache() drops cache to 0 bytes
 *   8. #14 Netchan fragment hardening: truncated header, uint32 overflow, >64 frags cap, 5s stale reset
 *   9. Step 7 layout clamp (1024B), dlconfigstrings (.ogg/.mp3/@moddir), stealth-door svc_sound fallback,
 *      auto-balance PRINT_HIGH notice, sv_autorecord float semantics, and SV_Codec_SelectForClient matrix
 */
#include "../server/server.h"
#include "../server/sv_watchdog.h"

#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/*
==============================================================================
MINIMAL ENGINE STUBS FOR STANDALONE LINKING
==============================================================================
*/
server_static_t	svs;
server_t		sv;
game_export_t	*ge = NULL;
unsigned int	curtime = 1000u;

static cvar_t	s_zero_cvar   = { "zero", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t	s_qport_cvar  = { "qport", "1234", NULL, 0, false, 1234.0f, NULL, NULL, 1234, NULL };
static cvar_t	s_maxcl_cvar  = { "maxclients", "32", NULL, 0, false, 32.0f, NULL, NULL, 32, NULL };
static cvar_t	s_svfps_cvar  = { "sv_fps", "40", NULL, 0, false, 40.0f, NULL, NULL, 40, NULL };
static cvar_t	s_maxmsg_cvar = { "net_maxmsglen", "1390", NULL, 0, false, 1390.0f, NULL, NULL, 1390, NULL };
static cvar_t	s_extworld    = { "kp_extlimits_world", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t	s_extgame     = { "kp_extlimits_game", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t	s_noareas     = { "map_noareas", "0", NULL, 0, false, 0.0f, NULL, NULL, 0, NULL };
static cvar_t	s_flushmap    = { "flushmap", "1", NULL, 0, false, 1.0f, NULL, NULL, 1, NULL };

cvar_t	*maxclients = &s_maxcl_cvar;
cvar_t	*sv_fps = &s_svfps_cvar;
cvar_t	*sv_gamedebug = &s_zero_cvar;
cvar_t	*nostdin = &s_zero_cvar;
cvar_t	*sv_packetdup_adaptive = &s_zero_cvar;

extern sizebuf_t msgbuff;
extern byte message_buff[0x10000];
extern jmp_buf abortframe;

/* Captured SV_AddMessage / SV_ClientPrintf emissions for Step 7 assertions */
static int	cap_centerprint_calls = 0;
static int	cap_sound_calls = 0;
static int	cap_sound_flags = 0;
static int	cap_sound_idx = 0;
static int	cap_sound_vol_byte = -1;
static int	cap_client_prints = 0;
static int	cap_client_print_level = -1;
static char	cap_client_print_buf[512];

static void reset_captures (void)
{
	cap_centerprint_calls = 0;
	cap_sound_calls = 0;
	cap_sound_flags = 0;
	cap_sound_idx = 0;
	cap_sound_vol_byte = -1;
	cap_client_prints = 0;
	cap_client_print_level = -1;
	cap_client_print_buf[0] = 0;
}

void Sys_DebugBreak (void) {}
void Sys_Error (const char *error, ...)
{
	va_list ap;
	va_start (ap, error);
	vfprintf (stderr, error, ap);
	va_end (ap);
	exit (2);
}
void Sys_Quit (void) { exit (0); }
void Sys_Init (void) {}
char *Sys_ConsoleInput (void) { return NULL; }
void Sys_ConsoleOutput (const char *string) { (void)string; }
void Sys_ProcessTimes_f (void) {}
void Sys_Spinstats_f (void) {}
unsigned int Sys_Milliseconds (void) { return curtime; }
int64 Sys_Microseconds (void) { return (int64)curtime * 1000LL; }

static void *EXPORT z_tagmalloc_stub (int size, int tag) { (void)tag; return calloc (1, (size_t)size); }
static void EXPORT z_free_stub (const void *ptr) { free ((void *)ptr); }

cvar_t *Cvar_Get (const char *var_name, const char *value, int flags)
{
	(void)value; (void)flags;
	if (!strcmp (var_name, "qport")) return &s_qport_cvar;
	if (!strcmp (var_name, "sv_fps")) return &s_svfps_cvar;
	if (!strcmp (var_name, "maxclients")) return &s_maxcl_cvar;
	if (!strcmp (var_name, "net_maxmsglen")) return &s_maxmsg_cvar;
	if (!strcmp (var_name, "kp_extlimits_world")) return &s_extworld;
	if (!strcmp (var_name, "map_noareas")) return &s_noareas;
	if (!strcmp (var_name, "flushmap")) return &s_flushmap;
	return &s_zero_cvar;
}
int Cvar_IntValue (const char *var_name)
{
	if (!strcmp (var_name, "flushmap")) return 1;
	if (!strcmp (var_name, "kp_extlimits_world")) return s_extworld.intvalue;
	return 0;
}
cvar_t *Cvar_ForceSet (const char *var_name, const char *value) { (void)var_name; (void)value; return &s_zero_cvar; }
const char *Cvar_VariableString (const char *var_name) { (void)var_name; return ""; }
void Cvar_Init (void) {}

void Cbuf_Init (void) {}
void Cbuf_AddText (const char *text) { (void)text; }
void Cbuf_AddEarlyCommands (qboolean clear) { (void)clear; }
qboolean Cbuf_AddLateCommands (void) { return false; }
void Cbuf_Execute (void) {}

void Cmd_Init (void) {}
void EXPORT Cmd_AddCommand (const char *cmd_name, xcommand_t function) { (void)cmd_name; (void)function; }
int EXPORT Cmd_Argc (void) { return 0; }
char *EXPORT Cmd_Argv (int arg) { (void)arg; return ""; }
char *EXPORT Cmd_Args (void) { return ""; }
void Cmd_ExecuteString (char *text) { (void)text; }

void FS_InitFilesystem (void) {}
void FS_AddPackDirs (void) {}
char *EXPORT FS_Gamedir (void) { return "main"; }
int EXPORT FS_LoadFile (const char *path, void **buffer) { (void)path; if (buffer) *buffer = NULL; return -1; }
void EXPORT FS_FreeFile (void *buffer) { free (buffer); }
int EXPORT FS_FOpenFile (const char *filename, FILE **file, handlestyle_t openHandle, qboolean *closeHandle)
{
	(void)filename; (void)openHandle;
	if (file) *file = NULL;
	if (closeHandle) *closeHandle = false;
	return -1;
}
void EXPORT FS_FCloseFile (FILE *f) { (void)f; }
void FS_FlushCache (void) {}
void EXPORT FS_Read (void *buffer, int len, FILE *f) { (void)buffer; (void)len; (void)f; }

void SV_Init (void) {}
void SV_Shutdown (char *finalmsg, qboolean reconnect, qboolean crashing) { (void)finalmsg; (void)reconnect; (void)crashing; }
void SV_Frame (int msec) { (void)msec; }

void SV_AddMessage (client_t *cl, qboolean reliable)
{
	byte *data = MSG_GetData ();
	int len = MSG_GetLength ();
	(void)cl;
	(void)reliable;
	if (len <= 0 || !data)
		return;
	if (data[0] == svc_centerprint)
	{
		cap_centerprint_calls++;
	}
	else if (data[0] == svc_sound && len >= 3)
	{
		cap_sound_calls++;
		cap_sound_flags = data[1];
		cap_sound_idx = data[2];
		if ((cap_sound_flags & SND_VOLUME) && len >= 4)
			cap_sound_vol_byte = data[3];
	}
	MSG_FreeData ();
}

void SV_ClientPrintf (client_t *cl, int level, const char *fmt, ...)
{
	va_list ap;
	(void)cl;
	cap_client_prints++;
	cap_client_print_level = level;
	va_start (ap, fmt);
	vsnprintf (cap_client_print_buf, sizeof(cap_client_print_buf) - 1, fmt, ap);
	va_end (ap);
	cap_client_print_buf[sizeof(cap_client_print_buf) - 1] = 0;
}

void NET_Init (void) {}
void WD_LogRingAppend (const char *msg) { (void)msg; }
qboolean WD_WorkerIsActive (void) { return false; }
qboolean WD_TierA_OnErrDrop (const char *failed_map, char *out_reload_map, size_t out_size, qboolean *out_exit_to_supervisor)
{
	(void)failed_map; (void)out_reload_map; (void)out_size;
	if (out_exit_to_supervisor) *out_exit_to_supervisor = false;
	return false;
}
void WD_WorkerShutdown (int exit_code) { (void)exit_code; }
int NET_SendPacket (netsrc_t sock, int length, const void *data, netadr_t *to)
{
	(void)sock; (void)data; (void)to;
	return length;
}
char *NET_AdrToString (netadr_t *a) { (void)a; return "127.0.0.1:31510"; }
void seedMT (uint32 seed) { (void)seed; }

/*
==============================================================================
1. kpx_sync_opts[] LOCKSTEP WITH kp_features.c
==============================================================================
*/
static qboolean has_sync_opt (const char *name)
{
	int i, n = SV_KPXSyncOptCount ();
	for (i = 0; i < n; i++)
	{
		const char *s = SV_KPXSyncOptName (i);
		if (s && strcmp (s, name) == 0)
			return true;
	}
	return false;
}

static void test_kpx_sync_opts_lockstep (void)
{
	static const char *const rel_paths[] = {
		"../kpx/deps/kingpin/src/engine/qcommon/kp_features.c",
		"../kingpin/src/engine/qcommon/kp_features.c",
		NULL
	};
	char env_path[512];
	const char *env_root = getenv ("KPX_CLIENT_ROOT");
	FILE *f = NULL;
	int i, j, n = SV_KPXSyncOptCount ();
	int found_in_kp_features = 0;

	CHECK (n >= 48 && n <= KPX_SYNC_OPT_MAX, "kpx_sync_opts count within [48..KPX_SYNC_OPT_MAX]");
	CHECK (SV_KPXSyncOptName (-1) == NULL && SV_KPXSyncOptName (n) == NULL, "SV_KPXSyncOptName bounds-safe");

	/* No duplicate entries in kpx_sync_opts[] */
	for (i = 0; i < n; i++)
	{
		for (j = i + 1; j < n; j++)
		{
			if (strcmp (SV_KPXSyncOptName (i), SV_KPXSyncOptName (j)) == 0)
			{
				fprintf (stderr, "Duplicate kpx_sync_opts entry: %s\n", SV_KPXSyncOptName (i));
				CHECK (0, "no duplicate kpx_sync_opts entries");
			}
		}
	}

	/* Required Phase B & Phase C additions */
	CHECK (has_sync_opt ("sv_kpx_vr_cmds"), "kpx_sync_opts includes sv_kpx_vr_cmds");
	CHECK (has_sync_opt ("sv_xmas"), "kpx_sync_opts includes sv_xmas");
	CHECK (has_sync_opt ("jb_bot_mode"), "kpx_sync_opts includes jb_bot_mode");
	CHECK (has_sync_opt ("g_rat_no_damage"), "kpx_sync_opts includes g_rat_no_damage");
	CHECK (has_sync_opt ("sv_pull_doors"), "kpx_sync_opts includes sv_pull_doors");
	CHECK (has_sync_opt ("sv_auto_balance"), "kpx_sync_opts includes sv_auto_balance");
	CHECK (has_sync_opt ("sv_pmove_rules"), "kpx_sync_opts includes sv_pmove_rules");

	/* ABI alignment invariants on game_import_ex_t / game_export_ex_t */
	CHECK (GMF_KPX_ANTILAG_SCOPE == 0x1000, "GMF_KPX_ANTILAG_SCOPE == 0x1000");
	CHECK (offsetof (game_import_ex_t, apiversion) == 0, "game_import_ex_t.apiversion at offset 0");
	CHECK (offsetof (game_import_ex_t, struct_size) == sizeof(int), "game_import_ex_t.struct_size at offset 4");
	CHECK (offsetof (game_import_ex_t, BeginFireScope) > offsetof (game_import_ex_t, PmoveEx),
		"game_import_ex_t.BeginFireScope strictly appended after PmoveEx");
	CHECK (offsetof (game_import_ex_t, EndFireScope) > offsetof (game_import_ex_t, BeginFireScope),
		"game_import_ex_t.EndFireScope strictly appended after BeginFireScope");
	CHECK (offsetof (game_export_ex_t, SetLevelMode) > offsetof (game_export_ex_t, client_pmove_ex_offset),
		"game_export_ex_t.SetLevelMode strictly appended after client_pmove_ex_offset");

	if (env_root && env_root[0])
	{
		snprintf (env_path, sizeof(env_path), "%s/deps/kingpin/src/engine/qcommon/kp_features.c", env_root);
		f = fopen (env_path, "rb");
		if (!f)
		{
			snprintf (env_path, sizeof(env_path), "%s/src/engine/qcommon/kp_features.c", env_root);
			f = fopen (env_path, "rb");
		}
	}
	for (i = 0; !f && rel_paths[i]; i++)
	{
		f = fopen (rel_paths[i], "rb");
	}
	if (!f)
	{
		printf ("test_kpx_contract: skipping optional sibling kp_features.c lockstep audit (set KPX_CLIENT_ROOT to enable)\n");
	}
	if (f)
	{
		long sz;
		char *buf;
		fseek (f, 0, SEEK_END);
		sz = ftell (f);
		fseek (f, 0, SEEK_SET);
		buf = (char *)malloc ((size_t)sz + 1);
		CHECK (buf != NULL, "allocated buffer for kp_features.c");
		if (buf)
		{
			size_t rd = fread (buf, 1, (size_t)sz, f);
			char *tbl, *tbl_end, *p;
			buf[rd] = 0;
			tbl = strstr (buf, "kp_feature_table[] = {");
			CHECK (tbl != NULL, "located kp_feature_table[] in kp_features.c");
			if (tbl)
			{
				tbl_end = strstr (tbl, "\n};");
				if (tbl_end)
					*tbl_end = 0;
				p = tbl;
				while ((p = strstr (p, "\n    {")) != NULL)
				{
					char *next_blk = strstr (p + 6, "\n    {");
					char *sync_pos = strstr (p + 6, "KP_SYNC_SERVER_OPT");
					if (sync_pos && (!next_blk || sync_pos < next_blk))
					{
						char *q1 = strchr (p + 6, '"');
						char *q2 = q1 ? strchr (q1 + 1, '"') : NULL;
						if (q1 && q2 && (size_t)(q2 - q1 - 1) < 64)
						{
							char cvar[64];
							size_t len = (size_t)(q2 - q1 - 1);
							memcpy (cvar, q1 + 1, len);
							cvar[len] = 0;
							found_in_kp_features++;
							if (!has_sync_opt (cvar))
							{
								fprintf (stderr, "MISSING from kpx_sync_opts[]: %s\n", cvar);
								CHECK (0, "KP_SYNC_SERVER_OPT cvar present in kpx_sync_opts[]");
							}
							else
							{
								CHECK (1, "KP_SYNC_SERVER_OPT cvar matched");
							}
						}
					}
					p += 6;
				}
			}
			free (buf);
		}
		fclose (f);
	}
	CHECK (found_in_kp_features >= 48, "verified all 48+ KP_SYNC_SERVER_OPT entries from kp_features.c");
}

/*
==============================================================================
2. STEP 7 VANILLA KILLER STATS (STRICT PRINT_MEDIUM, 0 svc_centerprint)
==============================================================================
*/
static void test_step7_killer_stats (void)
{
	const sv_codec_t *stock = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
	const sv_codec_t *mh    = SV_Codec_Get (SV_CODEC_LEGACY_MH);
	const sv_codec_t *kpx32 = SV_Codec_Get (SV_CODEC_KPX1_P32);
	client_t cl_legacy, cl_kpx;
	char out[256];

	memset (&cl_legacy, 0, sizeof(cl_legacy));
	memset (&cl_kpx, 0, sizeof(cl_kpx));
	cl_kpx.has_kpxopts = true;
	reset_captures ();

	/* Case A: KPX-token line translated to plain English for legacy PRINT_MEDIUM */
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_MEDIUM,
		"SaintRat had + 75  HH 50  LB 100  HL 25\n", 0, 0, 0, false, false, out, sizeof(out)) == true,
		"legacy stock translates KPX killer token string");
	CHECK (strcmp (out, "SaintRat had 75 health (Armor: Head 50H, Body 100L, Legs 25H)\n") == 0,
		"legacy stock plain-English armor formatting exact");

	CHECK (mh->format_killer_stats (&cl_legacy, PRINT_MEDIUM,
		"Joyeuse had + 12\n", 0, 0, 0, false, false, out, sizeof(out)) == true,
		"legacy MH translates KPX token with no armor");
	CHECK (strcmp (out, "Joyeuse had 12 health\n") == 0,
		"legacy MH plain-English health-only exact");

	/* Armor-only KPX token line (sv_killer_health 0 + sv_killer_armor 1) */
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_MEDIUM,
		"SaintRat had HH 50  LB 100  HL 25\n", 0, 0, 0, false, false, out, sizeof(out)) == true,
		"legacy stock translates armor-only KPX token string");
	CHECK (strcmp (out, "SaintRat had Armor: Head 50H, Body 100L, Legs 25H\n") == 0,
		"legacy stock plain-English armor-only formatting exact");
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_MEDIUM,
		"Joe had a nice coat\n", 0, 0, 0, false, false, out, sizeof(out)) == false,
		"legacy stock does not misparse normal sentences containing 'had'");

	/* Case B: 3rd-party / JoyBots plain obituary enriched in PRINT_MEDIUM; ignores >= 2000 invuln flash */
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_MEDIUM,
		"+BotKiller had 60 health\n", 1024 + 80, 45, 2023, true, true, out, sizeof(out)) == true,
		"legacy enriches plain killer health with armor stats");
	CHECK (strcmp (out, "+BotKiller had 60 health (Armor: Head 80H, Body 45L)\n") == 0,
		"legacy ignores >=2000 invuln flash and formats Head/Body cleanly");

	/* Strict PRINT_MEDIUM gate: PRINT_HIGH, PRINT_CHAT, PRINT_LOW must NEVER trigger */
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_HIGH,
		"SaintRat had + 75  HH 50\n", 0, 0, 0, false, false, out, sizeof(out)) == false,
		"killer stats rejected on PRINT_HIGH");
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_CHAT,
		"SaintRat had + 75  HH 50\n", 0, 0, 0, false, false, out, sizeof(out)) == false,
		"killer stats rejected on PRINT_CHAT");
	CHECK (stock->format_killer_stats (&cl_legacy, PRINT_LOW,
		"SaintRat had 60 health\n", 1024 + 50, 0, 0, true, true, out, sizeof(out)) == false,
		"killer stats rejected on PRINT_LOW");

	/* KPX client receives compact KPX token format in PRINT_MEDIUM */
	CHECK (kpx32->format_killer_stats (&cl_kpx, PRINT_MEDIUM,
		"Joyeuse had 60 health\n", 1024 + 50, 100, 0, true, true, out, sizeof(out)) == true,
		"kpx1 enriches plain killer health into KPX tokens");
	CHECK (strcmp (out, "Joyeuse had + 60  HH 50  LB 100\n") == 0,
		"kpx1 emits compact HH/LB tokens");
	CHECK (kpx32->format_killer_stats (&cl_kpx, PRINT_HIGH,
		"Joyeuse had 60 health\n", 1024 + 50, 100, 0, true, true, out, sizeof(out)) == false,
		"kpx1 also restricts killer stats to PRINT_MEDIUM");

	CHECK (cap_centerprint_calls == 0, "killer stats NEVER emit svc_centerprint (0 calls)");
}

/*
==============================================================================
3. STEP 7 TE_SPLASH(8) -> SPLASH_SPARKS_P(7) SILENT SPARKS FALLBACK
==============================================================================
*/
static void test_step7_te_splash_fallback (void)
{
	const sv_codec_t *stock = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
	const sv_codec_t *mh    = SV_Codec_Get (SV_CODEC_LEGACY_MH);
	const sv_codec_t *kpx32 = SV_Codec_Get (SV_CODEC_KPX1_P32);
	const sv_codec_t *kpx33 = SV_Codec_Get (SV_CODEC_KPX1_P33);
	byte pkt_armor[11] = { svc_temp_entity, TE_SPLASH, 16, 1, 2, 3, 4, 5, 6, 7, KPX_SPLASH_ARMOR };
	byte pkt_blood[11] = { svc_temp_entity, TE_SPLASH, 16, 1, 2, 3, 4, 5, 6, 7, SPLASH_BLOOD };
	byte buf[11];

	memcpy (buf, pkt_armor, sizeof(buf));
	stock->translate_temp_entity (NULL, buf, (int)sizeof(buf));
	CHECK (buf[10] == SPLASH_SPARKS_P, "legacy stock rewrites TE_SPLASH(8) -> SPLASH_SPARKS_P(7) silent sparks");

	memcpy (buf, pkt_armor, sizeof(buf));
	mh->translate_temp_entity (NULL, buf, (int)sizeof(buf));
	CHECK (buf[10] == SPLASH_SPARKS_P, "legacy MH rewrites TE_SPLASH(8) -> SPLASH_SPARKS_P(7) silent sparks");

	memcpy (buf, pkt_blood, sizeof(buf));
	stock->translate_temp_entity (NULL, buf, (int)sizeof(buf));
	CHECK (buf[10] == SPLASH_BLOOD, "legacy preserves SPLASH_BLOOD(6)");

	memcpy (buf, pkt_armor, sizeof(buf));
	kpx32->translate_temp_entity (NULL, buf, (int)sizeof(buf));
	CHECK (buf[10] == KPX_SPLASH_ARMOR, "kpx1-p32 preserves SPLASH_ARMOR(8)");

	memcpy (buf, pkt_armor, sizeof(buf));
	kpx33->translate_temp_entity (NULL, buf, (int)sizeof(buf));
	CHECK (buf[10] == KPX_SPLASH_ARMOR, "kpx1-p33 preserves SPLASH_ARMOR(8)");
}

/*
==============================================================================
4. STEP 7 RF2 HIGH BITS, keep_team_outline & U_SCALE CLAMP
==============================================================================
*/
static void test_step7_rf2_and_scale (void)
{
	const sv_codec_t *stock = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
	const sv_codec_t *mh    = SV_Codec_Get (SV_CODEC_LEGACY_MH);
	const sv_codec_t *kpx32 = SV_Codec_Get (SV_CODEC_KPX1_P32);
	const sv_codec_t *kpx33 = SV_Codec_Get (SV_CODEC_KPX1_P33);
	const uint32 stock_low = RF2_SURF_ALPHA | RF2_DIR_LIGHTS | RF2_PASSLIGHT;
	const uint32 kpx_high  = RF2_TEAM1 | (2u << RF2_ARMOR_HEAD_SHIFT) | (1u << RF2_ARMOR_BODY_SHIFT);
	entity_state_t st;
	client_t cl_noopts, cl_opts;

	memset (&cl_noopts, 0, sizeof(cl_noopts));
	memset (&cl_opts, 0, sizeof(cl_opts));
	cl_opts.has_kpxopts = true;

	CHECK (stock->allow_team_outline_pvs == false && stock->keep_rf2_high_bits == false,
		"legacy stock disables team outline PVS & RF2 high bits");
	CHECK (mh->allow_team_outline_pvs == false && mh->keep_rf2_high_bits == false,
		"legacy MH disables team outline PVS & RF2 high bits");
	CHECK (kpx32->allow_team_outline_pvs == true && kpx32->keep_rf2_high_bits == true,
		"kpx1-p32 enables team outline PVS & RF2 high bits");
	CHECK (kpx33->allow_team_outline_pvs == true && kpx33->keep_rf2_high_bits == true,
		"kpx1-p33 enables team outline PVS & RF2 high bits");

	/* Legacy strips bits 16..31 while preserving low bits 0..15 and clamping scale */
	memset (&st, 0, sizeof(st));
	st.renderfx2 = (int)(stock_low | kpx_high);
	st.scale = 5.0f;
	stock->sanitize_entity_state (&cl_noopts, &st);
	CHECK ((uint32)st.renderfx2 == stock_low, "legacy strips RF2 bits 16..31 and keeps low bits 0..15");
	CHECK (st.scale <= (255.0f / 127.0f - 1.0f) + 0.0001f, "legacy clamps upper scale to P32 byte max");

	st.scale = -4.0f;
	stock->sanitize_entity_state (&cl_noopts, &st);
	CHECK (fabsf (st.scale - (-1.0f)) < 0.0001f, "legacy clamps lower scale to -1.0");

	/* kpx1-p32 without has_kpxopts strips RF2 high bits; with has_kpxopts preserves them */
	st.renderfx2 = (int)(stock_low | kpx_high);
	kpx32->sanitize_entity_state (&cl_noopts, &st);
	CHECK ((uint32)st.renderfx2 == stock_low, "kpx1-p32 strips RF2 high bits when !has_kpxopts");

	st.renderfx2 = (int)(stock_low | kpx_high);
	kpx32->sanitize_entity_state (&cl_opts, &st);
	CHECK ((uint32)st.renderfx2 == (stock_low | kpx_high), "kpx1-p32 preserves RF2 high bits when has_kpxopts");

	/* kpx1-p33 preserves both RF2 high bits and full float scale */
	st.renderfx2 = (int)(stock_low | kpx_high);
	st.scale = 3.5f;
	kpx33->sanitize_entity_state (&cl_opts, &st);
	CHECK ((uint32)st.renderfx2 == (stock_low | kpx_high), "kpx1-p33 preserves full 32-bit RF2");
	CHECK (fabsf (st.scale - 3.5f) < 0.0001f, "kpx1-p33 preserves unclamped float scale");
}

/*
==============================================================================
5. ABI VERSION PREFIX ("kpded ")
==============================================================================
*/
static void test_version_prefix_abi (void)
{
	CHECK (strncmp (R1Q2_VERSION_STRING, "kpded ", 6) == 0,
		"R1Q2_VERSION_STRING starts with \"kpded \" for monkey-mod/crash/joybots ABI");
	CHECK (strstr (R1Q2_VERSION_STRING, "kpxded2") != NULL,
		"R1Q2_VERSION_STRING identifies kpxded2");
	CHECK (strcmp (KPBUILD, "2.4-kpxded2") == 0,
		"KPBUILD is 2.4-kpxded2");
}

/*
==============================================================================
6. P32 vs P33 SIZING, 8192 RING CAP & MAP COMPAT
==============================================================================
*/
static void test_p32_p33_sizing_and_compat (void)
{
	kpx_caps_t stock_caps, ext_caps;
	const sv_codec_t *stock = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
	const sv_codec_t *mh    = SV_Codec_Get (SV_CODEC_LEGACY_MH);
	const sv_codec_t *kpx32 = SV_Codec_Get (SV_CODEC_KPX1_P32);
	const sv_codec_t *kpx33 = SV_Codec_Get (SV_CODEC_KPX1_P33);
	char reject[256];

	KPX_CapsInitStock (&stock_caps);
	KPX_CapsInitExtended (&ext_caps);

	CHECK (stock_caps.max_edicts == MAX_EDICTS && MAX_EDICTS == 2048,
		"P32 stock caps allocate 2048 edicts");
	CHECK (ext_caps.max_edicts == KPX_DEFAULT_MAX_EDICTS && KPX_DEFAULT_MAX_EDICTS == 16384,
		"P33 extended caps allocate 16384 edicts");
	CHECK (KPX_P33_CLIENT_ENTITIES == 8192 && (KPX_P33_CLIENT_ENTITIES & (KPX_P33_CLIENT_ENTITIES - 1)) == 0,
		"KPX_P33_CLIENT_ENTITIES == 8192 and power-of-2");
	CHECK (kpx33->max_visible_entities == 512, "P33 visible entity cap == 512");
	CHECK (kpx32->max_visible_entities == 192, "KPX P32 visible entity cap == 192");
	CHECK (stock->max_visible_entities == 128 && mh->max_visible_entities == 128,
		"legacy visible entity cap == 128");

	/* IBSP 2-8MB lightmaps (e.g. bom_dukeburger_b56 2.18MB, bom_soviet_b1 2.42MB) fit stock 1.21's 16MB BSP hunk */
	reject[0] = 0;
	CHECK (stock->check_map_compat (NULL, false, "", "bom_dukeburger_b56", 2288418, 12000, 18000,
		reject, sizeof(reject)) == true,
		"stock 1.21 allowed on standard Crash IBSP with 2.18MB lightmap");

	/* IBSP >8MB lightmap: stock 1.21 rejected politely with KPX URL; MH Patch / SilentDuck & KPX allowed */
	reject[0] = 0;
	CHECK (stock->check_map_compat (NULL, false, "", "big_ibsp", SV_IBSP_STOCK_MAX_LIGHTMAP + 1, 1000, 2000,
		reject, sizeof(reject)) == false,
		"stock 1.21 rejected on IBSP >8MB lightmap");
	CHECK (strstr (reject, KPX_UPDATE_SITE_URL) != NULL && strstr (reject, "lightmap > 8 MB") != NULL,
		"stock 1.21 rejection cites lightmap > 8 MB and KPX URL");

	CHECK (mh->check_map_compat (NULL, false, "", "big_ibsp", SV_IBSP_STOCK_MAX_LIGHTMAP + 1, 1000, 2000,
		reject, sizeof(reject)) == true,
		"MH Patch / SilentDuck allowed on IBSP >8MB lightmap");

	/* P33 active map: stock, MH, and KPX P32 rejected; KPX P33 accepted */
	reject[0] = 0;
	CHECK (mh->check_map_compat (NULL, true, "QBSP v38", "mega_qbsp", 0, 0, 0, reject, sizeof(reject)) == false,
		"MH Patch rejected on P33 QBSP map");
	CHECK (strstr (reject, "QBSP v38") != NULL && strstr (reject, KPX_UPDATE_SITE_URL) != NULL,
		"P33 rejection includes reason and KPX URL");
	CHECK (kpx32->check_map_compat (NULL, true, "QBSP v38", "mega_qbsp", 0, 0, 0, reject, sizeof(reject)) == false,
		"KPX P32 rejected when server is P33 active");
	CHECK (kpx33->check_map_compat (NULL, true, "QBSP v38", "mega_qbsp", 0, 0, 0, reject, sizeof(reject)) == true,
		"KPX P33 accepted on P33 map");
}

/*
==============================================================================
7. 12-SERVER NEAR-FREE IDLE (10s BOOT, 65s POST-DC, CACHE PURGE)
==============================================================================
*/
static void test_idle_policy_and_cache_purge (void)
{
	/* Boot grace: 10,000 ms */
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 0, 109999u, 100000u, 0u) == false,
		"auto-idle blocked at 9999ms post-boot");
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 0, 110000u, 100000u, 0u) == true,
		"auto-idle allowed at 10000ms post-boot with 0 humans and no prior human dc");

	/* Post-human-disconnect grace: 65,000 ms (after 15-20s vote reset + 60s mod ResetServer) */
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 0, 200000u + 64999u, 100000u, 200000u) == false,
		"auto-idle blocked at 64999ms after last human disconnect");
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 0, 200000u + 65000u, 100000u, 200000u) == true,
		"auto-idle allowed at 65000ms after last human disconnect");

	/* Negative guards */
	CHECK (SV_ShouldEnterAutoIdle (false, false, false, 0, 500000u, 100000u, 0u) == false,
		"auto-idle blocked when sv_autoidle=0");
	CHECK (SV_ShouldEnterAutoIdle (true, true, false, 0, 500000u, 100000u, 0u) == false,
		"auto-idle blocked when already idle");
	CHECK (SV_ShouldEnterAutoIdle (true, false, true, 0, 500000u, 100000u, 0u) == false,
		"auto-idle blocked while SV_Vote_PendingEmptyReset is active");
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 1, 500000u, 100000u, 0u) == false,
		"auto-idle blocked while >= 1 human connected");

	/* uint32 millisecond wraparound safety */
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 0, 5000u, 0xFFFFF000u, 0u) == false,
		"uint32 wrap: 9096ms post-boot still blocked");
	CHECK (SV_ShouldEnterAutoIdle (true, false, false, 0, 7000u, 0xFFFFF000u, 0u) == true,
		"uint32 wrap: 11096ms post-boot allowed");

	/* CM_PurgeVisCache drops PVS/PHS cache bytes cleanly to 0 */
	CM_PurgeVisCache ();
	CHECK (CM_VisCacheBytes () == 0, "CM_PurgeVisCache drops CM_VisCacheBytes() to 0");
}

/*
==============================================================================
8. #14 NETCHAN FRAGMENT HARDENING
==============================================================================
*/
static void write_le32 (byte *p, unsigned int v)
{
	p[0] = (byte)(v & 0xFFu);
	p[1] = (byte)((v >> 8) & 0xFFu);
	p[2] = (byte)((v >> 16) & 0xFFu);
	p[3] = (byte)((v >> 24) & 0xFFu);
}

static void write_le16 (byte *p, unsigned int v)
{
	p[0] = (byte)(v & 0xFFu);
	p[1] = (byte)((v >> 8) & 0xFFu);
}

static void test_netchan_frag_hardening (void)
{
	netchan_t rx;
	netadr_t adr;
	sizebuf_t msg;
	byte pkt[2048];
	int i;

	memset (&rx, 0, sizeof(rx));
	memset (&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.port = 27901;

	Netchan_Setup (NS_SERVER, &rx, &adr, PROTOCOL_KPX, 1234, 0);
	CHECK (Netchan_EnableKPX (&rx, KPX_MAX_MSGLEN) == true, "Netchan_EnableKPX succeeds");
	CHECK (rx.kpx_magic == KPX_NETCHAN_MAGIC, "Netchan_EnableKPX stamps kpx_magic");

	/* 8a. Truncated fragment header (< 6 bytes after 10-byte client header) -> cleanly rejected */
	curtime = 5000u;
	memset (pkt, 0, sizeof(pkt));
	write_le32 (pkt + 0, 1u | NETCHAN_FRAG_BIT);
	write_le32 (pkt + 4, 0u);
	write_le16 (pkt + 8, 1234u);
	SZ_Init (&msg, pkt, sizeof(pkt));
	msg.cursize = 14; /* 10 + 4 (< 6 byte frag header) */
	CHECK (Netchan_Process (&rx, &msg) == false, "#14 truncated frag header rejected");

	/* 8b. uint32 overflow wrap: frag_off = 0xFFFFFFFC, frag_len = 8 -> rejected */
	memset (pkt, 0, sizeof(pkt));
	write_le32 (pkt + 0, 2u | NETCHAN_FRAG_BIT);
	write_le32 (pkt + 4, 0u);
	write_le16 (pkt + 8, 1234u);
	write_le32 (pkt + 10, 0xFFFFFFFCu);
	write_le16 (pkt + 14, 8u | 0x8000u);
	SZ_Init (&msg, pkt, sizeof(pkt));
	msg.cursize = 24;
	CHECK (Netchan_Process (&rx, &msg) == false, "#14 uint32 frag_off+frag_len overflow rejected");

	/* 8c. Exceeding max_msglen -> rejected */
	memset (pkt, 0, sizeof(pkt));
	write_le32 (pkt + 0, 3u | NETCHAN_FRAG_BIT);
	write_le32 (pkt + 4, 0u);
	write_le16 (pkt + 8, 1234u);
	write_le32 (pkt + 10, (unsigned int)KPX_MAX_MSGLEN);
	write_le16 (pkt + 14, 16u);
	SZ_Init (&msg, pkt, sizeof(pkt));
	msg.cursize = 32;
	CHECK (Netchan_Process (&rx, &msg) == false, "#14 frag past kpx_frag_buf_cap rejected");

	/* 8d. > KPX_MAX_FRAGS_PER_MSG (64) tiny fragments on one sequence -> 65th fragment rejected */
	for (i = 0; i < KPX_MAX_FRAGS_PER_MSG; i++)
	{
		memset (pkt, 0, sizeof(pkt));
		write_le32 (pkt + 0, 4u | NETCHAN_FRAG_BIT);
		write_le32 (pkt + 4, 0u);
		write_le16 (pkt + 8, 1234u);
		write_le32 (pkt + 10, (unsigned int)(i * 4));
		write_le16 (pkt + 14, 4u | 0x8000u); /* more=1 */
		SZ_Init (&msg, pkt, sizeof(pkt));
		msg.cursize = 20;
		CHECK (Netchan_Process (&rx, &msg) == false, "#14 partial frag within 64-frag cap accepted as incomplete");
	}
	/* 65th fragment (more=0) must be dropped & reset rather than completing */
	memset (pkt, 0, sizeof(pkt));
	write_le32 (pkt + 0, 4u | NETCHAN_FRAG_BIT);
	write_le32 (pkt + 4, 0u);
	write_le16 (pkt + 8, 1234u);
	write_le32 (pkt + 10, (unsigned int)(KPX_MAX_FRAGS_PER_MSG * 4));
	write_le16 (pkt + 14, 4u); /* more=0 */
	SZ_Init (&msg, pkt, sizeof(pkt));
	msg.cursize = 20;
	CHECK (Netchan_Process (&rx, &msg) == false, "#14 >64 fragments dropped & reset");
	CHECK (rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_count == 0, "#14 frag state cleared after cap exceed");

	/* 8e. Stale partial fragment buffer (>5s old) resets cleanly and delivers fresh sequence */
	curtime = 10000u;
	memset (pkt, 0, sizeof(pkt));
	write_le32 (pkt + 0, 5u | NETCHAN_FRAG_BIT);
	write_le32 (pkt + 4, 0u);
	write_le16 (pkt + 8, 1234u);
	write_le32 (pkt + 10, 0u);
	write_le16 (pkt + 14, 8u | 0x8000u);
	SZ_Init (&msg, pkt, sizeof(pkt));
	msg.cursize = 24;
	CHECK (Netchan_Process (&rx, &msg) == false, "partial seq 5 started");
	CHECK (rx.kpx_frag_recv_seq == 5, "seq 5 tracked in frag buffer");

	/* Advance 6 seconds -> stale buffer resets on arrival of seq 6 */
	curtime = 16000u;
	memset (pkt, 0, sizeof(pkt));
	write_le32 (pkt + 0, 6u | NETCHAN_FRAG_BIT);
	write_le32 (pkt + 4, 0u);
	write_le16 (pkt + 8, 1234u);
	write_le32 (pkt + 10, 0u);
	write_le16 (pkt + 14, 4u); /* single-frag final */
	pkt[16] = 0xAA; pkt[17] = 0xBB; pkt[18] = 0xCC; pkt[19] = 0xDD;
	SZ_Init (&msg, pkt, sizeof(pkt));
	msg.cursize = 20;
	CHECK (Netchan_Process (&rx, &msg) == true, "#14 fresh seq 6 completes after >5s stale reset");
	CHECK (msg.cursize - msg.readcount == 4 && msg.data[msg.readcount] == 0xAA,
		"#14 reassembled payload intact after stale reset");

	Netchan_FreeKPX (&rx);
	CHECK (rx.kpx_magic == 0 && rx.kpx_frag_recv_buf == NULL, "Netchan_FreeKPX clears kpx_magic and buffers");
}

/*
==============================================================================
9. STEP 7 FALLBACKS (LAYOUT, DL FILTER, STEALTH DOORS, AUTOBAL), AUTORECORD & DISPATCH
==============================================================================
*/
static void test_step7_misc_and_dispatch (void)
{
	const sv_codec_t *stock = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
	const sv_codec_t *mh    = SV_Codec_Get (SV_CODEC_LEGACY_MH);
	const sv_codec_t *kpx32 = SV_Codec_Get (SV_CODEC_KPX1_P32);
	const sv_codec_t *kpx33 = SV_Codec_Get (SV_CODEC_KPX1_P33);
	client_t cl;
	edict_t edicts[8];
	game_export_t mock_ge;

	/* Layout clamp */
	CHECK (stock->clamp_layout (NULL, 4096) == 1024, "legacy stock hard-clamps layout to 1024B");
	CHECK (mh->clamp_layout (NULL, 4096) == 1024, "legacy MH hard-clamps layout to 1024B");
	CHECK (kpx32->clamp_layout (NULL, 1400) == 1350, "kpx1-p32 clamps layout to 1350B");
	CHECK (kpx33->clamp_layout (NULL, KPX_MAX_MSGLEN) == KPX_MAX_LAYOUT, "kpx1-p33 allows KPX_MAX_LAYOUT");

	/* Download configstring filter: hide .ogg/.mp3 and @moddir from legacy */
	memset (&cl, 0, sizeof(cl));
	CHECK (stock->filter_dl_configstring (&cl, "music/track01.ogg") == false, "legacy hides .ogg");
	CHECK (stock->filter_dl_configstring (&cl, "sound/MUSIC.MP3") == false, "legacy hides .MP3");
	CHECK (stock->filter_dl_configstring (&cl, "@kpx/pak0.pak") == false, "legacy hides @moddir");
	CHECK (stock->filter_dl_configstring (&cl, "sound/doors/dr1_strt.wav") == true, "legacy allows .wav");
	cl.has_modstack = true;
	CHECK (kpx32->filter_dl_configstring (&cl, "music/track01.ogg") == true, "kpx1 allows .ogg");
	CHECK (kpx32->filter_dl_configstring (&cl, "@kpx/pak0.pak") == true, "kpx1 allows @moddir");

	/* Stealth-door fallback -> attenuated unicast svc_sound (0 centerprint) */
	memset (&mock_ge, 0, sizeof(mock_ge));
	memset (edicts, 0, sizeof(edicts));
	edicts[1].inuse = true;
	edicts[5].inuse = true;
	VectorSet (edicts[1].s.origin, 0.0f, 0.0f, 0.0f);
	VectorSet (edicts[5].s.origin, 64.0f, 0.0f, 0.0f);
	mock_ge.edicts = edicts;
	mock_ge.edict_size = (int)sizeof(edict_t);
	mock_ge.num_edicts = 8;
	ge = &mock_ge;

	memset (&cl, 0, sizeof(cl));
	cl.state = cs_spawned;
	cl.edict = &edicts[1];
	reset_captures ();
	CHECK (stock->handle_filtered_kpx_patch (&cl, "\x7fp sndofs 5 1 12 1.0 1.0 250\n") == true,
		"legacy handles stealth-door sndofs patch");
	CHECK (cap_sound_calls == 1 && cap_sound_idx == 12 && cap_sound_vol_byte == 153,
		"stealth-door fallback emits attenuated unicast svc_sound (0.6 * 255 = 153)");
	CHECK (cap_centerprint_calls == 0, "stealth-door fallback emits 0 svc_centerprint");

	/* Auto-balance fallback -> PRINT_HIGH text (0 centerprint) */
	reset_captures ();
	CHECK (stock->handle_filtered_kpx_patch (&cl, "\x7fp autobal 1 Dragons\n") == true,
		"legacy handles autobal patch");
	CHECK (cap_client_prints == 1 && cap_client_print_level == PRINT_HIGH,
		"autobal fallback uses PRINT_HIGH");
	CHECK (strstr (cap_client_print_buf, "Dragons") != NULL,
		"autobal fallback mentions assigned team name");
	CHECK (cap_centerprint_calls == 0, "autobal fallback emits 0 svc_centerprint");
	ge = NULL;

	/* Unified sv_autorecord float semantics */
	CHECK (SV_AutoRecordEffectiveCap (0.0f, 50) == 0, "sv_autorecord 0 -> disabled (0)");
	CHECK (SV_AutoRecordEffectiveCap (-1.0f, 50) == -1, "sv_autorecord -1 -> unlimited (-1)");
	CHECK (SV_AutoRecordEffectiveCap (1.0f, 50) == 50, "sv_autorecord 1 -> honors sv_autorecord_max (50)");
	CHECK (SV_AutoRecordEffectiveCap (1.0f, 0) == 50, "sv_autorecord 1 with max=0 -> fallback 50");
	CHECK (SV_AutoRecordEffectiveCap (25.0f, 50) == 25, "sv_autorecord 25 -> direct cap 25");

	/* SV_Codec_SelectForClient dispatch matrix */
	memset (&cl, 0, sizeof(cl));
	cl.protocol = PROTOCOL_ORIGINAL;
	CHECK (SV_Codec_SelectForClient (&cl)->id == SV_CODEC_LEGACY_STOCK, "stock 1.21 -> SV_CODEC_LEGACY_STOCK");
	cl.patched = 4;
	CHECK (SV_Codec_SelectForClient (&cl)->id == SV_CODEC_LEGACY_MH, "MH patched>=4 -> SV_CODEC_LEGACY_MH");
	cl.patched = 0;
	cl.has_xdownload = true;
	CHECK (SV_Codec_SelectForClient (&cl)->id == SV_CODEC_LEGACY_MH, "SilentDuck has_xdownload -> SV_CODEC_LEGACY_MH");
	cl.has_kpxopts = true;
	CHECK (SV_Codec_SelectForClient (&cl)->id == SV_CODEC_KPX1_P32, "KPX P32 has_kpxopts -> SV_CODEC_KPX1_P32");
	cl.protocol = PROTOCOL_KPX;
	CHECK (SV_Codec_SelectForClient (&cl)->id == SV_CODEC_KPX1_P33, "KPX P33 -> SV_CODEC_KPX1_P33");
	cl.protocol = PROTOCOL_KPNP;
	CHECK (SV_Codec_SelectForClient (&cl)->id == SV_CODEC_KPNP
		&& SV_Codec_Get (SV_CODEC_KPNP)->wire_protocol == PROTOCOL_KPNP,
		"KPNP v1 -> SV_CODEC_KPNP");
}

/*
==============================================================================
10. CONNECTED-CLIENT GAMEMAP TRANSITIONS (P32<->P33) & Netchan_FreeKPX HARDENING
==============================================================================
*/
static void cleanup_test_client (client_t *cl)
{
	if (cl->messageListData) { Z_Free (cl->messageListData); cl->messageListData = NULL; }
	if (cl->entities)        { Z_Free (cl->entities);        cl->entities = NULL; }
	cl->lastlines = NULL;
	if (cl->entity_state)    { Z_Free (cl->entity_state);    cl->entity_state = NULL; }
	cl->entity_state_count = 0;
	Netchan_FreeKPX (&cl->netchan);
}

static void test_gamemap_p32_p33_transitions (void)
{
	client_t cl, cl_modonline;
	netadr_t adr;
	char reject[256];
	entity_state_t *baselines_map1 = NULL;
	entity_state_t *baselines_map2 = NULL;
	byte test_msg_bytes[42];
	byte test_rel_bytes[28];
	int i;

	memset (&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.port = 27901;

	/* ---- 10a. P32 -> P32 (including has_varfps ring resize) ---- */
	memset (&sv, 0, sizeof(sv));
	KPX_CapsInitStock (&sv.kpx_caps);
	sv.kpx_active = false;
	sv.kpx_baselines = NULL;

	memset (&cl, 0, sizeof(cl));
	cl.protocol = PROTOCOL_ORIGINAL;
	cl.has_kpxopts = true;
	cl.kpx_capable = true;
	cl.has_varfps = false;
	cl.codec = SV_Codec_SelectForClient (&cl);
	Netchan_Setup (NS_SERVER, &cl.netchan, &adr, PROTOCOL_ORIGINAL, 1234, 0);

	CHECK (SV_TransitionClientProtocol (&cl, false, "", "kpdm1", 0, 0, 0, reject, sizeof(reject)) == true,
		"P32->P32 transition allowed");
	SV_EnsureClientBuffers (&cl);
	CHECK (cl.protocol == PROTOCOL_ORIGINAL && cl.codec->id == SV_CODEC_KPX1_P32, "P32->P32 stays KPX1 P32");
	CHECK (cl.num_entities == UPDATE_BACKUP * 256 && cl.lastlines == cl.entities + cl.num_entities,
		"KPX P32 Wave 2 A3.1 ring = UPDATE_BACKUP*256 (4096) and lastlines at tail");
	CHECK (cl.entity_state_count == MAX_EDICTS, "P32 entity_state_count == 2048");

	/* Flip KPXNET_RING64 -> SV_EnsureClientBuffers resizes ring to 8192 cleanly */
	cl.has_varfps = true;
	cl.kpxnet_active = KPXNET_RING64;
	SV_EnsureClientBuffers (&cl);
	CHECK (cl.num_entities == KPX_UPDATE_BACKUP_MAX * 128 && cl.lastlines == cl.entities + cl.num_entities,
		"KPX P32 RING64 resizes ring to KPX_UPDATE_BACKUP_MAX*128 (8192) cleanly");
	cl.kpxnet_active = 0;

	/* ---- 10b. P32 -> P33 Rejection for non-Full-KPX client (has_kpxopts=1, kpx_capable=0) ---- */
	memset (&cl_modonline, 0, sizeof(cl_modonline));
	cl_modonline.protocol = PROTOCOL_ORIGINAL;
	cl_modonline.has_kpxopts = true;
	cl_modonline.kpx_capable = false;
	cl_modonline.codec = SV_Codec_SelectForClient (&cl_modonline);
	reject[0] = 0;
	CHECK (SV_TransitionClientProtocol (&cl_modonline, true, "QBSP v38", "mega_qbsp", 0, 0, 0, reject, sizeof(reject)) == false,
		"P32->P33 rejects KPX Modern-Online client (kpx_capable=false)");
	CHECK (strstr (reject, KPX_UPDATE_SITE_URL) != NULL, "rejection cites KPX URL");

	/* ---- 10c. P32 -> P33 Promotion for Full-KPX client (kpx_capable=1) ---- */
	KPX_CapsInitExtended (&sv.kpx_caps);
	sv.kpx_active = true;
	baselines_map1 = (entity_state_t *)calloc (sv.kpx_caps.max_edicts, sizeof(entity_state_t));
	CHECK (baselines_map1 != NULL, "allocated Map 1 P33 kpx_baselines (16384 edicts)");
	sv.kpx_baselines = baselines_map1;
	cl.next_entities = 999;

	CHECK (SV_TransitionClientProtocol (&cl, true, "QBSP v38", "mega_qbsp", 0, 0, 0, reject, sizeof(reject)) == true,
		"P32->P33 transition succeeds for kpx_capable client");
	SV_EnsureClientBuffers (&cl);
	CHECK (cl.protocol == PROTOCOL_KPX && cl.netchan.protocol == PROTOCOL_KPX,
		"P32->P33 upgrades cl.protocol and netchan.protocol to PROTOCOL_KPX");
	CHECK (cl.codec->id == SV_CODEC_KPX1_P33, "P32->P33 switches codec to SV_CODEC_KPX1_P33");
	CHECK (cl.netchan.kpx_magic == KPX_NETCHAN_MAGIC && cl.netchan.kpx_frag_enabled == true,
		"P32->P33 enables KPX netchan");
	CHECK (cl.num_entities == KPX_P33_CLIENT_ENTITIES && cl.next_entities == 0,
		"P32->P33 allocates 8192-entry ring and resets next_entities");
	CHECK (cl.lastlines == baselines_map1, "P32->P33 binds lastlines to sv.kpx_baselines (no heap overflow)");
	CHECK (cl.entity_state_count == (int)sv.kpx_caps.max_edicts, "P32->P33 resizes entity_state to 16384");
	/* Simulate SV_CreateBaseline memset across full 16384 edicts */
	memset (cl.lastlines, 0x5A, (size_t)sv.kpx_caps.max_edicts * sizeof(entity_state_t));

	/* ---- 10d. P33 -> P33 gamemap: sv.kpx_baselines reallocated -> cl.lastlines MUST refresh (no UAF!) ---- */
	free (baselines_map1);
	baselines_map1 = NULL;
	baselines_map2 = (entity_state_t *)calloc (sv.kpx_caps.max_edicts, sizeof(entity_state_t));
	CHECK (baselines_map2 != NULL, "allocated Map 2 P33 kpx_baselines");
	sv.kpx_baselines = baselines_map2;

	CHECK (SV_TransitionClientProtocol (&cl, true, "QBSP v38", "mega_qbsp2", 0, 0, 0, reject, sizeof(reject)) == true,
		"P33->P33 transition succeeds");
	SV_EnsureClientBuffers (&cl);
	CHECK (cl.lastlines == baselines_map2, "P33->P33 refreshes cl.lastlines to new sv.kpx_baselines (0 UAF)");
	memset (cl.lastlines, 0, (size_t)sv.kpx_caps.max_edicts * sizeof(entity_state_t));

	/* ---- 10e. P33 -> P32 Live Downgrade: net_message rebind + payload preservation + 1390 limits ---- */
	for (i = 0; i < (int)sizeof(test_msg_bytes); i++) test_msg_bytes[i] = (byte)(0x10 + i);
	for (i = 0; i < (int)sizeof(test_rel_bytes); i++) test_rel_bytes[i] = (byte)(0x80 + i);
	memcpy (cl.netchan.kpx_message_buf, test_msg_bytes, sizeof(test_msg_bytes));
	cl.netchan.message.data = cl.netchan.kpx_message_buf;
	cl.netchan.message.cursize = (int)sizeof(test_msg_bytes);
	memcpy (cl.netchan.kpx_reliable_buf, test_rel_bytes, sizeof(test_rel_bytes));
	cl.netchan.reliable_length = (int)sizeof(test_rel_bytes);

	/* Point net_message into kpx_frag_recv_buf to test safe rebind before Netchan_FreeKPX */
	memcpy (cl.netchan.kpx_frag_recv_buf, "ABnew\n", 6);
	net_message.data = cl.netchan.kpx_frag_recv_buf;
	net_message.maxsize = (int)sv.kpx_caps.max_msglen;
	net_message.buffsize = (int)sv.kpx_caps.max_msglen;
	net_message.cursize = 6;
	net_message.readcount = 2;

	free (baselines_map2);
	baselines_map2 = NULL;
	KPX_CapsInitStock (&sv.kpx_caps);
	sv.kpx_active = false;
	sv.kpx_baselines = NULL;
	cl.next_entities = 5000;

	CHECK (SV_TransitionClientProtocol (&cl, false, "", "kpdm1", 0, 0, 0, reject, sizeof(reject)) == true,
		"P33->P32 downgrade succeeds");
	SV_EnsureClientBuffers (&cl);
	CHECK (net_message.data == net_message_buffer && net_message.cursize == 6 && net_message.readcount == 2
		&& memcmp (net_message.data, "ABnew\n", 6) == 0,
		"P33->P32 safely rebinds net_message into net_message_buffer before freeing kpx_frag_recv_buf");
	CHECK (cl.protocol == PROTOCOL_ORIGINAL && cl.netchan.protocol == PROTOCOL_ORIGINAL,
		"P33->P32 restores PROTOCOL_ORIGINAL");
	CHECK (cl.codec->id == SV_CODEC_KPX1_P32, "P33->P32 selects SV_CODEC_KPX1_P32");
	CHECK (cl.netchan.kpx_magic == 0 && cl.netchan.kpx_frag_enabled == false,
		"P33->P32 frees KPX netchan buffers");
	CHECK (cl.netchan.message.data == cl.netchan.message_buf
		&& cl.netchan.message.maxsize == 1390 && cl.netchan.message.buffsize == 1390,
		"Netchan_FreeKPX restores maxsize=buffsize=1390 (MAX_USABLEMSG)");
	CHECK (cl.netchan.message.cursize == (int)sizeof(test_msg_bytes)
		&& memcmp (cl.netchan.message_buf, test_msg_bytes, sizeof(test_msg_bytes)) == 0,
		"Netchan_FreeKPX preserves <=1390B message payload on live downgrade");
	CHECK (cl.netchan.reliable_length == (int)sizeof(test_rel_bytes)
		&& memcmp (cl.netchan.reliable_buf, test_rel_bytes, sizeof(test_rel_bytes)) == 0,
		"Netchan_FreeKPX preserves <=1390B reliable_buf payload on live downgrade");
	CHECK (cl.lastlines == cl.entities + cl.num_entities && cl.entity_state_count == MAX_EDICTS && cl.next_entities == 0,
		"P33->P32 reallocates P32 entities/lastlines/entity_state(2048) and resets ring cursor");

	/* ---- 10f. Netchan_FreeKPX oversized (>1390B) live payload guard ---- */
	CHECK (Netchan_EnableKPX (&cl.netchan, KPX_MAX_MSGLEN) == true, "re-enable KPX for oversize downgrade test");
	cl.netchan.message.cursize = 2000;
	cl.netchan.reliable_length = 2000;
	Netchan_FreeKPX (&cl.netchan);
	CHECK (cl.netchan.message.cursize == 0 && cl.netchan.reliable_length == 0
		&& cl.netchan.message.maxsize == 1390 && cl.netchan.message.buffsize == 1390,
		"Netchan_FreeKPX clears >1390B payloads cleanly instead of overflowing P32 buffers");

	cleanup_test_client (&cl);
}

/*
==============================================================================
11. SetLevelMode EDICT TABLE REALLOCATION (2048 <-> 16384) REBIND SAFETY
==============================================================================
*/
static void test_set_level_mode_edict_rebind (void)
{
	const int		mc = 8;
	client_t		clients[8];
	game_export_t	mock_ge;
	edict_t			*pool_p32 = NULL;
	edict_t			*pool_p33 = NULL;
	edict_t			*pool_p32_2 = NULL;
	client_t		*saved_clients = svs.clients;
	game_export_t	*saved_ge = ge;
	int				saved_mc = s_maxcl_cvar.intvalue;
	int				i;

	memset (clients, 0, sizeof(clients));
	memset (&mock_ge, 0, sizeof(mock_ge));

	pool_p32 = (edict_t *)calloc (MAX_EDICTS, sizeof(edict_t));
	CHECK (pool_p32 != NULL, "allocated initial 2048-edict P32 g_edicts pool");
	mock_ge.edicts = pool_p32;
	mock_ge.edict_size = (int)sizeof(edict_t);
	mock_ge.max_edicts = MAX_EDICTS;
	mock_ge.num_edicts = mc + 1;

	svs.clients = clients;
	ge = &mock_ge;
	s_maxcl_cvar.intvalue = mc;

	/* Initial P32 binding */
	SV_RebindClientEdicts ();
	for (i = 0; i < mc; i++)
	{
		CHECK (clients[i].edict == &pool_p32[i + 1], "initial P32 client edict bound to pool_p32[i+1]");
		CHECK (clients[i].edict->s.number == i + 1, "initial P32 client edict->s.number == i+1");
	}

	/* Simulate SetLevelMode(true): reallocate g_edicts 2048 -> 16384 and poison/free old pool */
	pool_p33 = (edict_t *)calloc (KPX_DEFAULT_MAX_EDICTS, sizeof(edict_t));
	CHECK (pool_p33 != NULL && pool_p33 != pool_p32, "allocated 16384-edict P33 g_edicts pool");
	memset (pool_p32, 0xDD, MAX_EDICTS * sizeof(edict_t));
	free (pool_p32);
	pool_p32 = NULL;

	mock_ge.edicts = pool_p33;
	mock_ge.max_edicts = KPX_DEFAULT_MAX_EDICTS;

	SV_RebindClientEdicts ();
	for (i = 0; i < mc; i++)
	{
		CHECK (clients[i].edict == &pool_p33[i + 1], "P32->P33 SetLevelMode rebinds svs.clients[i].edict to pool_p33[i+1]");
		CHECK (clients[i].edict->s.number == i + 1, "P32->P33 SetLevelMode restores edict->s.number == i+1");
	}

	/* Simulate SetLevelMode(false): downgrade g_edicts 16384 -> 2048 and poison/free P33 pool */
	pool_p32_2 = (edict_t *)calloc (MAX_EDICTS, sizeof(edict_t));
	CHECK (pool_p32_2 != NULL && pool_p32_2 != pool_p33, "allocated fresh 2048-edict P32 g_edicts pool");
	memset (pool_p33, 0xDD, KPX_DEFAULT_MAX_EDICTS * sizeof(edict_t));
	free (pool_p33);
	pool_p33 = NULL;

	mock_ge.edicts = pool_p32_2;
	mock_ge.max_edicts = MAX_EDICTS;

	SV_RebindClientEdicts ();
	for (i = 0; i < mc; i++)
	{
		CHECK (clients[i].edict == &pool_p32_2[i + 1], "P33->P32 SetLevelMode rebinds svs.clients[i].edict to pool_p32_2[i+1]");
		CHECK (clients[i].edict->s.number == i + 1, "P33->P32 SetLevelMode restores edict->s.number == i+1");
	}

	free (pool_p32_2);
	svs.clients = saved_clients;
	ge = saved_ge;
	s_maxcl_cvar.intvalue = saved_mc;
}

/*
==============================================================================
12. KPXNET_MOVERS (svc_movers opcode 31): full-tick tracking, quantization & stop TTL
==============================================================================
*/
static void test_kpxnet_movers_contract (void)
{
	edict_t			*pool = NULL;
	byte			dummy_gclient[64];
	byte			dummy_es[64];
	game_export_t	mock_ge;
	game_export_t	*saved_ge = ge;
	cvar_t			*saved_fps = sv_fps;
	cvar_t			fps40;
	client_t		cl;
	entity_state_t	ent_ring[128];
	byte			wire[256];
	sizebuf_t		msg;
	int				framenum;
	int				t;

	memset (&dummy_gclient, 0, sizeof(dummy_gclient));
	memset (dummy_es, 0, sizeof(dummy_es));
	memset (&mock_ge, 0, sizeof(mock_ge));
	memset (&fps40, 0, sizeof(fps40));
	memset (&cl, 0, sizeof(cl));
	memset (ent_ring, 0, sizeof(ent_ring));

	fps40.intvalue = 40;
	fps40.value = 40.0f;
	sv_fps = &fps40;

	pool = (edict_t *)calloc (32, sizeof(edict_t));
	CHECK (pool != NULL, "movers test allocated edict pool");
	mock_ge.edicts = pool;
	mock_ge.edict_size = (int)sizeof(edict_t);
	mock_ge.num_edicts = 16;
	mock_ge.max_edicts = 32;
	ge = &mock_ge;

	sv.state = ss_game;
	svs.spawncount = 77;
	sv.framenum = 100;
	sv.randomframe = 0;
	SV_ResetMoverTrack ();

	/* ent 10: linear lift (+200 u/s Z -> +5u per 25ms tick); ent 11: rotating platform (+90 deg/s yaw -> +2.25 deg/tick)
	 * ent 12: stationary SOLID_BSP; ent 13: moving SOLID_BBOX (must be excluded) */
	pool[10].inuse = true; pool[10].solid = SOLID_BSP; pool[10].s.number = 10; pool[10].s.modelindex = 2; pool[10].s.solid = 31;
	pool[11].inuse = true; pool[11].solid = SOLID_BSP; pool[11].s.number = 11; pool[11].s.modelindex = 3; pool[11].s.solid = 31;
	pool[12].inuse = true; pool[12].solid = SOLID_BSP; pool[12].s.number = 12; pool[12].s.modelindex = 4; pool[12].s.solid = 31;
	pool[13].inuse = true; pool[13].solid = SOLID_BBOX; pool[13].s.number = 13; pool[13].s.modelindex = 5; pool[13].s.solid = 100;

	/* Tick 100: seed initial poses */
	SV_UpdateMoverTrack ();

	/* Tick 101: advance movers */
	sv.framenum = 101;
	pool[10].s.origin[2] = 5.0f;
	pool[11].s.angles[1] = 2.25f;
	pool[13].s.origin[0] = 10.0f;
	SV_UpdateMoverTrack ();

	cl.protocol = PROTOCOL_ORIGINAL;
	cl.kpxnet_active = KPXNET_MOVERS;
	cl.framediv = 1;
	cl.entities = ent_ring;
	cl.num_entities = 128;
	pool[1].inuse = true;
	pool[1].client = (struct gclient_s *)dummy_gclient;
	cl.edict = &pool[1];
	cl.entity_state = (struct cl_entity_state_s *)dummy_es;
	cl.netchan.message.buffsize = 1390;
	cl.netchan.message.cursize = 0;
	cl.netchan.reliable_length = 0;
	framenum = sv.randomframe + sv.framenum / cl.framediv;
	cl.frames[framenum & UPDATE_MASK].first_entity = 0;
	cl.frames[framenum & UPDATE_MASK].num_entities = 4;
	ent_ring[0] = pool[10].s;
	ent_ring[1] = pool[11].s;
	ent_ring[2] = pool[12].s;
	ent_ring[3] = pool[13].s;

	/* Verify negotiated client receives exact svc_movers payload for ents 10 & 11 only */
	SZ_Init (&msg, wire, sizeof(wire));
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 6 + (3 + 6) + (3 + 6), "svc_movers exact wire length (6 header + 2x9 entries = 24B)");
	CHECK (wire[0] == svc_movers, "wire[0] == svc_movers (31)");
	CHECK (wire[5] == 2, "svc_movers emits exactly 2 active SOLID_BSP movers (excludes stationary & SOLID_BBOX)");
	{
		sizebuf_t rb;
		int rframe, rcnt, e0, f0, vx0, vy0, vz0, e1, f1, ax1, ay1, az1;
		SZ_Init (&rb, wire, msg.cursize);
		rb.cursize = msg.cursize;
		rb.readcount = 1;
		rframe = MSG_ReadLong (&rb);
		rcnt = MSG_ReadByte (&rb);
		e0 = (unsigned short)MSG_ReadShort (&rb);
		f0 = MSG_ReadByte (&rb);
		vx0 = (short)MSG_ReadShort (&rb);
		vy0 = (short)MSG_ReadShort (&rb);
		vz0 = (short)MSG_ReadShort (&rb);
		e1 = (unsigned short)MSG_ReadShort (&rb);
		f1 = MSG_ReadByte (&rb);
		ax1 = (short)MSG_ReadShort (&rb);
		ay1 = (short)MSG_ReadShort (&rb);
		az1 = (short)MSG_ReadShort (&rb);
		CHECK (rframe == framenum && rcnt == 2, "svc_movers header frame and count match");
		CHECK (e0 == 10 && f0 == KPX_MOVER_LINEAR && vx0 == 0 && vy0 == 0 && vz0 == 800,
			   "ent 10 linear +200 u/s quantizes cleanly to +800 (1/4 u/s)");
		CHECK (e1 == 11 && f1 == KPX_MOVER_ANGULAR && ax1 == 0 && ay1 == 1440 && az1 == 0,
			   "ent 11 angular +90 deg/s quantizes cleanly to +1440 (1/16 deg/s)");
	}

	/* Verify non-negotiated and KPNP clients get 0 bytes */
	cl.kpxnet_active = 0;
	SZ_Init (&msg, wire, sizeof(wire));
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 0, "unnegotiated client receives 0 svc_movers bytes");

	cl.kpxnet_active = KPXNET_MOVERS;
	cl.protocol = PROTOCOL_KPNP;
	SZ_Init (&msg, wire, sizeof(wire));
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 0, "PROTOCOL_KPNP client receives 0 svc_movers bytes");
	cl.protocol = PROTOCOL_ORIGINAL;

	/* Verify overflow guard skips writing when packet is nearly full */
	SZ_Init (&msg, wire, 20);
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 0 && !msg.overflowed, "near-full packet guard avoids overflow cleanly");

	/* Carbon MUST-FIX #1 regression: post-SV_WriteReliableMessages MTU budget guard */
	cl.netchan.message.buffsize = 1390;
	cl.netchan.message.cursize = 825; /* newly packed reliable burst */
	SZ_Init (&msg, wire, sizeof(wire));
	msg.maxsize = 1360; /* stale pre-reliable maxsize */
	msg.cursize = 560;  /* 825 + 560 = 1385 -> only 5B left in 1390B MTU! */
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 560 && !msg.overflowed,
		   "post-reliable MTU guard suppresses svc_movers when reliable+unreliable approaches 1390B");
	cl.netchan.message.cursize = 0;

	/* Carbon SHOULD-FIX #5 regression: same-tick edict modelindex reuse must NOT synthesize velocity spike */
	sv.framenum = 102;
	pool[10].s.modelindex = 9; /* reused slot with different bmodel */
	pool[10].s.origin[2] = 500.0f;
	SV_UpdateMoverTrack ();
	framenum = sv.randomframe + sv.framenum / cl.framediv;
	cl.frames[framenum & UPDATE_MASK].first_entity = 0;
	cl.frames[framenum & UPDATE_MASK].num_entities = 4;
	ent_ring[0] = pool[10].s;
	ent_ring[1] = pool[11].s;
	SZ_Init (&msg, wire, sizeof(wire));
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 6 + 3 && wire[0] == svc_movers && wire[5] == 1 && wire[6] == 11 && wire[8] == KPX_MOVER_STOPPED,
		   "modelindex reuse resets mover slot cleanly (no velocity spike) while ent 11 emits KPX_MOVER_STOPPED");

	/* Re-seed ent 10 and move both on tick 103, then stop both on tick 104 */
	sv.framenum = 103;
	pool[10].s.origin[2] = 505.0f;
	pool[11].s.angles[1] = 4.50f;
	SV_UpdateMoverTrack ();

	/* Tick 104: movers stop -> immediate KPX_MOVER_STOPPED signal (3B per mover, no vel payload) */
	sv.framenum = 104;
	SV_UpdateMoverTrack ();
	framenum = sv.randomframe + sv.framenum / cl.framediv;
	cl.frames[framenum & UPDATE_MASK].first_entity = 0;
	cl.frames[framenum & UPDATE_MASK].num_entities = 4;
	SZ_Init (&msg, wire, sizeof(wire));
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 6 + 3 + 3 && wire[0] == svc_movers && wire[5] == 2 && wire[8] == KPX_MOVER_STOPPED && wire[11] == KPX_MOVER_STOPPED,
		   "stopped movers emit compact KPX_MOVER_STOPPED immediately on stop tick");

	/* Drain stop_ttl ticks (8 ticks at 40Hz) -> verify silence afterwards */
	for (t = 0; t < 10; t++)
	{
		sv.framenum++;
		SV_UpdateMoverTrack ();
	}
	framenum = sv.randomframe + sv.framenum / cl.framediv;
	cl.frames[framenum & UPDATE_MASK].first_entity = 0;
	cl.frames[framenum & UPDATE_MASK].num_entities = 4;
	SZ_Init (&msg, wire, sizeof(wire));
	SV_WriteMoversForClient (&cl, &msg);
	CHECK (msg.cursize == 0, "stationary movers emit 0 bytes once stop_ttl expires");

	SV_ResetMoverTrack ();
	free (pool);
	ge = saved_ge;
	sv_fps = saved_fps;
}

static void test_legacy_crash_skin_translation (void)
{
	const sv_codec_t *stock = SV_Codec_Get (SV_CODEC_LEGACY_STOCK);
	const sv_codec_t *mh    = SV_Codec_Get (SV_CODEC_LEGACY_MH);
	const sv_codec_t *kpx32 = SV_Codec_Get (SV_CODEC_KPX1_P32);
	const sv_codec_t *kpx33 = SV_Codec_Get (SV_CODEC_KPX1_P33);
	const sv_codec_t *kpnp  = SV_Codec_Get (SV_CODEC_KPNP);
	client_t cl;
	char out[MAX_QPATH];

	memset (&cl, 0, sizeof(cl));

	CHECK (stock->translate_playerskin != NULL && mh->translate_playerskin != NULL,
		"legacy codecs expose translate_playerskin");
	CHECK (kpx32->translate_playerskin == NULL && kpx33->translate_playerskin == NULL && kpnp->translate_playerskin == NULL,
		"KPX and KPNP codecs keep canonical csq/cmf skins untranslated");

	/* Crash Squad (Team 1): csq csq -> 056 057 across thug, bitch, runt */
	CHECK (stock->translate_playerskin (&cl, true, "elfor\\male_thug/hlk csq csq 0000", out, sizeof(out))
		&& strcmp (out, "elfor\\male_thug/hlk 056 057 0000") == 0,
		"thug csq csq translates to 056 057 on Crash");
	CHECK (mh->translate_playerskin (&cl, true, "Player\\female_chick/001 csq csq 0000", out, sizeof(out))
		&& strcmp (out, "Player\\female_chick/001 056 057 0000") == 0,
		"female_chick csq csq translates to 056 057 on Crash");
	CHECK (mh->translate_playerskin (&cl, true, "+ward\\male_runt/cgf csq csq 0", out, sizeof(out))
		&& strcmp (out, "+ward\\male_runt/cgf 056 057 0") == 0,
		"male_runt csq csq translates to 056 057 on Crash");

	/* Crenshaw Mafia (Team 2): cmf cmf -> 031 031 across thug, bitch, runt */
	CHECK (stock->translate_playerskin (&cl, true, ")TPA(yakumo\\male_thug/009 cmf cmf 0000", out, sizeof(out))
		&& strcmp (out, ")TPA(yakumo\\male_thug/009 031 031 0000") == 0,
		"thug cmf cmf translates to 031 031 on Crash");
	CHECK (mh->translate_playerskin (&cl, true, "Player\\female_chick/002 cmf cmf", out, sizeof(out))
		&& strcmp (out, "Player\\female_chick/002 031 031") == 0,
		"female_chick cmf cmf without extras translates to 031 031 on Crash");
	CHECK (mh->translate_playerskin (&cl, true, "Bot\\male_runt/003 cmf cmf 0000", out, sizeof(out))
		&& strcmp (out, "Bot\\male_runt/003 031 031 0000") == 0,
		"male_runt cmf cmf translates to 031 031 on Crash");

	/* Non-Crash servers, VIP, empty strings, and unrelated skins stay untouched */
	CHECK (!stock->translate_playerskin (&cl, false, "elfor\\male_thug/hlk csq csq 0000", out, sizeof(out)),
		"non-Crash server does NOT rewrite csq csq");
	CHECK (!mh->translate_playerskin (&cl, true, "VIP\\male_vip/001 056 057 0000", out, sizeof(out)),
		"Crash VIP skin stays untouched");
	CHECK (!mh->translate_playerskin (&cl, true, "", out, sizeof(out)),
		"empty playerskin stays untouched");
	CHECK (!mh->translate_playerskin (&cl, true, "elfor\\male_thug/hlk csq csq 0000", out, 10),
		"tiny output buffer rejected safely");

	/* Download-list filter helper for unused Crash unique TGAs on legacy clients */
	CHECK (SV_Legacy_IsCrashUniqueSkinDlPath ("models/actors/thug/body_csq.tga")
		&& SV_Legacy_IsCrashUniqueSkinDlPath ("models/actors/bitch/legs_cmf.tga")
		&& SV_Legacy_IsCrashUniqueSkinDlPath ("models/actors/runt/body_csq.tga"),
		"identifies Crash unique actor skin download paths");
	CHECK (!SV_Legacy_IsCrashUniqueSkinDlPath ("pak1.pak")
		&& !SV_Legacy_IsCrashUniqueSkinDlPath ("pak2.pak")
		&& !SV_Legacy_IsCrashUniqueSkinDlPath ("readme.txt")
		&& !SV_Legacy_IsCrashUniqueSkinDlPath ("models/actors/thug/head_hlk.tga"),
		"preserves paks, readme, and head skins for legacy Crash clients");
}

int main (void)
{
	if (setjmp (abortframe))
	{
		fprintf (stderr, "test_kpx_contract: UNEXPECTED Com_Error\n");
		return 1;
	}

	Z_TagMalloc = z_tagmalloc_stub;
	Z_Free = z_free_stub;
	kp_extlimits_world = &s_extworld;
	kp_extlimits_game = &s_extgame;
	Swap_Init ();
	SZ_Init (&msgbuff, message_buff, sizeof(message_buff));
	Netchan_Init ();

	test_kpx_sync_opts_lockstep ();
	test_step7_killer_stats ();
	test_step7_te_splash_fallback ();
	test_step7_rf2_and_scale ();
	test_version_prefix_abi ();
	test_p32_p33_sizing_and_compat ();
	test_idle_policy_and_cache_purge ();
	test_netchan_frag_hardening ();
	test_step7_misc_and_dispatch ();
	test_gamemap_p32_p33_transitions ();
	test_set_level_mode_edict_rebind ();
	test_kpxnet_movers_contract ();
	test_legacy_crash_skin_translation ();

	printf ("test_kpx_contract: %d checks, %d failures\n", g_checks, g_fails);
	return g_fails ? 1 : 0;
}
