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
/*
 * tests/test_sv_security.c -- standalone C unit test for server/sv_security.c
 *
 * Build (Win32 MSVC x86):
 *   cl /nologo /W3 /O2 /I. /Izlib /DKINGPIN /DDEDICATED_ONLY /DWIN32 /DNDEBUG \
 *      tests/test_sv_security.c server/sv_security.c /Fe:test_sv_security.exe advapi32.lib
 *
 * Build (Linux GCC -m32):
 *   gcc -m32 -std=gnu99 -O2 -Wall -Wextra -Werror -I. -DKINGPIN -DDEDICATED_ONLY -DLINUX -DNDEBUG \
 *      tests/test_sv_security.c server/sv_security.c -o test_sv_security
 */

#include "../server/server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
==============================================================================
MINIMAL ENGINE STUBS FOR STANDALONE LINKING AGAINST server/sv_security.c
==============================================================================
*/

unsigned int	curtime = 1000u;
server_static_t	svs;
netblock_t		blackhole_exceptions;

static cvar_t	cvar_maxclients_val;
static cvar_t	cvar_max_pending_val;
static cvar_t	cvar_oob_max_kbps_val;
static cvar_t	cvar_blackhole_ttl_val;
static cvar_t	cvar_rcon_wl_val;

cvar_t	*maxclients = &cvar_maxclients_val;
cvar_t	*sv_max_pending_per_ip = &cvar_max_pending_val;
cvar_t	*sv_oob_max_kbps = &cvar_oob_max_kbps_val;
cvar_t	*sv_blackhole_ttl = &cvar_blackhole_ttl_val;
cvar_t	*sv_rcon_whitelist = &cvar_rcon_wl_val;

static void InitStubCvars (void)
{
	memset (&cvar_maxclients_val, 0, sizeof(cvar_maxclients_val));
	cvar_maxclients_val.name = "maxclients";
	cvar_maxclients_val.string = "16";
	cvar_maxclients_val.intvalue = 16;
	cvar_maxclients_val.value = 16.0f;

	memset (&cvar_max_pending_val, 0, sizeof(cvar_max_pending_val));
	cvar_max_pending_val.name = "sv_max_pending_per_ip";
	cvar_max_pending_val.string = "8";
	cvar_max_pending_val.intvalue = 8;
	cvar_max_pending_val.value = 8.0f;

	memset (&cvar_oob_max_kbps_val, 0, sizeof(cvar_oob_max_kbps_val));
	cvar_oob_max_kbps_val.name = "sv_oob_max_kbps";
	cvar_oob_max_kbps_val.string = "256";
	cvar_oob_max_kbps_val.intvalue = 256;
	cvar_oob_max_kbps_val.value = 256.0f;

	memset (&cvar_blackhole_ttl_val, 0, sizeof(cvar_blackhole_ttl_val));
	cvar_blackhole_ttl_val.name = "sv_blackhole_ttl";
	cvar_blackhole_ttl_val.string = "300";
	cvar_blackhole_ttl_val.intvalue = 300;
	cvar_blackhole_ttl_val.value = 300.0f;

	memset (&cvar_rcon_wl_val, 0, sizeof(cvar_rcon_wl_val));
	cvar_rcon_wl_val.name = "sv_rcon_whitelist";
	cvar_rcon_wl_val.string = "";
}

static int test_allocs = 0;
static int test_frees = 0;

static void *EXPORT Stub_Z_TagMalloc (int size, int tag)
{
	(void)tag;
	test_allocs++;
	return malloc ((size_t)size);
}

static void EXPORT Stub_Z_Free (const void *buf)
{
	if (buf)
	{
		test_frees++;
		free ((void *)buf);
	}
}

void *(EXPORT *Z_TagMalloc)(int size, int tag) = Stub_Z_TagMalloc;
void (EXPORT *Z_Free)(const void *buf) = Stub_Z_Free;

