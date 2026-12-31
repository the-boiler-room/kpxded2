/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_codec_legacy.c: Legacy protocol boundary adapters (Vanilla 1.21 & MH Patch / SilentDuck)
 * housing all Step 7 vanilla fallbacks and protective wire clamps.
 */
#include "server.h"
#include "sv_codec.h"
#include <ctype.h>

void SV_Codec_DecodeArmorStat (int raw, const char *light_tag, const char *heavy_tag, const char **out_tag, int *out_val)
{
	if (out_tag)
		*out_tag = NULL;
	if (out_val)
		*out_val = 0;

	if (raw > 0 && raw < 1024)
	{
		if (out_tag)
			*out_tag = light_tag;
		if (out_val)
			*out_val = raw;
	}
	else if (raw > 1024 && raw < 2000)
	{
		/* Ignore >= 2000 (e.g. MonkeyMod/Joybots 2023 spawn-invincibility HUD flash) */
		if (out_tag)
			*out_tag = heavy_tag;
		if (out_val)
			*out_val = raw - 1024;
	}
}

qboolean SV_Codec_ParseKillerPlainMsg (const char *msg, char *killer_out, size_t killer_size, int *hp_out, qboolean *had_nl_out)
{
	const char	*scan, *had = NULL, *p;
	int			hp = 0, neg = 0, digits = 0;
	qboolean	had_nl = false;
	size_t		klen;

	if (!msg || !msg[0] || !killer_out || killer_size < 2)
		return false;

	scan = msg;
	while ((scan = strstr (scan, " had ")) != NULL)
	{
		had = scan;
		scan += 5;
	}
	if (!had || had == msg)
		return false;

	p = had + 5;
	if (*p == '-')
	{
		neg = 1;
		p++;
	}
	while (*p >= '0' && *p <= '9')
	{
		hp = hp * 10 + (*p - '0');
		digits++;
		p++;
	}
	if (digits == 0)
		return false;
	if (neg)
		hp = -hp;
	if (strncmp (p, " health", 7) != 0)
		return false;
	p += 7;
	if (*p == '\n')
	{
		had_nl = true;
		p++;
	}
	if (*p != '\0')
		return false;

	klen = (size_t)(had - msg);
	if (klen == 0 || klen >= killer_size)
		return false;
	memcpy (killer_out, msg, klen);
	killer_out[klen] = 0;
	if (hp_out)
		*hp_out = hp;
	if (had_nl_out)
		*had_nl_out = had_nl;
	return true;
}

/*
 * Translate KPX-token killer obituary lines emitted by KPX-aware Game DLLs:
 *   "<killer> had + <hp>  HH <v>  LB <v>  HL <v>\n"
 * or armor-only lines when sv_killer_health is 0 and sv_killer_armor is 1:
 *   "<killer> had HH <v>  LB <v>  HL <v>\n"
 * into clean plain English for legacy PRINT_MEDIUM clients:
 *   "<killer> had <hp> health (Armor: Head <v>H, Body <v>L, Legs <v>H)\n"
 *   "<killer> had Armor: Head <v>H, Body <v>L, Legs <v>H\n"
 * Never uses svc_centerprint.
 */
