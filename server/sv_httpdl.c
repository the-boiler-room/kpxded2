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
 * server/sv_httpdl.c -- Step 5a HTTP/HTTPS FastDL configuration, strict URL +
 *                       anti-SSRF validation, \x7Fp httpdl framing & UDP fallback.
 */

#include "server.h"
#include "sv_httpdl.h"

#include <ctype.h>

#define HTTPDL_MAX_URL_LEN	512

cvar_t *sv_downloadurl = NULL;
cvar_t *sv_downloadurl_allow_private = NULL;

void SV_HttpDL_Init (void)
{
	sv_downloadurl = Cvar_Get ("sv_downloadurl", "", 0);
	sv_downloadurl->help = "Base HTTP/HTTPS FastDL mirror URL for KPX clients (e.g. https://dl.example.com/kingpin/). Default empty (UDP fallback).\n";

	sv_downloadurl_allow_private = Cvar_Get ("sv_downloadurl_allow_private", "0", 0);
	sv_downloadurl_allow_private->help = "Allow private/LAN/loopback hosts in sv_downloadurl (0 = block SSRF/private targets, 1 = allow for LAN testing). Default 0.\n";
}

const char *SV_HttpDL_StatusString (sv_httpdl_status_t st)
{
	switch (st)
	{
	case HTTPDL_OK:				return "ok";
	case HTTPDL_ERR_EMPTY:		return "empty";
	case HTTPDL_ERR_TOO_LONG:	return "too_long";
	case HTTPDL_ERR_BAD_CHAR:	return "bad_char";
	case HTTPDL_ERR_BAD_SCHEME:	return "bad_scheme";
	case HTTPDL_ERR_USERINFO:	return "userinfo_disallowed";
	case HTTPDL_ERR_QUERY_OR_FRAG: return "query_or_fragment_disallowed";
	case HTTPDL_ERR_BAD_HOST:	return "bad_host";
	case HTTPDL_ERR_PRIVATE_HOST: return "private_or_reserved_host";
	case HTTPDL_ERR_BAD_PORT:	return "bad_port";
	case HTTPDL_ERR_BAD_PATH:	return "bad_path";
	case HTTPDL_ERR_BAD_HASH:	return "bad_sha256";
	default:					return "unknown";
	}
}

static qboolean IsAsciiLowerEqual (const char *a, size_t alen, const char *lit)
{
	size_t i;
	size_t llen = strlen (lit);
	if (alen != llen)
		return false;
	for (i = 0; i < alen; i++)
	{
		int ca = (unsigned char)a[i];
		if (ca >= 'A' && ca <= 'Z')
			ca += 'a' - 'A';
		if (ca != (unsigned char)lit[i])
			return false;
	}
	return true;
}

static qboolean EndsWithIgnoreCase (const char *s, size_t slen, const char *suffix)
{
	size_t suflen = strlen (suffix);
	if (slen < suflen)
		return false;
	return IsAsciiLowerEqual (s + slen - suflen, suflen, suffix);
}

static qboolean IsPrivateIPv4 (uint32 ip)
{
	unsigned int a = (ip >> 24) & 0xFFu;
	unsigned int b = (ip >> 16) & 0xFFu;

	if (a == 0u)								return true; /* 0.0.0.0/8 */
	if (a == 10u)								return true; /* 10.0.0.0/8 (RFC1918) */
	if (a == 100u && (b >= 64u && b <= 127u))	return true; /* 100.64.0.0/10 (CGNAT) */
	if (a == 127u)								return true; /* 127.0.0.0/8 (loopback) */
	if (a == 169u && b == 254u)					return true; /* 169.254.0.0/16 (link-local / cloud metadata) */
	if (a == 172u && (b >= 16u && b <= 31u))	return true; /* 172.16.0.0/12 (RFC1918) */
	if (a == 192u && b == 168u)					return true; /* 192.168.0.0/16 (RFC1918) */
	if (a == 192u && b == 0u && (((ip >> 8) & 0xFFu) == 0u || ((ip >> 8) & 0xFFu) == 2u))
		return true; /* 192.0.0.0/24, 192.0.2.0/24 */
	if (a == 198u && (b == 18u || b == 19u))	return true; /* 198.18.0.0/15 (benchmark) */
	if (a >= 224u)								return true; /* multicast / reserved / broadcast */
	return false;
}

