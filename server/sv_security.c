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
// sv_security.c -- server input validation, stateless challenges & anti-DoS

#include "server.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#endif

/*
==============================================================================
CONSTANTS & STATE
==============================================================================
*/

#define SV_CHALLENGE_ROTATE_MS	60000u	/* 60s rotation -> 60-120s validity window */
#define SV_POST_BOOT_GRACE_MS	30000u	/* 30s post-boot NAT reconnect burst window */

#define SV_IP_TABLE_SETS		256
#define SV_IP_TABLE_WAYS		4		/* 1024 static entries, 0 heap allocs */

#define SV_RCON_FAIL_WINDOW_MS	60000u
#define SV_RCON_BLOCK_MS		60000u
#define SV_RCON_MAX_FAILS		5		/* allow 5 typos per 60s before blocking IP */
#define SV_RCON_QUIET_AFTER		2		/* suppress reply packet after 2nd failure */

typedef struct
{
	uint32		ip;
	uint32		last_seen;
	qboolean	used;

	/* Per-IP OOB millitoken buckets */
	uint32		status_tokens;
	uint32		status_last_ms;
	uint32		info_tokens;
	uint32		info_last_ms;
	uint32		challenge_tokens;
	uint32		challenge_last_ms;

	/* Per-IP RCON failure tracking */
	uint32		rcon_fail_window_ms;
	uint32		rcon_block_until_ms;
	uint16		rcon_fails;
} sv_ip_bucket_t;

static byte			sv_sec_key_cur[16];
static byte			sv_sec_key_prev[16];
static uint32		sv_sec_key_epoch;
static uint32		sv_sec_key_rotate_ms;
static qboolean		sv_sec_has_prev_key;
static qboolean		sv_sec_initialized;
static uint32		sv_sec_boot_ms;

static sv_ip_bucket_t sv_ip_table[SV_IP_TABLE_SETS][SV_IP_TABLE_WAYS];

/* Global non-whitelisted OOB egress byte bucket */
static uint32		sv_oob_egress_bytes;
static uint32		sv_oob_egress_last_ms;

/*
==============================================================================
SIPHASH-2-4 (RFC / Aumasson & Bernstein reference, zero external deps)
==============================================================================
*/

static uint64 SV_LoadLE64 (const byte *p)
{
	return ((uint64)p[0])
		| ((uint64)p[1] << 8)
		| ((uint64)p[2] << 16)
		| ((uint64)p[3] << 24)
		| ((uint64)p[4] << 32)
		| ((uint64)p[5] << 40)
		| ((uint64)p[6] << 48)
		| ((uint64)p[7] << 56);
}

#define ROTL64(x, b) (uint64)(((x) << (b)) | ((x) >> (64 - (b))))

#define SIPROUND			\
	do {					\
		v0 += v1; v1 = ROTL64(v1, 13); v1 ^= v0; v0 = ROTL64(v0, 32); \
		v2 += v3; v3 = ROTL64(v3, 16); v3 ^= v2; \
		v0 += v3; v3 = ROTL64(v3, 21); v3 ^= v0; \
		v2 += v1; v1 = ROTL64(v1, 17); v1 ^= v2; v2 = ROTL64(v2, 32); \
	} while (0)

static uint64 SV_SipHash24 (const byte key[16], const byte *in, size_t inlen)
{
	uint64 k0 = SV_LoadLE64 (key);
	uint64 k1 = SV_LoadLE64 (key + 8);
	uint64 v0 = 0x736f6d6570736575ULL ^ k0;
	uint64 v1 = 0x646f72616e646f6dULL ^ k1;
	uint64 v2 = 0x6c7967656e657261ULL ^ k0;
	uint64 v3 = 0x7465646279746573ULL ^ k1;
	uint64 b = ((uint64)inlen) << 56;
	const byte *end = in + (inlen - (inlen & 7u));
	size_t left = inlen & 7u;

	for (; in != end; in += 8)
	{
		uint64 m = SV_LoadLE64 (in);
		v3 ^= m;
		SIPROUND;
		SIPROUND;
		v0 ^= m;
	}

	switch (left)
	{
	case 7: b |= ((uint64)in[6]) << 48; /* fallthrough */
	case 6: b |= ((uint64)in[5]) << 40; /* fallthrough */
	case 5: b |= ((uint64)in[4]) << 32; /* fallthrough */
	case 4: b |= ((uint64)in[3]) << 24; /* fallthrough */
	case 3: b |= ((uint64)in[2]) << 16; /* fallthrough */
	case 2: b |= ((uint64)in[1]) << 8;  /* fallthrough */
	case 1: b |= ((uint64)in[0]); break;
	case 0: break;
	}

	v3 ^= b;
	SIPROUND;
	SIPROUND;
	v0 ^= b;

	v2 ^= 0xff;
	SIPROUND;
	SIPROUND;
	SIPROUND;
	SIPROUND;

	return v0 ^ v1 ^ v2 ^ v3;
}