qboolean SV_Codec_TranslateKPXKillerToPlain (const char *msg, char *out, size_t out_size)
{
	const char	*scan, *had = NULL, *p;
	char		killer_name[64];
	char		armor_parts[160];
	size_t		klen, apos = 0;
	int			hp = 0, neg = 0, digits = 0, part_count = 0;
	qboolean	has_hp = false;
	qboolean	had_nl = false;

	if (!msg || !msg[0] || !out || out_size < 32)
		return false;

	scan = msg;
	while ((scan = strstr (scan, " had + ")) != NULL)
	{
		had = scan;
		scan += 7;
	}
	if (had && had != msg)
	{
		has_hp = true;
		p = had + 7;
	}
	else
	{
		/* Armor-only fallback ("<killer> had HH 50  LB 100") when sv_killer_health=0, sv_killer_armor=1 */
		had = NULL;
		scan = msg;
		while ((scan = strstr (scan, " had ")) != NULL)
		{
			had = scan;
			scan += 5;
		}
		if (!had || had == msg)
			return false;
		p = had + 5;
	}

	klen = (size_t)(had - msg);
	if (klen == 0 || klen >= sizeof(killer_name))
		return false;
	memcpy (killer_name, msg, klen);
	killer_name[klen] = 0;

	if (has_hp)
	{
		if (*p == '-')
		{
			neg = 1;
			p++;
		}
		while (*p >= '0' && *p <= '9')
		{
			hp = hp * 10 + (*p - '0');
			digits++;
			p++;
		}
		if (digits == 0)
			return false;
		if (neg)
			hp = -hp;
	}

	armor_parts[0] = 0;
	while (*p)
	{
		const char	*slot_name = NULL;
		char		grade = 0;
		int			val = 0, vdigits = 0;

		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\n')
		{
			had_nl = true;
			p++;
			if (*p == '\0')
				break;
			return false;
		}
		if (*p == '\0')
			break;

		if ((p[0] == 'H' || p[0] == 'L') && (p[1] == 'H' || p[1] == 'B' || p[1] == 'L') && (p[2] == ' ' || p[2] == '\t'))
		{
			grade = p[0];
			if (p[1] == 'H')
				slot_name = "Head";
			else if (p[1] == 'B')
				slot_name = "Body";
			else
				slot_name = "Legs";
			p += 2;
			while (*p == ' ' || *p == '\t')
				p++;
			while (*p >= '0' && *p <= '9')
			{
				val = val * 10 + (*p - '0');
				vdigits++;
				p++;
			}
			if (vdigits == 0)
				return false;

			if (apos < sizeof(armor_parts) - 1)
			{
				apos += (size_t)Com_sprintf (armor_parts + apos, (int)(sizeof(armor_parts) - apos),
					"%s%s %i%c", part_count ? ", " : "", slot_name, val, grade);
			}
			part_count++;
		}
		else
		{
			/* Unknown trailing token; leave untouched so non-killer messages are never mangled */
			return false;
		}
	}

	if (!has_hp)
	{
		if (part_count == 0)
			return false;
		Com_sprintf (out, (int)out_size, "%s had Armor: %s%s",
			killer_name, armor_parts, had_nl ? "\n" : "");
		return true;
	}

	if (part_count > 0)
		Com_sprintf (out, (int)out_size, "%s had %i health (Armor: %s)%s",
			killer_name, hp, armor_parts, had_nl ? "\n" : "");
	else
		Com_sprintf (out, (int)out_size, "%s had %i health%s",
			killer_name, hp, had_nl ? "\n" : "");
	return true;
}

