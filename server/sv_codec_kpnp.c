/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_codec_kpnp.c -- Phase D libkpnp (KPNP v1) server-side protocol adapter
 * for kpxded2.
 */

#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "sv_codec_kpnp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#define KPNP_ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define SV_KPNP_MAX_SCHEMA_CLASSES 10u
#define SV_KPNP_MAX_FIELDS_PER_CLASS 84u

/* ---- Portable Aligned Tracking Allocator (zero-leak accounting) ---- */

static void *kpnp_track_alloc (void *ctx, size_t bytes, size_t align)
{
	sv_kpnp_alloc_stats_t *st = (sv_kpnp_alloc_stats_t *)ctx;
	size_t a = (align < sizeof(void *)) ? sizeof(void *) : align;
	size_t total;
	void *raw;
	uintptr_t addr;
	void **slot;

	if (bytes == 0u || bytes > KPNP_ALLOC_MAX)
		return NULL;
	total = bytes + a + sizeof(void *);
	raw = malloc (total);
	if (raw == NULL)
		return NULL;
	addr = ((uintptr_t)raw + sizeof(void *) + (a - 1u)) & ~(uintptr_t)(a - 1u);
	slot = (void **)(addr - sizeof(void *));
	*slot = raw;
	st->live_bytes += bytes;
	if (st->live_bytes > st->peak_bytes)
		st->peak_bytes = st->live_bytes;
	st->live_blocks++;
	st->alloc_calls++;
	return (void *)addr;
}

static void kpnp_track_free (void *ctx, void *p, size_t bytes)
{
	sv_kpnp_alloc_stats_t *st = (sv_kpnp_alloc_stats_t *)ctx;
	void **slot = (void **)((uintptr_t)p - sizeof(void *));

	free (*slot);
	st->live_bytes -= bytes;
	st->live_blocks--;
	st->free_calls++;
}

/* ---- OS CSPRNG Default Fallback (unpredictable KPNP CIDs per RFC Sec 4.2) ---- */

static kpnp_result kpnp_os_csprng_fill (void *ctx, kpnp_mspan out)
{
	(void)ctx;
	if (out.n == 0u)
		return KPNP_OK;
	if (out.p == NULL)
		return KPNP_E_INVALID;

#ifdef _WIN32
	{
		typedef LONG (WINAPI *bcrypt_gen_fn)(void *, PUCHAR, ULONG, ULONG);
		typedef BOOLEAN (APIENTRY *rtl_gen_fn)(PVOID, ULONG);
		static bcrypt_gen_fn p_bcrypt = NULL;
		static rtl_gen_fn p_rtl = NULL;
		static int resolved = 0;

		if (!resolved)
		{
			HMODULE h_bcrypt = LoadLibraryA ("bcrypt.dll");
			if (h_bcrypt != NULL)
				p_bcrypt = (bcrypt_gen_fn)(void *)GetProcAddress (h_bcrypt, "BCryptGenRandom");
			if (p_bcrypt == NULL)
			{
				HMODULE h_adv = LoadLibraryA ("advapi32.dll");
				if (h_adv != NULL)
					p_rtl = (rtl_gen_fn)(void *)GetProcAddress (h_adv, "SystemFunction036");
			}
			resolved = 1;
		}
		if (p_bcrypt != NULL)
		{
			/* 0x00000002u == BCRYPT_USE_SYSTEM_PREFERRED_RNG */
			if (p_bcrypt (NULL, out.p, (ULONG)out.n, 0x00000002u) == 0)
				return KPNP_OK;
			return KPNP_E_RANDOM;
		}
		if (p_rtl != NULL)
		{
			if (p_rtl (out.p, (ULONG)out.n))
				return KPNP_OK;
			return KPNP_E_RANDOM;
		}
		return KPNP_E_RANDOM;
	}
#else
	{
		int fd = open ("/dev/urandom", O_RDONLY | O_CLOEXEC);
		size_t done = 0u;
		if (fd < 0)
			return KPNP_E_RANDOM;
		while (done < out.n)
		{
			ssize_t got = read (fd, out.p + done, out.n - done);
			if (got < 0)
			{
				if (errno == EINTR)
					continue;
				close (fd);
				return KPNP_E_RANDOM;
			}
			if (got == 0)
			{
				close (fd);
				return KPNP_E_RANDOM;
			}
			done += (size_t)got;
		}
		close (fd);
		return KPNP_OK;
	}
#endif
}

/* ---- Schema Field Specifications (RFC Sec 16 + KPX Extensions) ---- */

enum { F_INT = 0, F_F32 = 1, F_BYTES = 2 };
enum { E_UINT = 0, E_SINT = 1, E_DELTA = 2, E_ANGLE = 3, E_INDEX = 4, E_ENTITY = 5 };

typedef struct fspec_s {
	const char *name;
	uint64_t    form;
	uint64_t    enc;
	uint64_t    param;
	uint64_t    flags;
	uint32_t    ctype;
	uint64_t    scale;
	size_t      offset;
	size_t      capacity;
} fspec_t;

#define FS_ONE(row, name, form, enc, param, flags, ct, sc, m) \
	{name, form, enc, param, flags, ct, sc, offsetof(row, m), 0u}
#define FS_AT(row, name, form, enc, param, flags, ct, sc, m, i, T) \
	{name, form, enc, param, flags, ct, sc, offsetof(row, m) + (i) * sizeof(T), 0u}
#define FS_BYTES(row, name, m, cap) \
	{name, F_BYTES, 0u, cap, 0u, KPNP_CT_BYTES, 0u, offsetof(row, m), cap}

#define E_POS(name, i) FS_AT(sv_kpnp_entity_t, name, F_INT, E_DELTA, 8u, 0u, KPNP_CT_F32, 0u, origin, i, float)
#define E_OLD(name, i) FS_AT(sv_kpnp_entity_t, name, F_INT, E_DELTA, 8u, 0u, KPNP_CT_F32, 0u, old_origin, i, float)
#define E_ANG(name, i) FS_AT(sv_kpnp_entity_t, name, F_INT, E_ANGLE, 8u, 0u, KPNP_CT_F32_DEG, 0u, angles, i, float)
#define E_I32(name, enc, param, m) FS_ONE(sv_kpnp_entity_t, name, F_INT, enc, param, 0u, KPNP_CT_I32, 0u, m)
#define E_U32(name, m) FS_ONE(sv_kpnp_entity_t, name, F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, m)

/* Class 1: kp.entity (RFC Sec 16 frequency-sorted order) */
static const fspec_t g_spec_entity[] = {
	E_I32("frame", E_SINT, 0u, frame),
	E_ANG("angles.y", 1u),
	E_POS("origin.y", 1u),
	E_POS("origin.x", 0u),
	E_U32("effects", effects),
	E_POS("origin.z", 2u),
	E_U32("renderfx2", renderfx2),
	E_OLD("old_origin.x", 0u),
	E_OLD("old_origin.y", 1u),
	E_OLD("old_origin.z", 2u),
	E_ANG("angles.z", 2u),
	FS_BYTES(sv_kpnp_entity_t, "lighting", lighting, SV_KPNP_BYTES_CAP),
	E_ANG("angles.x", 0u),
	E_I32("event", E_SINT, 0u, event),
	E_I32("modelindex", E_INDEX, SV_KPNP_TBL_MODELS, modelindex),
	FS_BYTES(sv_kpnp_entity_t, "parts", parts, SV_KPNP_BYTES_CAP),
	E_I32("solid", E_SINT, 0u, solid),
	E_U32("renderfx", renderfx),
	E_I32("skinnum", E_SINT, 0u, skinnum),
	E_I32("sound", E_INDEX, SV_KPNP_TBL_SOUNDS, sound),
	FS_ONE(sv_kpnp_entity_t, "scale", F_F32, 0u, 0u, 0u, KPNP_CT_F32, 0u, scale)
};

#define P_PM(row, name, m, i, enc) FS_AT(row, name, F_INT, enc, 8u, KPNP_FIELD_EXACT, KPNP_CT_I16, 8u, m, i, int16_t)
#define P_DA(row, name, m, i)      FS_AT(row, name, F_INT, E_ANGLE, 16u, KPNP_FIELD_EXACT, KPNP_CT_I16, 16u, m, i, int16_t)
#define P_VA(row, name, m, i)      FS_AT(row, name, F_INT, E_ANGLE, 16u, 0u, KPNP_CT_F32_DEG, 0u, m, i, float)
#define P_R(row, name, m, i, d)    FS_AT(row, name, F_INT, E_SINT, d, 0u, KPNP_CT_F32, 0u, m, i, float)
#define P_BL(row, name, m, i)      FS_AT(row, name, F_INT, E_UINT, 255u, 0u, KPNP_CT_F32, 0u, m, i, float)
#define P_ST(row, name, m, i)      FS_AT(row, name, F_INT, E_SINT, 0u, 0u, KPNP_CT_I16, 0u, m, i, int16_t)
#define P_U8X(row, name, m)        FS_ONE(row, name, F_INT, E_UINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_U8, 0u, m)