uint32 NET_htonl (uint32 ip)
{
	return ((ip & 0x000000FFu) << 24)
		| ((ip & 0x0000FF00u) << 8)
		| ((ip & 0x00FF0000u) >> 8)
		| ((ip & 0xFF000000u) >> 24);
}

uint32 CalcMask (int32 bits)
{
	return bits ? (0xFFFFFFFFu << (32 - bits)) : 0u;
}

/*
==============================================================================
TEST HARNESS HELPERS
==============================================================================
*/

static int tests_run = 0;
static int tests_failed = 0;

#define CHECK(expr) \
	do { \
		tests_run++; \
		if (!(expr)) { \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
			tests_failed++; \
		} \
	} while (0)

static netadr_t MakeIPv4 (byte a, byte b, byte c, byte d, uint16 port)
{
	netadr_t adr;
	memset (&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.ip[0] = a;
	adr.ip[1] = b;
	adr.ip[2] = c;
	adr.ip[3] = d;
	adr.port = (uint16)(((port & 0xFFu) << 8) | ((port >> 8) & 0xFFu));
	return adr;
}

static netadr_t MakeLoopback (void)
{
	netadr_t adr;
	memset (&adr, 0, sizeof(adr));
	adr.type = NA_LOOPBACK;
	adr.ip[0] = 127;
	adr.ip[3] = 1;
	return adr;
}

static void ClearWhiteholes (void)
{
	netblock_t *n;
	while ((n = blackhole_exceptions.next) != NULL)
	{
		blackhole_exceptions.next = n->next;
		Z_Free (n);
	}
}

static void AddWhitehole (byte a, byte b, byte c, byte d, int maskbits)
{
	netblock_t *n = (netblock_t *)Z_TagMalloc (sizeof(*n), TAGMALLOC_BLACKHOLE);
	byte raw[4];
	uint32 ip;

	raw[0] = a; raw[1] = b; raw[2] = c; raw[3] = d;
	memcpy (&ip, raw, 4);
	n->mask = NET_htonl (CalcMask (maskbits));
	n->ip = ip & n->mask;
	n->next = blackhole_exceptions.next;
	blackhole_exceptions.next = n;
}

static void ClearBlackholes (blackhole_t *head)
{
	blackhole_t *bh;
	while ((bh = head->next) != NULL)
	{
		head->next = bh->next;
		Z_Free (bh);
	}
}

static int CountBlackholes (const blackhole_t *head, qboolean auto_only)
{
	const blackhole_t *bh;
	int count = 0;

	for (bh = head->next; bh; bh = bh->next)
	{
		if (!auto_only || bh->is_auto)
			count++;
	}
	return count;
}

/*
==============================================================================
1. SIPHASH-2-4 STATELESS ROTATING CHALLENGES & CSPRNG
==============================================================================
*/

static void Test_Challenges (void)
{
	netadr_t a1 = MakeIPv4 (198, 51, 100, 10, 27901);
	netadr_t a2 = MakeIPv4 (198, 51, 100, 10, 27902);
	netadr_t a3 = MakeIPv4 (198, 51, 100, 11, 27901);
	uint32 c1_e1, c2_e1, c3_e1, c1_e2, c1_e3;
	byte r1[16], r2[16];
	int i;

	curtime = 10000u;
	SV_Sec_Init ();

	/* OS CSPRNG produces non-trivial independent entropy */
	memset (r1, 0, sizeof(r1));
	memset (r2, 0, sizeof(r2));
	SV_Sec_RandomBytes (r1, sizeof(r1));
	SV_Sec_RandomBytes (r2, sizeof(r2));
	CHECK (memcmp (r1, r2, sizeof(r1)) != 0);

	/* 30-bit positive invariant across 1024 distinct endpoints */
	for (i = 0; i < 1024; i++)
	{
		netadr_t ep = MakeIPv4 (10, (byte)((i >> 8) & 0xFF), (byte)(i & 0xFF), 1, (uint16)(30000 + i));
		uint32 ch = SV_Sec_MakeChallenge (&ep);
		CHECK (ch > 0u && ch <= 0x3FFFFFFFu);
		CHECK (SV_Sec_VerifyChallenge (&ep, ch));
	}

	/* Consistent within epoch, distinct across port and IP */
	c1_e1 = SV_Sec_MakeChallenge (&a1);
	CHECK (SV_Sec_MakeChallenge (&a1) == c1_e1);
	c2_e1 = SV_Sec_MakeChallenge (&a2);
	c3_e1 = SV_Sec_MakeChallenge (&a3);
	CHECK (c1_e1 != c2_e1);
	CHECK (c1_e1 != c3_e1);

	/* Reject wrong IP, wrong port, zero, high-bit tampered, bit-flipped */
	CHECK (SV_Sec_VerifyChallenge (&a1, c1_e1));
	CHECK (!SV_Sec_VerifyChallenge (&a2, c1_e1));
	CHECK (!SV_Sec_VerifyChallenge (&a3, c1_e1));
	CHECK (!SV_Sec_VerifyChallenge (&a1, 0u));
	CHECK (!SV_Sec_VerifyChallenge (&a1, c1_e1 ^ 1u));
	CHECK (!SV_Sec_VerifyChallenge (&a1, c1_e1 | 0x40000000u));
	CHECK (!SV_Sec_VerifyChallenge (&a1, c1_e1 | 0x80000000u));

	/* Just before 60s rotation: still epoch 1 */
	curtime += 59999u;
	CHECK (SV_Sec_MakeChallenge (&a1) == c1_e1);
	CHECK (SV_Sec_VerifyChallenge (&a1, c1_e1));

	/* At 60s rotation: epoch 2 issued, BOTH epoch-1 (prev) and epoch-2 (cur) valid */
	curtime += 1u;
	c1_e2 = SV_Sec_MakeChallenge (&a1);
	CHECK (c1_e2 > 0u && c1_e2 <= 0x3FFFFFFFu);
	CHECK (c1_e2 != c1_e1);
	CHECK (SV_Sec_VerifyChallenge (&a1, c1_e1));
	CHECK (SV_Sec_VerifyChallenge (&a1, c1_e2));
	CHECK (!SV_Sec_VerifyChallenge (&a2, c1_e1));
	CHECK (!SV_Sec_VerifyChallenge (&a2, c1_e2));

	/* At +120s (second rotation): epoch-1 expired, epoch-2 & epoch-3 valid */
	curtime += 60000u;
	c1_e3 = SV_Sec_MakeChallenge (&a1);
	CHECK (c1_e3 > 0u && c1_e3 <= 0x3FFFFFFFu);
	CHECK (!SV_Sec_VerifyChallenge (&a1, c1_e1));
	CHECK (SV_Sec_VerifyChallenge (&a1, c1_e2));
	CHECK (SV_Sec_VerifyChallenge (&a1, c1_e3));

	/* Re-init rotates fresh secret keys so prior cookies are invalidated */
	SV_Sec_Init ();
	CHECK (!SV_Sec_VerifyChallenge (&a1, c1_e3));

	printf ("[PASS] Test_Challenges (1024 endpoints + 60s/120s rotation window)\n");
}

/*
==============================================================================
2. CONSTANT-TIME STRING COMPARE
==============================================================================
*/

static void Test_ConstTimeStrEqual (void)
{
	CHECK (SV_ConstTimeStrEqual ("", ""));
	CHECK (SV_ConstTimeStrEqual ("a", "a"));
	CHECK (SV_ConstTimeStrEqual ("rcon_s3cr3t_pw!", "rcon_s3cr3t_pw!"));

	CHECK (!SV_ConstTimeStrEqual ("", "a"));
	CHECK (!SV_ConstTimeStrEqual ("a", ""));
	CHECK (!SV_ConstTimeStrEqual ("rcon_s3cr3t_pw!", "rcon_s3cr3t_pw?"));
	CHECK (!SV_ConstTimeStrEqual ("Rcon_s3cr3t_pw!", "rcon_s3cr3t_pw!"));
	CHECK (!SV_ConstTimeStrEqual ("rcon_s3cr3t_pw", "rcon_s3cr3t_pw!"));
	CHECK (!SV_ConstTimeStrEqual ("rcon_s3cr3t_pw!x", "rcon_s3cr3t_pw!"));
	CHECK (!SV_ConstTimeStrEqual (NULL, "secret"));
	CHECK (!SV_ConstTimeStrEqual ("secret", NULL));
	CHECK (!SV_ConstTimeStrEqual (NULL, NULL));

	printf ("[PASS] Test_ConstTimeStrEqual\n");
}

/*
==============================================================================
3. SAFE RELATIVE PATH & FORMAT STRING SANITIZER
==============================================================================
*/

static void Test_PathAndFormatValidation (void)
{
	char fmtbuf[128];

	/* Valid relative paths */
	CHECK (SV_IsSafeRelPath ("maps/kpdm1.bsp", true));
	CHECK (SV_IsSafeRelPath ("players/male_thug/head.mdx", true));
	CHECK (SV_IsSafeRelPath ("sound/weapons/shotgun.wav", true));
	CHECK (SV_IsSafeRelPath ("pak1.pak", true));
	CHECK (SV_IsSafeRelPath ("kpdm1.bsp.override", false));
	CHECK (SV_IsSafeRelPath ("male_thug", false));
	CHECK (SV_IsSafeRelPath ("maps/console.bsp", true));	/* "console" != "con" */
	CHECK (SV_IsSafeRelPath ("maps/com10.bsp", true));		/* "com10" != "com1..9" */

	/* Subdir forbidden when allow_subdirs == false */
	CHECK (!SV_IsSafeRelPath ("maps/kpdm1.bsp", false));

	/* Empty / NULL / leading or trailing separators, dots, spaces */
	CHECK (!SV_IsSafeRelPath (NULL, true));
	CHECK (!SV_IsSafeRelPath ("", true));
	CHECK (!SV_IsSafeRelPath ("/maps/kpdm1.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm1.bsp/", true));
	CHECK (!SV_IsSafeRelPath ("maps//kpdm1.bsp", true));
	CHECK (!SV_IsSafeRelPath (".", true));
	CHECK (!SV_IsSafeRelPath ("./maps/kpdm1.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/.", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm1.", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm1 ", true));
	CHECK (!SV_IsSafeRelPath (" maps/kpdm1.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/dir./kpdm1.bsp", true));

	/* Traversal & backslashes */
	CHECK (!SV_IsSafeRelPath ("..", true));
	CHECK (!SV_IsSafeRelPath ("../server.cfg", true));
	CHECK (!SV_IsSafeRelPath ("maps/../server.cfg", true));
	CHECK (!SV_IsSafeRelPath ("maps/a..b.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps\\kpdm1.bsp", true));
	CHECK (!SV_IsSafeRelPath ("\\server.cfg", true));

	/* Colons, drive letters, NTFS alternate data streams (::$DATA) */
	CHECK (!SV_IsSafeRelPath ("c:/windows/win.ini", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm1.bsp::$DATA", true));
	CHECK (!SV_IsSafeRelPath ("server.cfg:stream", true));

	/* Windows reserved device names (with and without extensions, mixed case) */
	CHECK (!SV_IsSafeRelPath ("con", false));
	CHECK (!SV_IsSafeRelPath ("CON", false));
	CHECK (!SV_IsSafeRelPath ("maps/con", true));
	CHECK (!SV_IsSafeRelPath ("maps/CON.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/nul.bsp", true));
	CHECK (!SV_IsSafeRelPath ("prn", false));
	CHECK (!SV_IsSafeRelPath ("aux.txt", false));
	CHECK (!SV_IsSafeRelPath ("maps/com1", true));
	CHECK (!SV_IsSafeRelPath ("maps/COM9.tga", true));
	CHECK (!SV_IsSafeRelPath ("lpt1", false));
	CHECK (!SV_IsSafeRelPath ("maps/LPT9.bsp", true));
	CHECK (!SV_IsSafeRelPath ("con/head.mdx", true));

	/* Control chars and illegal filename characters */
	CHECK (!SV_IsSafeRelPath ("maps/bad\x07name.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/bad\x7f.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/bad\x80.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm*.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm?.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm<1>.bsp", true));
	CHECK (!SV_IsSafeRelPath ("maps/kpdm|1.bsp", true));

	/* Format-string mode 3 sanitizer */
	strcpy (fmtbuf, "100% legit 50%% bonus");
	SV_SanitizeFormatString (fmtbuf);
	CHECK (!strcmp (fmtbuf, "100% legit 50%% bonus"));

	strcpy (fmtbuf, "boom %n %s %p %08x %.2f");
	SV_SanitizeFormatString (fmtbuf);
	CHECK (strstr (fmtbuf, "%n") == NULL);
	CHECK (strstr (fmtbuf, "%s") == NULL);
	CHECK (strstr (fmtbuf, "%p") == NULL);
	CHECK (strstr (fmtbuf, "%08x") == NULL);
	CHECK (strstr (fmtbuf, "%.2f") == NULL);

	printf ("[PASS] Test_PathAndFormatValidation\n");
}

/*
==============================================================================
4. PER-IP OOB & RCON TOKEN BUCKETS + POST-BOOT PENDING CAP
==============================================================================
*/

static void Test_OOBAndRconBuckets (void)
{
	netadr_t ip_normal = MakeIPv4 (203, 0, 113, 5, 27901);
	netadr_t ip_player = MakeIPv4 (203, 0, 113, 6, 27901);
	netadr_t ip_master = MakeIPv4 (203, 0, 113, 7, 27900);
	netadr_t ip_other  = MakeIPv4 (203, 0, 113, 8, 27901);
	netadr_t lb = MakeLoopback ();
	qboolean just_blocked = false;
	int i;

	curtime = 50000u;
	cvar_oob_max_kbps_val.intvalue = 256;
	cvar_max_pending_val.intvalue = 8;
	cvar_rcon_wl_val.string = "";
	ClearWhiteholes ();
	SV_Sec_Init ();

	/* Post-boot 30s NAT pending cap bump (8 -> 16 for 30s, then 8) */
	CHECK (SV_Sec_EffectiveMaxPendingPerIP () == 16);
	curtime += 29999u;
	CHECK (SV_Sec_EffectiveMaxPendingPerIP () == 16);
	curtime += 1u;
	CHECK (SV_Sec_EffectiveMaxPendingPerIP () == 8);
	cvar_max_pending_val.intvalue = 0;
	CHECK (SV_Sec_EffectiveMaxPendingPerIP () == 0);
	cvar_max_pending_val.intvalue = 8;

	/* Per-IP status bucket: burst 6, refill 2/s */
	for (i = 0; i < 6; i++)
		CHECK (SV_Sec_AllowOOB (&ip_normal, SV_OOB_STATUS, 1000, false, false));
	CHECK (!SV_Sec_AllowOOB (&ip_normal, SV_OOB_STATUS, 1000, false, false));

	/* After 500ms, exactly 1 status token refills */
	curtime += 500u;
	CHECK (SV_Sec_AllowOOB (&ip_normal, SV_OOB_STATUS, 1000, false, false));
	CHECK (!SV_Sec_AllowOOB (&ip_normal, SV_OOB_STATUS, 1000, false, false));

	/* Per-IP info (burst 12) and getchallenge (burst 16) */
	for (i = 0; i < 12; i++)
		CHECK (SV_Sec_AllowOOB (&ip_normal, SV_OOB_INFO, 64, false, false));
	CHECK (!SV_Sec_AllowOOB (&ip_normal, SV_OOB_INFO, 64, false, false));

	for (i = 0; i < 16; i++)
		CHECK (SV_Sec_AllowOOB (&ip_normal, SV_OOB_CHALLENGE, 32, false, false));
	CHECK (!SV_Sec_AllowOOB (&ip_normal, SV_OOB_CHALLENGE, 32, false, false));

	/* Active cs_spawned player IP gets 2x allowance (12 status, 24 info, 32 challenge) */
	for (i = 0; i < 12; i++)
		CHECK (SV_Sec_AllowOOB (&ip_player, SV_OOB_STATUS, 1000, false, true));
	CHECK (!SV_Sec_AllowOOB (&ip_player, SV_OOB_STATUS, 1000, false, true));

	/* Global sv_oob_max_kbps safety cap vs exempt master/whitehole */
	cvar_oob_max_kbps_val.intvalue = 4; /* 4096 bytes/s tight cap */
	SV_Sec_Init ();
	/* 4 x 1024B exhausts global 4 KB cap across distinct IPs */
	for (i = 0; i < 4; i++)
	{
		netadr_t flood_ip = MakeIPv4 (198, 18, 0, (byte)(i + 1), 27901);
		CHECK (SV_Sec_AllowOOB (&flood_ip, SV_OOB_STATUS, 1024, false, false));
	}
	{
		netadr_t flood_ip5 = MakeIPv4 (198, 18, 0, 5, 27901);
		CHECK (!SV_Sec_AllowOOB (&flood_ip5, SV_OOB_STATUS, 1024, false, false));
	}
	/* Master / whitehole / loopback remain 100% exempt even while global cap is saturated */
	for (i = 0; i < 50; i++)
		CHECK (SV_Sec_AllowOOB (&ip_master, SV_OOB_STATUS, 1400, true, false));
	AddWhitehole (203, 0, 113, 7, 32);
	CHECK (SV_Sec_IsWhiteholed (&ip_master));
	CHECK (!SV_Sec_IsWhiteholed (&ip_normal));

	/* Per-IP RCON failure tracking: 2 replies, 3 quiet, 6th blocks IP; other IP & valid auth unaffected */
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_REPLY && !just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_REPLY && !just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_QUIET && !just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_QUIET && !just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_QUIET && !just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_BLOCKED && just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_BLOCKED && !just_blocked);

	/* Other IP is completely unaffected */
	CHECK (SV_Sec_RconNoteFailure (&ip_other, &just_blocked) == SV_RCON_FAIL_REPLY && !just_blocked);

	/* Valid admin auth resets failures/block immediately */
	SV_Sec_RconNoteSuccess (&ip_normal);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_REPLY && !just_blocked);

	/* Block expires automatically after 60s window */
	for (i = 0; i < 5; i++)
		SV_Sec_RconNoteFailure (&ip_normal, &just_blocked);
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_BLOCKED);
	curtime += 60000u;
	CHECK (SV_Sec_RconNoteFailure (&ip_normal, &just_blocked) == SV_RCON_FAIL_REPLY);

	/* Optional sv_rcon_whitelist CIDR + whitehole + loopback */
	cvar_rcon_wl_val.string = "10.20.30.0/24, 192.168.5.9";
	{
		netadr_t ok1 = MakeIPv4 (10, 20, 30, 42, 27901);
		netadr_t ok2 = MakeIPv4 (192, 168, 5, 9, 27901);
		netadr_t bad = MakeIPv4 (10, 20, 31, 42, 27901);
		CHECK (SV_Sec_RconIsWhitelisted (&ok1));
		CHECK (SV_Sec_RconIsWhitelisted (&ok2));
		CHECK (!SV_Sec_RconIsWhitelisted (&bad));
		CHECK (SV_Sec_RconIsWhitelisted (&ip_master)); /* whiteholed */
		CHECK (SV_Sec_RconIsWhitelisted (&lb));        /* NA_LOOPBACK */
	}
	cvar_rcon_wl_val.string = "";
	ClearWhiteholes ();

	printf ("[PASS] Test_OOBAndRconBuckets\n");
}