#undef SIPROUND
#undef ROTL64

/*
==============================================================================
OS CSPRNG (BCryptGenRandom / RtlGenRandom on Win32, /dev/urandom on Linux)
==============================================================================
*/

void SV_Sec_RandomBytes (byte *out, size_t len)
{
	qboolean ok = false;

	if (!out || len == 0)
		return;

#ifdef _WIN32
	{
		typedef LONG (WINAPI *bcrypt_gen_fn)(void *, unsigned char *, unsigned long, unsigned long);
		typedef BOOLEAN (WINAPI *rtl_gen_fn)(void *, unsigned long);
		static int rng_init = 0;
		static bcrypt_gen_fn pBCryptGenRandom = NULL;
		static rtl_gen_fn pRtlGenRandom = NULL;

		if (!rng_init)
		{
			HMODULE hBcrypt = LoadLibraryA ("bcrypt.dll");
			if (hBcrypt)
			{
				FARPROC fp = GetProcAddress (hBcrypt, "BCryptGenRandom");
				if (fp)
					memcpy (&pBCryptGenRandom, &fp, sizeof(pBCryptGenRandom));
			}
			if (!pBCryptGenRandom)
			{
				HMODULE hAdvapi = GetModuleHandleA ("advapi32.dll");
				if (!hAdvapi)
					hAdvapi = LoadLibraryA ("advapi32.dll");
				if (hAdvapi)
				{
					FARPROC fp = GetProcAddress (hAdvapi, "SystemFunction036");
					if (fp)
						memcpy (&pRtlGenRandom, &fp, sizeof(pRtlGenRandom));
				}
			}
			rng_init = 1;
		}

		if (pBCryptGenRandom)
		{
			/* BCRYPT_USE_SYSTEM_PREFERRED_RNG = 0x00000002 */
			if (pBCryptGenRandom (NULL, out, (unsigned long)len, 0x00000002UL) == 0)
				ok = true;
		}
		else if (pRtlGenRandom)
		{
			if (pRtlGenRandom (out, (unsigned long)len))
				ok = true;
		}
	}
#else
	{
		int fd = open ("/dev/urandom", O_RDONLY);
		if (fd >= 0)
		{
			size_t got = 0;
			while (got < len)
			{
				ssize_t r = read (fd, out + got, len - got);
				if (r < 0)
				{
					if (errno == EINTR)
						continue;
					break;
				}
				if (r == 0)
					break;
				got += (size_t)r;
			}
			close (fd);
			if (got == len)
				ok = true;
		}
	}
#endif

	if (!ok)
	{
		/* Defensive fallback mixer if OS RNG is unavailable */
		static uint64 counter = 0;
		byte seedkey[16];
		byte material[32];
		uint64 h;
		size_t pos = 0;
		time_t now = time (NULL);

		memset (seedkey, 0, sizeof(seedkey));
		memset (material, 0, sizeof(material));
		counter++;
		memcpy (material, &now, sizeof(now) < 8 ? sizeof(now) : 8);
		memcpy (material + 8, &curtime, sizeof(curtime));
		memcpy (material + 16, &counter, sizeof(counter));
#ifdef _WIN32
		{
			LARGE_INTEGER qpc;
			DWORD pid = GetCurrentProcessId ();
			QueryPerformanceCounter (&qpc);
			memcpy (seedkey, &qpc.QuadPart, 8);
			memcpy (seedkey + 8, &pid, 4);
		}
#else
		{
			pid_t pid = getpid ();
			struct timespec ts;
			clock_gettime (CLOCK_MONOTONIC, &ts);
			memcpy (seedkey, &ts.tv_nsec, sizeof(ts.tv_nsec) < 8 ? sizeof(ts.tv_nsec) : 8);
			memcpy (seedkey + 8, &pid, sizeof(pid) < 8 ? sizeof(pid) : 8);
		}
#endif
		while (pos < len)
		{
			size_t chunk;
			counter++;
			memcpy (material + 24, &counter, 8);
			h = SV_SipHash24 (seedkey, material, sizeof(material));
			chunk = (len - pos) < 8 ? (len - pos) : 8;
			memcpy (out + pos, &h, chunk);
			pos += chunk;
		}
	}
}