#define PLAYER_CORE_FIELDS(row, pfx) \
	FS_ONE(row, "gunframe", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, pfx gunframe), \
	P_VA(row, "viewangles.y", pfx viewangles, 1u), \
	P_R(row, "viewoffset.z", pfx viewoffset, 2u, 8192u), \
	P_PM(row, "pm.origin.x", pfx pm_origin, 0u, E_DELTA), \
	P_PM(row, "pm.velocity.x", pfx pm_velocity, 0u, E_SINT), \
	P_PM(row, "pm.velocity.y", pfx pm_velocity, 1u, E_SINT), \
	P_PM(row, "pm.origin.y", pfx pm_origin, 1u, E_DELTA), \
	P_VA(row, "viewangles.x", pfx viewangles, 0u), \
	P_PM(row, "pm.velocity.z", pfx pm_velocity, 2u, E_SINT), \
	P_R(row, "kick_angles.x", pfx kick_angles, 0u, 4u), \
	P_R(row, "kick_angles.z", pfx kick_angles, 2u, 4u), \
	P_BL(row, "blend.a", pfx blend, 3u), \
	P_ST(row, "stats.18", pfx stats, 18u), \
	P_R(row, "viewoffset.x", pfx viewoffset, 0u, 4u), \
	P_ST(row, "stats.3", pfx stats, 3u), \
	P_ST(row, "stats.23", pfx stats, 23u), \
	P_R(row, "kick_angles.y", pfx kick_angles, 1u, 4u), \
	P_R(row, "viewoffset.y", pfx viewoffset, 1u, 4u), \
	P_BL(row, "blend.r", pfx blend, 0u), \
	P_PM(row, "pm.origin.z", pfx pm_origin, 2u, E_DELTA), \
	FS_BYTES(row, "parts", pfx parts, SV_KPNP_BYTES_CAP), \
	P_BL(row, "blend.g", pfx blend, 1u), \
	P_BL(row, "blend.b", pfx blend, 2u), \
	P_ST(row, "stats.11", pfx stats, 11u), \
	P_U8X(row, "pm.flags", pfx pm_flags), \
	FS_ONE(row, "rdflags", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, pfx rdflags), \
	P_ST(row, "stats.17", pfx stats, 17u), \
	FS_ONE(row, "gunindex", F_INT, E_INDEX, SV_KPNP_TBL_MODELS, 0u, KPNP_CT_I32, 0u, pfx gunindex), \
	P_ST(row, "stats.2", pfx stats, 2u), \
	P_ST(row, "stats.1", pfx stats, 1u), \
	P_ST(row, "stats.12", pfx stats, 12u), \
	P_R(row, "fov", pfx fov, 0u, 1u), \
	FS_ONE(row, "pm.gravity", F_INT, E_SINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_I16, 0u, pfx pm_gravity), \
	P_DA(row, "pm.delta_angles.y", pfx pm_delta_angles, 1u), \
	P_ST(row, "stats.21", pfx stats, 21u), \
	P_ST(row, "stats.4", pfx stats, 4u), \
	P_ST(row, "stats.15", pfx stats, 15u), \
	P_ST(row, "stats.7", pfx stats, 7u), \
	P_ST(row, "stats.8", pfx stats, 8u), \
	P_ST(row, "stats.31", pfx stats, 31u), \
	P_U8X(row, "pm.type", pfx pm_type), \
	P_ST(row, "stats.0", pfx stats, 0u), \
	P_ST(row, "stats.16", pfx stats, 16u), \
	P_ST(row, "stats.30", pfx stats, 30u), \
	P_VA(row, "viewangles.z", pfx viewangles, 2u), \
	P_DA(row, "pm.delta_angles.x", pfx pm_delta_angles, 0u), \
	P_DA(row, "pm.delta_angles.z", pfx pm_delta_angles, 2u), \
	P_U8X(row, "pm.time", pfx pm_time), \
	P_R(row, "gunangles.x", pfx gunangles, 0u, 4u), \
	P_R(row, "gunangles.y", pfx gunangles, 1u, 4u), \
	P_R(row, "gunangles.z", pfx gunangles, 2u, 4u), \
	P_R(row, "gunoffset.x", pfx gunoffset, 0u, 4u), \
	P_R(row, "gunoffset.y", pfx gunoffset, 1u, 4u), \
	P_R(row, "gunoffset.z", pfx gunoffset, 2u, 4u), \
	P_ST(row, "stats.5", pfx stats, 5u), \
	P_ST(row, "stats.6", pfx stats, 6u), \
	P_ST(row, "stats.9", pfx stats, 9u), \
	P_ST(row, "stats.10", pfx stats, 10u), \
	P_ST(row, "stats.13", pfx stats, 13u), \
	P_ST(row, "stats.14", pfx stats, 14u), \
	P_ST(row, "stats.19", pfx stats, 19u), \
	P_ST(row, "stats.20", pfx stats, 20u), \
	P_ST(row, "stats.22", pfx stats, 22u), \
	P_ST(row, "stats.24", pfx stats, 24u), \
	P_ST(row, "stats.25", pfx stats, 25u), \
	P_ST(row, "stats.26", pfx stats, 26u), \
	P_ST(row, "stats.27", pfx stats, 27u), \
	P_ST(row, "stats.28", pfx stats, 28u), \
	P_ST(row, "stats.29", pfx stats, 29u)

/* Class 2: kp.player (stock RFC Sec 16) */
static const fspec_t g_spec_player[] = {
	PLAYER_CORE_FIELDS(sv_kpnp_player_t, )
};

/* Class 5: KPX_player (RFC Sec 16 base + KPX_PRED_V1 exact binary32 fields) */
static const fspec_t g_spec_kpx_player[] = {
	PLAYER_CORE_FIELDS(sv_kpnp_kpx_player_t, base.),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_pm_origin.x", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_pm_origin, 0u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_pm_origin.y", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_pm_origin, 1u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_pm_origin.z", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_pm_origin, 2u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_pm_velocity.x", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_pm_velocity, 0u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_pm_velocity.y", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_pm_velocity, 1u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_pm_velocity.z", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_pm_velocity, 2u, float),
	FS_ONE(sv_kpnp_kpx_player_t, "KPX_pm_rules", F_INT, E_UINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_U32, 0u, kpx_pm_rules),
	FS_ONE(sv_kpnp_kpx_player_t, "KPX_ground_ent", F_INT, E_ENTITY, 0u, KPNP_FIELD_EXACT, KPNP_CT_U32, 0u, kpx_ground_ent),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_base_vel.x", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_base_vel, 0u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_base_vel.y", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_base_vel, 1u, float),
	FS_AT(sv_kpnp_kpx_player_t, "KPX_base_vel.z", F_F32, 0u, 0u, KPNP_FIELD_EXACT, KPNP_CT_F32, 0u, kpx_base_vel, 2u, float)
};

/* Class 3: kp.sound (RFC Sec 16) */
static const fspec_t g_spec_sound[] = {
	FS_ONE(sv_kpnp_sound_t, "entity", F_INT, E_ENTITY, 0u, 0u, KPNP_CT_U32, 0u, entity),
	FS_ONE(sv_kpnp_sound_t, "index", F_INT, E_INDEX, SV_KPNP_TBL_SOUNDS, 0u, KPNP_CT_U32, 0u, index),
	FS_ONE(sv_kpnp_sound_t, "channel", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, channel),
	FS_ONE(sv_kpnp_sound_t, "flags", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, flags),
	FS_AT(sv_kpnp_sound_t, "origin.x", F_INT, E_SINT, 8u, 0u, KPNP_CT_F32, 0u, origin, 0u, float),
	FS_AT(sv_kpnp_sound_t, "origin.y", F_INT, E_SINT, 8u, 0u, KPNP_CT_F32, 0u, origin, 1u, float),
	FS_AT(sv_kpnp_sound_t, "origin.z", F_INT, E_SINT, 8u, 0u, KPNP_CT_F32, 0u, origin, 2u, float),
	FS_ONE(sv_kpnp_sound_t, "volume", F_INT, E_SINT, 255u, 0u, KPNP_CT_F32, 0u, volume),
	FS_ONE(sv_kpnp_sound_t, "attenuation", F_INT, E_SINT, 64u, 0u, KPNP_CT_F32, 0u, attenuation),
	FS_ONE(sv_kpnp_sound_t, "offset", F_INT, E_SINT, 64000u, 0u, KPNP_CT_F32, 0u, offset)
};

/* Class 4: kp.usercmd (RFC Sec 16) */
static const fspec_t g_spec_usercmd[] = {
	FS_ONE(sv_kpnp_usercmd_t, "msec", F_INT, E_UINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_U8, 0u, msec),
	FS_AT(sv_kpnp_usercmd_t, "angles.y", F_INT, E_ANGLE, 16u, KPNP_FIELD_EXACT, KPNP_CT_I16, 16u, angles, 1u, int16_t),
	FS_AT(sv_kpnp_usercmd_t, "angles.x", F_INT, E_ANGLE, 16u, KPNP_FIELD_EXACT, KPNP_CT_I16, 16u, angles, 0u, int16_t),
	FS_ONE(sv_kpnp_usercmd_t, "forwardmove", F_INT, E_SINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_I16, 0u, forwardmove),
	FS_ONE(sv_kpnp_usercmd_t, "sidemove", F_INT, E_SINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_I16, 0u, sidemove),
	FS_ONE(sv_kpnp_usercmd_t, "buttons", F_INT, E_UINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_U8, 0u, buttons),
	FS_ONE(sv_kpnp_usercmd_t, "upmove", F_INT, E_SINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_I16, 0u, upmove),
	FS_AT(sv_kpnp_usercmd_t, "angles.z", F_INT, E_ANGLE, 16u, KPNP_FIELD_EXACT, KPNP_CT_I16, 16u, angles, 2u, int16_t),
	FS_ONE(sv_kpnp_usercmd_t, "impulse", F_INT, E_UINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_U8, 0u, impulse),
	FS_ONE(sv_kpnp_usercmd_t, "lightlevel", F_INT, E_UINT, 0u, KPNP_FIELD_EXACT, KPNP_CT_U8, 0u, lightlevel)
};

/* Class 10: KPX_subtick_fire (CEVENT) */
static const fspec_t g_spec_subtick[] = {
	FS_ONE(sv_kpnp_subtick_fire_t, "KPX_render_frame", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, render_frame),
	FS_ONE(sv_kpnp_subtick_fire_t, "KPX_render_lerp", F_INT, E_UINT, 0u, 0u, KPNP_CT_U16, 0u, render_lerp),
	FS_ONE(sv_kpnp_subtick_fire_t, "KPX_subtick_frac", F_INT, E_UINT, 0u, 0u, KPNP_CT_U16, 0u, subtick_frac),
	FS_ONE(sv_kpnp_subtick_fire_t, "KPX_fire_pitch", F_F32, 0u, 0u, 0u, KPNP_CT_F32, 0u, fire_pitch),
	FS_ONE(sv_kpnp_subtick_fire_t, "KPX_fire_yaw", F_F32, 0u, 0u, 0u, KPNP_CT_F32, 0u, fire_yaw)
};

/* Class 11: KPX_ragdoll (EVENT) */
static const fspec_t g_spec_ragdoll[] = {
	FS_ONE(sv_kpnp_ragdoll_t, "KPX_entity", F_INT, E_ENTITY, 0u, 0u, KPNP_CT_U32, 0u, entity),
	FS_AT(sv_kpnp_ragdoll_t, "KPX_dir.x", F_INT, E_SINT, 128u, 0u, KPNP_CT_F32, 0u, dir, 0u, float),
	FS_AT(sv_kpnp_ragdoll_t, "KPX_dir.y", F_INT, E_SINT, 128u, 0u, KPNP_CT_F32, 0u, dir, 1u, float),
	FS_AT(sv_kpnp_ragdoll_t, "KPX_dir.z", F_INT, E_SINT, 128u, 0u, KPNP_CT_F32, 0u, dir, 2u, float),
	FS_ONE(sv_kpnp_ragdoll_t, "KPX_force", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, force),
	FS_ONE(sv_kpnp_ragdoll_t, "KPX_hitloc", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, hitloc),
	FS_ONE(sv_kpnp_ragdoll_t, "KPX_weapon", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, weapon)
};

/* Class 12: KPX_vote_state (EVENT, matches kpxded2 vcfg / 10-int vst / vbots) */
static const fspec_t g_spec_vote_state[] = {
	FS_ONE(sv_kpnp_vote_state_t, "KPX_kind", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, kind),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_status", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, status),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_allow", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, allow_mask),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_allow_srv", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, allow_srv_mask),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_map_hash", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, map_hash),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_yes", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, yes_count),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_no", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, no_count),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_abstain", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, abstain_count),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_needed", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, needed_count),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_score", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, score),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_unvoted", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, unvoted_count),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_msec_left", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, msec_left),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_total_ms", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, total_ms),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_my_choice", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, my_choice),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_bot_mode", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, bot_mode),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_bot_skill", F_F32, 0u, 0u, 0u, KPNP_CT_F32, 0u, bot_skill),
	FS_ONE(sv_kpnp_vote_state_t, "KPX_bot_chat", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, bot_chat),
	FS_BYTES(sv_kpnp_vote_state_t, "KPX_desc", desc, SV_KPNP_TEXT_CAP)
};

/* Class 13: KPX_vote_cmd (CEVENT) */
static const fspec_t g_spec_vote_cmd[] = {
	FS_ONE(sv_kpnp_vote_cmd_t, "KPX_op", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, op),
	FS_ONE(sv_kpnp_vote_cmd_t, "KPX_kind", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, kind),
	FS_BYTES(sv_kpnp_vote_cmd_t, "KPX_arg", arg, SV_KPNP_TEXT_CAP)
};