static qboolean Legacy_FormatKillerStats (const client_t *cl, int print_level, const char *in_msg,
	int armor_head_raw, int armor_body_raw, int armor_legs_raw,
	qboolean has_killer_armor_stats, qboolean sv_killer_armor_on,
	char *out_msg, size_t out_size)
{
	char		killer_name[64];
	int			hp = 0;
	qboolean	had_nl = false;

	(void)cl;

	/* Step 7 strict invariant: killer health & armor ONLY in PRINT_MEDIUM, never centerprint. */
	if ((print_level & 3) != PRINT_MEDIUM || !in_msg || !in_msg[0] || !out_msg || out_size < 32)
		return false;

	/* Case A: KPX-native Game DLL sent KPX token syntax ("had + 75  HH 50  LB 100") -> plain English */
	if (SV_Codec_TranslateKPXKillerToPlain (in_msg, out_msg, out_size))
		return true;

	/* Case B: 3rd-party / JoyBots DLL sent plain "<killer> had <hp> health" -> enrich in plain English */
	if (!sv_killer_armor_on || !has_killer_armor_stats)
		return false;

	if (!SV_Codec_ParseKillerPlainMsg (in_msg, killer_name, sizeof(killer_name), &hp, &had_nl))
		return false;

	{
		const char	*htag, *btag, *ltag;
		int			hval, bval, lval;
		char		armor_parts[160];
		size_t		apos = 0;
		int			part_count = 0;

		SV_Codec_DecodeArmorStat (armor_head_raw, "L", "H", &htag, &hval);
		SV_Codec_DecodeArmorStat (armor_body_raw, "L", "H", &btag, &bval);
		SV_Codec_DecodeArmorStat (armor_legs_raw, "L", "H", &ltag, &lval);
		if (!htag && !btag && !ltag)
			return false;

		armor_parts[0] = 0;
		if (htag)
		{
			apos += (size_t)Com_sprintf (armor_parts + apos, (int)(sizeof(armor_parts) - apos),
				"Head %i%s", hval, htag);
			part_count++;
		}
		if (btag)
		{
			apos += (size_t)Com_sprintf (armor_parts + apos, (int)(sizeof(armor_parts) - apos),
				"%sBody %i%s", part_count ? ", " : "", bval, btag);
			part_count++;
		}
		if (ltag)
		{
			apos += (size_t)Com_sprintf (armor_parts + apos, (int)(sizeof(armor_parts) - apos),
				"%sLegs %i%s", part_count ? ", " : "", lval, ltag);
			part_count++;
		}

		Com_sprintf (out_msg, (int)out_size, "%s had %i health (Armor: %s)%s",
			killer_name, hp, armor_parts, had_nl ? "\n" : "");
		return true;
	}
}

static qboolean Legacy_HasExtCI (const char *path, const char *ext)
{
	size_t	plen, elen;

	if (!path || !ext)
		return false;
	plen = strlen (path);
	elen = strlen (ext);
	if (plen < elen)
		return false;
	return (Q_stricmp (path + plen - elen, ext) == 0) ? true : false;
}

static qboolean Legacy_FilterDlConfigstring (const client_t *cl, const char *dl_path)
{
	if (!dl_path || !dl_path[0])
		return false;
	/* Never advertise @moddir/ modstack entries to clients without modstack support */
	if (dl_path[0] == '@' && (!cl || !cl->has_modstack))
		return false;
	/* Stock 1.21 & MH Patch cannot decode .ogg or .mp3 audio */
	if (Legacy_HasExtCI (dl_path, ".ogg") || Legacy_HasExtCI (dl_path, ".mp3"))
		return false;
	return true;
}

qboolean SV_Legacy_IsCrashUniqueSkinDlPath (const char *dl_path)
{
	if (!dl_path || Q_strncasecmp (dl_path, "models/actors/", 14) != 0)
		return false;
	if (Legacy_HasExtCI (dl_path, "_csq.tga") || Legacy_HasExtCI (dl_path, "_cmf.tga"))
		return true;
	return false;
}

qboolean SV_Legacy_TranslateCrashPlayerSkin (const char *in_skin, char *out_skin, size_t out_size)
{
	const char	*bslash, *slash;
	size_t		mlen, slen, slash_ofs;
	const char	*body_repl = NULL, *legs_repl = NULL;

	if (!in_skin || !in_skin[0] || !out_skin || out_size < 2)
		return false;

	bslash = strchr (in_skin, '\\');
	if (!bslash)
		return false;
	slash = strchr (bslash + 1, '/');
	if (!slash || slash <= bslash + 1)
		return false;

	mlen = (size_t)(slash - (bslash + 1));
	if (!((mlen == 9 && Q_strncasecmp (bslash + 1, "male_thug", 9) == 0)
		|| (mlen == 12 && Q_strncasecmp (bslash + 1, "female_chick", 12) == 0)
		|| (mlen == 9 && Q_strncasecmp (bslash + 1, "male_runt", 9) == 0)))
		return false;

	/* Expect "/HHH BBB LLL" (12 chars) optionally followed by " <extras>" */
	if (strlen (slash) < 12)
		return false;
	if ((unsigned char)slash[1] <= ' ' || (unsigned char)slash[2] <= ' ' || (unsigned char)slash[3] <= ' ')
		return false;
	if (slash[4] != ' ' || slash[8] != ' ' || (slash[12] != '\0' && slash[12] != ' '))
		return false;

	if (Q_strncasecmp (slash + 5, "csq", 3) == 0 && Q_strncasecmp (slash + 9, "csq", 3) == 0)
	{
		body_repl = "056";
		legs_repl = "057";
	}
	else if (Q_strncasecmp (slash + 5, "cmf", 3) == 0 && Q_strncasecmp (slash + 9, "cmf", 3) == 0)
	{
		body_repl = "031";
		legs_repl = "031";
	}
	else
		return false;

	slen = strlen (in_skin);
	if (slen >= out_size)
		return false;

	memcpy (out_skin, in_skin, slen + 1);
	slash_ofs = (size_t)(slash - in_skin);
	memcpy (out_skin + slash_ofs + 5, body_repl, 3);
	memcpy (out_skin + slash_ofs + 9, legs_repl, 3);
	return true;
}