uint32 SV_Sec_RandomU32 (void)
{
	uint32 val = 0;
	SV_Sec_RandomBytes ((byte *)&val, sizeof(val));
	return val;
}

/*
==============================================================================
INITIALIZATION & STATELESS CHALLENGES
==============================================================================
*/

void SV_Sec_Init (void)
{
	SV_Sec_RandomBytes (sv_sec_key_cur, sizeof(sv_sec_key_cur));
	memset (sv_sec_key_prev, 0, sizeof(sv_sec_key_prev));
	sv_sec_key_epoch = 1;
	sv_sec_key_rotate_ms = curtime;
	sv_sec_has_prev_key = false;
	sv_sec_boot_ms = curtime;

	memset (sv_ip_table, 0, sizeof(sv_ip_table));
	sv_oob_egress_bytes = 0;
	sv_oob_egress_last_ms = 0;

	sv_sec_initialized = true;
}

static void SV_Sec_MaybeRotateKeys (void)
{
	if (!sv_sec_initialized)
	{
		SV_Sec_Init ();
		return;
	}

	if ((curtime - sv_sec_key_rotate_ms) >= SV_CHALLENGE_ROTATE_MS)
	{
		memcpy (sv_sec_key_prev, sv_sec_key_cur, sizeof(sv_sec_key_prev));
		SV_Sec_RandomBytes (sv_sec_key_cur, sizeof(sv_sec_key_cur));
		sv_sec_key_epoch++;
		sv_sec_key_rotate_ms = curtime;
		sv_sec_has_prev_key = true;
	}
}

static uint32 SV_Sec_ComputeChallenge (const byte key[16], const netadr_t *adr, uint32 epoch)
{
	byte	in[10];
	uint64	h;
	uint32	c;

	memcpy (in, adr->ip, 4);
	memcpy (in + 4, &adr->port, 2);
	in[6] = (byte)(epoch & 0xFFu);
	in[7] = (byte)((epoch >> 8) & 0xFFu);
	in[8] = (byte)((epoch >> 16) & 0xFFu);
	in[9] = (byte)((epoch >> 24) & 0xFFu);

	h = SV_SipHash24 (key, in, sizeof(in));
	c = (uint32)(h & 0x3FFFFFFFu);
	if (c == 0)
		c = 1;
	return c;
}

uint32 SV_Sec_MakeChallenge (const netadr_t *adr)
{
	SV_Sec_MaybeRotateKeys ();
	return SV_Sec_ComputeChallenge (sv_sec_key_cur, adr, sv_sec_key_epoch);
}

qboolean SV_Sec_VerifyChallenge (const netadr_t *adr, uint32 challenge)
{
	SV_Sec_MaybeRotateKeys ();

	if (challenge == 0 || (challenge & ~0x3FFFFFFFu) != 0)
		return false;

	if (challenge == SV_Sec_ComputeChallenge (sv_sec_key_cur, adr, sv_sec_key_epoch))
		return true;

	if (sv_sec_has_prev_key &&
		challenge == SV_Sec_ComputeChallenge (sv_sec_key_prev, adr, sv_sec_key_epoch - 1u))
		return true;

	return false;
}

/*
==============================================================================
INPUT & PATH VALIDATION
==============================================================================
*/

qboolean SV_ConstTimeStrEqual (const char *input, const char *secret)
{
	size_t i = 0;
	size_t j = 0;
	volatile unsigned int diff = 0;

	if (!input || !secret)
		return false;

	while (secret[j] != '\0')
	{
		unsigned char ca = (unsigned char)input[i];
		unsigned char cb = (unsigned char)secret[j];

		diff |= (unsigned int)(ca ^ cb);
		if (ca != '\0')
			i++;
		j++;
	}

	diff |= (unsigned int)(unsigned char)input[i];
	return diff == 0 ? true : false;
}