/* Class 14: KPX_autobal (EVENT) */
static const fspec_t g_spec_autobal[] = {
	FS_ONE(sv_kpnp_autobal_t, "KPX_team", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, team),
	FS_BYTES(sv_kpnp_autobal_t, "KPX_team_name", team_name, SV_KPNP_BYTES_CAP)
};

/* Class 15: KPX_hud_item (EVENT, matches real kpxded2 \x7Fp itm / itmc) */
static const fspec_t g_spec_hud_item[] = {
	FS_ONE(sv_kpnp_hud_item_t, "KPX_itm_op", F_INT, E_UINT, 0u, 0u, KPNP_CT_U8, 0u, op),
	FS_ONE(sv_kpnp_hud_item_t, "KPX_itm_ent", F_INT, E_ENTITY, 0u, 0u, KPNP_CT_U32, 0u, entity),
	FS_AT(sv_kpnp_hud_item_t, "KPX_itm_org.x", F_INT, E_SINT, 8u, 0u, KPNP_CT_F32, 0u, origin, 0u, float),
	FS_AT(sv_kpnp_hud_item_t, "KPX_itm_org.y", F_INT, E_SINT, 8u, 0u, KPNP_CT_F32, 0u, origin, 1u, float),
	FS_AT(sv_kpnp_hud_item_t, "KPX_itm_org.z", F_INT, E_SINT, 8u, 0u, KPNP_CT_F32, 0u, origin, 2u, float),
	FS_ONE(sv_kpnp_hud_item_t, "KPX_itm_rem_ms", F_INT, E_SINT, 0u, 0u, KPNP_CT_I32, 0u, rem_ms),
	FS_ONE(sv_kpnp_hud_item_t, "KPX_itm_cat", F_INT, E_UINT, 0u, 0u, KPNP_CT_U32, 0u, category),
	FS_BYTES(sv_kpnp_hud_item_t, "KPX_itm_icon", icon, SV_KPNP_BYTES_CAP)
};

typedef struct class_meta_s {
	uint32_t       id;
	const char    *name;
	uint64_t       kind;
	uint64_t       rate;
	size_t         row_size;
	const fspec_t *fields;
	size_t         field_count;
	bool           is_kpx_ext;
} class_meta_t;

static const class_meta_t g_class_meta[SV_KPNP_MAX_SCHEMA_CLASSES] = {
	{SV_KPNP_CLS_ENTITY,       "kp.entity",        KPNP_KIND_ENTITY,       0u,  sizeof(sv_kpnp_entity_t),       g_spec_entity,     KPNP_ARRAY_COUNT(g_spec_entity),     false},
	{SV_KPNP_CLS_PLAYER,       "kp.player",        KPNP_KIND_PLAYER,       0u,  sizeof(sv_kpnp_player_t),       g_spec_player,     KPNP_ARRAY_COUNT(g_spec_player),     false},
	{SV_KPNP_CLS_SOUND,        "kp.sound",         KPNP_KIND_EVENT,        0u,  sizeof(sv_kpnp_sound_t),        g_spec_sound,      KPNP_ARRAY_COUNT(g_spec_sound),      false},
	{SV_KPNP_CLS_USERCMD,      "kp.usercmd",       KPNP_KIND_INPUT,        0u,  sizeof(sv_kpnp_usercmd_t),      g_spec_usercmd,    KPNP_ARRAY_COUNT(g_spec_usercmd),    false},
	{SV_KPNP_CLS_KPX_PLAYER,   "KPX_player",       KPNP_KIND_PLAYER,       0u,  sizeof(sv_kpnp_kpx_player_t),   g_spec_kpx_player, KPNP_ARRAY_COUNT(g_spec_kpx_player), true},
	{SV_KPNP_CLS_SUBTICK_FIRE, "KPX_subtick_fire", KPNP_KIND_CLIENT_EVENT, 40u, sizeof(sv_kpnp_subtick_fire_t), g_spec_subtick,    KPNP_ARRAY_COUNT(g_spec_subtick),    true},
	{SV_KPNP_CLS_RAGDOLL,      "KPX_ragdoll",      KPNP_KIND_EVENT,        0u,  sizeof(sv_kpnp_ragdoll_t),      g_spec_ragdoll,    KPNP_ARRAY_COUNT(g_spec_ragdoll),    true},
	{SV_KPNP_CLS_VOTE_STATE,   "KPX_vote_state",   KPNP_KIND_EVENT,        0u,  sizeof(sv_kpnp_vote_state_t),   g_spec_vote_state, KPNP_ARRAY_COUNT(g_spec_vote_state), true},
	{SV_KPNP_CLS_VOTE_CMD,     "KPX_vote_cmd",     KPNP_KIND_CLIENT_EVENT, 4u,  sizeof(sv_kpnp_vote_cmd_t),     g_spec_vote_cmd,   KPNP_ARRAY_COUNT(g_spec_vote_cmd),   true},
	{SV_KPNP_CLS_AUTOBAL,      "KPX_autobal",      KPNP_KIND_EVENT,        0u,  sizeof(sv_kpnp_autobal_t),      g_spec_autobal,    KPNP_ARRAY_COUNT(g_spec_autobal),    true}
};

static const class_meta_t g_class_hud_item = {
	SV_KPNP_CLS_HUD_ITEM, "KPX_hud_item", KPNP_KIND_EVENT, 0u,
	sizeof(sv_kpnp_hud_item_t), g_spec_hud_item, KPNP_ARRAY_COUNT(g_spec_hud_item), true
};

typedef struct table_meta_s {
	uint32_t    id;
	const char *name;
	uint64_t    entries;
	uint64_t    length;
} table_meta_t;

static const table_meta_t g_tables[14] = {
	{SV_KPNP_TBL_MODELS,      "kp.models",      256u,   63u},
	{SV_KPNP_TBL_SOUNDS,      "kp.sounds",      384u,   63u},
	{SV_KPNP_TBL_LEVEL,       "kp.level",        32u, 1024u},
	{SV_KPNP_TBL_IMAGES,      "kp.images",      256u,   63u},
	{SV_KPNP_TBL_MODELSKINS,  "kp.modelskins",  256u,   63u},
	{SV_KPNP_TBL_LIGHTSTYLES, "kp.lightstyles", 256u,   63u},
	{SV_KPNP_TBL_ITEMS,       "kp.items",       256u,   63u},
	{SV_KPNP_TBL_PLAYERSKINS, "kp.playerskins", 256u,   63u},
	{SV_KPNP_TBL_LIGHTFLARES, "kp.lightflares", 128u,   63u},
	{SV_KPNP_TBL_JUNIORS,     "kp.juniors",     512u,   63u},
	{SV_KPNP_TBL_GENERAL,     "kp.general",     512u,   63u},
	{SV_KPNP_TBL_KPX_OPTS,    "KPX_opts",        64u,   63u},
	{SV_KPNP_TBL_KPX_ITEMS,   "KPX_items_ext",   64u,   63u},
	{SV_KPNP_TBL_KPX_VMAPS,   "KPX_vmaps",      512u,   63u}
};

static size_t table_max_len (uint32_t table_id)
{
	size_t i;
	for (i = 0u; i < KPNP_ARRAY_COUNT (g_tables); i++)
	{
		if (g_tables[i].id == table_id)
			return (size_t)g_tables[i].length;
	}
	return 0u;
}

/* ---- Cached Level State (Allows Clean Destroy on Idle & Instant Lazy Re-Init) ---- */

typedef struct cached_table_entry_s {
	uint32_t table_id;
	uint32_t index;
	char    *value;
	size_t   value_len;
} cached_table_entry_t;

typedef struct cached_baseline_s {
	uint32_t         entnum;
	sv_kpnp_entity_t ent;
} cached_baseline_t;

struct sv_kpnp_ctx_s {
	sv_kpnp_config_t      cfg;
	char                  software_buf[65];
	sv_kpnp_alloc_stats_t alloc_stats;
	kpnp_allocator        alloc_port;
	kpnp_random           os_rng_port;

	kpnp_server          *srv;
	bool                  has_level;
	sv_kpnp_level_cfg_t   level_cfg;

	/* Cached level declarations for replay after SV_CodecKPNP_OnIdle() */
	cached_table_entry_t *cached_tables;
	size_t                cached_tables_count;
	size_t                cached_tables_cap;

	cached_baseline_t    *cached_baselines;
	size_t                cached_baselines_count;
	size_t                cached_baselines_cap;

	/* Live clients & zero-cost fast-path counters */
	sv_kpnp_client_info_t clients[SV_KPNP_MAX_CLIENTS];
	uint32_t              active_clients;
	uint32_t              pending_clients;
	uint64_t              ticks_pushed;

	/* Opts table index mapping for \x7Fp opts key=val */
	char                  opt_keys[SV_KPNP_MAX_CACHED_OPTS][32];
	uint32_t              opt_count;
};

static uint64_t table_max_entries (const sv_kpnp_ctx_t *ctx, uint32_t table_id)
{
	size_t i;
	bool ext = (ctx != NULL && ctx->has_level && ctx->level_cfg.kpx_extended);

	if (ext)
	{
		switch (table_id)
		{
		case SV_KPNP_TBL_MODELS:
		case SV_KPNP_TBL_SOUNDS:
		case SV_KPNP_TBL_IMAGES:
		case SV_KPNP_TBL_MODELSKINS:
		case SV_KPNP_TBL_LIGHTFLARES:
			return 4096u;
		case SV_KPNP_TBL_JUNIORS:
			return 16384u;
		default:
			break;
		}
	}

	for (i = 0u; i < KPNP_ARRAY_COUNT (g_tables); i++)
	{
		if (g_tables[i].id == table_id)
			return g_tables[i].entries;
	}
	return 0u;
}

static void free_cached_tables (sv_kpnp_ctx_t *ctx)
{
	size_t i;
	for (i = 0u; i < ctx->cached_tables_count; i++)
	{
		free (ctx->cached_tables[i].value);
		ctx->cached_tables[i].value = NULL;
		ctx->cached_tables[i].value_len = 0u;
	}
	ctx->cached_tables_count = 0u;
}

static bool kpnp_ext_eq (const kpnp_ext_name *n, const char *s)
{
	size_t slen = strlen (s);
	return n->len == slen && memcmp (n->text, s, slen) == 0;
}

static void fill_one_class (const class_meta_t *m, kpnp_field_bind *binds,
                            kpnp_field_desc *descs, kpnp_class_desc *out_cls)
{
	size_t i;

	for (i = 0u; i < m->field_count; i++)
	{
		const fspec_t *f = &m->fields[i];
		memset (&binds[i], 0, sizeof binds[i]);
		binds[i].size = (uint32_t)sizeof binds[i];
		binds[i].ctype = f->ctype;
		binds[i].scale = f->scale;
		binds[i].name = f->name;
		binds[i].offset = f->offset;
		binds[i].count = 1u;
		binds[i].capacity = f->capacity;

		memset (&descs[i], 0, sizeof descs[i]);
		descs[i].size = (uint32_t)sizeof descs[i];
		descs[i].form = f->form;
		descs[i].enc = f->enc;
		descs[i].param = f->param;
		descs[i].flags = f->flags;
		descs[i].bind = &binds[i];
	}

	memset (out_cls, 0, sizeof *out_cls);
	out_cls->size = (uint32_t)sizeof *out_cls;
	out_cls->id = kpnp_class_id_of (m->id);
	out_cls->kind = m->kind;
	out_cls->rate = m->rate;
	out_cls->name = m->name;
	out_cls->row_size = m->row_size;
	out_cls->fields = descs;
	out_cls->field_count = m->field_count;
}

