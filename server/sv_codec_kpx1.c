/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_codec_kpx1.c: KPX v1 protocol boundary adapters (Protocol 32 & Protocol 33)
 * and codec selection dispatch.
 */
#include "server.h"
#include "sv_codec.h"

extern const sv_codec_t sv_codec_legacy_stock;
extern const sv_codec_t sv_codec_legacy_mh;

static qboolean KPX1_CheckMapCompatP32 (const client_t *cl, qboolean kpx_active,
	const char *kpx_reason, const char *mapname, int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	const char *mname = (mapname && mapname[0]) ? mapname : "current";

	(void)cl;
	(void)lightmap_bytes;
	(void)num_faces;
	(void)num_verts;

	if (kpx_active)
	{
		if (reject_msg && reject_size > 0)
			Com_sprintf (reject_msg, (int)reject_size,
				"Map '%s' requires KPX Protocol 33 (%s). Update KPX at %s\n",
				mname, (kpx_reason && kpx_reason[0]) ? kpx_reason : "extended limits", KPX_UPDATE_SITE_URL);
		return false;
	}
	return true;
}

static qboolean KPX1_CheckMapCompatP33 (const client_t *cl, qboolean kpx_active,
	const char *kpx_reason, const char *mapname, int lightmap_bytes, int num_faces, int num_verts,
	char *reject_msg, size_t reject_size)
{
	(void)cl;
	(void)kpx_active;
	(void)kpx_reason;
	(void)mapname;
	(void)lightmap_bytes;
	(void)num_faces;
	(void)num_verts;
	(void)reject_msg;
	(void)reject_size;
	return true;
}

static void KPX1_SanitizeEntityStateP32 (const client_t *cl, entity_state_t *state)
{
	if (!state)
		return;
	/* Strip KPX RF2 high bits 16..31 if client did not negotiate kpxopts=1 */
	if (cl && !cl->has_kpxopts)
		state->renderfx2 &= 0xFFFF;
	/* Clamp scale for P32 wire byte */
	if (state->scale < -1.0f)
		state->scale = -1.0f;
	else if (state->scale > (255.0f / 127.0f - 1.0f))
		state->scale = (255.0f / 127.0f - 1.0f);
}

static void KPX1_SanitizeEntityStateP33 (const client_t *cl, entity_state_t *state)
{
	(void)cl;
	(void)state;
	/* Protocol 33 transmits full 32-bit renderfx2 and float scale natively */
}

static qboolean KPX1_FormatKillerStats (const client_t *cl, int print_level, const char *in_msg,
	int armor_head_raw, int armor_body_raw, int armor_legs_raw,
	qboolean has_killer_armor_stats, qboolean sv_killer_armor_on,
	char *out_msg, size_t out_size)
{
	char		killer_name[64];
	int			hp = 0;
	qboolean	had_nl = false;
	const char	*htag, *btag, *ltag;
	int			hval, bval, lval;
	size_t		pos;

	if (!cl || !cl->has_kpxopts || (print_level & 3) != PRINT_MEDIUM)
		return false;
	if (!sv_killer_armor_on || !has_killer_armor_stats || !in_msg || !out_msg || out_size < 32)
		return false;

	if (!SV_Codec_ParseKillerPlainMsg (in_msg, killer_name, sizeof(killer_name), &hp, &had_nl))
		return false;

	SV_Codec_DecodeArmorStat (armor_head_raw, "LH", "HH", &htag, &hval);
	SV_Codec_DecodeArmorStat (armor_body_raw, "LB", "HB", &btag, &bval);
	SV_Codec_DecodeArmorStat (armor_legs_raw, "LL", "HL", &ltag, &lval);
	if (!htag && !btag && !ltag)
		return false;

	Com_sprintf (out_msg, (int)out_size, "%s had + %i", killer_name, hp);
	if (htag)
	{
		pos = strlen (out_msg);
		Com_sprintf (out_msg + pos, (int)(out_size - pos), "  %s %i", htag, hval);
	}
	if (btag)
	{
		pos = strlen (out_msg);
		Com_sprintf (out_msg + pos, (int)(out_size - pos), "  %s %i", btag, bval);
	}
	if (ltag)
	{
		pos = strlen (out_msg);
		Com_sprintf (out_msg + pos, (int)(out_size - pos), "  %s %i", ltag, lval);
	}
	if (had_nl)
	{
		pos = strlen (out_msg);
		if (pos + 2 <= out_size)
		{
			out_msg[pos] = '\n';
			out_msg[pos + 1] = 0;
		}
	}
	return true;
}