static qboolean SV_IsWinReservedDevice (const char *seg, size_t len)
{
	char base[8];
	size_t i;

	if (len == 0)
		return false;

	for (i = 0; i < len && seg[i] != '.'; i++)
	{
		if (i < sizeof(base) - 1)
			base[i] = (char)tolower ((unsigned char)seg[i]);
	}
	if (i >= sizeof(base))
		return false;
	base[i] = '\0';

	if (i == 3)
	{
		if (!strcmp (base, "con") || !strcmp (base, "prn") ||
			!strcmp (base, "aux") || !strcmp (base, "nul"))
			return true;
	}
	else if (i == 4)
	{
		if ((!strncmp (base, "com", 3) || !strncmp (base, "lpt", 3)) &&
			base[3] >= '1' && base[3] <= '9')
			return true;
	}

	return false;
}

qboolean SV_IsSafeRelPath (const char *path, qboolean allow_subdirs)
{
	const char *p;
	const char *seg;
	size_t len;

	if (!path || !path[0])
		return false;

	len = strlen (path);
	if (len >= MAX_QPATH)
		return false;

	if (path[0] == '/' || path[0] == '.' || path[0] == ' ')
		return false;
	if (path[len - 1] == '/' || path[len - 1] == '.' || path[len - 1] == ' ')
		return false;

	seg = path;
	for (p = path; ; p++)
	{
		unsigned char c = (unsigned char)*p;

		if (c == '\0' || c == '/')
		{
			size_t seglen = (size_t)(p - seg);

			if (c == '/' && !allow_subdirs)
				return false;

			if (seglen == 0)
				return false;
			if ((seglen == 1 && seg[0] == '.') ||
				(seglen == 2 && seg[0] == '.' && seg[1] == '.'))
				return false;
			if (seg[seglen - 1] == '.' || seg[seglen - 1] == ' ')
				return false;
			if (SV_IsWinReservedDevice (seg, seglen))
				return false;

			if (c == '\0')
				break;
			seg = p + 1;
			continue;
		}

		if (c < 0x20 || c >= 0x7f)
			return false;
		if (c == '\\' || c == ':' || c == '*' || c == '?' ||
			c == '\"' || c == '<' || c == '>' || c == '|')
			return false;

		if (c == '.' && p[1] == '.')
			return false;
	}

	return true;
}

void SV_SanitizeFormatString (char *s)
{
	char *p = s;

	if (!p)
		return;

	while ((p = strchr (p, '%')) != NULL)
	{
		unsigned char next = (unsigned char)p[1];

		if (next == '\0' || next == ' ' || next == '\t' || next == '\n' || next == '\r')
		{
			p++;
			continue;
		}
		if (next == '%')
		{
			p += 2;
			continue;
		}
		if (isalpha (next) || isdigit (next) || next == '.' || next == '*' ||
			next == '-' || next == '+' || next == '#' || next == '$')
		{
			p[0] = ' ';
		}
		p++;
	}
}

/*
==============================================================================
NAT / WHITELIST / TOKEN BUCKETS
==============================================================================
*/

static uint32 SV_AdrToIPv4 (const netadr_t *adr)
{
	uint32 ip = 0;
	memcpy (&ip, adr->ip, 4);
	return ip;
}

qboolean SV_Sec_IsWhiteholed (const netadr_t *adr)
{
	netblock_t *whitehole = &blackhole_exceptions;
	uint32 network_ip = SV_AdrToIPv4 (adr);

	while (whitehole->next)
	{
		whitehole = whitehole->next;
		if ((network_ip & whitehole->mask) == (whitehole->ip & whitehole->mask))
			return true;
	}
	return false;
}

qboolean SV_Sec_HasSpawnedOnIP (const netadr_t *adr, const netadr_t *exclude_exact)
{
	int i;
	client_t *cl;

	if (!svs.clients || !maxclients)
		return false;

	for (i = 0, cl = svs.clients; i < maxclients->intvalue; i++, cl++)
	{
		if (cl->state != cs_spawned)
			continue;
		if (!NET_CompareBaseAdr ((netadr_t *)adr, &cl->netchan.remote_address))
			continue;
		if (exclude_exact && exclude_exact->port &&
			NET_CompareAdr ((netadr_t *)exclude_exact, &cl->netchan.remote_address))
			continue;
		return true;
	}
	return false;
}

int SV_Sec_EffectiveMaxPendingPerIP (void)
{
	int base = sv_max_pending_per_ip ? sv_max_pending_per_ip->intvalue : 8;

	if (base <= 0)
		return 0;

	/* Bump to 16 for 30s post-boot/restart so NAT households reconnecting together never hit pending cap */
	if (sv_sec_initialized && (curtime - sv_sec_boot_ms) < SV_POST_BOOT_GRACE_MS && base < 16)
		return 16;

	return base;
}