/* Strict dotted-quad IPv4 parser (rejects octal leading zeroes, hex, and integer shorthand). */
static qboolean ParseStrictIPv4 (const char *host, size_t len, uint32 *out_ip)
{
	uint32 parts[4];
	int part_idx = 0;
	size_t i = 0;

	while (i < len && part_idx < 4)
	{
		size_t start = i;
		uint32 val = 0;

		while (i < len && host[i] >= '0' && host[i] <= '9')
		{
			val = val * 10u + (uint32)(host[i] - '0');
			if (val > 255u)
				return false;
			i++;
		}
		if (i == start)
			return false;
		/* Reject leading zero like 0177.0.0.1 (octal SSRF bypass) */
		if ((i - start) > 1 && host[start] == '0')
			return false;

		parts[part_idx++] = val;
		if (part_idx < 4)
		{
			if (i >= len || host[i] != '.')
				return false;
			i++;
		}
	}

	if (part_idx != 4 || i != len)
		return false;

	*out_ip = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
	return true;
}

/* Detect obfuscated numeric IPv4 forms (decimal 2130706433, hex 0x7f000001, octal 0177.0.0.1) */
static qboolean LooksLikeObfuscatedNumericHost (const char *host, size_t len)
{
	size_t i;
	qboolean all_digits_or_dots = true;

	if (len == 0)
		return true;

	if (len >= 2 && host[0] == '0' && (host[1] == 'x' || host[1] == 'X'))
		return true;

	for (i = 0; i < len; i++)
	{
		char c = host[i];
		if (!((c >= '0' && c <= '9') || c == '.'))
		{
			all_digits_or_dots = false;
			break;
		}
	}
	if (all_digits_or_dots)
		return true;

	/* Last label of a valid public DNS TLD is never purely numeric (RFC 1123 / ICANN) */
	{
		size_t last_dot = len;
		qboolean last_all_num = true;
		qboolean last_hex_prefix = false;
		for (i = len; i > 0; i--)
		{
			if (host[i - 1] == '.')
			{
				last_dot = i - 1;
				break;
			}
		}
		{
			size_t lstart = (last_dot == len) ? 0 : (last_dot + 1);
			size_t llen = len - lstart;
			if (llen >= 2 && host[lstart] == '0' && (host[lstart + 1] == 'x' || host[lstart + 1] == 'X'))
				last_hex_prefix = true;
			for (i = lstart; i < len; i++)
			{
				if (host[i] < '0' || host[i] > '9')
				{
					last_all_num = false;
					break;
				}
			}
			if (llen > 0 && (last_all_num || last_hex_prefix))
				return true;
		}
	}

	return false;
}

/* Parse IPv6 literal (inside [...]) into 16 bytes for strict SSRF checking. */
static qboolean ParseIPv6Bytes (const char *s, size_t len, byte out[16])
{
	uint16 words[8];
	int nwords = 0;
	int compress_at = -1;
	size_t i = 0;

	memset (words, 0, sizeof(words));
	memset (out, 0, 16);

	if (len < 2)
		return false;

	if (s[0] == ':' && s[1] == ':')
	{
		compress_at = 0;
		i = 2;
		if (i == len)
			return true; /* "::" */
	}

	while (i < len)
	{
		size_t start = i;
		uint32 val = 0;
		int digits = 0;

		if (nwords >= 8)
			return false;

		/* Check for trailing embedded IPv4 (e.g. ::ffff:127.0.0.1) */
		{
			size_t scan;
			qboolean has_dot = false;
			for (scan = i; scan < len && s[scan] != ':'; scan++)
			{
				if (s[scan] == '.')
				{
					has_dot = true;
					break;
				}
			}
			if (has_dot)
			{
				uint32 ip4 = 0;
				if (nwords > 6 || !ParseStrictIPv4 (s + i, len - i, &ip4))
					return false;
				words[nwords++] = (uint16)((ip4 >> 16) & 0xFFFFu);
				words[nwords++] = (uint16)(ip4 & 0xFFFFu);
				i = len;
				break;
			}
		}

		while (i < len && s[i] != ':')
		{
			char c = s[i];
			uint32 d;
			if (c >= '0' && c <= '9') d = (uint32)(c - '0');
			else if (c >= 'a' && c <= 'f') d = 10u + (uint32)(c - 'a');
			else if (c >= 'A' && c <= 'F') d = 10u + (uint32)(c - 'A');
			else return false;
			if (++digits > 4)
				return false;
			val = (val << 4) | d;
			i++;
		}
		if (i == start)
			return false;

		words[nwords++] = (uint16)val;

		if (i < len)
		{
			if (s[i] != ':')
				return false;
			i++;
			if (i == len)
				return false; /* trailing single ':' */
			if (s[i] == ':')
			{
				if (compress_at >= 0)
					return false; /* multiple "::" */
				compress_at = nwords;
				i++;
			}
		}
	}

	if (compress_at >= 0)
	{
		int zeros = 8 - nwords;
		int k;
		if (zeros < 1)
			return false;
		for (k = nwords - 1; k >= compress_at; k--)
			words[k + zeros] = words[k];
		for (k = 0; k < zeros; k++)
			words[compress_at + k] = 0;
	}
	else if (nwords != 8)
	{
		return false;
	}

	for (i = 0; i < 8; i++)
	{
		out[i * 2]     = (byte)((words[i] >> 8) & 0xFFu);
		out[i * 2 + 1] = (byte)(words[i] & 0xFFu);
	}
	return true;
}