static qboolean Legacy_TranslatePlayerSkin (const client_t *cl, qboolean is_crash_game,
	const char *in_skin, char *out_skin, size_t out_size)
{
	(void)cl;
	if (!is_crash_game)
		return false;
	return SV_Legacy_TranslateCrashPlayerSkin (in_skin, out_skin, out_size);
}

static void Legacy_SanitizeEntityState (const client_t *cl, entity_state_t *state)
{
	(void)cl;
	if (!state)
		return;

	/* Strip KPX-only RF2 high bits (16..31: visual armor & team outlines) */
	state->renderfx2 &= 0xFFFF;

	/* Hard-clamp entity scale to P32 wire byte range [0..255] => [-1.0 .. 1.007874] */
	if (state->scale < -1.0f)
		state->scale = -1.0f;
	else if (state->scale > (255.0f / 127.0f - 1.0f))
		state->scale = (255.0f / 127.0f - 1.0f);
}

static void Legacy_TranslateTempEntity (const client_t *cl, byte *data, int len)
{
	(void)cl;
	/*
	 * P32 TE_SPLASH layout:
	 *   [0] = svc_temp_entity, [1] = TE_SPLASH, [2] = cnt,
	 *   [3..8] = 3x int16 pos, [9] = dir, [10] = splash_type
	 * Rewrite KPX SPLASH_ARMOR (8) -> stock SPLASH_SPARKS_P (7) (sparks with no electrical arc sound).
	 */
	if (!data || len < 11)
		return;
	if (data[0] == svc_temp_entity && data[1] == TE_SPLASH && data[10] == KPX_SPLASH_ARMOR)
		data[10] = SPLASH_SPARKS_P;
}

qboolean SV_Legacy_ParseStealthDoorPatch (const char *patch_str, int *entnum, int *channel,
	int *sound_idx, float *volume, float *attenuation, int *offset_ms)
{
	int		e = 0, ch = 0, sidx = 0, ofs = 0;
	float	vol = 0.0f, attn = 0.0f;

	if (!patch_str)
		return false;
	if (strncmp (patch_str, "\x7fp sndofs ", 10) != 0 && strncmp (patch_str, "\x7fP sndofs ", 10) != 0)
		return false;

	if (sscanf (patch_str + 10, "%d %d %d %f %f %d", &e, &ch, &sidx, &vol, &attn, &ofs) != 6)
		return false;

	if (e <= 0 || sidx <= 0)
		return false;

	/* Stock 1.21 cannot seek into a mid-stream WAV offset; attenuate slightly for soft door feedback */
	if (vol < 0.0f)
		vol = 0.0f;
	else if (vol > 1.0f)
		vol = 1.0f;
	if (ofs > 0)
	{
		vol *= 0.6f;
		if (vol < 0.05f)
			vol = 0.05f;
	}
	if (attn < 0.0f)
		attn = 0.0f;
	else if (attn >= 4.0f)
		attn = 3.984375f;

	if (entnum) *entnum = e;
	if (channel) *channel = ch;
	if (sound_idx) *sound_idx = sidx;
	if (volume) *volume = vol;
	if (attenuation) *attenuation = attn;
	if (offset_ms) *offset_ms = ofs;
	return true;
}