qboolean SV_Sec_TokenConsume (uint32 *tokens, uint32 *last_ms, uint32 max_tokens, uint32 refill_per_sec_milli, uint32 cost)
{
	if (*last_ms == 0)
	{
		*tokens = max_tokens;
		*last_ms = curtime ? curtime : 1u;
	}
	else
	{
		uint32 now = curtime ? curtime : 1u;
		uint32 elapsed = now - *last_ms;
		if (elapsed > 0)
		{
			uint32 add;
			if (elapsed > 60000u)
				elapsed = 60000u;
			add = (uint32)(((uint64)elapsed * (uint64)refill_per_sec_milli) / 1000u);
			if (add > 0)
			{
				*tokens += add;
				if (*tokens > max_tokens)
					*tokens = max_tokens;
				*last_ms = now;
			}
		}
	}

	if (*tokens < cost)
		return false;

	*tokens -= cost;
	return true;
}

static sv_ip_bucket_t *SV_Sec_GetIPBucket (const netadr_t *adr)
{
	uint32 ip = SV_AdrToIPv4 (adr);
	uint32 set = ((ip * 2654435761u) >> 24) & (SV_IP_TABLE_SETS - 1u);
	sv_ip_bucket_t *ways = sv_ip_table[set];
	sv_ip_bucket_t *victim = &ways[0];
	uint32 oldest_age = 0;
	int i;

	for (i = 0; i < SV_IP_TABLE_WAYS; i++)
	{
		if (ways[i].used && ways[i].ip == ip)
		{
			ways[i].last_seen = curtime;
			return &ways[i];
		}
		if (!ways[i].used)
		{
			victim = &ways[i];
			oldest_age = 0xFFFFFFFFu;
		}
		else if (oldest_age != 0xFFFFFFFFu)
		{
			uint32 age = curtime - ways[i].last_seen;
			if (age >= oldest_age)
			{
				oldest_age = age;
				victim = &ways[i];
			}
		}
	}

	memset (victim, 0, sizeof(*victim));
	victim->ip = ip;
	victim->used = true;
	victim->last_seen = curtime;
	return victim;
}

qboolean SV_Sec_AllowOOB (const netadr_t *adr, sv_oob_type_t type, int est_bytes, qboolean is_exempt, qboolean has_active_player)
{
	sv_ip_bucket_t *b;
	uint32 mult = has_active_player ? 2u : 1u;
	qboolean per_ip_ok = false;

	if (!sv_sec_initialized)
		SV_Sec_Init ();

	/* Masters, addwhitehole, and NA_LOOPBACK are 100% exempt and never starved */
	if (is_exempt)
		return true;

	b = SV_Sec_GetIPBucket (adr);

	switch (type)
	{
	case SV_OOB_STATUS:
		/* burst 6, refill 2/s (2x for active player IPs) */
		per_ip_ok = SV_Sec_TokenConsume (&b->status_tokens, &b->status_last_ms, 6000u * mult, 2000u * mult, 1000u);
		break;
	case SV_OOB_INFO:
		/* burst 12, refill 4/s (2x for active player IPs) */
		per_ip_ok = SV_Sec_TokenConsume (&b->info_tokens, &b->info_last_ms, 12000u * mult, 4000u * mult, 1000u);
		break;
	case SV_OOB_CHALLENGE:
		/* burst 16, refill 4/s (2x for active player IPs) */
		per_ip_ok = SV_Sec_TokenConsume (&b->challenge_tokens, &b->challenge_last_ms, 16000u * mult, 4000u * mult, 1000u);
		break;
	}

	if (!per_ip_ok)
		return false;

	/* Global non-whitelisted OOB egress cap (sv_oob_max_kbps, default 256 KB/s) */
	if (sv_oob_max_kbps && sv_oob_max_kbps->intvalue > 0 && est_bytes > 0)
	{
		uint32 max_bytes = (uint32)sv_oob_max_kbps->intvalue * 1024u;
		if (!SV_Sec_TokenConsume (&sv_oob_egress_bytes, &sv_oob_egress_last_ms, max_bytes, max_bytes, (uint32)est_bytes))
			return false;
	}

	return true;
}

