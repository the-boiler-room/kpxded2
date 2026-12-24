/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// sv_security.h -- server input validation, stateless challenges & anti-DoS

#ifndef SV_SECURITY_H
#define SV_SECURITY_H

typedef enum
{
	SV_OOB_STATUS = 0,
	SV_OOB_INFO,
	SV_OOB_CHALLENGE
} sv_oob_type_t;

typedef enum
{
	SV_RCON_FAIL_REPLY = 0,		/* send "Bad rcon_password.\n" and log */
	SV_RCON_FAIL_QUIET,			/* log only (suppress reply packet to prevent reflection) */
	SV_RCON_FAIL_BLOCKED		/* silently drop (IP temporarily blocked from rcon) */
} sv_rcon_fail_action_t;

/* Security cvars */
extern cvar_t *sv_ghost_name_timeout;
extern cvar_t *sv_connect_timeout;
extern cvar_t *sv_handshake_timeout;
extern cvar_t *sv_spawn_timeout;
extern cvar_t *sv_download_stall_timeout;
extern cvar_t *sv_max_pending_per_ip;
extern cvar_t *sv_oob_max_kbps;
extern cvar_t *sv_max_connects_per_frame;
extern cvar_t *sv_blackhole_ttl;
extern cvar_t *sv_rcon_whitelist;

/* Initialization */
void SV_Sec_Init (void);

/* Input & path validation */
qboolean SV_ConstTimeStrEqual (const char *input, const char *secret);
qboolean SV_IsSafeRelPath (const char *path, qboolean allow_subdirs);
void SV_SanitizeFormatString (char *s);

/* OS CSPRNG & stateless SipHash-2-4 challenges */
void SV_Sec_RandomBytes (byte *out, size_t len);
uint32 SV_Sec_RandomU32 (void);
uint32 SV_Sec_MakeChallenge (const netadr_t *adr);
qboolean SV_Sec_VerifyChallenge (const netadr_t *adr, uint32 challenge);

/* NAT/whitelist/active-player helpers */
qboolean SV_Sec_IsWhiteholed (const netadr_t *adr);
qboolean SV_Sec_HasSpawnedOnIP (const netadr_t *adr, const netadr_t *exclude_exact);
int SV_Sec_EffectiveMaxPendingPerIP (void);

/* Per-IP OOB & RCON token buckets */
qboolean SV_Sec_AllowOOB (const netadr_t *adr, sv_oob_type_t type, int est_bytes, qboolean is_exempt, qboolean has_active_player);
qboolean SV_Sec_RconIsWhitelisted (const netadr_t *adr);
void SV_Sec_RconNoteSuccess (const netadr_t *adr);
sv_rcon_fail_action_t SV_Sec_RconNoteFailure (const netadr_t *adr, qboolean *just_blocked);

/* NAT-safe expiring auto-blackhole helpers */
blackhole_t *SV_Sec_BlackholeAdd (blackhole_t *head, const netadr_t *from, qboolean isAutomatic, int mask, int method, const char *reason, qboolean *skipped_nat, qboolean *updated_existing);
blackhole_t *SV_Sec_BlackholeMatch (blackhole_t *head, const netadr_t *from);
int SV_Sec_ExpireAutoBlackholes (blackhole_t *head);

/* Generic millitoken bucket helper (1 token = 1000 millitokens) */
qboolean SV_Sec_TokenConsume (uint32 *tokens, uint32 *last_ms, uint32 max_tokens, uint32 refill_per_sec_milli, uint32 cost);

/* Deferred client buffer & verification hooks (implemented in sv_main.c) */
void SV_EnsureClientBuffers (client_t *cl);
void SV_NotifyClientVerified (client_t *cl);
void SV_InvalidateStatusCache (void);

#endif /* SV_SECURITY_H */