static bool apply_level_to_server (sv_kpnp_ctx_t *ctx)
{
	kpnp_level_desc ldesc;
	kpnp_table_desc tdesc[14];
	kpnp_class_desc cdesc[SV_KPNP_MAX_SCHEMA_CLASSES + 1u];
	kpnp_field_bind (*fbinds)[SV_KPNP_MAX_FIELDS_PER_CLASS];
	kpnp_field_desc (*fdescs)[SV_KPNP_MAX_FIELDS_PER_CLASS];
	size_t i;
	kpnp_result r;

	if (ctx->srv == NULL || !ctx->has_level)
		return false;

	fbinds = (kpnp_field_bind (*)[SV_KPNP_MAX_FIELDS_PER_CLASS])calloc (
		SV_KPNP_MAX_SCHEMA_CLASSES + 1u, sizeof *fbinds);
	fdescs = (kpnp_field_desc (*)[SV_KPNP_MAX_FIELDS_PER_CLASS])calloc (
		SV_KPNP_MAX_SCHEMA_CLASSES + 1u, sizeof *fdescs);
	if (fbinds == NULL || fdescs == NULL)
	{
		free (fbinds);
		free (fdescs);
		return false;
	}

	memset (&ldesc, 0, sizeof ldesc);
	ldesc.size = (uint32_t)sizeof ldesc;
	ldesc.flags = ctx->level_cfg.open_level ? KPNP_LEVEL_OPEN : 0u;
	ldesc.tick_len = kpnp_dur_of (ctx->level_cfg.tick_len_us ? ctx->level_cfg.tick_len_us : 25000u);
	ldesc.game = ctx->level_cfg.game[0] ? ctx->level_cfg.game : "main";
	ldesc.map = ctx->level_cfg.map[0] ? ctx->level_cfg.map : "kpdm1";
	ldesc.title = ctx->level_cfg.title[0] ? ctx->level_cfg.title : ldesc.map;
	ldesc.movement = ctx->level_cfg.movement[0] ? ctx->level_cfg.movement : "kp.pmove";

	r = kpnp_server_level_begin (ctx->srv, &ldesc);
	if (r != KPNP_OK)
		goto fail;

	for (i = 0u; i < KPNP_ARRAY_COUNT (g_tables); i++)
	{
		memset (&tdesc[i], 0, sizeof tdesc[i]);
		tdesc[i].size = (uint32_t)sizeof tdesc[i];
		tdesc[i].id = kpnp_table_id_of (g_tables[i].id);
		tdesc[i].entries = table_max_entries (ctx, g_tables[i].id);
		tdesc[i].length = g_tables[i].length;
		tdesc[i].name = g_tables[i].name;
	}
	r = kpnp_server_tables (ctx->srv, tdesc, KPNP_ARRAY_COUNT (g_tables));
	if (r != KPNP_OK)
		goto fail;

	for (i = 0u; i < SV_KPNP_MAX_SCHEMA_CLASSES; i++)
		fill_one_class (&g_class_meta[i], fbinds[i], fdescs[i], &cdesc[i]);
	fill_one_class (&g_class_hud_item, fbinds[SV_KPNP_MAX_SCHEMA_CLASSES],
	                fdescs[SV_KPNP_MAX_SCHEMA_CLASSES], &cdesc[SV_KPNP_MAX_SCHEMA_CLASSES]);

	r = kpnp_server_classes (ctx->srv, cdesc, SV_KPNP_MAX_SCHEMA_CLASSES + 1u);
	if (r != KPNP_OK)
		goto fail;

	/* Replay cached table entries */
	for (i = 0u; i < ctx->cached_tables_count; i++)
	{
		const cached_table_entry_t *e = &ctx->cached_tables[i];
		kpnp_span s = kpnp_span_of (e->value, e->value_len);
		(void)kpnp_server_table_set (ctx->srv, kpnp_table_id_of (e->table_id),
		                             kpnp_table_ix_of (e->index), s);
	}

	/* Replay cached static entity baselines */
	for (i = 0u; i < ctx->cached_baselines_count; i++)
	{
		const cached_baseline_t *b = &ctx->cached_baselines[i];
		(void)kpnp_server_baseline (ctx->srv, kpnp_entity_of (b->entnum),
		                            kpnp_class_id_of (SV_KPNP_CLS_ENTITY), &b->ent);
	}

	free (fbinds);
	free (fdescs);
	return true;

fail:
	free (fbinds);
	free (fdescs);
	return false;
}

static bool ensure_server_created (sv_kpnp_ctx_t *ctx)
{
	kpnp_limits lim;
	kpnp_ext_offer exts[3];
	kpnp_server_config scfg;
	kpnp_result r;

	if (ctx->srv != NULL)
		return true;

	memset (&lim, 0, sizeof lim);
	lim.size = (uint32_t)sizeof lim;
	lim.mtu = (ctx->cfg.mtu >= KPNP_MTU_MIN && ctx->cfg.mtu <= KPNP_MTU_MAX) ? ctx->cfg.mtu : 1390u;
	lim.rate = kpnp_rate_of (ctx->cfg.server_rate_cap ? ctx->cfg.server_rate_cap : 100000u);
	lim.window = 65536u;
	lim.max_message = 65536u;
	lim.max_table_bytes = 1048576u;
	lim.max_manifest = 16384u;
	lim.ack_delay = kpnp_dur_of_ms (10u);

	memset (exts, 0, sizeof exts);
	exts[0].size = (uint32_t)sizeof exts[0];
	exts[0].needs_block = 0u;
	exts[0].name = SV_KPNP_EXT_PRED;

	exts[1].size = (uint32_t)sizeof exts[1];
	exts[1].needs_block = 0u;
	exts[1].name = SV_KPNP_EXT_SUBTICK;

	exts[2].size = (uint32_t)sizeof exts[2];
	exts[2].needs_block = 0u;
	exts[2].name = SV_KPNP_EXT_SIDEBAND;

	memset (&scfg, 0, sizeof scfg);
	scfg.size = (uint32_t)sizeof scfg;
	scfg.limits = &lim;
	scfg.alloc = &ctx->alloc_port;
	scfg.random = ctx->cfg.random ? ctx->cfg.random : &ctx->os_rng_port;
	scfg.ext = exts;
	scfg.ext_count = KPNP_ARRAY_COUNT (exts);
	scfg.max_connections = ctx->cfg.max_connections ? ctx->cfg.max_connections : 32u;
	if (scfg.max_connections > SV_KPNP_MAX_CLIENTS)
		scfg.max_connections = SV_KPNP_MAX_CLIENTS;
	scfg.software = ctx->software_buf[0] ? ctx->software_buf : "kpxded2";

	r = kpnp_server_create (&scfg, &ctx->srv);
	if (r != KPNP_OK)
	{
		ctx->srv = NULL;
		return false;
	}

	if (ctx->has_level)
	{
		if (!apply_level_to_server (ctx))
		{
			kpnp_server_destroy (ctx->srv);
			ctx->srv = NULL;
			return false;
		}
	}
	return true;
}

/* ---- Public API Implementation ---- */

sv_kpnp_ctx_t *SV_CodecKPNP_Create (const sv_kpnp_config_t *cfg)
{
	sv_kpnp_ctx_t *ctx;

	if (cfg == NULL || kpnp_api_version () != KPNP_API_VERSION)
		return NULL;

	ctx = (sv_kpnp_ctx_t *)calloc (1u, sizeof *ctx);
	if (ctx == NULL)
		return NULL;

	ctx->cfg = *cfg;
	if (cfg->software && cfg->software[0])
	{
		size_t n = strlen (cfg->software);
		if (n >= sizeof ctx->software_buf)
			n = sizeof ctx->software_buf - 1u;
		memcpy (ctx->software_buf, cfg->software, n);
		ctx->software_buf[n] = '\0';
	}
	ctx->cfg.software = ctx->software_buf;

	ctx->alloc_port.size = (uint32_t)sizeof ctx->alloc_port;
	ctx->alloc_port.ctx = &ctx->alloc_stats;
	ctx->alloc_port.allocate = kpnp_track_alloc;
	ctx->alloc_port.release = kpnp_track_free;

	ctx->os_rng_port.size = (uint32_t)sizeof ctx->os_rng_port;
	ctx->os_rng_port.ctx = NULL;
	ctx->os_rng_port.fill = kpnp_os_csprng_fill;

	return ctx;
}

void SV_CodecKPNP_Destroy (sv_kpnp_ctx_t *ctx)
{
	if (ctx == NULL)
		return;
	if (ctx->srv != NULL)
	{
		kpnp_server_destroy (ctx->srv);
		ctx->srv = NULL;
	}
	free_cached_tables (ctx);
	free (ctx->cached_tables);
	free (ctx->cached_baselines);
	free (ctx);
}

bool SV_CodecKPNP_BeginLevel (sv_kpnp_ctx_t *ctx, const sv_kpnp_level_cfg_t *lvl)
{
	if (ctx == NULL || lvl == NULL)
		return false;

	ctx->level_cfg = *lvl;
	ctx->has_level = true;
	free_cached_tables (ctx);
	ctx->cached_baselines_count = 0u;
	ctx->opt_count = 0u;
	memset (ctx->opt_keys, 0, sizeof ctx->opt_keys);

	if (ctx->srv != NULL)
	{
		if (!apply_level_to_server (ctx))
			return false;
	}
	return true;
}

bool SV_CodecKPNP_CommitLevel (sv_kpnp_ctx_t *ctx)
{
	size_t i;

	if (ctx == NULL || !ctx->has_level)
		return false;

	if (ctx->srv == NULL)
		return true;

	for (i = 0u; i < SV_KPNP_MAX_CLIENTS; i++)
	{
		if (ctx->clients[i].inuse && ctx->clients[i].connected)
		{
			ctx->clients[i].entered = false;
			(void)kpnp_server_level (ctx->srv, ctx->clients[i].conn,
			                         kpnp_entity_of (ctx->clients[i].player_ent));
		}
	}
	return true;
}

bool SV_CodecKPNP_SetTableEntry (sv_kpnp_ctx_t *ctx, uint32_t table_id, uint32_t index, const char *value)
{
	size_t i;
	size_t vlen;
	size_t max_len;
	uint64_t max_entries;
	char *copy;

	if (ctx == NULL || value == NULL)
		return false;

	max_len = table_max_len (table_id);
	max_entries = table_max_entries (ctx, table_id);
	if (max_len == 0u || max_entries == 0u || (uint64_t)index >= max_entries)
		return false;

	vlen = strlen (value);
	if (vlen > max_len)
		vlen = max_len;

	/* Deduplicate identical table entries with 0 allocations & 0 wire broadcasts */
	for (i = 0u; i < ctx->cached_tables_count; i++)
	{
		if (ctx->cached_tables[i].table_id == table_id && ctx->cached_tables[i].index == index)
		{
			if (ctx->cached_tables[i].value_len == vlen
				&& (vlen == 0u || memcmp (ctx->cached_tables[i].value, value, vlen) == 0))
			{
				return true;
			}
			copy = (char *)malloc (vlen + 1u);
			if (copy == NULL)
				return false;
			memcpy (copy, value, vlen);
			copy[vlen] = '\0';
			free (ctx->cached_tables[i].value);
			ctx->cached_tables[i].value = copy;
			ctx->cached_tables[i].value_len = vlen;
			break;
		}
	}
	if (i == ctx->cached_tables_count)
	{
		copy = (char *)malloc (vlen + 1u);
		if (copy == NULL)
			return false;
		memcpy (copy, value, vlen);
		copy[vlen] = '\0';
		if (ctx->cached_tables_count == ctx->cached_tables_cap)
		{
			size_t ncap = ctx->cached_tables_cap ? ctx->cached_tables_cap * 2u : 64u;
			cached_table_entry_t *nb = (cached_table_entry_t *)realloc (
				ctx->cached_tables, ncap * sizeof *nb);
			if (nb == NULL)
			{
				free (copy);
				return false;
			}
			ctx->cached_tables = nb;
			ctx->cached_tables_cap = ncap;
		}
		ctx->cached_tables[i].table_id = table_id;
		ctx->cached_tables[i].index = index;
		ctx->cached_tables[i].value = copy;
		ctx->cached_tables[i].value_len = vlen;
		ctx->cached_tables_count++;
	}

	if (ctx->srv != NULL && ctx->has_level)
	{
		kpnp_span s = kpnp_span_of (ctx->cached_tables[i].value, vlen);
		return kpnp_server_table_set (ctx->srv, kpnp_table_id_of (table_id),
		                              kpnp_table_ix_of (index), s) == KPNP_OK;
	}
	return true;
}