static qboolean IsPrivateIPv6 (const byte ip6[16])
{
	int i;
	qboolean all_zero_first_15 = true;
	qboolean is_v4_mapped = true;

	for (i = 0; i < 15; i++)
	{
		if (ip6[i] != 0)
			all_zero_first_15 = false;
	}
	/* :: (unspecified) and ::1 (loopback) */
	if (all_zero_first_15 && (ip6[15] == 0 || ip6[15] == 1))
		return true;

	/* fc00::/7 (unique local) */
	if ((ip6[0] & 0xFEu) == 0xFCu)
		return true;

	/* fe80::/10 (link-local) and fec0::/10 (deprecated site-local) */
	if (ip6[0] == 0xFEu && ((ip6[1] & 0xC0u) == 0x80u || (ip6[1] & 0xC0u) == 0xC0u))
		return true;

	/* ff00::/8 (multicast) */
	if (ip6[0] == 0xFFu)
		return true;

	/* ::ffff:0:0/96 (IPv4-mapped IPv6) */
	for (i = 0; i < 10; i++)
	{
		if (ip6[i] != 0)
			is_v4_mapped = false;
	}
	if (is_v4_mapped && ip6[10] == 0xFFu && ip6[11] == 0xFFu)
	{
		uint32 ip4 = ((uint32)ip6[12] << 24) | ((uint32)ip6[13] << 16)
			| ((uint32)ip6[14] << 8) | (uint32)ip6[15];
		return IsPrivateIPv4 (ip4);
	}

	/* ::/96 (deprecated IPv4-compatible IPv6, e.g. [::127.0.0.1]) */
	if (is_v4_mapped && ip6[10] == 0x00u && ip6[11] == 0x00u)
	{
		uint32 ip4 = ((uint32)ip6[12] << 24) | ((uint32)ip6[13] << 16)
			| ((uint32)ip6[14] << 8) | (uint32)ip6[15];
		return IsPrivateIPv4 (ip4);
	}

	/* 64:ff9b::/96 (RFC 6052 well-known NAT64) & 64:ff9b:1::/48 (RFC 8215 local NAT64) */
	if (ip6[0] == 0x00u && ip6[1] == 0x64u && ip6[2] == 0xFFu && ip6[3] == 0x9Bu)
	{
		if (ip6[4] == 0x00u && ip6[5] == 0x01u)
			return true;
		if (ip6[4] == 0u && ip6[5] == 0u && ip6[6] == 0u && ip6[7] == 0u
			&& ip6[8] == 0u && ip6[9] == 0u && ip6[10] == 0u && ip6[11] == 0u)
		{
			uint32 ip4 = ((uint32)ip6[12] << 24) | ((uint32)ip6[13] << 16)
				| ((uint32)ip6[14] << 8) | (uint32)ip6[15];
			return IsPrivateIPv4 (ip4);
		}
	}

	/* 2002::/16 (RFC 3056 6to4, embedded IPv4 in bytes 2..5) */
	if (ip6[0] == 0x20u && ip6[1] == 0x02u)
	{
		uint32 ip4 = ((uint32)ip6[2] << 24) | ((uint32)ip6[3] << 16)
			| ((uint32)ip6[4] << 8) | (uint32)ip6[5];
		return IsPrivateIPv4 (ip4);
	}

	return false;
}