static void KPX1_TranslateTempEntity (const client_t *cl, byte *data, int len)
{
	(void)cl;
	(void)data;
	(void)len;
	/* KPX client renders TE_SPLASH(SPLASH_ARMOR=8) natively */
}

static qboolean KPX1_HandleFilteredKPXPatch (client_t *cl, const char *patch_str)
{
	(void)cl;
	(void)patch_str;
	return false;
}

static qboolean KPX1_FilterDlConfigstring (const client_t *cl, const char *dl_path)
{
	if (!dl_path || !dl_path[0])
		return false;
	if (dl_path[0] == '@' && (!cl || !cl->has_modstack))
		return false;
	return true;
}

static int KPX1_ClampLayoutP32 (const client_t *cl, int netchan_buffsize)
{
	int max_l = netchan_buffsize - 16;
	(void)cl;
	if (max_l > 1350)
		max_l = 1350;
	if (max_l < 1024)
		max_l = 1024;
	return max_l;
}

static int KPX1_ClampLayoutP33 (const client_t *cl, int netchan_buffsize)
{
	(void)cl;
	(void)netchan_buffsize;
	return KPX_MAX_LAYOUT;
}

const sv_codec_t sv_codec_kpx1_p32 = {
	SV_CODEC_KPX1_P32,
	"kpx1-p32",
	PROTOCOL_ORIGINAL,
	KPX_P32_MAX_VISIBLE_ENTS,
	1350,
	true,	/* accepts_kpx_patch */
	true,	/* allow_team_outline_pvs */
	true,	/* keep_rf2_high_bits */
	true,	/* allow_modern_audio_dl */
	true,	/* allow_modstack_dl */
	KPX1_CheckMapCompatP32,
	KPX1_SanitizeEntityStateP32,
	KPX1_FormatKillerStats,
	KPX1_TranslateTempEntity,
	KPX1_HandleFilteredKPXPatch,
	KPX1_FilterDlConfigstring,
	KPX1_ClampLayoutP32
};

const sv_codec_t sv_codec_kpx1_p33 = {
	SV_CODEC_KPX1_P33,
	"kpx1-p33",
	PROTOCOL_KPX,
	KPX_P33_MAX_VISIBLE_ENTS,
	KPX_MAX_LAYOUT,
	true,	/* accepts_kpx_patch */
	true,	/* allow_team_outline_pvs */
	true,	/* keep_rf2_high_bits */
	true,	/* allow_modern_audio_dl */
	true,	/* allow_modstack_dl */
	KPX1_CheckMapCompatP33,
	KPX1_SanitizeEntityStateP33,
	KPX1_FormatKillerStats,
	KPX1_TranslateTempEntity,
	KPX1_HandleFilteredKPXPatch,
	KPX1_FilterDlConfigstring,
	KPX1_ClampLayoutP33
};

const sv_codec_t *SV_Codec_Get (sv_codec_id_t id)
{
	switch (id)
	{
	case SV_CODEC_LEGACY_STOCK: return &sv_codec_legacy_stock;
	case SV_CODEC_LEGACY_MH:    return &sv_codec_legacy_mh;
	case SV_CODEC_KPX1_P32:     return &sv_codec_kpx1_p32;
	case SV_CODEC_KPX1_P33:     return &sv_codec_kpx1_p33;
	default:                    return &sv_codec_legacy_stock;
	}
}

const sv_codec_t *SV_Codec_SelectForClient (const client_t *cl)
{
	if (!cl)
		return &sv_codec_legacy_stock;

	if (cl->protocol == PROTOCOL_KPX)
		return &sv_codec_kpx1_p33;

	if (cl->has_kpxopts || cl->has_vote_proto)
		return &sv_codec_kpx1_p32;

	if (cl->patched >= 4 || cl->has_xdownload)
		return &sv_codec_legacy_mh;

	return &sv_codec_legacy_stock;
}

const sv_codec_t *SV_Codec_ForClient (const client_t *cl)
{
	if (cl && cl->codec)
		return cl->codec;
	return SV_Codec_SelectForClient (cl);
}
