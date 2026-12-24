/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_votecore.c: Pure core voting logic, map filtering, BSP entity parsing, and legacy fallback parsing.
 */
#include "cl_votecore.h"
#include "kp_vote_baseline.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#define _snprintf snprintf
#endif

void KP_Vote_ComputeTally (const kp_vote_voter_t *voters, int max_voters, kp_vote_tally_t *out)
{
	int i;
	int spec_yes = 0, spec_no = 0, spec_abstain = 0, spec_unvoted = 0;
	int spec_voted = 0;
	int pool;

	if (!out)
		return;
	memset (out, 0, sizeof(*out));

	if (voters && max_voters > 0)
	{
		for (i = 0; i < max_voters; i++)
		{
			if (!voters[i].connected)
				continue;
			if (voters[i].is_spec)
			{
				out->spec_players++;
				switch (voters[i].choice)
				{
				case KP_VOTE_YES:     spec_yes++;     spec_voted++; break;
				case KP_VOTE_NO:      spec_no++;      spec_voted++; break;
				case KP_VOTE_ABSTAIN: spec_abstain++; break;
				default:              spec_unvoted++; break;
				}
			}
			else
			{
				out->active_players++;
				switch (voters[i].choice)
				{
				case KP_VOTE_YES:     out->yes_count++;     break;
				case KP_VOTE_NO:      out->no_count++;      break;
				case KP_VOTE_ABSTAIN: out->abstain_count++; break;
				default:              out->unvoted_count++; break;
				}
			}
		}
	}

	/* Participating pool = all active players + any spectators who actively cast
	 * a Yes/No vote (disregarding spectators who haven't voted or abstained).
	 * When no active players exist (pregame / intermission / spectator-only),
	 * all connected spectators form the voter pool.
	 * Strict >50% majority: floor(pool/2) + 1. */
	if (out->active_players > 0)
	{
		pool = out->active_players + spec_voted;
		out->yes_count += spec_yes;
		out->no_count += spec_no;
	}
	else
	{
		pool = out->spec_players;
		out->yes_count = spec_yes;
		out->no_count = spec_no;
		out->abstain_count = spec_abstain;
		out->unvoted_count = spec_unvoted;
	}

	out->needed = (pool > 0) ? ((pool / 2) + 1) : 1;
	out->score = out->yes_count - out->no_count;
	out->yes_more_needed = (out->score < out->needed) ? (out->needed - out->score) : 0;
	out->yes_total_needed = out->needed + out->no_count;

	if (out->score >= out->needed)
		out->status = KP_VSTAT_PASSED;
	else if (out->score + out->unvoted_count < out->needed)
		out->status = KP_VSTAT_FAILED;
	else
		out->status = KP_VSTAT_ACTIVE;
}