bool SV_CodecKPNP_SetStaticBaseline (sv_kpnp_ctx_t *ctx, uint32_t entnum, const sv_kpnp_entity_t *ent)
{
	size_t i;

	if (ctx == NULL || ent == NULL || entnum == 0u)
		return false;

	for (i = 0u; i < ctx->cached_baselines_count; i++)
	{
		if (ctx->cached_baselines[i].entnum == entnum)
		{
			ctx->cached_baselines[i].ent = *ent;
			break;
		}
	}
	if (i == ctx->cached_baselines_count)
	{
		if (ctx->cached_baselines_count >= SV_KPNP_MAX_CACHED_BASELINES)
			return false;
		if (ctx->cached_baselines_count == ctx->cached_baselines_cap)
		{
			size_t ncap = ctx->cached_baselines_cap ? ctx->cached_baselines_cap * 2u : 32u;
			if (ncap > SV_KPNP_MAX_CACHED_BASELINES)
				ncap = SV_KPNP_MAX_CACHED_BASELINES;
			cached_baseline_t *nb = (cached_baseline_t *)realloc (
				ctx->cached_baselines, ncap * sizeof *nb);
			if (nb == NULL)
				return false;
			ctx->cached_baselines = nb;
			ctx->cached_baselines_cap = ncap;
		}
		ctx->cached_baselines[i].entnum = entnum;
		ctx->cached_baselines[i].ent = *ent;
		ctx->cached_baselines_count++;
	}

	if (ctx->srv != NULL && ctx->has_level)
	{
		return kpnp_server_baseline (ctx->srv, kpnp_entity_of (entnum),
		                             kpnp_class_id_of (SV_KPNP_CLS_ENTITY), ent) == KPNP_OK;
	}
	return true;
}

uint32_t SV_CodecKPNP_ActiveClients (const sv_kpnp_ctx_t *ctx)
{
	return ctx ? ctx->active_clients : 0u;
}

uint32_t SV_CodecKPNP_PendingClients (const sv_kpnp_ctx_t *ctx)
{
	return ctx ? ctx->pending_clients : 0u;
}

bool SV_CodecKPNP_IsAllocated (const sv_kpnp_ctx_t *ctx)
{
	return ctx != NULL && ctx->srv != NULL;
}

bool SV_CodecKPNP_OnIdle (sv_kpnp_ctx_t *ctx)
{
	if (ctx == NULL)
		return false;
	if (ctx->active_clients > 0u || ctx->pending_clients > 0u)
		return false;
	if (ctx->srv != NULL)
	{
		kpnp_server_destroy (ctx->srv);
		ctx->srv = NULL;
	}
	return true;
}

static int find_slot_by_conn (const sv_kpnp_ctx_t *ctx, kpnp_conn_id conn)
{
	uint32_t i;
	for (i = 0u; i < SV_KPNP_MAX_CLIENTS; i++)
	{
		if (ctx->clients[i].inuse && kpnp_conn_id_eq (ctx->clients[i].conn, conn))
			return (int)i;
	}
	return -1;
}

static int alloc_client_slot (sv_kpnp_ctx_t *ctx, kpnp_conn_id conn, uint32_t player_ent)
{
	uint32_t i;
	for (i = 0u; i < SV_KPNP_MAX_CLIENTS; i++)
	{
		if (!ctx->clients[i].inuse)
		{
			memset (&ctx->clients[i], 0, sizeof ctx->clients[i]);
			ctx->clients[i].inuse = true;
			ctx->clients[i].conn = conn;
			ctx->clients[i].player_ent = player_ent ? player_ent : (i + 1u);
			ctx->clients[i].max_entities = 2048u;
			ctx->pending_clients++;
			return (int)i;
		}
	}
	return -1;
}

static void release_client_slot (sv_kpnp_ctx_t *ctx, int slot)
{
	if (slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS || !ctx->clients[slot].inuse)
		return;
	if (ctx->clients[slot].connected)
	{
		if (ctx->active_clients > 0u)
			ctx->active_clients--;
	}
	else
	{
		if (ctx->pending_clients > 0u)
			ctx->pending_clients--;
	}
	memset (&ctx->clients[slot], 0, sizeof ctx->clients[slot]);
}

/* RFC 4.1.1 argument-split check matching libkpnp kpnp_connect_word_find():
 * only argument index >= 5 (after connect <proto> <qport> <challenge> "<userinfo>")
 * beginning with "kpnp=" is a KPNP connect word. Prevents plain P32 clients with
 * "\name\kpnp=1" inside quoted userinfo (arg 4) from allocating arenas! */
static bool request_mentions_kpnp (const uint8_t *req, size_t len)
{
	size_t i = 4u;
	size_t arg_idx = 0u;

	if (len < 10u || req[0] != 0xFFu || req[1] != 0xFFu || req[2] != 0xFFu || req[3] != 0xFFu)
		return false;

	while (i < len)
	{
		size_t tok_start, tok_len;

		/* Skip Q2 separators (<= 0x20), stopping at line end (\0, \n, 0xFF) */
		while (i < len && req[i] != 0u && req[i] != '\n' && req[i] != 0xFFu && req[i] <= 0x20u)
			i++;
		if (i >= len || req[i] == 0u || req[i] == '\n' || req[i] == 0xFFu)
			break;
		/* Q2 // comment ends the tokenized line */
		if (i + 1u < len && req[i] == '/' && req[i + 1u] == '/')
			break;

		if (req[i] == '"')
		{
			i++;
			tok_start = i;
			while (i < len && req[i] != '"' && req[i] != 0u && req[i] != '\n' && req[i] != 0xFFu)
				i++;
			tok_len = i - tok_start;
			if (i < len && req[i] == '"')
				i++;
		}
		else
		{
			tok_start = i;
			while (i < len && req[i] > 0x20u && req[i] != 0xFFu)
				i++;
			tok_len = i - tok_start;
		}

		if (arg_idx >= 5u && tok_len >= 5u
			&& req[tok_start] == 'k' && req[tok_start + 1u] == 'p' && req[tok_start + 2u] == 'n'
			&& req[tok_start + 3u] == 'p' && req[tok_start + 4u] == '=')
			return true;
		arg_idx++;
	}
	return false;
}

bool SV_CodecKPNP_SetPlayerEntity (sv_kpnp_ctx_t *ctx, int slot, uint32_t player_ent)
{
	if (ctx == NULL || player_ent == 0u || slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS)
		return false;
	if (!ctx->clients[slot].inuse)
		return false;
	ctx->clients[slot].player_ent = player_ent;
	return true;
}

kpnp_result SV_CodecKPNP_HandleConnect (sv_kpnp_ctx_t *ctx, const kpnp_addr *from,
                                        const uint8_t *req_bytes, size_t req_len,
                                        uint32_t player_ent, uint64_t now_us,
                                        kpnp_connect_ans *out_ans, int *out_slot)
{
	kpnp_connect_req req;
	kpnp_result r;

	if (out_slot)
		*out_slot = -1;
	if (ctx == NULL || from == NULL || req_bytes == NULL || out_ans == NULL)
		return KPNP_E_INVALID;

	memset (out_ans, 0, sizeof *out_ans);
	out_ans->size = (uint32_t)sizeof *out_ans;

	/* Zero-cost fast-path: if connect request has no RFC 4.1.1 arg >= 5 "kpnp=" word,
	 * return KPNP_ANS_P32 immediately without allocating or calling into libkpnp! */
	if (!request_mentions_kpnp (req_bytes, req_len))
	{
		out_ans->kind = KPNP_ANS_P32;
		return KPNP_OK;
	}

	if (!ctx->has_level)
		return KPNP_E_STATE;

	if (!ensure_server_created (ctx))
		return KPNP_E_NOMEM;

	memset (&req, 0, sizeof req);
	req.size = (uint32_t)sizeof req;
	req.request = kpnp_span_of (req_bytes, req_len);
	req.from = from;
	req.refusal_text = "KPNP protocol version unsupported; connect with standard P32 or update client.";

	r = kpnp_server_connect (ctx->srv, &req, kpnp_time_of (now_us), out_ans);

	/* Drain events IMMEDIATELY so KPNP_SEV_REPLACED releases old_slot and fires on_closed
	 * BEFORE we allocate a slot (handles same-addr reconnect at SV_KPNP_MAX_CLIENTS cleanly!). */
	SV_CodecKPNP_DrainEvents (ctx);

	if (r == KPNP_OK && out_ans->kind == KPNP_ANS_ACCEPT)
	{
		/* REQ-XLOSS-001: duplicate connect retry returns the SAME conn CID -- reuse existing slot! */
		int slot = find_slot_by_conn (ctx, out_ans->conn);
		if (slot >= 0)
		{
			if (player_ent != 0u)
				ctx->clients[slot].player_ent = player_ent;
		}
		else
		{
			slot = alloc_client_slot (ctx, out_ans->conn, player_ent);
			if (slot < 0)
			{
				(void)kpnp_server_cancel (ctx->srv, out_ans->conn);
				out_ans->kind = KPNP_ANS_SILENT;
				return KPNP_E_LIMIT;
			}
		}
		if (out_slot)
			*out_slot = slot;
	}
	return r;
}

sv_kpnp_demux_t SV_CodecKPNP_RouteDatagram (sv_kpnp_ctx_t *ctx, const kpnp_addr *from,
                                            const uint8_t *data, size_t len, uint64_t now_us)
{
	kpnp_result r;

	/* Step 1: 0xFFFFFFFF OOB ALWAYS routes to SV_ConnectionlessPacket (rate-limit/challenge/RCON) */
	if (data != NULL && len >= 4u && data[0] == 0xFFu && data[1] == 0xFFu
		&& data[2] == 0xFFu && data[3] == 0xFFu)
		return SV_KPNP_DEMUX_OOB;

	/* Step 2: Zero-cost fast-path bypass when no KPNP clients exist */
	if (ctx == NULL || ctx->srv == NULL || (ctx->active_clients == 0u && ctx->pending_clients == 0u))
		return SV_KPNP_DEMUX_LEGACY;

	if (from == NULL || data == NULL || len == 0u)
		return SV_KPNP_DEMUX_LEGACY;

	/* Step 3: libkpnp 5-step demux (addr+port -> addr+CID NAT rebind -> quarantine -> NOT_MINE) */
	r = kpnp_server_datagram (ctx->srv, from, kpnp_span_of (data, len), kpnp_time_of (now_us));
	if (r == KPNP_NOT_MINE)
		return SV_KPNP_DEMUX_LEGACY;

	SV_CodecKPNP_DrainEvents (ctx);
	return (r == KPNP_DISCARDED) ? SV_KPNP_DEMUX_DISCARDED : SV_KPNP_DEMUX_CONSUMED;
}