qboolean SV_Legacy_ParseAutoBalPatch (const char *patch_str, int *team_num, char *team_name, size_t team_name_size)
{
	const char	*p;
	int			tnum = 0;
	int			consumed = 0;
	size_t		len;

	if (!patch_str || !team_name || team_name_size < 2)
		return false;
	if (strncmp (patch_str, "\x7fp autobal ", 11) != 0 && strncmp (patch_str, "\x7fP autobal ", 11) != 0)
		return false;

	if (sscanf (patch_str + 11, "%d%n", &tnum, &consumed) != 1)
		return false;
	p = patch_str + 11 + consumed;
	while (*p == ' ' || *p == '\t')
		p++;
	if (!*p)
		return false;

	Q_strncpy (team_name, p, team_name_size - 1);
	team_name[team_name_size - 1] = 0;
	len = strlen (team_name);
	while (len > 0 && (team_name[len - 1] == '\n' || team_name[len - 1] == '\r' || team_name[len - 1] == ' ' || team_name[len - 1] == '\t'))
		team_name[--len] = 0;
	if (!team_name[0])
		return false;

	if (team_num)
		*team_num = tnum;
	return true;
}

static qboolean Legacy_HandleFilteredKPXPatch (client_t *cl, const char *patch_str)
{
	int		entnum, channel, sound_idx, offset_ms;
	float	volume, attenuation;
	int		team_num;
	char	team_name[64];

	if (!cl || cl->state != cs_spawned || !patch_str || !patch_str[0])
		return false;

	/* Step 7: Early-released stealth door fallback -> attenuated unicast svc_sound */
	if (SV_Legacy_ParseStealthDoorPatch (patch_str, &entnum, &channel, &sound_idx, &volume, &attenuation, &offset_ms))
	{
		int max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;
		if (ge && ge->edicts && entnum < ge->num_edicts && sound_idx < max_sounds && sound_idx <= 255)
		{
			edict_t *ent = EDICT_NUM (entnum);
			if (ent && ent->inuse && cl->edict)
			{
				vec3_t	origin_v;
				int		i, flags = 0, sendchan;

				for (i = 0; i < 3; i++)
					origin_v[i] = ent->s.origin[i] + 0.5f * (ent->mins[i] + ent->maxs[i]);

				/* Distance check if attenuated */
				if (attenuation > 0.0f)
				{
					vec3_t	delta;
					float	dist;
					VectorSubtract (origin_v, cl->edict->s.origin, delta);
					dist = VectorLength (delta);
					if (dist * attenuation * 0.001f >= 1.0f)
						return true;
				}

				if (volume != 1.0f)
					flags |= SND_VOLUME;
				if (attenuation != 1.0f)
					flags |= SND_ATTENUATION;
				flags |= SND_POS;
				sendchan = (entnum << 3) | (channel & 7);
				if (entnum < 8192)
					flags |= SND_ENT;

				MSG_BeginWriting (svc_sound);
				MSG_WriteByte (flags);
				MSG_WriteByte (sound_idx);
				if (flags & SND_VOLUME)
					MSG_WriteByte ((int)(volume * 255.0f));
				if (flags & SND_ATTENUATION)
					MSG_WriteByte ((int)(attenuation * 64.0f));
				if (flags & SND_ENT)
					MSG_WriteShort (sendchan);
				if (flags & SND_POS)
					MSG_WritePos (origin_v);
				SV_AddMessage (cl, (channel & CHAN_RELIABLE) ? true : false);
			}
		}
		return true;
	}

	/* Step 7: Auto-balance notification -> PRINT_HIGH text */
	if (SV_Legacy_ParseAutoBalPatch (patch_str, &team_num, team_name, sizeof(team_name)))
	{
		SV_ClientPrintf (cl, PRINT_HIGH, "Auto-Balance assigned you to %s\n", team_name);
		return true;
	}

	return false;
}

static int Legacy_ClampLayout (const client_t *cl, int netchan_buffsize)
{
	(void)cl;
	(void)netchan_buffsize;
	return 1024;
}

