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

/*
=================
SV_ConstTimeStrEqual

Constant-time comparison against a secret string. Loop trip count depends only
on strlen(secret) to avoid timing leaks on password verification.
=================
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

	/* Strip extension at first '.' (Windows treats "con.txt", "nul.bsp", etc. as devices) */
	for (i = 0; i < len && seg[i] != '.'; i++)
	{
		if (i < sizeof(base) - 1)
			base[i] = (char)tolower((unsigned char)seg[i]);
	}
	if (i >= sizeof(base))
		return false;
	base[i] = '\0';

	if (i == 3)
	{
		if (!strcmp(base, "con") || !strcmp(base, "prn") ||
			!strcmp(base, "aux") || !strcmp(base, "nul"))
			return true;
	}
	else if (i == 4)
	{
		if ((!strncmp(base, "com", 3) || !strncmp(base, "lpt", 3)) &&
			base[3] >= '1' && base[3] <= '9')
			return true;
	}

	return false;
}

/*
=================
SV_IsSafeRelPath

Validates a client- or command-supplied relative path against traversal,
alternate data streams, illegal characters, and Windows reserved device names.
=================
*/
qboolean SV_IsSafeRelPath (const char *path, qboolean allow_subdirs)
{
	const char *p;
	const char *seg;
	size_t len;

	if (!path || !path[0])
		return false;

	len = strlen(path);
	if (len >= MAX_QPATH)
		return false;

	/* Disallow leading/trailing slashes, dots, or spaces */
	if (path[0] == '/' || path[0] == '.' || path[0] == ' ')
		return false;
	if (path[len - 1] == '/' || path[len - 1] == '.' || path[len - 1] == ' ')
		return false;

	/* Scan characters and validate each path segment */
	seg = path;
	for (p = path; ; p++)
	{
		unsigned char c = (unsigned char)*p;

		if (c == '\0' || c == '/')
		{
			size_t seglen = (size_t)(p - seg);

			if (c == '/' && !allow_subdirs)
				return false;

			/* Reject empty segment ("//"), "." or "..", and trailing dot/space on segment */
			if (seglen == 0)
				return false;
			if ((seglen == 1 && seg[0] == '.') ||
				(seglen == 2 && seg[0] == '.' && seg[1] == '.'))
				return false;
			if (seg[seglen - 1] == '.' || seg[seglen - 1] == ' ')
				return false;
			if (SV_IsWinReservedDevice(seg, seglen))
				return false;

			if (c == '\0')
				break;
			seg = p + 1;
			continue;
		}

		/* Reject control chars, backslashes, colons (drives / ::$DATA), wildcards, quotes */
		if (c < 0x20 || c >= 0x7f)
			return false;
		if (c == '\\' || c == ':' || c == '*' || c == '?' ||
			c == '\"' || c == '<' || c == '>' || c == '|')
			return false;

		/* Reject ".." anywhere in the path */
		if (c == '.' && p[1] == '.')
			return false;
	}

	return true;
}

/*
=================
SV_SanitizeFormatString

Mode 3 format-string sanitizer: neutralizes printf format specifiers while
leaving benign percentages like "100% legit" untouched.
=================
*/
void SV_SanitizeFormatString (char *s)
{
	char *p = s;

	if (!p)
		return;

	while ((p = strchr(p, '%')) != NULL)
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
		/* Neutralize any printf flag, width, precision, length modifier, or specifier */
		if (isalpha(next) || isdigit(next) || next == '.' || next == '*' ||
			next == '-' || next == '+' || next == '#' || next == '$')
		{
			p[0] = ' ';
		}
		p++;
	}
}