static bool is_safe_cevent_arg (const uint8_t *data, uint32_t len)
{
	uint32_t i;
	if (len >= SV_KPNP_TEXT_CAP)
		return false;
	for (i = 0u; i < len; i++)
	{
		uint8_t c = data[i];
		if (c < 0x20u || c >= 0x7Fu || c == ';')
			return false;
	}
	return true;
}

void SV_CodecKPNP_DrainEvents (sv_kpnp_ctx_t *ctx)
{
	if (ctx == NULL || ctx->srv == NULL)
		return;

	for (;;)
	{
		kpnp_server_event ev;
		kpnp_result r;
		int slot;

		memset (&ev, 0, sizeof ev);
		ev.size = (uint32_t)sizeof ev;
		r = kpnp_server_next_event (ctx->srv, &ev);
		if (r != KPNP_OK)
			break;

		slot = find_slot_by_conn (ctx, ev.conn);
		switch (ev.kind)
		{
		case KPNP_SEV_CONNECTED:
			if (slot >= 0)
			{
				sv_kpnp_client_info_t *ci = &ctx->clients[slot];
				size_t k;
				if (!ci->connected)
				{
					ci->connected = true;
					if (ctx->pending_clients > 0u)
						ctx->pending_clients--;
					ctx->active_clients++;
				}
				if (ev.u.connected.limits != NULL && ev.u.connected.limits->max_entities > 0u)
					ci->max_entities = ev.u.connected.limits->max_entities;

				ci->has_kpx_pred = false;
				ci->has_kpx_subtick = false;
				ci->has_kpx_sideband = false;
				for (k = 0u; k < ev.u.connected.ext_count; k++)
				{
					const kpnp_ext_info *ei = (const kpnp_ext_info *)kpnp_strided_at (ev.u.connected.ext, k);
					if (kpnp_ext_eq (&ei->name, SV_KPNP_EXT_PRED))
						ci->has_kpx_pred = true;
					else if (kpnp_ext_eq (&ei->name, SV_KPNP_EXT_SUBTICK))
						ci->has_kpx_subtick = true;
					else if (kpnp_ext_eq (&ei->name, SV_KPNP_EXT_SIDEBAND))
						ci->has_kpx_sideband = true;
				}
				if (ctx->has_level)
				{
					(void)kpnp_server_level (ctx->srv, ci->conn, kpnp_entity_of (ci->player_ent));
				}
				if (ctx->cfg.cb.on_connected)
					ctx->cfg.cb.on_connected (ctx->cfg.cb.user, slot, ci);
			}
			break;

		case KPNP_SEV_ENTER:
			if (slot >= 0)
			{
				ctx->clients[slot].entered = true;
				if (ctx->cfg.cb.on_entered)
					ctx->cfg.cb.on_entered (ctx->cfg.cb.user, slot, ev.u.enter.serial);
			}
			break;

		case KPNP_SEV_CLOSED:
			if (slot >= 0)
			{
				uint32_t cause = ev.u.closed.cause;
				kpnp_close_reason reason = ev.u.closed.reason;
				release_client_slot (ctx, slot);
				if (ctx->cfg.cb.on_closed)
					ctx->cfg.cb.on_closed (ctx->cfg.cb.user, slot, cause, reason);
			}
			break;

		case KPNP_SEV_REPLACED:
			{
				int old_slot = find_slot_by_conn (ctx, ev.u.replaced.old_conn);
				if (old_slot >= 0)
				{
					release_client_slot (ctx, old_slot);
					if (ctx->cfg.cb.on_closed)
						ctx->cfg.cb.on_closed (ctx->cfg.cb.user, old_slot, KPNP_CAUSE_PEER,
						                       kpnp_close_reason_of (KPNP_CLOSE_FINISHED));
				}
			}
			break;

		case KPNP_SEV_INPUT:
			if (slot >= 0 && ev.u.input.row.n >= sizeof (sv_kpnp_usercmd_t))
			{
				sv_kpnp_usercmd_t cmd;
				memcpy (&cmd, ev.u.input.row.p, sizeof cmd);
				ctx->clients[slot].last_cmd_num = ev.u.input.cmd;
				if (ctx->cfg.cb.on_input)
					ctx->cfg.cb.on_input (ctx->cfg.cb.user, slot, ev.u.input.cmd, &cmd);
			}
			break;

		case KPNP_SEV_CEVENT:
			if (slot >= 0)
			{
				const sv_kpnp_client_info_t *ci = &ctx->clients[slot];
				if (ev.u.cevent.cls.v == SV_KPNP_CLS_SUBTICK_FIRE
					&& ci->has_kpx_subtick
					&& ev.u.cevent.row.n >= sizeof (sv_kpnp_subtick_fire_t))
				{
					sv_kpnp_subtick_fire_t fire;
					memcpy (&fire, ev.u.cevent.row.p, sizeof fire);
					if (isfinite (fire.fire_pitch) && isfinite (fire.fire_yaw)
						&& fire.render_lerp <= 4095u)
					{
						if (ctx->cfg.cb.on_subtick_fire)
							ctx->cfg.cb.on_subtick_fire (ctx->cfg.cb.user, slot, ev.u.cevent.after, &fire);
					}
				}
				else if (ev.u.cevent.cls.v == SV_KPNP_CLS_VOTE_CMD
					&& ci->has_kpx_sideband
					&& ev.u.cevent.row.n >= sizeof (sv_kpnp_vote_cmd_t))
				{
					sv_kpnp_vote_cmd_t vcmd;
					memcpy (&vcmd, ev.u.cevent.row.p, sizeof vcmd);
					if (is_safe_cevent_arg (vcmd.arg.data, vcmd.arg.len))
					{
						vcmd.arg.data[vcmd.arg.len] = '\0';
						if (ctx->cfg.cb.on_vote_cmd)
							ctx->cfg.cb.on_vote_cmd (ctx->cfg.cb.user, slot, &vcmd);
					}
				}
			}
			break;

		case KPNP_SEV_COMMAND:
			if (slot >= 0 && ctx->cfg.cb.on_command)
				ctx->cfg.cb.on_command (ctx->cfg.cb.user, slot,
				                        (const char *)ev.u.command.text.p, ev.u.command.text.n);
			break;

		case KPNP_SEV_USERINFO:
			if (slot >= 0 && ctx->cfg.cb.on_userinfo)
				ctx->cfg.cb.on_userinfo (ctx->cfg.cb.user, slot,
				                         (const char *)ev.u.userinfo.text.p, ev.u.userinfo.text.n);
			break;

		default:
			break;
		}
	}
}

bool SV_CodecKPNP_PushTick (sv_kpnp_ctx_t *ctx, uint64_t tick_num,
                            const sv_kpnp_entity_t *ents, const kpnp_class_id *class_of,
                            size_t ent_count)
{
	kpnp_rows rows;

	/* Strict zero-cost bypass: NEVER invoke kpnp_server_tick when active_clients == 0! */
	if (ctx == NULL || ctx->srv == NULL || ctx->active_clients == 0u)
		return true;

	if (ents == NULL || class_of == NULL || ent_count == 0u)
		return false;

	memset (&rows, 0, sizeof rows);
	rows.size = (uint32_t)sizeof rows;
	rows.base = ents;
	rows.stride = sizeof (sv_kpnp_entity_t);
	rows.class_of = class_of;
	rows.count = ent_count;

	if (kpnp_server_tick (ctx->srv, kpnp_tick_of (tick_num), &rows) != KPNP_OK)
		return false;

	ctx->ticks_pushed++;
	return true;
}

bool SV_CodecKPNP_SendSnapshot (sv_kpnp_ctx_t *ctx, int slot, uint64_t now_us,
                                const sv_kpnp_kpx_player_t *kpx_player,
                                const uint8_t *vis_bytes, size_t vis_len,
                                const kpnp_entity *visible, size_t visible_count)
{
	const sv_kpnp_client_info_t *ci;
	bool due = false;
	kpnp_view vw;
	kpnp_result r;

	if (ctx == NULL || ctx->srv == NULL || kpx_player == NULL)
		return false;
	if (slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS)
		return false;

	ci = &ctx->clients[slot];
	if (!ci->inuse || !ci->entered)
		return false;

	r = kpnp_server_snapshot_due (ctx->srv, ci->conn, kpnp_time_of (now_us), &due);
	if (r != KPNP_OK || !due)
		return true;

	memset (&vw, 0, sizeof vw);
	vw.size = (uint32_t)sizeof vw;
	if (ci->has_kpx_pred)
	{
		vw.player_class = kpnp_class_id_of (SV_KPNP_CLS_KPX_PLAYER);
		vw.player_row = kpx_player;
	}
	else
	{
		vw.player_class = kpnp_class_id_of (SV_KPNP_CLS_PLAYER);
		vw.player_row = &kpx_player->base;
	}
	vw.input_applied = ci->last_cmd_num;
	vw.vis = kpnp_span_of (vis_bytes, vis_len);
	vw.visible = visible;
	vw.visible_count = visible_count;

	return kpnp_server_snapshot (ctx->srv, ci->conn, &vw) == KPNP_OK;
}

static bool send_event_to_targets (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                                   uint32_t cls_id, const void *row, bool reliable,
                                   bool require_kpx_sideband)
{
	kpnp_event_out ev;
	uint32_t i;
	bool sent_any = false;

	if (ctx == NULL || ctx->srv == NULL || ctx->active_clients == 0u)
		return false;

	memset (&ev, 0, sizeof ev);
	ev.size = (uint32_t)sizeof ev;
	ev.cls = kpnp_class_id_of (cls_id);
	ev.tick = kpnp_tick_of (tick_num);
	ev.row = row;
	ev.reliable = reliable ? 1u : 0u;

	if (slot >= 0)
	{
		if ((uint32_t)slot >= SV_KPNP_MAX_CLIENTS || !ctx->clients[slot].inuse || !ctx->clients[slot].connected)
			return false;
		if (require_kpx_sideband && !ctx->clients[slot].has_kpx_sideband)
			return false;
		return kpnp_server_send_event (ctx->srv, ctx->clients[slot].conn, &ev) == KPNP_OK;
	}

	for (i = 0u; i < SV_KPNP_MAX_CLIENTS; i++)
	{
		if (!ctx->clients[i].inuse || !ctx->clients[i].connected)
			continue;
		if (require_kpx_sideband && !ctx->clients[i].has_kpx_sideband)
			continue;
		if (kpnp_server_send_event (ctx->srv, ctx->clients[i].conn, &ev) == KPNP_OK)
			sent_any = true;
	}
	return sent_any;
}

bool SV_CodecKPNP_SendSound (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                             const sv_kpnp_sound_t *snd, bool reliable)
{
	if (snd == NULL)
		return false;
	return send_event_to_targets (ctx, slot, tick_num, SV_KPNP_CLS_SOUND, snd, reliable, false);
}