static qboolean IsValidDnsHostname (const char *host, size_t len)
{
	size_t i = 0;
	size_t label_len = 0;

	if (len == 0 || len > 253)
		return false;
	if (host[0] == '.' || host[len - 1] == '.')
		return false;

	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)host[i];
		if (c == '.')
		{
			if (label_len == 0 || label_len > 63 || host[i - 1] == '-')
				return false;
			label_len = 0;
		}
		else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')
		{
			if (label_len == 0 && c == '-')
				return false;
			label_len++;
			if (label_len > 63)
				return false;
		}
		else
		{
			return false;
		}
	}

	if (label_len == 0 || host[len - 1] == '-')
		return false;
	return true;
}

static qboolean IsPrivateHostname (const char *host, size_t len)
{
	if (IsAsciiLowerEqual (host, len, "localhost"))
		return true;
	if (EndsWithIgnoreCase (host, len, ".localhost"))
		return true;
	if (EndsWithIgnoreCase (host, len, ".local"))
		return true;
	if (EndsWithIgnoreCase (host, len, ".internal"))
		return true;
	if (IsAsciiLowerEqual (host, len, "metadata.google.internal"))
		return true;
	return false;
}

sv_httpdl_status_t SV_HttpDL_ValidateBaseUrl (const char *url, qboolean allow_private,
	char *normalized_out, size_t normalized_size)
{
	size_t len, i;
	size_t scheme_len;
	const char *authority_start;
	const char *path_start;
	const char *host_start;
	size_t host_len;
	const char *port_start = NULL;
	size_t port_len = 0;
	qboolean is_ipv6 = false;
	uint32 ip4 = 0;

	if (!url || !url[0])
		return HTTPDL_ERR_EMPTY;

	len = strlen (url);
	if (len >= HTTPDL_MAX_URL_LEN)
		return HTTPDL_ERR_TOO_LONG;

	/* Reject control chars, whitespace, quotes, semicolons, backslashes, '$' (cvar macro expansion), high-bit bytes */
	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)url[i];
		if (c <= 32u || c >= 127u || c == '"' || c == '\'' || c == ';' || c == '\\' || c == '<' || c == '>' || c == '$')
			return HTTPDL_ERR_BAD_CHAR;
		if (c == '?' || c == '#')
			return HTTPDL_ERR_QUERY_OR_FRAG;
	}

	/* Scheme allowlist: strictly http:// or https:// */
	if (len > 8 && IsAsciiLowerEqual (url, 8, "https://"))
		scheme_len = 8;
	else if (len > 7 && IsAsciiLowerEqual (url, 7, "http://"))
		scheme_len = 7;
	else
		return HTTPDL_ERR_BAD_SCHEME;

	authority_start = url + scheme_len;
	path_start = strchr (authority_start, '/');
	{
		size_t auth_len = path_start ? (size_t)(path_start - authority_start) : strlen (authority_start);
		if (auth_len == 0)
			return HTTPDL_ERR_BAD_HOST;

		/* Reject embedded credentials (user:pass@host) */
		for (i = 0; i < auth_len; i++)
		{
			if (authority_start[i] == '@')
				return HTTPDL_ERR_USERINFO;
		}

		if (authority_start[0] == '[')
		{
			const char *close_b = memchr (authority_start, ']', auth_len);
			if (!close_b || close_b == authority_start + 1)
				return HTTPDL_ERR_BAD_HOST;
			is_ipv6 = true;
			host_start = authority_start + 1;
			host_len = (size_t)(close_b - host_start);
			if ((size_t)(close_b + 1 - authority_start) < auth_len)
			{
				if (close_b[1] != ':')
					return HTTPDL_ERR_BAD_HOST;
				port_start = close_b + 2;
				port_len = auth_len - (size_t)(port_start - authority_start);
			}
		}
		else
		{
			const char *colon = memchr (authority_start, ':', auth_len);
			host_start = authority_start;
			if (colon)
			{
				host_len = (size_t)(colon - authority_start);
				port_start = colon + 1;
				port_len = auth_len - host_len - 1;
			}
			else
			{
				host_len = auth_len;
			}
		}
	}

	if (host_len == 0)
		return HTTPDL_ERR_BAD_HOST;

	if (port_start)
	{
		uint32 port = 0;
		if (port_len == 0 || port_len > 5)
			return HTTPDL_ERR_BAD_PORT;
		for (i = 0; i < port_len; i++)
		{
			if (port_start[i] < '0' || port_start[i] > '9')
				return HTTPDL_ERR_BAD_PORT;
			port = port * 10u + (uint32)(port_start[i] - '0');
		}
		if (port == 0 || port > 65535u)
			return HTTPDL_ERR_BAD_PORT;
	}

	if (is_ipv6)
	{
		byte ip6[16];
		if (!ParseIPv6Bytes (host_start, host_len, ip6))
			return HTTPDL_ERR_BAD_HOST;
		if (!allow_private && IsPrivateIPv6 (ip6))
			return HTTPDL_ERR_PRIVATE_HOST;
	}
	else if (ParseStrictIPv4 (host_start, host_len, &ip4))
	{
		if (!allow_private && IsPrivateIPv4 (ip4))
			return HTTPDL_ERR_PRIVATE_HOST;
	}
	else
	{
		if (LooksLikeObfuscatedNumericHost (host_start, host_len))
			return HTTPDL_ERR_BAD_HOST;
		if (!IsValidDnsHostname (host_start, host_len))
			return HTTPDL_ERR_BAD_HOST;
		if (!allow_private && IsPrivateHostname (host_start, host_len))
			return HTTPDL_ERR_PRIVATE_HOST;
	}

	/* Validate optional URL path prefix (no ".." segments) */
	if (path_start)
	{
		if (strstr (path_start, "..") != NULL)
			return HTTPDL_ERR_BAD_PATH;
	}

	if (normalized_out && normalized_size > 0)
	{
		qboolean need_slash = (url[len - 1] != '/');
		size_t out_len = len + (need_slash ? 1u : 0u);
		if (out_len + 1u > normalized_size)
			return HTTPDL_ERR_TOO_LONG;
		memcpy (normalized_out, url, len);
		/* Normalize scheme to lowercase */
		for (i = 0; i < scheme_len; i++)
		{
			if (normalized_out[i] >= 'A' && normalized_out[i] <= 'Z')
				normalized_out[i] = (char)(normalized_out[i] + ('a' - 'A'));
		}
		if (need_slash)
			normalized_out[len] = '/';
		normalized_out[out_len] = '\0';
	}

	return HTTPDL_OK;
}