static qboolean LegacyStock_CheckMapCompat (const client_t *cl, qboolean kpx_active,
	const char *kpx_reason, const char *mapname, int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	const char *mname = (mapname && mapname[0]) ? mapname : "current";

	(void)cl;

	if (kpx_active)
	{
		if (reject_msg && reject_size > 0)
			Com_sprintf (reject_msg, (int)reject_size,
				"Map '%s' requires KPX (%s). Download free at %s\n",
				mname, (kpx_reason && kpx_reason[0]) ? kpx_reason : "extended limits", KPX_UPDATE_SITE_URL);
		return false;
	}

	if (lightmap_bytes > SV_IBSP_STOCK_MAX_LIGHTMAP
		|| num_faces > SV_IBSP_STOCK_MAX_FACES
		|| num_verts > SV_IBSP_STOCK_MAX_VERTS)
	{
		const char *limit_why = (lightmap_bytes > SV_IBSP_STOCK_MAX_LIGHTMAP) ? "lightmap > 8 MB"
			: ((num_faces > SV_IBSP_STOCK_MAX_FACES) ? "faces > 65536" : "vertices > 65536");
		if (reject_msg && reject_size > 0)
			Com_sprintf (reject_msg, (int)reject_size,
				"Map '%s' exceeds stock Kingpin 1.21 renderer limits (%s). Download KPX free at %s\n",
				mname, limit_why, KPX_UPDATE_SITE_URL);
		return false;
	}

	return true;
}

static qboolean LegacyMH_CheckMapCompat (const client_t *cl, qboolean kpx_active,
	const char *kpx_reason, const char *mapname, int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	const char *mname = (mapname && mapname[0]) ? mapname : "current";

	(void)cl;
	(void)lightmap_bytes;
	(void)num_faces;
	(void)num_verts;

	/* MH Patch (patched >= 4) and SilentDuck handle large IBSP lightmaps/faces/verts cleanly on P32. */
	if (kpx_active)
	{
		if (reject_msg && reject_size > 0)
			Com_sprintf (reject_msg, (int)reject_size,
				"Map '%s' requires KPX (%s). Download free at %s\n",
				mname, (kpx_reason && kpx_reason[0]) ? kpx_reason : "extended limits", KPX_UPDATE_SITE_URL);
		return false;
	}

	return true;
}

const sv_codec_t sv_codec_legacy_stock = {
	SV_CODEC_LEGACY_STOCK,
	"legacy-1.21",
	PROTOCOL_ORIGINAL,
	KPX_LEGACY_MAX_VISIBLE_ENTS,
	1024,
	false,	/* accepts_kpx_patch */
	false,	/* allow_team_outline_pvs */
	false,	/* keep_rf2_high_bits */
	false,	/* allow_modern_audio_dl */
	false,	/* allow_modstack_dl */
	LegacyStock_CheckMapCompat,
	Legacy_SanitizeEntityState,
	Legacy_FormatKillerStats,
	Legacy_TranslateTempEntity,
	Legacy_HandleFilteredKPXPatch,
	Legacy_FilterDlConfigstring,
	Legacy_TranslatePlayerSkin,
	Legacy_ClampLayout
};

const sv_codec_t sv_codec_legacy_mh = {
	SV_CODEC_LEGACY_MH,
	"legacy-mh",
	PROTOCOL_ORIGINAL,
	KPX_LEGACY_MAX_VISIBLE_ENTS,
	1024,
	false,	/* accepts_kpx_patch */
	false,	/* allow_team_outline_pvs */
	false,	/* keep_rf2_high_bits */
	false,	/* allow_modern_audio_dl */
	false,	/* allow_modstack_dl */
	LegacyMH_CheckMapCompat,
	Legacy_SanitizeEntityState,
	Legacy_FormatKillerStats,
	Legacy_TranslateTempEntity,
	Legacy_HandleFilteredKPXPatch,
	Legacy_FilterDlConfigstring,
	Legacy_TranslatePlayerSkin,
	Legacy_ClampLayout
};