static qboolean SV_ParseIPv4Mask (const char *token, uint32 *out_ip, uint32 *out_mask)
{
	unsigned int a, b, c, d, bits = 32;
	int n;
	byte raw[4];
	uint32 ip;

	n = sscanf (token, "%u.%u.%u.%u/%u", &a, &b, &c, &d, &bits);
	if (n < 4 || a > 255 || b > 255 || c > 255 || d > 255 || bits > 32)
		return false;

	raw[0] = (byte)a;
	raw[1] = (byte)b;
	raw[2] = (byte)c;
	raw[3] = (byte)d;
	memcpy (&ip, raw, 4);

	*out_mask = NET_htonl (CalcMask ((int32)bits));
	*out_ip = ip & (*out_mask);
	return true;
}

qboolean SV_Sec_RconIsWhitelisted (const netadr_t *adr)
{
	const char *list;
	uint32 target_ip;

	if (!sv_rcon_whitelist || !sv_rcon_whitelist->string[0])
		return true;

	if (NET_IsLocalHost ((netadr_t *)adr) || SV_Sec_IsWhiteholed (adr))
		return true;

	target_ip = SV_AdrToIPv4 (adr);
	list = sv_rcon_whitelist->string;

	while (*list)
	{
		char tok[64];
		size_t tlen = 0;
		uint32 net_ip, net_mask;

		while (*list == ' ' || *list == ',' || *list == ';' || *list == '\t')
			list++;
		if (!*list)
			break;

		while (*list && *list != ' ' && *list != ',' && *list != ';' && *list != '\t')
		{
			if (tlen < sizeof(tok) - 1)
				tok[tlen++] = *list;
			list++;
		}
		tok[tlen] = '\0';

		if (SV_ParseIPv4Mask (tok, &net_ip, &net_mask))
		{
			if ((target_ip & net_mask) == net_ip)
				return true;
		}
	}

	return false;
}

void SV_Sec_RconNoteSuccess (const netadr_t *adr)
{
	sv_ip_bucket_t *b;

	if (!sv_sec_initialized)
		SV_Sec_Init ();

	b = SV_Sec_GetIPBucket (adr);
	b->rcon_fails = 0;
	b->rcon_block_until_ms = 0;
}

sv_rcon_fail_action_t SV_Sec_RconNoteFailure (const netadr_t *adr, qboolean *just_blocked)
{
	sv_ip_bucket_t *b;

	if (just_blocked)
		*just_blocked = false;

	if (!sv_sec_initialized)
		SV_Sec_Init ();

	b = SV_Sec_GetIPBucket (adr);

	if (b->rcon_block_until_ms && (int)(b->rcon_block_until_ms - curtime) > 0)
		return SV_RCON_FAIL_BLOCKED;

	if (!b->rcon_fail_window_ms || (curtime - b->rcon_fail_window_ms) >= SV_RCON_FAIL_WINDOW_MS)
	{
		b->rcon_fails = 0;
		b->rcon_fail_window_ms = curtime ? curtime : 1u;
		b->rcon_block_until_ms = 0;
	}

	b->rcon_fails++;

	if (b->rcon_fails > SV_RCON_MAX_FAILS)
	{
		b->rcon_block_until_ms = curtime + SV_RCON_BLOCK_MS;
		if (just_blocked)
			*just_blocked = true;
		return SV_RCON_FAIL_BLOCKED;
	}

	if (b->rcon_fails > SV_RCON_QUIET_AFTER)
		return SV_RCON_FAIL_QUIET;

	return SV_RCON_FAIL_REPLY;
}

/*
==============================================================================
NAT-SAFE EXPIRING AUTO-BLACKHOLES
==============================================================================
*/

#define SV_MAX_AUTO_BLACKHOLES 512

int SV_Sec_ExpireAutoBlackholes (blackhole_t *head)
{
	blackhole_t *prev = head;
	blackhole_t *bh;
	int expired = 0;

	if (!head)
		return 0;

	while ((bh = prev->next) != NULL)
	{
		if (bh->is_auto && bh->expire_time && (int)(curtime - bh->expire_time) >= 0)
		{
			prev->next = bh->next;
			Z_Free (bh);
			expired++;
			continue;
		}
		prev = bh;
	}

	return expired;
}