static qboolean IsReservedWinDeviceSegment (const char *seg, size_t len)
{
	size_t base_len = len;
	size_t i;

	for (i = 0; i < len; i++)
	{
		if (seg[i] == '.')
		{
			base_len = i;
			break;
		}
	}

	if (base_len == 3)
	{
		if (IsAsciiLowerEqual (seg, 3, "con")
			|| IsAsciiLowerEqual (seg, 3, "prn")
			|| IsAsciiLowerEqual (seg, 3, "aux")
			|| IsAsciiLowerEqual (seg, 3, "nul"))
			return true;
	}
	else if (base_len == 4)
	{
		char d = seg[3];
		if (d >= '1' && d <= '9')
		{
			if (IsAsciiLowerEqual (seg, 3, "com") || IsAsciiLowerEqual (seg, 3, "lpt"))
				return true;
		}
	}
	return false;
}

static qboolean HasBlockedExecutableExt (const char *path, size_t len)
{
	static const char *const blocked[] = {
		".exe", ".dll", ".so", ".dylib", ".bat", ".cmd",
		".ps1", ".sh", ".vbs", ".js", ".scr", ".com", ".msi", ".pif"
	};
	size_t i;

	for (i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++)
	{
		if (EndsWithIgnoreCase (path, len, blocked[i]))
			return true;
	}
	return false;
}

sv_httpdl_status_t SV_HttpDL_ValidateRelPath (const char *rel_path)
{
	size_t len, i;
	size_t seg_start = 0;

	if (!rel_path || !rel_path[0])
		return HTTPDL_ERR_EMPTY;

	len = strlen (rel_path);
	if (len >= MAX_QPATH * 2)
		return HTTPDL_ERR_TOO_LONG;

	if (rel_path[0] == '/' || rel_path[0] == '\\' || rel_path[len - 1] == '/')
		return HTTPDL_ERR_BAD_PATH;

	for (i = 0; i <= len; i++)
	{
		unsigned char c = (i < len) ? (unsigned char)rel_path[i] : (unsigned char)'/';
		if (i < len)
		{
			if (c <= 32u || c >= 127u || c == '\\' || c == ':' || c == '?' || c == '#' || c == '$'
				|| c == '"' || c == '\'' || c == ';' || c == '*' || c == '<' || c == '>' || c == '|')
				return HTTPDL_ERR_BAD_PATH;
		}
		if (c == '/')
		{
			size_t seg_len = i - seg_start;
			const char *seg = rel_path + seg_start;
			if (seg_len == 0)
				return HTTPDL_ERR_BAD_PATH;
			if ((seg_len == 1 && seg[0] == '.') || (seg_len == 2 && seg[0] == '.' && seg[1] == '.'))
				return HTTPDL_ERR_BAD_PATH;
			if (seg[seg_len - 1] == '.' || seg[seg_len - 1] == ' ')
				return HTTPDL_ERR_BAD_PATH;
			if (IsReservedWinDeviceSegment (seg, seg_len))
				return HTTPDL_ERR_BAD_PATH;
			seg_start = i + 1;
		}
	}

	if (HasBlockedExecutableExt (rel_path, len))
		return HTTPDL_ERR_BAD_PATH;

	return HTTPDL_OK;
}