static int StrContainsI (const char *hay, const char *needle)
{
	size_t nlen;
	const char *p;

	if (!needle || !needle[0])
		return 1;
	if (!hay || !hay[0])
		return 0;

	nlen = strlen (needle);
	for (p = hay; *p; p++)
	{
		size_t k = 0;
		while (k < nlen && p[k] && tolower ((unsigned char)p[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

int KP_Vote_MapMatchesFilter (const kp_vote_map_t *m, const char *filter)
{
	if (!m)
		return 0;
	if (!filter || !filter[0])
		return 1;
	return StrContainsI (m->bsp, filter) || StrContainsI (m->title, filter);
}

int KP_Vote_FilterMaps (const kp_vote_map_t *maps, int count, const char *filter, int *out_indices, int max_out)
{
	int i, n = 0;

	if (!maps || !out_indices || count <= 0 || max_out <= 0)
		return 0;

	for (i = 0; i < count && n < max_out; i++)
	{
		if (KP_Vote_MapMatchesFilter (&maps[i], filter))
			out_indices[n++] = i;
	}
	return n;
}

static int EqCI (const char *a, const char *b)
{
	while (*a && *b)
	{
		if (tolower ((unsigned char)*a) != tolower ((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return (*a == 0 && *b == 0);
}

static int EqCILen (const char *a, const char *b, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
	{
		if (!a[i] || !b[i])
			return 0;
		if (tolower ((unsigned char)a[i]) != tolower ((unsigned char)b[i]))
			return 0;
	}
	return 1;
}

static int StartsWithCI (const char *s, const char *prefix)
{
	size_t plen;
	if (!s || !prefix)
		return 0;
	plen = strlen (prefix);
	return EqCILen (s, prefix, plen);
}

int KP_Vote_IsCrashGamedir (const char *gdir)
{
	const char *end, *seg;
	size_t len;

	if (!gdir || !gdir[0])
		return 0;

	end = gdir + strlen (gdir);
	while (end > gdir && (end[-1] == '/' || end[-1] == '\\'))
		end--;
	if (end == gdir)
		return 0;

	seg = end;
	while (seg > gdir && seg[-1] != '/' && seg[-1] != '\\')
		seg--;
	len = (size_t)(end - seg);

	if (len == 5 && EqCILen (seg, "crash", 5))
		return 1;
	if (len > 6 && EqCILen (seg, "crash_", 6))
		return 1;
	if (len > 6 && EqCILen (end - 6, "_crash", 6))
		return 1;
	return 0;
}

int KP_Vote_IsKpq2Gamedir (const char *gdir)
{
	const char *end, *seg;
	size_t len, i;

	if (!gdir || !gdir[0])
		return 0;

	end = gdir + strlen (gdir);
	while (end > gdir && (end[-1] == '/' || end[-1] == '\\'))
		end--;
	if (end == gdir)
		return 0;

	seg = end;
	while (seg > gdir && seg[-1] != '/' && seg[-1] != '\\')
		seg--;
	len = (size_t)(end - seg);
	if (len < 4)
		return 0;

	for (i = 0; i + 4 <= len; i++)
	{
		if (EqCILen (seg + i, "kpq2", 4))
			return 1;
	}
	return 0;
}

int KP_Vote_IsKpq2Map (const char *bsp)
{
	if (!bsp || !bsp[0])
		return 0;
	return StrContainsI (bsp, "kpq2");
}

int KP_Vote_MapMatchesMode (const kp_vote_map_t *m, int dm, int tp, const char *gdir)
{
	if (!m)
		return 0;
	if (KP_Vote_IsKpq2Map (m->bsp) && !KP_Vote_IsKpq2Gamedir (gdir))
		return 0;
	if (dm == 0)
		return 1;
	if (KP_Vote_IsCrashGamedir (gdir))
	{
		return ((m->flags & KP_MAPFLAG_CRASH)
			|| StartsWithCI (m->bsp, "bom_")
			|| StartsWithCI (m->bsp, "vip_")
			|| StartsWithCI (m->bsp, "xmas_bom_")
			|| StartsWithCI (m->bsp, "xmas_vip_")
			|| StartsWithCI (m->bsp, "crash_")
			|| StrContainsI (m->bsp, "_vip")) ? 1 : 0;
	}
	if (tp == 1)
	{
		return ((m->flags & KP_MAPFLAG_BAGMAN)
			|| StartsWithCI (m->bsp, "team_")
			|| StartsWithCI (m->bsp, "bm_")) ? 1 : 0;
	}
	return (m->flags & KP_MAPFLAG_DM) ? 1 : 0;
}

int KP_Vote_ServerAddrSafe (const char *addr)
{
	size_t len;
	const char *colon = NULL;
	const char *p;
	size_t host_len;
	int has_dot = 0;
	int prev_dot = 0;

	if (!addr || !addr[0])
		return 0;

	len = strlen (addr);
	if (len == 0 || len > 60)
		return 0;

	for (p = addr; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c == ':')
		{
			if (colon)
				return 0;	/* at most one :port separator */
			colon = p;
		}
		else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '-'))
		{
			return 0;
		}
	}

	host_len = colon ? (size_t)(colon - addr) : len;
	if (host_len == 0 || host_len >= KP_VOTE_ADDR_LEN)
		return 0;
	if (addr[0] == '.' || addr[0] == '-' || addr[host_len - 1] == '.' || addr[host_len - 1] == '-')
		return 0;

	for (p = addr; p < addr + host_len; p++)
	{
		if (*p == '.')
		{
			if (prev_dot)
				return 0;
			has_dot = 1;
			prev_dot = 1;
		}
		else
		{
			prev_dot = 0;
		}
	}

	if (!has_dot)
	{
		char host_buf[KP_VOTE_ADDR_LEN];
		memcpy (host_buf, addr, host_len);
		host_buf[host_len] = 0;
		if (!EqCI (host_buf, "localhost"))
			return 0;
	}

	if (colon)
	{
		const char *port_s = colon + 1;
		int port_val = 0;
		int digits = 0;

		if (!port_s[0])
			return 0;
		while (*port_s)
		{
			if (*port_s < '0' || *port_s > '9')
				return 0;
			digits++;
			if (digits > 5)
				return 0;
			port_val = port_val * 10 + (*port_s - '0');
			port_s++;
		}
		if (port_val < 1 || port_val > 65535)
			return 0;
	}

	return 1;
}

void KP_Vote_SanitizeText (const char *src, char *dst, int dst_size)
{
	int out = 0;
	int prev_space = 1;

	if (!dst || dst_size <= 0)
		return;
	dst[0] = 0;
	if (!src)
		return;

	while (*src && out + 1 < dst_size)
	{
		unsigned char c = (unsigned char)(*src++ & 0x7f);
		if (c == '\r' || c == '\n' || c == '\t')
			c = ' ';
		if (c < 32 || c == '"' || c == ';' || c == '|' || c == '$')
			continue;
		if (c == ' ')
		{
			if (prev_space)
				continue;
			prev_space = 1;
		}
		else
		{
			prev_space = 0;
		}
		dst[out++] = (char)c;
	}
	while (out > 0 && dst[out - 1] == ' ')
		out--;
	dst[out] = 0;
}

int KP_Vote_ServerMatchesFilter (const kp_vote_server_t *s, const char *filter)
{
	if (!s)
		return 0;
	if (!filter || !filter[0])
		return 1;
	return StrContainsI (s->name, filter)
		|| StrContainsI (s->addr, filter)
		|| StrContainsI (s->map, filter)
		|| StrContainsI (s->gametype, filter);
}

int KP_Vote_FilterServers (const kp_vote_server_t *servers, int count, const char *filter, int *out_indices, int max_out)
{
	int i, n = 0;

	if (!servers || !out_indices || count <= 0 || max_out <= 0)
		return 0;

	for (i = 0; i < count && n < max_out; i++)
	{
		if (KP_Vote_ServerMatchesFilter (&servers[i], filter))
			out_indices[n++] = i;
	}
	return n;
}

int KP_Vote_BotMatchesFilter (const kp_vote_bot_t *b, const char *filter)
{
	if (!b)
		return 0;
	if (!filter || !filter[0])
		return 1;
	return StrContainsI (b->name, filter)
		|| StrContainsI (b->slug, filter)
		|| StrContainsI (b->info, filter);
}

int KP_Vote_FilterBots (const kp_vote_bot_t *bots, int count, const char *filter, int *out_indices, int max_out)
{
	int i, n = 0;

	if (!bots || !out_indices || count <= 0 || max_out <= 0)
		return 0;

	for (i = 0; i < count && n < max_out; i++)
	{
		if (KP_Vote_BotMatchesFilter (&bots[i], filter))
			out_indices[n++] = i;
	}
	return n;
}

int KP_Vote_ShouldIgnoreClick (int now_ms, int last_click_ms, int debounce_ms)
{
	int dt;

	if (debounce_ms <= 0 || last_click_ms <= 0)
		return 0;
	dt = now_ms - last_click_ms;
	return (dt >= 0 && dt < debounce_ms) ? 1 : 0;
}

static const char *ParseQuotedToken (const char *p, const char *end, char *out, int out_size)
{
	int n = 0;

	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
		p++;
	if (p >= end)
		return NULL;

	if (*p == '{' || *p == '}')
	{
		if (out && out_size >= 2)
		{
			out[0] = *p;
			out[1] = 0;
		}
		return p + 1;
	}

	if (*p == '"')
	{
		p++;
		while (p < end && *p != '"')
		{
			unsigned char c = (unsigned char)*p++;
			/* Kingpin BSP worldspawn "message" strings often contain literal \n line breaks */
			if (c == '\\' && p < end && (*p == 'n' || *p == 'r' || *p == 't'))
			{
				char esc = *p++;
				if (esc == 'n' || esc == 'r')
				{
					/* Collapse repeated \n into a clean " - " separator */
					while (p + 1 < end && p[0] == '\\' && (p[1] == 'n' || p[1] == 'r'))
						p += 2;
					if (out && n > 0 && n + 3 < out_size)
					{
						while (n > 0 && out[n - 1] == ' ')
							n--;
						if (n > 0 && n + 3 < out_size && out[n - 1] != '-')
						{
							out[n++] = ' ';
							out[n++] = '-';
							out[n++] = ' ';
						}
					}
					continue;
				}
				c = ' ';
			}
			if (c == '\r' || c == '\n' || c == '\t')
				c = ' ';
			if (out && n + 1 < out_size && c >= 32 && c < 127)
				out[n++] = (char)c;
		}
		if (p < end && *p == '"')
			p++;
		if (out && out_size > 0)
		{
			while (n > 0 && out[n - 1] == ' ')
				n--;
			if (n >= 3 && out[n - 3] == ' ' && out[n - 2] == '-' && out[n - 1] == ' ')
				n -= 3;
			else if (n >= 2 && out[n - 2] == ' ' && out[n - 1] == '-')
				n -= 2;
			out[n] = 0;
		}
		return p;
	}

	while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '{' && *p != '}')
	{
		unsigned char c = (unsigned char)*p++;
		if (out && n + 1 < out_size && c >= 32 && c < 127)
			out[n++] = (char)c;
	}
	if (out && out_size > 0)
		out[n] = 0;
	return p;
}

void KP_Vote_ParseEntLump (const char *ents, int len, char *out_title, int title_size, int *out_flags)
{
	const char *p, *end;
	char key[128], val[256];
	int in_ent = 0;
	int ent_index = -1;
	int is_worldspawn = 0;
	int flags = 0;
	int has_crash_start = 0;
	int has_gang_start = 0;
	char pending_msg[KP_VOTE_TITLE_LEN];

	if (out_title && title_size > 0)
		out_title[0] = 0;
	if (out_flags)
		*out_flags = 0;
	if (!ents || len <= 0)
		return;

	p = ents;
	end = ents + len;
	pending_msg[0] = 0;

	while (p && p < end)
	{
		p = ParseQuotedToken (p, end, key, sizeof(key));
		if (!p)
			break;
		if (key[0] == '{' && key[1] == 0)
		{
			in_ent = 1;
			ent_index++;
			is_worldspawn = 0;
			pending_msg[0] = 0;
			continue;
		}
		if (key[0] == '}' && key[1] == 0)
		{
			if (in_ent && is_worldspawn && pending_msg[0] && out_title && title_size > 0 && !out_title[0])
			{
				strncpy (out_title, pending_msg, (size_t)(title_size - 1));
				out_title[title_size - 1] = 0;
			}
			in_ent = 0;
			continue;
		}
		if (!in_ent)
			continue;

		p = ParseQuotedToken (p, end, val, sizeof(val));
		if (!p)
			break;

		if (strcmp (key, "classname") == 0)
		{
			if (strcmp (val, "worldspawn") == 0)
				is_worldspawn = 1;
			else if (strcmp (val, "info_player_deathmatch") == 0)
				flags |= KP_MAPFLAG_DM;
			else if (strcmp (val, "dm_safebag") == 0 || strcmp (val, "team_cash_spawner") == 0
				|| strcmp (val, "dm_cashspawn") == 0)
				flags |= KP_MAPFLAG_BAGMAN | KP_MAPFLAG_DM;
			else if (strcmp (val, "trigger_bomb") == 0 || strcmp (val, "trigger_vip") == 0
				|| strcmp (val, "info_vip_start") == 0)
				flags |= KP_MAPFLAG_CRASH;
			else if (strcmp (val, "info_crash_start") == 0)
				has_crash_start = 1;
			else if (strcmp (val, "info_gang_start") == 0)
				has_gang_start = 1;
			else if (strcmp (val, "info_player_start") == 0)
				flags |= KP_MAPFLAG_SP;
		}
		else if (strcmp (key, "message") == 0 && (is_worldspawn || ent_index == 0))
		{
			strncpy (pending_msg, val, sizeof(pending_msg) - 1);
			pending_msg[sizeof(pending_msg) - 1] = 0;
		}
	}

	if (has_crash_start && has_gang_start)
		flags |= KP_MAPFLAG_CRASH;

	if (out_flags)
		*out_flags = flags;
}

static int ParseLegacyPrintLine (const char *line, char *out_desc, int desc_size, int *out_yes, int *out_total)
{
	char clean[512];
	const char *p;
	size_t n = 0;
	int y = 0, tot = 0;

	if (out_desc && desc_size > 0)
		out_desc[0] = 0;
	if (out_yes)
		*out_yes = 0;
	if (out_total)
		*out_total = 0;
	if (!line)
		return KP_VLEG_NONE;

	while (*line && n + 1 < sizeof(clean))
	{
		unsigned char c = (unsigned char)(*line++ & 0x7f);
		if (c == '\r' || c == '\n')
			break;
		if (c >= 32)
			clean[n++] = (char)c;
	}
	clean[n] = 0;
	if (n == 0)
		return KP_VLEG_NONE;

	/* "<player> has requested a map change to <map>. Please vote YES or NO" */
	p = strstr (clean, " has requested a map change to ");
	if (p)
	{
		char mapname[KP_VOTE_BSP_LEN];
		const char *mstart = p + strlen (" has requested a map change to ");
		size_t mlen = 0;
		while (mstart[mlen] && mstart[mlen] != '.' && mstart[mlen] != ' ' && mlen + 1 < sizeof(mapname))
		{
			mapname[mlen] = mstart[mlen];
			mlen++;
		}
		mapname[mlen] = 0;
		if (out_desc && desc_size > 0)
		{
			_snprintf (out_desc, (size_t)desc_size, "Change map: %s", mapname);
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	if (strstr (clean, " has requested admin privil"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Elect admin", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_ADMIN;
	}

	if (strstr (clean, " has called a vote to remove all bots"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Remove all bots", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	if (strstr (clean, " has called a vote to re-enable bots"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Re-enable bots", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	if (strstr (clean, " has called a vote to set bots to level teams"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Bots: Level Teams", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	/* General MonkeyMod / JoyBots vote announcement: "<player> has called a vote to <action>." */
	p = strstr (clean, " has called a vote to ");
	if (p)
	{
		const char *astart = p + strlen (" has called a vote to ");
		char act[KP_VOTE_DESC_LEN];
		size_t alen = 0;
		while (astart[alen] && astart[alen] != '.' && alen + 1 < sizeof(act))
		{
			act[alen] = astart[alen];
			alen++;
		}
		while (alen > 0 && act[alen - 1] == ' ')
			alen--;
		act[alen] = 0;
		if (act[0])
		{
			if (out_desc && desc_size > 0)
			{
				act[0] = (char)toupper ((unsigned char)act[0]);
				strncpy (out_desc, act, (size_t)(desc_size - 1));
				out_desc[desc_size - 1] = 0;
			}
			return KP_VLEG_START_MAP;
		}
	}

	/* General JoyBots vote announcement: "<player> has requested <action>. Please vote YES or NO" */
	p = strstr (clean, " has requested ");
	if (p && strstr (p, "Please vote YES or NO"))
	{
		const char *astart = p + strlen (" has requested ");
		const char *endp = strstr (astart, ". Please vote");
		char act[KP_VOTE_DESC_LEN];
		size_t alen = 0;
		while (astart[alen] && (!endp || astart + alen < endp) && alen + 1 < sizeof(act))
		{
			act[alen] = astart[alen];
			alen++;
		}
		while (alen > 0 && (act[alen - 1] == ' ' || act[alen - 1] == '.'))
			alen--;
		act[alen] = 0;
		if (act[0])
		{
			if (out_desc && desc_size > 0)
			{
				act[0] = (char)toupper ((unsigned char)act[0]);
				strncpy (out_desc, act, (size_t)(desc_size - 1));
				out_desc[desc_size - 1] = 0;
			}
			return KP_VLEG_START_MAP;
		}
	}

	/* "%d out of %d have voted YES" */
	if (sscanf (clean, "%d out of %d have voted YES", &y, &tot) == 2 && tot > 0)
	{
		if (out_yes)
			*out_yes = y;
		if (out_total)
			*out_total = tot;
		return KP_VLEG_PROGRESS;
	}

	if (strstr (clean, "vote has passed") || strstr (clean, "has been elected admin")
		|| strstr (clean, "removed by vote") || strstr (clean, "re-enabled by vote")
		|| strstr (clean, "level teams only by vote"))
		return KP_VLEG_PASSED;

	if (strstr (clean, "has been voted down") || strstr (clean, "vote failed")
		|| strstr (clean, "vote timed out") || strstr (clean, "has failed"))
		return KP_VLEG_FAILED;

	return KP_VLEG_NONE;
}

int KP_Vote_ParseLegacyPrint (const char *msg, char *out_desc, int desc_size, int *out_yes, int *out_total)
{
	const char *p;
	int best_ev = KP_VLEG_NONE;
	char best_desc[KP_VOTE_DESC_LEN];
	int best_yes = 0, best_total = 0;

	if (out_desc && desc_size > 0)
		out_desc[0] = 0;
	if (out_yes)
		*out_yes = 0;
	if (out_total)
		*out_total = 0;
	if (!msg)
		return KP_VLEG_NONE;

	best_desc[0] = 0;
	p = msg;
	while (*p)
	{
		char line[512];
		char ldesc[KP_VOTE_DESC_LEN];
		size_t ln = 0;
		int ly = 0, ltot = 0, lev;

		while (*p && *p != '\n')
		{
			unsigned char c = (unsigned char)(*p++ & 0x7f);
			if (c != '\r' && ln + 1 < sizeof(line))
				line[ln++] = (char)c;
		}
		if (*p == '\n')
			p++;
		line[ln] = 0;
		if (ln == 0)
			continue;

		lev = ParseLegacyPrintLine (line, ldesc, sizeof(ldesc), &ly, &ltot);
		if (lev == KP_VLEG_NONE)
			continue;

		if (lev == KP_VLEG_START_MAP || lev == KP_VLEG_START_ADMIN)
		{
			best_ev = lev;
			strncpy (best_desc, ldesc, sizeof(best_desc) - 1);
			best_desc[sizeof(best_desc) - 1] = 0;
			best_yes = 0;
			best_total = 0;
		}
		else if (lev == KP_VLEG_PROGRESS)
		{
			best_yes = ly;
			best_total = ltot;
			if (best_ev == KP_VLEG_NONE || best_ev == KP_VLEG_PROGRESS)
				best_ev = KP_VLEG_PROGRESS;
		}
		else if (lev == KP_VLEG_PASSED || lev == KP_VLEG_FAILED)
		{
			best_ev = lev;
		}
	}

	if (out_desc && desc_size > 0 && best_desc[0])
	{
		strncpy (out_desc, best_desc, (size_t)(desc_size - 1));
		out_desc[desc_size - 1] = 0;
	}
	if (out_yes)
		*out_yes = best_yes;
	if (out_total)
		*out_total = best_total;
	return best_ev;
}

int KP_Vote_ParseBotPrint (const char *msg, kp_vote_bot_print_t *out)
{
	const char *p;
	int updated = 0;

	if (out)
		memset (out, 0, sizeof(*out));
	if (!msg || !out)
		return 0;

	p = msg;
	while (*p)
	{
		char clean[512];
		size_t n = 0;
		const char *m;

		while (*p && *p != '\n')
		{
			unsigned char c = (unsigned char)(*p++ & 0x7f);
			if (c == '\r')
				continue;
			if (c >= 32 && n + 1 < sizeof(clean))
				clean[n++] = (char)c;
		}
		if (*p == '\n')
			p++;
		clean[n] = 0;
		if (n == 0)
			continue;

		if (strstr (clean, "All bots have been removed by vote")
			|| strstr (clean, "Bots have already been voted off"))
		{
			out->has_mode = 1;
			out->mode = 1;
			updated = 1;
		}
		else if (strstr (clean, "Bots set to level teams only by vote")
			|| strstr (clean, "Bots are already set to level teams only"))
		{
			out->has_mode = 1;
			out->mode = 2;
			updated = 1;
		}
		else if (strstr (clean, "Bots have been re-enabled by vote")
			|| strstr (clean, "Bots are already enabled")
			|| strstr (clean, "all human players left; re-enabling bots")
			|| strstr (clean, "all human players left; restoring default bot mode"))
		{
			out->has_mode = 1;
			out->mode = 0;
			updated = 1;
		}

		if ((m = strstr (clean, "The bot vote has passed (bot skill ")) != NULL)
		{
			float sk = 0.0f;
			if (sscanf (m + 35, "%f", &sk) == 1 && sk >= 0.1f && sk <= 5.0f)
			{
				out->has_skill = 1;
				out->skill = sk;
				updated = 1;
			}
		}
		else if (strstr (clean, "The bot vote has passed (bot chat OFF)"))
		{
			out->has_chat = 1;
			out->chat = 0;
			updated = 1;
		}
		else if (strstr (clean, "The bot vote has passed (bot chat ON)"))
		{
			out->has_chat = 1;
			out->chat = 1;
			updated = 1;
		}
		else if ((m = strstr (clean, "The bot vote has passed (target players = ")) != NULL)
		{
			int cnt = 0;
			if (sscanf (m + 42, "%d", &cnt) == 1 && cnt >= 0)
			{
				out->has_target = 1;
				out->target_count = cnt;
				updated = 1;
			}
		}
		else if (strstr (clean, "The bot vote has passed (bot count reset to auto)"))
		{
			out->has_target = 1;
			out->target_count = 0;
			updated = 1;
		}
	}

	return updated;
}

int KP_Vote_ShouldExpireActive (int status, int rem_ms, int local_sim, int legacy_vote, int server_kpx)
{
	if (status != KP_VSTAT_ACTIVE)
		return 0;
	if (rem_ms <= 0 && (local_sim || legacy_vote || !server_kpx))
		return 1;
	if (rem_ms <= -KP_VOTE_KPX_EXPIRE_GRACE_MS)
		return 1;
	return 0;
}

static int LegacyMapTokenChar (unsigned char c)
{
	return (isalnum (c) || c == '_' || c == '-' || c == '.');
}

int KP_Vote_ParseLegacyMapLine (const char *line, char out_maps[4][KP_VOTE_BSP_LEN])
{
	const unsigned char *p;
	int lead_spaces = 0;
	int count = 0;

	if (!line || !out_maps)
		return 0;

	p = (const unsigned char *)line;
	while (*p == ' ' || *p == '\t')
	{
		lead_spaces += (*p == '\t') ? 4 : 1;
		p++;
	}
	/* MonkeyMod Cmd_MapList_f always indents map rows by 3 spaces ("   %-17s   %s\n") */
	if (lead_spaces < 2 || *p == 0 || *p == '\r' || *p == '\n')
		return 0;

	while (*p && *p != '\r' && *p != '\n')
	{
		char tok[KP_VOTE_BSP_LEN];
		int tn = 0;

		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '\r' || *p == '\n')
			break;

		if (count >= 4)
			return 0;	/* too many words on one line -> prose sentence, not a maplist row */

		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		{
			unsigned char c = (unsigned char)(*p & 0x7f);
			if (!LegacyMapTokenChar (c))
				return 0;
			if (tn + 1 >= KP_VOTE_BSP_LEN)
				return 0;
			tok[tn++] = (char)c;
			p++;
		}
		tok[tn] = 0;

		/* Strip optional .bsp suffix */
		if (tn > 4 && tolower ((unsigned char)tok[tn - 4]) == '.'
			&& tolower ((unsigned char)tok[tn - 3]) == 'b'
			&& tolower ((unsigned char)tok[tn - 2]) == 's'
			&& tolower ((unsigned char)tok[tn - 1]) == 'p')
		{
			tok[tn - 4] = 0;
			tn -= 4;
		}
		if (tn < 2 || strstr (tok, ".."))
			return 0;

		strncpy (out_maps[count], tok, KP_VOTE_BSP_LEN - 1);
		out_maps[count][KP_VOTE_BSP_LEN - 1] = 0;
		count++;
	}

	return count;
}

int KP_Vote_ParseLegacyMapChunk (const char *msg, int *in_out_state,
	char (*out_maps)[KP_VOTE_BSP_LEN], int max_out,
	int *out_saw_header, int *out_saw_anymap, int *out_consume)
{
	const char *p;
	int total_added = 0;
	int saw_header = 0;
	int saw_anymap = 0;
	int matched_lines = 0;
	int nonblank_lines = 0;
	int state;

	if (out_saw_header) *out_saw_header = 0;
	if (out_saw_anymap) *out_saw_anymap = 0;
	if (out_consume) *out_consume = 0;
	if (!msg || !in_out_state)
		return 0;

	state = *in_out_state;
	if (state != 1 && state != 2)
		return 0;

	p = msg;
	while (*p)
	{
		char line[256];
		int ln = 0;
		const char *nl = p;

		while (*nl && *nl != '\n')
		{
			unsigned char c = (unsigned char)(*nl & 0x7f);
			if (c != '\r' && ln + 1 < (int)sizeof(line))
				line[ln++] = (char)c;
			nl++;
		}
		line[ln] = 0;
		p = (*nl == '\n') ? (nl + 1) : nl;

		{
			const char *t = line;
			while (*t == ' ' || *t == '\t')
				t++;
			if (!*t)
				continue;
		}
		nonblank_lines++;

		if (state == 1)
		{
			if (strstr (line, "Valid maps for this server") || strstr (line, "valid maps for this server"))
			{
				state = 2;
				saw_header = 1;
				matched_lines++;
				continue;
			}
			if (strstr (line, "Any map on this server may be loaded") || strstr (line, "Unknown command"))
			{
				saw_anymap = 1;
				matched_lines++;
				break;
			}
		}
		else if (state == 2)
		{
			char toks[4][KP_VOTE_BSP_LEN];
			int n = KP_Vote_ParseLegacyMapLine (line, toks);
			if (n > 0)
			{
				int k;
				matched_lines++;
				for (k = 0; k < n && total_added < max_out; k++)
				{
					if (out_maps)
					{
						strncpy (out_maps[total_added], toks[k], KP_VOTE_BSP_LEN - 1);
						out_maps[total_added][KP_VOTE_BSP_LEN - 1] = 0;
					}
					total_added++;
				}
			}
			/* Interleaved non-maplist lines (deposits, kills, team joins) do NOT abort capture */
		}
	}

	*in_out_state = state;
	if (out_saw_header) *out_saw_header = saw_header;
	if (out_saw_anymap) *out_saw_anymap = saw_anymap;
	if (out_consume) *out_consume = (matched_lines > 0 && matched_lines == nonblank_lines) ? 1 : 0;
	return total_added;
}

int KP_Vote_IsLegacyCaller (const char *msg, const char *local_name)
{
	char clean[256];
	char loc[64];
	const char *p;
	size_t n = 0, ln = 0, prefix_len;

	if (!msg || !local_name || !local_name[0])
		return 0;

	while (*msg && n + 1 < sizeof(clean))
	{
		unsigned char c = (unsigned char)(*msg++ & 0x7f);
		if (c == '\r' || c == '\n')
			break;
		if (c >= 32)
			clean[n++] = (char)c;
	}
	clean[n] = 0;

	while (*local_name && ln + 1 < sizeof(loc))
	{
		unsigned char c = (unsigned char)(*local_name++ & 0x7f);
		if (c >= 32)
			loc[ln++] = (char)c;
	}
	loc[ln] = 0;
	if (ln == 0)
		return 0;

	p = strstr (clean, " has requested ");
	if (!p)
		p = strstr (clean, " has called a vote ");
	if (!p)
		return 0;

	prefix_len = (size_t)(p - clean);
	if (prefix_len != ln)
		return 0;
	{
		size_t i;
		for (i = 0; i < ln; i++)
		{
			if (tolower ((unsigned char)clean[i]) != tolower ((unsigned char)loc[i]))
				return 0;
		}
	}
	return 1;
}

int KP_Vote_ShouldInterceptVoteKey (int status, int my_vote)
{
	return (status == KP_VSTAT_ACTIVE && my_vote == KP_VOTE_NONE) ? 1 : 0;
}

float KP_Vote_SlideEase (float t)
{
	float inv;
	if (t <= 0.0f)
		return 0.0f;
	if (t >= 1.0f)
		return 1.0f;
	inv = 1.0f - t;
	return 1.0f - inv * inv * inv;
}

float KP_Vote_MouseSpeedScale (float sensitivity)
{
	if (!(sensitivity > 0.0f))
		sensitivity = 3.0f;
	if (sensitivity < 0.005f)
		sensitivity = 0.005f;
	if (sensitivity > 100.0f)
		sensitivity = 100.0f;
	/* 0.25 virtual px per (raw count * sensitivity): resolution-independent across
	   480p..4K and tracks the player's effective DPI (DPI * sensitivity) directly,
	   including high-DPI mice with very low sensitivity (e.g. 0.085). */
	return sensitivity * 0.25f;
}

int KP_Vote_RemainingSeconds (int msec_left, int elapsed_ms)
{
	int rem = msec_left - (elapsed_ms > 0 ? elapsed_ms : 0);
	if (rem <= 0)
		return 0;
	return (rem + 999) / 1000;
}

int KP_Vote_HudWantVisible (int status, int my_vote, int now_ms, int cast_ms, int cast_hold_ms,
	int end_ms, int result_hold_ms)
{
	if (status == KP_VSTAT_ACTIVE)
	{
		if (my_vote == KP_VOTE_NONE)
			return 1;
		if (cast_hold_ms > 0 && now_ms - cast_ms >= 0 && now_ms - cast_ms < cast_hold_ms)
			return 1;
		return 0;
	}
	if (status == KP_VSTAT_PASSED || status == KP_VSTAT_FAILED || status == KP_VSTAT_TIMEOUT)
	{
		if (result_hold_ms > 0 && now_ms - end_ms >= 0 && now_ms - end_ms < result_hold_ms)
			return 1;
		return 0;
	}
	return 0;
}

static int VoteSubstrCI (const char *hay, const char *needle)
{
	size_t nlen;
	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		size_t k = 0;
		while (k < nlen && hay[k] && tolower ((unsigned char)hay[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int VoteEqCI (const char *a, const char *b)
{
	while (*a && *b)
	{
		if (tolower ((unsigned char)*a) != tolower ((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return (*a == 0 && *b == 0) ? 1 : 0;
}

static int VotePrefixCI (const char *s, const char *prefix)
{
	while (*prefix)
	{
		if (!*s || tolower ((unsigned char)*s) != tolower ((unsigned char)*prefix))
			return 0;
		s++;
		prefix++;
	}
	return 1;
}

int KP_Vote_IsSafeServerCvar (const char *name, const char *value)
{
	static const char *const blocked_substrings[] = {
		"password", "pass", "rcon", "admin", "secret", "token", "auth", "key",
		"ban", "kick", "master", "download", "log", "file", "path", "dir",
		"cmd", "exec", "alias", "plugin", "hook", "script", "sql", "http",
		"url", "proxy", "addr", "port", "host", "bind", "cheat", "debug",
		"developer", "dedicat", "maxclient", "reserved", "recycle", "quit",
		"exit", "kill", "maplist", "mapcycle", "autorecord", "demo",
		"version", "protocol", "require_kpx", "kpx_force", "extlimits",
		"gamedir", "basedir", "cddir", "writedir", "flood", "rate",
		"uptime", "public", "sv_allow_vote", "sv_vote_", "jb_test",
		"ip", "ver",
		NULL
	};
	static const char *const allowed_exact[] = {
		"timelimit", "map_timelimit", "cashlimit", "fraglimit", "dmflags",
		"sv_gravity", "sv_maxvelocity", "sv_airaccelerate",
		"sv_reload_cancel", "g_weapon_cancel",
		"sv_easy_ladders", "sv_stealth_doors", "sv_pull_doors",
		"sv_auto_balance", "sv_no_weapon_rng", "sv_melee_balance",
		"sv_melee_cone", "sv_flame_hit", "sv_item_timers",
		"sv_activate_range", "sv_fast_respawn",
		"sv_fall_impact", "sv_magmod_drop_invuln", "sv_persist_pistol_mods",
		"sv_team_outline", "sv_antilag",
		"sv_dm_spawn_fix", "sv_allow_dm_entities", "sv_dm_cutscenes",
		"sv_respawn_time", "sv_respawn_armor", "sv_respawn_health",
		"sv_respawn_mods", "sv_respawn_weapons", "sv_respawn_ammo",
		"sv_respawn_powerups",
		"g_cashspawndelay", "g_select_empty",
		"g_props_model", "g_entity_scale", "g_unrestricted_keys", "g_rat_no_damage",
		"teamplay", "anti_spawncamp", "no_spec", "realmode",
		"idle_client", "antilag", "props", "bonus", "no_zoom",
		"weapon_spawn_delay",
		"sv_killer_health", "sv_killer_armor",
		"sv_ragdoll_corpses", "sv_gore",
		"crash_weap_order", "crash_round_hold",
		NULL
	};
	static const char *const allowed_prefixes[] = {
		"dm_", "bm_", "jb_", "g_dm_", "crash_", "bot_", "sv_bot_",
		NULL
	};
	const char *p;
	size_t nlen, vlen;
	int i, allowed = 0;

	if (!name || !name[0] || !value || !value[0])
		return 0;

	nlen = strlen (name);
	if (nlen < 2 || nlen >= 64)
		return 0;
	if (!(isalpha ((unsigned char)name[0]) || name[0] == '_'))
		return 0;
	for (p = name; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (!(isalnum (c) || c == '_'))
			return 0;
	}

	vlen = strlen (value);
	if (vlen == 0 || vlen >= 64)
		return 0;
	for (p = value; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c < 32 || c > 126)
			return 0;
		if (c == ';' || c == '"' || c == '$' || c == '\\' || c == '`' || c == '|' || c == '&')
			return 0;
	}

	/* Block exact sensitive names that are short enough to avoid overly broad substrings */
	if (VoteEqCI (name, "game") || VoteEqCI (name, "ip") || VoteEqCI (name, "ver")
		|| VoteEqCI (name, "lan") || VoteEqCI (name, "fps") || VoteEqCI (name, "sv_fps"))
		return 0;

	/* Strict security blocklist (checked before allowlist; skips "ip"/"ver" substring on safe exacts like sv_killer_*, jb_botskill) */
	for (i = 0; blocked_substrings[i]; i++)
	{
		const char *blk = blocked_substrings[i];
		/* Allow known safe exact gameplay names containing "kill" (sv_killer_*, botskill) or "kick" (crash_kick) */
		if (strcmp (blk, "kill") == 0)
		{
			if (VoteEqCI (name, "sv_killer_health") || VoteEqCI (name, "sv_killer_armor")
				|| VotePrefixCI (name, "jb_") || VotePrefixCI (name, "bot_"))
				continue;
		}
		if (strcmp (blk, "kick") == 0)
		{
			if (VoteEqCI (name, "crash_kick"))
				continue;
		}
		if (strcmp (blk, "key") == 0)
		{
			if (VoteEqCI (name, "g_unrestricted_keys"))
				continue;
		}
		if (strcmp (blk, "ip") == 0)
		{
			/* Only block standalone ip or *_ip / ip_* / net_ip, not words like clip/flip/vip */
			if (VoteEqCI (name, "ip") || VotePrefixCI (name, "ip_") || VoteSubstrCI (name, "_ip"))
				return 0;
			continue;
		}
		if (strcmp (blk, "ver") == 0)
		{
			if (VoteEqCI (name, "ver") || VotePrefixCI (name, "ver_") || VoteSubstrCI (name, "_ver")
				|| VoteSubstrCI (name, "server"))
				return 0;
			continue;
		}
		if (VoteSubstrCI (name, blk))
			return 0;
	}

	for (i = 0; allowed_exact[i]; i++)
	{
		if (VoteEqCI (name, allowed_exact[i]))
		{
			allowed = 1;
			break;
		}
	}
	if (!allowed)
	{
		for (i = 0; allowed_prefixes[i]; i++)
		{
			if (VotePrefixCI (name, allowed_prefixes[i]))
			{
				allowed = 1;
				break;
			}
		}
	}

	return allowed;
}

int KP_Vote_ParseBotDbgCmd (const char *s, int *out_allowed, unsigned int *out_mask, int *out_hud)
{
	const char *w;
	int allowed = 0, hud = 0;
	unsigned int mask = 0;
	int n;

	if (!s || (unsigned char)s[0] != 0x7f || s[1] != 'p' || s[2] != ' ')
		return 0;
	w = s + 3;
	while (*w == ' ')
		w++;
	if (strncmp (w, "vbotdbg", 7) != 0 || (w[7] != ' ' && w[7] != '\t' && w[7] != '\n' && w[7] != '\r' && w[7] != 0))
		return 0;
	w += 7;
	n = sscanf (w, "%d %x %d", &allowed, &mask, &hud);
	if (n < 1)
		return 0;
	if (out_allowed)
		*out_allowed = (allowed == 1) ? 1 : 0;
	if (out_mask)
		*out_mask = (n >= 2) ? mask : 0u;
	if (out_hud)
		*out_hud = (n >= 3 && hud != 0) ? 1 : 0;
	return 1;
}

const char *KP_Vote_ToggleOppositeValue (int cur_on)
{
	return cur_on ? "0" : "1";
}

int KP_Vote_ValidateNumericInput (const char *buf, int min_v, int max_v, int allow_zero, int *out_val)
{
	const char *p;
	int val = 0;
	int digits = 0;

	if (out_val)
		*out_val = 0;
	if (!buf)
		return 0;

	p = buf;
	while (*p == ' ' || *p == '\t')
		p++;
	if (!*p)
		return 0;

	while (*p >= '0' && *p <= '9')
	{
		digits++;
		if (digits > 7)
			return 0;
		val = val * 10 + (*p - '0');
		p++;
	}
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p != 0 || digits == 0)
		return 0;

	if (val == 0)
	{
		if (!allow_zero && min_v > 0)
			return 0;
		if (out_val)
			*out_val = 0;
		return 1;
	}

	if (val < min_v || val > max_v)
		return 0;

	if (out_val)
		*out_val = val;
	return 1;
}

int KP_Vote_BotSkillTierFromFloat (float skill)
{
	if (skill < 0.75f)
		return 0;	/* Soft (0.65) */
	if (skill < 0.925f)
		return 1;	/* Easy (0.85) */
	if (skill < 1.125f)
		return 2;	/* Medium (1.00) */
	if (skill < 1.375f)
		return 3;	/* Hard (1.25) */
	return 4;		/* Real (1.50) */
}

const char *KP_Vote_BotSkillTierLabel (int tier)
{
	static const char *const labels[KP_VOTE_BOTSKILL_COUNT] = {
		"Soft", "Easy", "Medium", "Hard", "Real"
	};
	if (tier < 0)
		tier = 0;
	if (tier >= KP_VOTE_BOTSKILL_COUNT)
		tier = KP_VOTE_BOTSKILL_COUNT - 1;
	return labels[tier];
}

const char *KP_Vote_BotSkillTierArg (int tier)
{
	static const char *const args[KP_VOTE_BOTSKILL_COUNT] = {
		"soft", "easy", "medium", "hard", "real"
	};
	if (tier < 0)
		tier = 0;
	if (tier >= KP_VOTE_BOTSKILL_COUNT)
		tier = KP_VOTE_BOTSKILL_COUNT - 1;
	return args[tier];
}

int KP_Vote_ParseBotStateCmd (const char *s, int *out_mode,
	float *out_skill, int *out_has_skill, int *out_chat, int *out_has_chat)
{
	const char *w;
	int mode = 0, chat = 1;
	float skill = 1.0f;
	int n;

	if (out_has_skill)
		*out_has_skill = 0;
	if (out_has_chat)
		*out_has_chat = 0;
	if (!s || (unsigned char)s[0] != 0x7f || s[1] != 'p' || s[2] != ' ')
		return 0;
	w = s + 3;
	while (*w == ' ')
		w++;
	if (strncmp (w, "vbots", 5) != 0 || (w[5] != ' ' && w[5] != '\t'))
		return 0;
	w += 5;
	n = sscanf (w, "%d %f %d", &mode, &skill, &chat);
	if (n < 1)
		return 0;
	if (out_mode)
		*out_mode = (mode == 1 || mode == 2) ? mode : 0;
	if (n >= 2 && skill >= 0.1f && skill <= 5.0f)
	{
		if (out_skill)
			*out_skill = skill;
		if (out_has_skill)
			*out_has_skill = 1;
	}
	if (n >= 3)
	{
		if (out_chat)
			*out_chat = (chat != 0) ? 1 : 0;
		if (out_has_chat)
			*out_has_chat = 1;
	}
	return 1;
}

float KP_Vote_ComputeMenuScale (int vid_w, int vid_h, float menusize_val, float hudsize_val, int can_scale_2d)
{
	float s, cap;

	if (!can_scale_2d || vid_w <= 0 || vid_h <= 600)
		return 1.0f;

	if (menusize_val >= 1.0f)
	{
		s = menusize_val;
	}
	else if (hudsize_val >= 0.0f)
	{
		float n = hudsize_val > 10.0f ? 10.0f : hudsize_val;
		float vh = (float)vid_h - ((float)vid_h - 600.0f) * n * 0.1f;
		s = (vh > 1.0f) ? ((float)vid_h / vh) : 1.0f;
	}
	else
	{
		s = (float)vid_h * (1.0f / 600.0f);
	}

	cap = (float)vid_w * (1.0f / 640.0f);
	if ((float)vid_h * (1.0f / 480.0f) < cap)
		cap = (float)vid_h * (1.0f / 480.0f);
	if (s > cap)
		s = cap;
	if (s < 1.0f)
		s = 1.0f;
	return s;
}

float KP_Vote_ComputeHudPanelScale (int vid_w, int vid_h, float gui_scale, int panel_w, int panel_h, int can_scale_2d)
{
	float s, cap_w, cap_h;

	if (!can_scale_2d || vid_w <= 0 || vid_h <= 0)
		return 1.0f;

	if (gui_scale < 1.0f)
		gui_scale = 1.0f;

	s = gui_scale * 1.50f;
	if (panel_w > 0)
	{
		cap_w = ((float)vid_w * 0.44f) / (float)panel_w;
		if (s > cap_w)
			s = cap_w;
	}
	if (panel_h > 0)
	{
		cap_h = ((float)vid_h * 0.22f) / (float)panel_h;
		if (s > cap_h)
			s = cap_h;
	}
	if (s < 1.0f)
		s = 1.0f;
	return s;
}

static int CmpCI (const char *a, const char *b)
{
	while (*a && *b)
	{
		int ca = tolower ((unsigned char)*a);
		int cb = tolower ((unsigned char)*b);
		if (ca != cb)
			return ca - cb;
		a++;
		b++;
	}
	return tolower ((unsigned char)*a) - tolower ((unsigned char)*b);
}

static int VoteMapCmpAlpha (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	return CmpCI (ma->bsp, mb->bsp);
}

static int VoteMapCmpPopular (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	if (ma->plays != mb->plays)
		return (mb->plays > ma->plays) ? 1 : -1;
	return CmpCI (ma->bsp, mb->bsp);
}

static int VoteMapCmpDate (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	unsigned int ta = KP_Vote_SanitizeMtime (ma->mtime);
	unsigned int tb = KP_Vote_SanitizeMtime (mb->mtime);
	if (ta != tb)
		return (tb > ta) ? 1 : -1;
	return CmpCI (ma->bsp, mb->bsp);
}

void KP_Vote_SortMaps (kp_vote_map_t *maps, int count, int sort_mode)
{
	if (!maps || count <= 1)
		return;
	if (sort_mode == KP_MAPSORT_DATE)
		qsort (maps, (size_t)count, sizeof(maps[0]), VoteMapCmpDate);
	else if (sort_mode == KP_MAPSORT_POPULAR)
		qsort (maps, (size_t)count, sizeof(maps[0]), VoteMapCmpPopular);
	else
		qsort (maps, (size_t)count, sizeof(maps[0]), VoteMapCmpAlpha);
}

const char *KP_Vote_MapSortLabel (int sort_mode)
{
	switch (sort_mode)
	{
	case KP_MAPSORT_POPULAR: return "Popular";
	case KP_MAPSORT_DATE:    return "Date";
	default:                 return "A - Z";
	}
}

int KP_Vote_NextMapSortMode (int sort_mode)
{
	if (sort_mode < 0 || sort_mode >= KP_MAPSORT_COUNT)
		return KP_MAPSORT_POPULAR;
	return (sort_mode + 1) % KP_MAPSORT_COUNT;
}

int KP_Vote_CatalogCount (void)
{
	return KP_VOTE_CATALOG_COUNT;
}

int KP_Vote_LookupCatalog (const char *bsp, kp_vote_catalog_info_t *out)
{
	int lo = 0;
	int hi = KP_VOTE_CATALOG_COUNT - 1;

	if (out)
		memset (out, 0, sizeof(*out));
	if (!bsp || !bsp[0])
		return 0;

	while (lo <= hi)
	{
		int mid = lo + (hi - lo) / 2;
		int cmp = CmpCI (bsp, kp_vote_catalog[mid].bsp);
		if (cmp == 0)
		{
			if (out)
			{
				out->bsp        = kp_vote_catalog[mid].bsp;
				out->title      = kp_vote_catalog[mid].title;
				out->flags      = (int)kp_vote_catalog[mid].flags;
				out->base_plays = (int)kp_vote_catalog[mid].base_plays;
				out->base_mtime = KP_Vote_SanitizeMtime (kp_vote_catalog[mid].base_mtime);
			}
			return 1;
		}
		if (cmp < 0)
			hi = mid - 1;
		else
			lo = mid + 1;
	}
	return 0;
}

int KP_Vote_BaselineMapPlays (const char *bsp)
{
	kp_vote_catalog_info_t info;
	if (KP_Vote_LookupCatalog (bsp, &info))
		return info.base_plays;
	return 0;
}

static unsigned int VoteCrc32UpdateByte (unsigned int crc, unsigned char b)
{
	int k;
	crc ^= (unsigned int)b;
	for (k = 0; k < 8; k++)
	{
		if (crc & 1u)
			crc = (crc >> 1) ^ 0xEDB88320u;
		else
			crc >>= 1;
	}
	return crc;
}

static unsigned int VoteCrc32UpdateU32 (unsigned int crc, unsigned int v)
{
	crc = VoteCrc32UpdateByte (crc, (unsigned char)(v & 0xFFu));
	crc = VoteCrc32UpdateByte (crc, (unsigned char)((v >> 8) & 0xFFu));
	crc = VoteCrc32UpdateByte (crc, (unsigned char)((v >> 16) & 0xFFu));
	crc = VoteCrc32UpdateByte (crc, (unsigned char)((v >> 24) & 0xFFu));
	return crc;
}

static unsigned int VoteCrc32UpdateStrLower (unsigned int crc, const char *s)
{
	if (!s)
		return crc;
	while (*s)
	{
		crc = VoteCrc32UpdateByte (crc, (unsigned char)tolower ((unsigned char)*s));
		s++;
	}
	return crc;
}

static unsigned int VoteCrc32UpdateStr (unsigned int crc, const char *s)
{
	if (!s)
		return crc;
	while (*s)
	{
		crc = VoteCrc32UpdateByte (crc, (unsigned char)*s);
		s++;
	}
	return crc;
}

unsigned int KP_Vote_HashMapList (const kp_vote_map_t *maps, int count)
{
	unsigned int crc = 0xFFFFFFFFu;
	int i;

	if (!maps || count <= 0)
		return 0u;

	crc = VoteCrc32UpdateU32 (crc, (unsigned int)count);
	for (i = 0; i < count; i++)
	{
		crc = VoteCrc32UpdateStrLower (crc, maps[i].bsp);
		crc = VoteCrc32UpdateByte (crc, 0x1Fu);
		crc = VoteCrc32UpdateStr (crc, maps[i].title);
		crc = VoteCrc32UpdateByte (crc, 0x1Fu);
		crc = VoteCrc32UpdateU32 (crc, (unsigned int)(maps[i].plays > 0 ? maps[i].plays : 0));
		crc = VoteCrc32UpdateU32 (crc, maps[i].mtime);
		crc = VoteCrc32UpdateByte (crc, 0x1Eu);
	}
	crc ^= 0xFFFFFFFFu;
	return (crc == 0u) ? 1u : crc;
}

int KP_Vote_ParseMapCacheLine (const char *line, char *out_bsp, int bsp_size,
	unsigned int *out_filesize, unsigned int *out_mtime, int *out_flags,
	char *out_title, int title_size)
{
	const char *p;
	int n = 0;
	unsigned int fsize = 0u, mtime = 0u;
	int flags = 0;
	int has_digits;

	if (out_bsp && bsp_size > 0) out_bsp[0] = 0;
	if (out_title && title_size > 0) out_title[0] = 0;
	if (out_filesize) *out_filesize = 0u;
	if (out_mtime) *out_mtime = 0u;
	if (out_flags) *out_flags = 0;

	if (!line)
		return 0;
	p = line;
	while (*p == ' ' || *p == '\t')
		p++;
	if (!*p || *p == '#' || *p == '\r' || *p == '\n')
		return 0;

	/* Field 1: bsp */
	while (*p && *p != ',' && *p != '\r' && *p != '\n')
	{
		if (out_bsp && n + 1 < bsp_size)
			out_bsp[n++] = *p;
		p++;
	}
	if (out_bsp && bsp_size > 0)
		out_bsp[n] = 0;
	if (*p != ',' || n == 0)
		return 0;
	if (out_bsp && EqCI (out_bsp, "bsp"))
		return 0; /* CSV header line */
	p++;

	/* Field 2: filesize */
	has_digits = 0;
	while (*p >= '0' && *p <= '9')
	{
		unsigned int d = (unsigned int)(*p - '0');
		if (fsize < 429496729u || (fsize == 429496729u && d <= 5u))
			fsize = fsize * 10u + d;
		has_digits = 1;
		p++;
	}
	if (!has_digits || *p != ',')
		return 0;
	p++;

	/* Field 3: mtime */
	has_digits = 0;
	while (*p >= '0' && *p <= '9')
	{
		unsigned int d = (unsigned int)(*p - '0');
		if (mtime < 429496729u || (mtime == 429496729u && d <= 5u))
			mtime = mtime * 10u + d;
		has_digits = 1;
		p++;
	}
	if (!has_digits || *p != ',')
		return 0;
	p++;

	/* Field 4: flags */
	has_digits = 0;
	while (*p >= '0' && *p <= '9')
	{
		if (flags < 1000000)
			flags = flags * 10 + (*p - '0');
		has_digits = 1;
		p++;
	}
	if (!has_digits || *p != ',')
		return 0;
	p++;

	/* Field 5: title (optional RFC-4180 double-quoted CSV string) */
	n = 0;
	if (*p == '"')
	{
		p++;
		while (*p && *p != '\r' && *p != '\n')
		{
			if (*p == '"')
			{
				if (p[1] == '"')
				{
					if (out_title && n + 1 < title_size)
						out_title[n++] = '"';
					p += 2;
					continue;
				}
				p++;
				break;
			}
			if (out_title && n + 1 < title_size)
				out_title[n++] = *p;
			p++;
		}
	}
	else
	{
		while (*p && *p != '\r' && *p != '\n')
		{
			if (out_title && n + 1 < title_size)
				out_title[n++] = *p;
			p++;
		}
	}
	if (out_title && title_size > 0)
		out_title[n] = 0;

	if (out_filesize) *out_filesize = fsize;
	if (out_mtime) *out_mtime = mtime;
	if (out_flags) *out_flags = flags;
	return 1;
}

int KP_Vote_FormatMapCacheLine (const char *bsp, unsigned int filesize, unsigned int mtime,
	int flags, const char *title, char *out_line, int out_size)
{
	int len;
	int need_quote = 0;
	const char *t = title ? title : "";
	const char *p;

	if (!bsp || !bsp[0] || !out_line || out_size < 32)
		return 0;

	for (p = t; *p; p++)
	{
		if (*p == ',' || *p == '"' || *p == '\r' || *p == '\n')
		{
			need_quote = 1;
			break;
		}
	}

	len = _snprintf (out_line, (size_t)out_size, "%s,%u,%u,%d,", bsp, filesize, mtime, flags);
	if (len < 0 || len >= out_size - 2)
		return 0;

	if (need_quote)
	{
		if (len + 2 >= out_size)
			return 0;
		out_line[len++] = '"';
		for (p = t; *p && len + 3 < out_size; p++)
		{
			char c = (*p == '\r' || *p == '\n' || *p == '\t' || *p == '|') ? ' ' : *p;
			if (c == '"')
			{
				if (len + 4 >= out_size)
					break;
				out_line[len++] = '"';
				out_line[len++] = '"';
			}
			else
				out_line[len++] = c;
		}
		out_line[len++] = '"';
	}
	else
	{
		for (p = t; *p && len + 2 < out_size; p++)
		{
			char c = (*p == '\r' || *p == '\n' || *p == '\t' || *p == '|') ? ' ' : *p;
			out_line[len++] = c;
		}
	}
	out_line[len] = 0;
	return len;
}

unsigned int KP_Vote_SanitizeMtime (unsigned int mtime)
{
	time_t now;
	if (mtime < 852076800u) /* before 1997-01-01 UTC */
		return 0u;
	now = time (NULL);
	if (now > 915148800 && (double)mtime > (double)now + 86400.0)
		return 0u;
	return mtime;
}

void KP_Vote_FormatMapDate (unsigned int mtime, char *out, int out_size)
{
	unsigned int z, era, doe, yoe, doy, mp, d, m;
	int y;

	if (!out || out_size <= 0)
		return;
	out[0] = 0;
	mtime = KP_Vote_SanitizeMtime (mtime);
	if (mtime == 0u)
		return;

	/* Convert Unix epoch seconds to UTC YYYY-MM-DD (Howard Hinnant civil_from_days). */
	z = (mtime / 86400u) + 719468u;
	era = z / 146097u;
	doe = z - era * 146097u;
	yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
	y = (int)(yoe + era * 400u);
	doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
	mp = (5u * doy + 2u) / 153u;
	d = doy - (153u * mp + 2u) / 5u + 1u;
	m = (mp < 10u) ? (mp + 3u) : (mp - 9u);
	if (m <= 2u)
		y++;
	_snprintf (out, (size_t)out_size, "%04d-%02u-%02u", y, m, d);
	out[out_size - 1] = 0;
}

int KP_Vote_AutoBalModeFromInt (int raw_val)
{
	if (raw_val <= 0)
		return 0;
	if (raw_val >= 2)
		return 2;
	return 1;
}

const char *KP_Vote_AutoBalModeLabel (int mode)
{
	switch (KP_Vote_AutoBalModeFromInt (mode))
	{
	case 0:  return "Off";
	case 2:  return "Per Round";
	default: return "Per Map";
	}
}

const char *KP_Vote_AutoBalModeArg (int mode)
{
	switch (KP_Vote_AutoBalModeFromInt (mode))
	{
	case 0:  return "0";
	case 2:  return "2";
	default: return "1";
	}
}

int KP_Vote_ParseAutoBalValue (const char *s)
{
	if (!s || !s[0])
		return -1;
	if (EqCI (s, "0") || EqCI (s, "off"))
		return 0;
	if (EqCI (s, "1") || EqCI (s, "map") || EqCI (s, "permap") || EqCI (s, "per_map"))
		return 1;
	if (EqCI (s, "2") || EqCI (s, "round") || EqCI (s, "perround") || EqCI (s, "per_round"))
		return 2;
	return -1;
}

int KP_Vote_PointBlankModeFromInt (int raw_val)
{
	if (raw_val <= 0)
		return 0;
	if (raw_val >= 2)
		return 2;
	return 1;
}

const char *KP_Vote_PointBlankModeLabel (int mode)
{
	switch (KP_Vote_PointBlankModeFromInt (mode))
	{
	case 0:  return "Off";
	case 2:  return "All";
	default: return "Shotgun";
	}
}

const char *KP_Vote_PointBlankModeArg (int mode)
{
	switch (KP_Vote_PointBlankModeFromInt (mode))
	{
	case 0:  return "0";
	case 2:  return "2";
	default: return "1";
	}
}

int KP_Vote_ParsePointBlankValue (const char *s)
{
	if (!s || !s[0])
		return -1;
	if (EqCI (s, "0") || EqCI (s, "off"))
		return 0;
	if (EqCI (s, "1") || EqCI (s, "shotgun"))
		return 1;
	if (EqCI (s, "2") || EqCI (s, "all"))
		return 2;
	return -1;
}

int KP_Vote_ApplyMapPlaysBatch (kp_vote_map_t *maps, int count, const char *payload)
{
	const char *p = payload;
	int updated = 0;

	if (!maps || count <= 0 || !payload || !payload[0])
		return 0;

	while (*p && *p != '\n' && *p != '\r')
	{
		char bsp[KP_VOTE_BSP_LEN];
		int bn = 0;
		int val = 0;
		int has_digits = 0;
		unsigned int mtime_val = 0u;
		int has_mtime = 0;
		int i;

		while (*p == ' ' || *p == '\t' || *p == '|')
			p++;
		if (!*p || *p == '\n' || *p == '\r')
			break;

		while (*p && *p != '=' && *p != '|' && *p != '\n' && *p != '\r')
		{
			if (bn + 1 < (int)sizeof(bsp))
				bsp[bn++] = *p;
			p++;
		}
		bsp[bn] = 0;

		if (*p == '=')
		{
			p++;
			while (*p >= '0' && *p <= '9')
			{
				if (val < 100000000)
					val = val * 10 + (*p - '0');
				has_digits = 1;
				p++;
			}
			if (*p == ',')
			{
				p++;
				while (*p >= '0' && *p <= '9')
				{
					unsigned int d = (unsigned int)(*p - '0');
					if (mtime_val < 429496729u || (mtime_val == 429496729u && d <= 5u))
						mtime_val = mtime_val * 10u + d;
					has_mtime = 1;
					p++;
				}
			}
		}
		while (*p && *p != '|' && *p != '\n' && *p != '\r')
			p++;
		if (*p == '|')
			p++;

		if (bsp[0] && (has_digits || has_mtime))
		{
			for (i = 0; i < count; i++)
			{
				if (EqCI (maps[i].bsp, bsp))
				{
					int touched = 0;
					if (has_digits && val >= 0)
					{
						if (val > maps[i].plays)
							maps[i].plays = val;
						touched = 1;
					}
					if (has_mtime)
					{
						maps[i].mtime = KP_Vote_SanitizeMtime (mtime_val);
						touched = 1;
					}
					if (touched)
						updated++;
					break;
				}
			}
		}
	}
	return updated;
}

void KP_Vote_EvalSplitFlapEx (int elapsed_ms, int delay_ms, int duration_ms, kp_vote_flap_t *out)
{
	int row_ms;
	float t;

	if (!out)
		return;

	out->active = 0;
	out->phase = KP_VOTE_FLAP_REST;
	out->local_t = 1.0f;
	out->top_shade = 1.0f;
	out->bot_shade = 1.0f;
	out->flap_scale = 0.0f;
	out->flap_flare = 0.0f;
	out->flap_shade = 1.0f;

	if (elapsed_ms < 0 || delay_ms < 0 || duration_ms <= 0)
		return;

	row_ms = elapsed_ms - delay_ms;
	if (row_ms <= 0)
	{
		out->active = 1;
		out->phase = KP_VOTE_FLAP_WAIT;
		out->local_t = 0.0f;
		out->flap_scale = 1.0f;
		return;
	}
	if (row_ms >= duration_ms)
		return;

	t = (float)row_ms / (float)duration_ms;
	out->active = 1;
	out->local_t = t;
	if (t < 0.5f)
	{
		float theta = t * 3.14159265f;
		float c = (float)cos (theta);
		float s = (float)sin (theta);
		out->phase = KP_VOTE_FLAP_FOLD_TOP;
		out->top_shade = 0.72f + 0.28f * s;
		out->bot_shade = 1.0f;
		out->flap_scale = c;
		out->flap_flare = s;
		out->flap_shade = 0.44f + 0.56f * c;
	}
	else
	{
		float phi = (t - 0.5f) * 3.14159265f;
		float c = (float)cos (phi);
		float s = (float)sin (phi);
		out->phase = KP_VOTE_FLAP_UNFOLD_BOT;
		out->top_shade = 1.0f;
		out->bot_shade = 0.72f + 0.28f * s;
		out->flap_scale = s;
		out->flap_flare = c;
		out->flap_shade = 0.56f + 0.44f * s;
	}
}

void KP_Vote_EvalSplitFlap (int elapsed_ms, int row_idx, kp_vote_flap_t *out)
{
	if (row_idx < 0)
	{
		KP_Vote_EvalSplitFlapEx (-1, 0, KP_VOTE_FLAP_DURATION_MS, out);
		return;
	}
	KP_Vote_EvalSplitFlapEx (elapsed_ms, row_idx * KP_VOTE_FLAP_STAGGER_MS, KP_VOTE_FLAP_DURATION_MS, out);
}

int KP_Vote_ShouldPlayFlapTick (int now_ms, int last_sfx_ms, int any_moving, int min_interval_ms)
{
	if (!any_moving)
		return 0;
	if (min_interval_ms < 1)
		min_interval_ms = 1;
	if (last_sfx_ms <= 0)
		return 1;
	if (now_ms < last_sfx_ms)
		return 1;
	return ((now_ms - last_sfx_ms) >= min_interval_ms) ? 1 : 0;
}

int KP_Vote_LeftCategoryForScreen (int screen_id)
{
	switch (screen_id)
	{
	case KP_VSCR_SERVER:   return KP_VCAT_SERVER;
	case KP_VSCR_KICK:     return KP_VCAT_KICK;
	case KP_VSCR_RESTART:  return KP_VCAT_RESTART;
	case KP_VSCR_BOTS:
	case KP_VSCR_ADDBOT:
	case KP_VSCR_BOTDBG:   return KP_VCAT_BOTS;
	case KP_VSCR_SETTINGS: return KP_VCAT_SETTINGS;
	case KP_VSCR_MAP:
	default:               return KP_VCAT_MAP;
	}
}

int KP_Vote_BotOptionCount (int botdbg_allowed)
{
	return botdbg_allowed ? 7 : 6;
}

void KP_Vote_FormatOdometer (int count, char out_digits[4])
{
	KP_Vote_FormatOdometerEx (count, out_digits, 4);
}

int KP_Vote_FormatOdometerEx (int count, char *out_digits, int max_digits)
{
	if (!out_digits || max_digits < 4)
	{
		if (out_digits && max_digits > 0)
			out_digits[0] = '\0';
		return 0;
	}
	if (count < 0)
		count = 0;
	if (count > 9999)
		count = 9999;
	if (count >= 1000 && max_digits >= 5)
	{
		out_digits[0] = (char)('0' + (count / 1000) % 10);
		out_digits[1] = (char)('0' + (count / 100) % 10);
		out_digits[2] = (char)('0' + (count / 10) % 10);
		out_digits[3] = (char)('0' + (count % 10));
		out_digits[4] = '\0';
		return 4;
	}
	if (count > 999)
		count = 999;
	out_digits[0] = (char)('0' + (count / 100) % 10);
	out_digits[1] = (char)('0' + (count / 10) % 10);
	out_digits[2] = (char)('0' + (count % 10));
	out_digits[3] = '\0';
	return 3;
}