blackhole_t *SV_Sec_BlackholeAdd (blackhole_t *head, const netadr_t *from, qboolean isAutomatic, int mask, int method, const char *reason, qboolean *skipped_nat, qboolean *updated_existing)
{
	blackhole_t	*prev, *bh, *temp;
	blackhole_t	*lru_prev = NULL;
	uint32		lru_age = 0;
	uint32		net_ip, net_mask;
	int			auto_count = 0;
	int			ttl_sec;

	if (skipped_nat)
		*skipped_nat = false;
	if (updated_existing)
		*updated_existing = false;

	if (!head || !from)
		return NULL;

	if (isAutomatic)
	{
		if (NET_IsLocalHost ((netadr_t *)from) || SV_Sec_IsWhiteholed (from))
			return NULL;
		/* NAT-safe guard: NEVER auto-blackhole an IP that has another cs_spawned player */
		if (SV_Sec_HasSpawnedOnIP (from, from))
		{
			if (skipped_nat)
				*skipped_nat = true;
			return NULL;
		}
	}

	net_mask = NET_htonl (CalcMask (mask));
	net_ip = SV_AdrToIPv4 (from) & net_mask;

	ttl_sec = (isAutomatic && sv_blackhole_ttl) ? sv_blackhole_ttl->intvalue : 0;

	/* Expire stale entries, deduplicate matching entry, and find LRU auto entry */
	prev = head;
	while ((bh = prev->next) != NULL)
	{
		if (bh->is_auto && bh->expire_time && (int)(curtime - bh->expire_time) >= 0)
		{
			prev->next = bh->next;
			Z_Free (bh);
			continue;
		}

		if (bh->ip == net_ip && bh->mask == net_mask)
		{
			if (!isAutomatic)
			{
				/* Manual addhole overrides/upgrades auto entry to permanent */
				bh->is_auto = false;
				bh->expire_time = 0;
				bh->method = method;
				if (reason)
				{
					strncpy (bh->reason, reason, sizeof(bh->reason) - 1);
					bh->reason[sizeof(bh->reason) - 1] = '\0';
				}
				else
					bh->reason[0] = '\0';
			}
			else if (bh->is_auto)
			{
				bh->last_hit = curtime;
				bh->expire_time = ttl_sec > 0 ? (curtime + (uint32)ttl_sec * 1000u) : 0;
			}
			if (updated_existing)
				*updated_existing = true;
			return bh;
		}

		if (bh->is_auto)
		{
			uint32 age = curtime - bh->last_hit;
			auto_count++;
			if (!lru_prev || age >= lru_age)
			{
				lru_age = age;
				lru_prev = prev;
			}
		}

		prev = bh;
	}

	if (isAutomatic && auto_count >= SV_MAX_AUTO_BLACKHOLES && lru_prev && lru_prev->next)
	{
		blackhole_t *evict = lru_prev->next;
		lru_prev->next = evict->next;
		Z_Free (evict);
	}

	temp = head;
	while (temp->next)
		temp = temp->next;

	temp->next = Z_TagMalloc (sizeof(blackhole_t), TAGMALLOC_BLACKHOLE);
	if (!temp->next)
		return NULL;

	temp = temp->next;
	memset (temp, 0, sizeof(*temp));

	temp->ip = net_ip;
	temp->mask = net_mask;
	temp->method = method;
	temp->ratelimit.period = 1000;
	temp->is_auto = isAutomatic;
	temp->last_hit = curtime;
	temp->expire_time = ttl_sec > 0 ? (curtime + (uint32)ttl_sec * 1000u) : 0;

	if (reason)
	{
		strncpy (temp->reason, reason, sizeof(temp->reason) - 1);
		temp->reason[sizeof(temp->reason) - 1] = '\0';
	}

	return temp;
}

blackhole_t *SV_Sec_BlackholeMatch (blackhole_t *head, const netadr_t *from)
{
	blackhole_t	*prev = head;
	blackhole_t	*bh;
	uint32		network_ip;

	if (!head || !from)
		return NULL;

	if (SV_Sec_IsWhiteholed (from))
		return NULL;

	network_ip = SV_AdrToIPv4 (from);

	while ((bh = prev->next) != NULL)
	{
		if (bh->is_auto && bh->expire_time && (int)(curtime - bh->expire_time) >= 0)
		{
			prev->next = bh->next;
			Z_Free (bh);
			continue;
		}

		if ((network_ip & bh->mask) == (bh->ip & bh->mask))
		{
			bh->last_hit = curtime;
			return bh;
		}

		prev = bh;
	}

	return NULL;
}