/*
==============================================================================
5. NAT-SAFE AUTO-BLACKHOLE TTL EXPIRY, LRU CAP & ACTIVE-PLAYER IMMUNITY
==============================================================================
*/

static void Test_NatSafeBlackholes (void)
{
	static client_t fake_clients[16];
	blackhole_t bh_head;
	blackhole_t *entry;
	qboolean skipped_nat = false;
	qboolean updated = false;
	netadr_t nat_spawned = MakeIPv4 (192, 0, 2, 50, 27901);
	netadr_t nat_troll   = MakeIPv4 (192, 0, 2, 50, 27902);
	netadr_t solo_bad    = MakeIPv4 (192, 0, 2, 60, 27901);
	netadr_t wh_ip       = MakeIPv4 (192, 0, 2, 70, 27901);
	netadr_t manual_ip   = MakeIPv4 (192, 0, 2, 80, 27901);
	netadr_t lb          = MakeLoopback ();
	int i;

	memset (fake_clients, 0, sizeof(fake_clients));
	memset (&bh_head, 0, sizeof(bh_head));
	svs.clients = fake_clients;
	cvar_maxclients_val.intvalue = 16;
	cvar_blackhole_ttl_val.intvalue = 300;
	ClearWhiteholes ();

	curtime = 100000u;

	/* Spawn one legitimate player on 192.0.2.50:27901 */
	fake_clients[0].state = cs_spawned;
	fake_clients[0].netchan.remote_address = nat_spawned;

	/* Auto-blackhole on roommate port 192.0.2.50:27902 MUST be refused (NAT immunity) */
	CHECK (SV_Sec_HasSpawnedOnIP (&nat_troll, &nat_troll));
	entry = SV_Sec_BlackholeAdd (&bh_head, &nat_troll, true, 32, BLACKHOLE_SILENT, "nat test", &skipped_nat, &updated);
	CHECK (entry == NULL && skipped_nat == true);
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &nat_troll) == NULL);
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &nat_spawned) == NULL);

	/* Auto-blackhole on whiteholed IP or NA_LOOPBACK MUST be refused */
	AddWhitehole (192, 0, 2, 70, 32);
	entry = SV_Sec_BlackholeAdd (&bh_head, &wh_ip, true, 32, BLACKHOLE_SILENT, "wh test", &skipped_nat, &updated);
	CHECK (entry == NULL && skipped_nat == false);
	entry = SV_Sec_BlackholeAdd (&bh_head, &lb, true, 32, BLACKHOLE_SILENT, "lb test", &skipped_nat, &updated);
	CHECK (entry == NULL);

	/* Auto-blackhole on solo IP (no spawned players) succeeds with 300s TTL */
	entry = SV_Sec_BlackholeAdd (&bh_head, &solo_bad, true, 32, BLACKHOLE_SILENT, "solo abuse", &skipped_nat, &updated);
	CHECK (entry != NULL && entry->is_auto && entry->expire_time == curtime + 300000u && !updated);
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &solo_bad) == entry);

	/* Deduplication refreshes TTL without creating a duplicate entry */
	curtime += 100000u;
	entry = SV_Sec_BlackholeAdd (&bh_head, &solo_bad, true, 32, BLACKHOLE_SILENT, "solo abuse 2", &skipped_nat, &updated);
	CHECK (entry != NULL && updated == true && CountBlackholes (&bh_head, true) == 1);
	CHECK (entry->expire_time == curtime + 300000u);

	/* Still active 1ms before TTL expiry */
	curtime += 299999u;
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &solo_bad) != NULL);

	/* Automatically expires and frees at TTL boundary */
	curtime += 1u;
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &solo_bad) == NULL);
	CHECK (CountBlackholes (&bh_head, true) == 0);

	/* Also verify SV_Sec_ExpireAutoBlackholes background sweep frees expired entries */
	entry = SV_Sec_BlackholeAdd (&bh_head, &solo_bad, true, 32, BLACKHOLE_SILENT, "sweep test", &skipped_nat, &updated);
	CHECK (entry != NULL && CountBlackholes (&bh_head, true) == 1);
	curtime += 300000u;
	CHECK (SV_Sec_ExpireAutoBlackholes (&bh_head) == 1);
	CHECK (CountBlackholes (&bh_head, true) == 0);

	/* Manual addhole is permanent (expire_time == 0) and upgrades an auto entry */
	entry = SV_Sec_BlackholeAdd (&bh_head, &manual_ip, true, 32, BLACKHOLE_SILENT, "auto first", &skipped_nat, &updated);
	CHECK (entry != NULL && entry->is_auto);
	entry = SV_Sec_BlackholeAdd (&bh_head, &manual_ip, false, 32, BLACKHOLE_MESSAGE, "perm ban", &skipped_nat, &updated);
	CHECK (entry != NULL && updated && !entry->is_auto && entry->expire_time == 0u);
	curtime += 1000000u;
	CHECK (SV_Sec_ExpireAutoBlackholes (&bh_head) == 0);
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &manual_ip) == entry);

	/* 512 auto-blackhole LRU cap never exceeds 512 and never evicts manual entries */
	for (i = 0; i < 530; i++)
	{
		netadr_t flood = MakeIPv4 (100, 64, (byte)((i >> 8) & 0xFF), (byte)(i & 0xFF), 27901);
		curtime += 10u;
		entry = SV_Sec_BlackholeAdd (&bh_head, &flood, true, 32, BLACKHOLE_SILENT, "flood", &skipped_nat, &updated);
		CHECK (entry != NULL);
	}
	CHECK (CountBlackholes (&bh_head, true) == 512);
	CHECK (SV_Sec_BlackholeMatch (&bh_head, &manual_ip) != NULL);

	/* Oldest auto entry (i=0) was evicted; newest (i=529) is present */
	{
		netadr_t oldest = MakeIPv4 (100, 64, 0, 0, 27901);
		netadr_t newest = MakeIPv4 (100, 64, (byte)((529 >> 8) & 0xFF), (byte)(529 & 0xFF), 27901);
		CHECK (SV_Sec_BlackholeMatch (&bh_head, &oldest) == NULL);
		CHECK (SV_Sec_BlackholeMatch (&bh_head, &newest) != NULL);
	}

	ClearBlackholes (&bh_head);
	ClearWhiteholes ();
	svs.clients = NULL;

	printf ("[PASS] Test_NatSafeBlackholes (NAT immunity, TTL expiry, manual override, 512 LRU cap)\n");
}

int main (void)
{
	InitStubCvars ();

	Test_Challenges ();
	Test_ConstTimeStrEqual ();
	Test_PathAndFormatValidation ();
	Test_OOBAndRconBuckets ();
	Test_NatSafeBlackholes ();

	/* Verify zero memory leaks across all blackhole/whitehole allocations */
	CHECK (test_allocs == test_frees);

	if (tests_failed > 0)
	{
		fprintf (stderr, "FAILED: %d / %d assertions failed (allocs=%d frees=%d)\n",
			tests_failed, tests_run, test_allocs, test_frees);
		return 1;
	}

	printf ("ALL %d ASSERTIONS PASSED (0 leaks: allocs=%d frees=%d)\n",
		tests_run, test_allocs, test_frees);
	return 0;
}