bool SV_CodecKPNP_SendRagdoll (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                               const sv_kpnp_ragdoll_t *rgt)
{
	if (rgt == NULL)
		return false;
	return send_event_to_targets (ctx, slot, tick_num, SV_KPNP_CLS_RAGDOLL, rgt, false, true);
}

bool SV_CodecKPNP_SendVoteState (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                                 const sv_kpnp_vote_state_t *vst)
{
	if (vst == NULL)
		return false;
	return send_event_to_targets (ctx, slot, tick_num, SV_KPNP_CLS_VOTE_STATE, vst, true, true);
}

bool SV_CodecKPNP_SendLegacyBytes (sv_kpnp_ctx_t *ctx, int slot,
                                   const uint8_t *data, size_t len, bool reliable)
{
	kpnp_game_bytes gb;

	if (ctx == NULL || ctx->srv == NULL || data == NULL || len == 0u)
		return false;
	if (slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS)
		return false;
	if (!ctx->clients[slot].inuse || !ctx->clients[slot].connected)
		return false;

	memset (&gb, 0, sizeof gb);
	gb.size = (uint32_t)sizeof gb;
	gb.kind = KPNP_GB_LEGACY;
	gb.unit = kpnp_span_of (data, len);
	gb.reliable = reliable ? 1u : 0u;
	return kpnp_server_game_bytes (ctx->srv, ctx->clients[slot].conn, &gb) == KPNP_OK;
}

bool SV_CodecKPNP_ShouldSuppressStufftext (const char *text)
{
	const char *p;

	if (text == NULL)
		return true;

	p = text;
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	if (*p == '\0')
		return true;

	/* Never send \x7fp / \x7fP sideband directives as legacy stuffed text (RFC Sec 9.4) */
	if ((unsigned char)p[0] == 0x7Fu && (p[1] == 'p' || p[1] == 'P'))
		return true;

	if (strncmp (p, "changing", 8u) == 0
		&& (p[8] == '\0' || p[8] == '\n' || p[8] == '\r' || p[8] == ' '))
		return true;
	if (strncmp (p, "reconnect", 9u) == 0
		&& (p[9] == '\0' || p[9] == '\n' || p[9] == '\r' || p[9] == ' '))
		return true;
	if (strncmp (p, "disconnect", 10u) == 0
		&& (p[10] == '\0' || p[10] == '\n' || p[10] == '\r' || p[10] == ' '))
		return true;
	if (strncmp (p, "cmd \177", 5u) == 0)
		return true;
	if (strncmp (p, "precache", 8u) == 0
		&& (p[8] == '\0' || p[8] == '\n' || p[8] == '\r' || p[8] == ' '))
		return true;
	if (strncmp (p, "echo \"Your 'rate'", 17u) == 0)
		return true;
	if (strncmp (p, "set rate ", 9u) == 0)
		return true;

	return false;
}

bool SV_CodecKPNP_FormatVoteCmd (const sv_kpnp_vote_cmd_t *vcmd, char *out, size_t out_size)
{
	const char *arg;
	int n = -1;

	if (vcmd == NULL || out == NULL || out_size < 16u)
		return false;

	arg = (vcmd->arg.len > 0u && vcmd->arg.len < SV_KPNP_TEXT_CAP)
		? (const char *)vcmd->arg.data : "";

	if (vcmd->op == 1u)
	{
		n = (arg[0] != '\0')
			? snprintf (out, out_size, "\x7fp vmaps %s", arg)
			: snprintf (out, out_size, "\x7fp vmaps");
	}
	else if (vcmd->op == 2u)
	{
		const char *kind_str = NULL;
		switch (vcmd->kind)
		{
		case 1u: kind_str = "map"; break;
		case 2u: kind_str = "server"; break;
		case 3u: kind_str = "kick"; break;
		case 4u: kind_str = "restart"; break;
		case 5u: kind_str = "cvar"; break;
		default: return false;
		}
		if (vcmd->kind == 4u)
			n = snprintf (out, out_size, "\x7fp vcall %s", kind_str);
		else
		{
			if (arg[0] == '\0')
				return false;
			n = snprintf (out, out_size, "\x7fp vcall %s %s", kind_str, arg);
		}
	}
	else if (vcmd->op == 3u)
	{
		if (arg[0] == '\0')
			return false;
		n = snprintf (out, out_size, "\x7fp vcast %s", arg);
	}
	else
	{
		return false;
	}

	return (n > 0 && (size_t)n < out_size);
}

static uint32_t find_or_add_opt_index (sv_kpnp_ctx_t *ctx, const char *key, size_t klen)
{
	uint32_t i;
	if (klen >= 32u)
		klen = 31u;
	for (i = 0u; i < ctx->opt_count; i++)
	{
		if (strlen (ctx->opt_keys[i]) == klen && memcmp (ctx->opt_keys[i], key, klen) == 0)
			return i;
	}
	if (ctx->opt_count >= SV_KPNP_MAX_CACHED_OPTS)
		return SV_KPNP_MAX_CACHED_OPTS - 1u;
	i = ctx->opt_count++;
	memcpy (ctx->opt_keys[i], key, klen);
	ctx->opt_keys[i][klen] = '\0';
	return i;
}

static void trim_tail_ws (char *s)
{
	size_t n = strlen (s);
	while (n > 0u && (s[n - 1u] == '\n' || s[n - 1u] == '\r' || s[n - 1u] == ' ' || s[n - 1u] == '\t'))
		s[--n] = '\0';
}

static bool is_safe_rgt_preset (const char *s)
{
	size_t i, n;
	if (s == NULL || !s[0])
		return false;
	n = strlen (s);
	if (n > 44u || strstr (s, "..") != NULL)
		return false;
	for (i = 0u; i < n; i++)
	{
		unsigned char c = (unsigned char)s[i];
		if (c <= 0x20u || c >= 0x7Fu || c == '$' || c == ';' || c == '\\' || c == ':' || c == '"' || c == '\'')
			return false;
	}
	return true;
}