sv_httpdl_status_t SV_HttpDL_ValidateSha256 (const char *sha256_hex)
{
	size_t i;

	if (!sha256_hex || !sha256_hex[0])
		return HTTPDL_OK;

	if (strlen (sha256_hex) != 64)
		return HTTPDL_ERR_BAD_HASH;

	for (i = 0; i < 64; i++)
	{
		char c = sha256_hex[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
			return HTTPDL_ERR_BAD_HASH;
	}
	return HTTPDL_OK;
}

sv_httpdl_status_t SV_HttpDL_BuildFileUrl (const char *base_url, const char *rel_path,
	qboolean allow_private, char *out_url, size_t out_size)
{
	char norm_base[HTTPDL_MAX_URL_LEN];
	sv_httpdl_status_t st;
	size_t blen, plen;

	st = SV_HttpDL_ValidateBaseUrl (base_url, allow_private, norm_base, sizeof(norm_base));
	if (st != HTTPDL_OK)
		return st;

	st = SV_HttpDL_ValidateRelPath (rel_path);
	if (st != HTTPDL_OK)
		return st;

	blen = strlen (norm_base);
	plen = strlen (rel_path);
	if (blen + plen + 1u > out_size)
		return HTTPDL_ERR_TOO_LONG;

	memcpy (out_url, norm_base, blen);
	memcpy (out_url + blen, rel_path, plen + 1u);
	return HTTPDL_OK;
}

qboolean SV_HttpDL_FormatBaseDirective (const char *base_url, qboolean allow_private,
	char *out_cmd, size_t out_size)
{
	char norm_base[HTTPDL_MAX_URL_LEN];
	int n;

	if (!out_cmd || out_size < 32)
		return false;

	if (SV_HttpDL_ValidateBaseUrl (base_url, allow_private, norm_base, sizeof(norm_base)) != HTTPDL_OK)
	{
		out_cmd[0] = '\0';
		return false;
	}

	n = Com_sprintf (out_cmd, (int)out_size, "\177p httpdl base %s\n", norm_base);
	if (n <= 0 || (size_t)n >= out_size)
	{
		out_cmd[0] = '\0';
		return false;
	}
	return true;
}

qboolean SV_HttpDL_FormatFileDirective (const char *base_url, const char *rel_path,
	const char *sha256_hex, uint64 file_size, qboolean allow_private,
	char *out_cmd, size_t out_size)
{
	char norm_base[HTTPDL_MAX_URL_LEN];
	char lower_hash[65];
	int n;

	if (!out_cmd || out_size < 32)
		return false;

	if (SV_HttpDL_ValidateBaseUrl (base_url, allow_private, norm_base, sizeof(norm_base)) != HTTPDL_OK
		|| SV_HttpDL_ValidateRelPath (rel_path) != HTTPDL_OK
		|| SV_HttpDL_ValidateSha256 (sha256_hex) != HTTPDL_OK)
	{
		out_cmd[0] = '\0';
		return false;
	}

	if (sha256_hex && sha256_hex[0])
	{
		int i;
		for (i = 0; i < 64; i++)
		{
			char c = sha256_hex[i];
			lower_hash[i] = (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
		}
		lower_hash[64] = '\0';
		n = Com_sprintf (out_cmd, (int)out_size, "\177p httpdl get %s %llu %s\n",
			rel_path, (unsigned long long)file_size, lower_hash);
	}
	else
	{
		n = Com_sprintf (out_cmd, (int)out_size, "\177p httpdl get %s %llu\n",
			rel_path, (unsigned long long)file_size);
	}

	if (n <= 0 || (size_t)n >= out_size)
	{
		out_cmd[0] = '\0';
		return false;
	}
	return true;
}