/* Native \x7Fp sideband translator -> KPNP TABLEDEF/EVENT (ZERO stuffed text emitted!) */
bool SV_CodecKPNP_TranslatePatch (sv_kpnp_ctx_t *ctx, int slot, uint64_t tick_num,
                                  const char *patch_str)
{
	const char *p;

	if (ctx == NULL || patch_str == NULL)
		return false;
	if ((unsigned char)patch_str[0] != 0x7Fu
		|| (patch_str[1] != 'p' && patch_str[1] != 'P')
		|| patch_str[2] != ' ')
		return false;

	p = patch_str + 3;

	/* 1. "\x7Fp optsend\n" -> clean no-op (KPNP TABLEDEF entries are already atomic/stream-ordered) */
	if (strncmp (p, "optsend", 7u) == 0
		&& (p[7] == '\0' || p[7] == '\n' || p[7] == '\r' || p[7] == ' '))
		return true;

	/* 2. "\x7Fp opts k1=v1;k2=v2;...;" (kpxded2 sv_send.c:886) or whitespace-delimited -> TABLEDEF KPX_opts */
	if (strncmp (p, "opts ", 5u) == 0)
	{
		const char *cur = p + 5;
		bool ok_any = false;
		while (*cur)
		{
			const char *tok_start;
			const char *eq = NULL;
			char kv[64];
			size_t tlen;

			while (*cur == ' ' || *cur == '\t' || *cur == '\n' || *cur == '\r' || *cur == ';')
				cur++;
			if (!*cur)
				break;
			tok_start = cur;
			while (*cur && *cur != ' ' && *cur != '\t' && *cur != '\n' && *cur != '\r' && *cur != ';')
			{
				if (*cur == '=' && eq == NULL)
					eq = cur;
				cur++;
			}
			tlen = (size_t)(cur - tok_start);
			if (eq != NULL && eq > tok_start && tlen < sizeof kv)
			{
				uint32_t idx = find_or_add_opt_index (ctx, tok_start, (size_t)(eq - tok_start));
				memcpy (kv, tok_start, tlen);
				kv[tlen] = '\0';
				if (SV_CodecKPNP_SetTableEntry (ctx, SV_KPNP_TBL_KPX_OPTS, idx, kv))
					ok_any = true;
			}
		}
		return ok_any;
	}

	/* 3. "\x7Fp sndofs <ent> <ch> <idx> <vol> <attn> <ofs_ms>" -> native kp.sound EVENT (with offset!) */
	if (strncmp (p, "sndofs ", 7u) == 0)
	{
		unsigned int ent = 0u, ch = 0u, idx = 0u;
		float vol = 1.0f, attn = 1.0f;
		int ofs_ms = 0;
		sv_kpnp_sound_t snd;

		if (sscanf (p + 7, "%u %u %u %f %f %d", &ent, &ch, &idx, &vol, &attn, &ofs_ms) != 6)
			return false;
		memset (&snd, 0, sizeof snd);
		snd.entity = ent;
		snd.channel = (uint8_t)ch;
		snd.index = idx;
		snd.volume = vol;
		snd.attenuation = attn;
		snd.offset = (float)ofs_ms * 0.001f;
		return SV_CodecKPNP_SendSound (ctx, slot, tick_num, &snd, false);
	}

	/* 4. "\x7Fp rgt ..." -> supports BOTH:
	 *      (a) real kpxded2 "\x7Fp rgt <preset.rgt>" (sv_user.c:1181) -> KPX_opts sv_ragdoll_tuning=<preset>
	 *      (b) numeric 7-arg impulse "\x7Fp rgt <ent> <dx> <dy> <dz> <force> <hitloc> <weapon>" -> KPX_ragdoll */
	if (strncmp (p, "rgt ", 4u) == 0)
	{
		unsigned int ent = 0u, force = 0u, hitloc = 0u, weapon = 0u;
		float dx = 0.0f, dy = 0.0f, dz = 0.0f;
		if (sscanf (p + 4, "%u %f %f %f %u %u %u", &ent, &dx, &dy, &dz, &force, &hitloc, &weapon) == 7)
		{
			sv_kpnp_ragdoll_t rgt;
			memset (&rgt, 0, sizeof rgt);
			rgt.entity = ent;
			rgt.dir[0] = dx; rgt.dir[1] = dy; rgt.dir[2] = dz;
			rgt.force = force; rgt.hitloc = hitloc; rgt.weapon = weapon;
			return SV_CodecKPNP_SendRagdoll (ctx, slot, tick_num, &rgt);
		}
		else
		{
			char preset[48];
			char kv[64];
			const char *s = p + 4;
			size_t slen;
			while (*s == ' ' || *s == '\t')
				s++;
			slen = strlen (s);
			if (slen >= sizeof preset)
				slen = sizeof preset - 1u;
			memcpy (preset, s, slen);
			preset[slen] = '\0';
			trim_tail_ws (preset);
			if (!is_safe_rgt_preset (preset))
				return false;
			snprintf (kv, sizeof kv, "sv_ragdoll_tuning=%s", preset);
			{
				uint32_t idx = find_or_add_opt_index (ctx, "sv_ragdoll_tuning", 17u);
				return SV_CodecKPNP_SetTableEntry (ctx, SV_KPNP_TBL_KPX_OPTS, idx, kv);
			}
		}
	}

	/* 5. "\x7Fp autobal <team> <team_name>" -> KPX_autobal reliable EVENT */
	if (strncmp (p, "autobal ", 8u) == 0)
	{
		int team = 0, consumed = 0;
		char name[SV_KPNP_BYTES_CAP];
		size_t nlen;
		sv_kpnp_autobal_t ab;

		if (sscanf (p + 8, "%d%n", &team, &consumed) != 1)
			return false;
		p += 8 + consumed;
		while (*p == ' ' || *p == '\t')
			p++;
		nlen = strlen (p);
		if (nlen >= sizeof name)
			nlen = sizeof name - 1u;
		memcpy (name, p, nlen);
		name[nlen] = '\0';
		trim_tail_ws (name);
		if (!name[0])
			return false;
		memset (&ab, 0, sizeof ab);
		ab.team = (uint8_t)team;
		ab.team_name.len = (uint32_t)strlen (name);
		memcpy (ab.team_name.data, name, ab.team_name.len);
		return send_event_to_targets (ctx, slot, tick_num, SV_KPNP_CLS_AUTOBAL, &ab, true, true);
	}

	/* 6. Real kpxded2 "\x7Fp itm <edict> <x> <y> <z> <rem_ms> <cat> [icon]" & "\x7Fp itmc [edict]" (sv_send.c:1338-1476) */
	if (strncmp (p, "itm ", 4u) == 0)
	{
		unsigned int ent = 0u, cat = 0u;
		float ox = 0.0f, oy = 0.0f, oz = 0.0f;
		int rem_ms = 0, consumed = 0;
		sv_kpnp_hud_item_t itm;

		if (sscanf (p + 4, "%u %f %f %f %d %u%n", &ent, &ox, &oy, &oz, &rem_ms, &cat, &consumed) != 6)
			return false;
		memset (&itm, 0, sizeof itm);
		itm.op = SV_KPNP_ITM_SET;
		itm.entity = ent;
		itm.origin[0] = ox; itm.origin[1] = oy; itm.origin[2] = oz;
		itm.rem_ms = rem_ms;
		itm.category = cat;
		{
			const char *ic = p + 4 + consumed;
			char icon_buf[SV_KPNP_BYTES_CAP];
			size_t ilen;
			while (*ic == ' ' || *ic == '\t')
				ic++;
			ilen = strlen (ic);
			if (ilen >= sizeof icon_buf)
				ilen = sizeof icon_buf - 1u;
			memcpy (icon_buf, ic, ilen);
			icon_buf[ilen] = '\0';
			trim_tail_ws (icon_buf);
			if (icon_buf[0])
			{
				itm.icon.len = (uint32_t)strlen (icon_buf);
				memcpy (itm.icon.data, icon_buf, itm.icon.len);
			}
		}
		return send_event_to_targets (ctx, slot, tick_num, SV_KPNP_CLS_HUD_ITEM, &itm, true, true);
	}
	if (strncmp (p, "itmc", 4u) == 0
		&& (p[4] == '\0' || p[4] == '\n' || p[4] == '\r' || p[4] == ' '))
	{
		sv_kpnp_hud_item_t itm;
		unsigned int ent = 0u;
		memset (&itm, 0, sizeof itm);
		if (p[4] == ' ' && sscanf (p + 5, "%u", &ent) == 1)
		{
			itm.op = SV_KPNP_ITM_CLEAR_ONE;
			itm.entity = ent;
		}
		else
		{
			itm.op = SV_KPNP_ITM_CLEAR_ALL;
			itm.entity = 0u;
		}
		return send_event_to_targets (ctx, slot, tick_num, SV_KPNP_CLS_HUD_ITEM, &itm, true, true);
	}

	/* 7. Real kpxded2 vote directives: vcfg, 10-int vst + desc, and vbots (sv_vote.c:621, 1474) */
	if (strncmp (p, "vcfg ", 5u) == 0)
	{
		unsigned int allow = 0u, allow_srv = 0u, mhash = 0u;
		sv_kpnp_vote_state_t vst;

		if (sscanf (p + 5, "%u %u %x", &allow, &allow_srv, &mhash) != 3)
			return false;
		memset (&vst, 0, sizeof vst);
		vst.kind = SV_KPNP_VOTE_KIND_VCFG;
		vst.allow_mask = allow;
		vst.allow_srv_mask = allow_srv;
		vst.map_hash = mhash;
		return SV_CodecKPNP_SendVoteState (ctx, slot, tick_num, &vst);
	}
	if (strncmp (p, "vbots ", 6u) == 0)
	{
		int mode = 0, chat = 0;
		float skill = 0.0f;
		sv_kpnp_vote_state_t vst;

		if (sscanf (p + 6, "%d %f %d", &mode, &skill, &chat) != 3)
			return false;
		memset (&vst, 0, sizeof vst);
		vst.kind = SV_KPNP_VOTE_KIND_VBOTS;
		vst.bot_mode = mode;
		vst.bot_skill = skill;
		vst.bot_chat = chat ? 1u : 0u;
		return SV_CodecKPNP_SendVoteState (ctx, slot, tick_num, &vst);
	}
	if (strncmp (p, "vst ", 4u) == 0)
	{
		int status = 0, yes = 0, no = 0, ab = 0, need = 0;
		int score = 0, unvoted = 0, msec_left = 0, total_ms = 0, my_choice = 0;
		int consumed = 0;
		char desc[SV_KPNP_TEXT_CAP];
		size_t dlen;
		sv_kpnp_vote_state_t vst;

		if (sscanf (p + 4, "%d %d %d %d %d %d %d %d %d %d%n",
		            &status, &yes, &no, &ab, &need, &score, &unvoted,
		            &msec_left, &total_ms, &my_choice, &consumed) != 10)
			return false;
		p += 4 + consumed;
		while (*p == ' ' || *p == '\t')
			p++;
		dlen = strlen (p);
		if (dlen >= sizeof desc)
			dlen = sizeof desc - 1u;
		memcpy (desc, p, dlen);
		desc[dlen] = '\0';
		trim_tail_ws (desc);
		memset (&vst, 0, sizeof vst);
		vst.kind = SV_KPNP_VOTE_KIND_VST;
		vst.status = status;
		vst.yes_count = yes;
		vst.no_count = no;
		vst.abstain_count = ab;
		vst.needed_count = need;
		vst.score = score;
		vst.unvoted_count = unvoted;
		vst.msec_left = msec_left;
		vst.total_ms = total_ms;
		vst.my_choice = my_choice;
		vst.desc.len = (uint32_t)strlen (desc);
		memcpy (vst.desc.data, desc, vst.desc.len);
		return SV_CodecKPNP_SendVoteState (ctx, slot, tick_num, &vst);
	}

	return false;
}

kpnp_result SV_CodecKPNP_Poll (sv_kpnp_ctx_t *ctx, int slot, uint64_t now_us,
                               uint8_t *out_buf, size_t out_cap, size_t *out_len, kpnp_addr *out_to)
{
	kpnp_outgoing out;
	kpnp_result r;

	if (out_len)
		*out_len = 0u;
	if (ctx == NULL || ctx->srv == NULL || out_buf == NULL || out_to == NULL)
		return KPNP_EMPTY;
	if (slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS || !ctx->clients[slot].inuse)
		return KPNP_EMPTY;

	memset (&out, 0, sizeof out);
	out.size = (uint32_t)sizeof out;
	out.buf = kpnp_mspan_of (out_buf, out_cap);
	memset (out_to, 0, sizeof *out_to);
	out_to->size = (uint32_t)sizeof *out_to;

	r = kpnp_server_poll (ctx->srv, ctx->clients[slot].conn, kpnp_time_of (now_us), &out, out_to);
	if (r == KPNP_OK && out_len)
		*out_len = out.len;
	SV_CodecKPNP_DrainEvents (ctx);
	return r;
}

uint64_t SV_CodecKPNP_NextWakeUs (const sv_kpnp_ctx_t *ctx)
{
	if (ctx == NULL || ctx->srv == NULL || (ctx->active_clients == 0u && ctx->pending_clients == 0u))
		return KPNP_TIME_NEVER;
	return kpnp_server_wake (ctx->srv).v;
}

bool SV_CodecKPNP_CloseClient (sv_kpnp_ctx_t *ctx, int slot, kpnp_close_reason reason, const char *text)
{
	if (ctx == NULL || ctx->srv == NULL || slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS)
		return false;
	if (!ctx->clients[slot].inuse)
		return false;
	return kpnp_server_close (ctx->srv, ctx->clients[slot].conn, reason, text) == KPNP_OK;
}

const sv_kpnp_client_info_t *SV_CodecKPNP_GetClient (const sv_kpnp_ctx_t *ctx, int slot)
{
	if (ctx == NULL || slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS || !ctx->clients[slot].inuse)
		return NULL;
	return &ctx->clients[slot];
}

bool SV_CodecKPNP_GetConnStats (const sv_kpnp_ctx_t *ctx, int slot, kpnp_conn_stats *out)
{
	if (ctx == NULL || ctx->srv == NULL || out == NULL)
		return false;
	if (slot < 0 || (uint32_t)slot >= SV_KPNP_MAX_CLIENTS || !ctx->clients[slot].inuse)
		return false;

	memset (out, 0, sizeof *out);
	out->size = (uint32_t)sizeof *out;
	return kpnp_server_conn_stats (ctx->srv, ctx->clients[slot].conn, out) == KPNP_OK;
}

void SV_CodecKPNP_GetAllocStats (const sv_kpnp_ctx_t *ctx, sv_kpnp_alloc_stats_t *out)
{
	if (ctx == NULL || out == NULL)
		return;
	*out = ctx->alloc_stats;
}

uint64_t SV_CodecKPNP_TicksPushedCount (const sv_kpnp_ctx_t *ctx)
{
	return ctx ? ctx->ticks_pushed : 0u;
}

static void append_client_bind (const class_meta_t *m, kpnp_class_bind *out_binds,
                                size_t *out_count, kpnp_field_bind *pool,
                                size_t pool_cap, size_t *pool_used)
{
	size_t i;
	kpnp_field_bind *fb;
	kpnp_class_bind *cb;

	if (*pool_used + m->field_count > pool_cap)
		return;

	fb = &pool[*pool_used];
	for (i = 0u; i < m->field_count; i++)
	{
		const fspec_t *f = &m->fields[i];
		memset (&fb[i], 0, sizeof fb[i]);
		fb[i].size = (uint32_t)sizeof fb[i];
		fb[i].ctype = f->ctype;
		fb[i].scale = f->scale;
		fb[i].name = f->name;
		fb[i].offset = f->offset;
		fb[i].count = 1u;
		fb[i].capacity = f->capacity;
	}
	*pool_used += m->field_count;

	cb = &out_binds[*out_count];
	memset (cb, 0, sizeof *cb);
	cb->size = (uint32_t)sizeof *cb;
	cb->kind = m->kind;
	cb->class_name = m->name;
	cb->row_size = m->row_size;
	cb->fields = fb;
	cb->field_count = m->field_count;
	(*out_count)++;
}

void SV_CodecKPNP_FillClientBindings (bool include_kpx_extensions,
                                      kpnp_class_bind *out_binds, size_t *out_count,
                                      kpnp_field_bind *field_pool, size_t pool_cap)
{
	size_t i;
	size_t used = 0u;

	*out_count = 0u;
	for (i = 0u; i < SV_KPNP_MAX_SCHEMA_CLASSES; i++)
	{
		if (!include_kpx_extensions && g_class_meta[i].is_kpx_ext)
			continue;
		append_client_bind (&g_class_meta[i], out_binds, out_count, field_pool, pool_cap, &used);
	}
	if (include_kpx_extensions)
		append_client_bind (&g_class_hud_item, out_binds, out_count, field_pool, pool_cap, &used);
}
