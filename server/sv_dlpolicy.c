#include <string.h>
#include <ctype.h>
#include "sv_dlpolicy.h"

static qboolean Dl_StrCaseEq (const char *a, const char *b)
{
	while (*a && *b)
	{
		if (tolower ((unsigned char)*a) != tolower ((unsigned char)*b))
			return false;
		a++;
		b++;
	}
	return (*a == 0 && *b == 0) ? true : false;
}

qboolean SV_DownloadShouldCompress (const char *name, int remaining_bytes)
{
	const char	*slash, *bslash, *base, *dot;
	static const char *const skip_exts[] = {
		".jpg", ".jpeg", ".png", ".webp",
		".ogg", ".mp3", ".flac", ".m4a", ".aac", ".wav",
		".zip", ".pk3", ".pkz", ".gz", ".bz2", ".7z", ".xz",
		".roq", ".bik", ".mp4",
		NULL
	};
	int			i;

	if (!name || !name[0] || remaining_bytes < SV_DLPOLICY_MIN_COMPRESS_BYTES)
		return false;

	slash = strrchr (name, '/');
	bslash = strrchr (name, '\\');
	base = name;
	if (slash && slash + 1 > base)
		base = slash + 1;
	if (bslash && bslash + 1 > base)
		base = bslash + 1;

	dot = strrchr (base, '.');
	if (!dot)
		return true;

	for (i = 0; skip_exts[i]; i++)
	{
		if (Dl_StrCaseEq (dot, skip_exts[i]))
			return false;
	}
	return true;
}

int SV_ComputeDownloadRate (const sv_dlrate_in_t *in)
{
	int		cap, dlrate, c, cp, bw;

	if (!in)
		return SV_DLPOLICY_MIN_RATE;

	if (!in->patched_or_xdl)
		cap = SV_DLPOLICY_STOCK_MAXRATE;
	else if (!in->kpx_fastdl)
		cap = SV_DLPOLICY_LEGACY_MH_MAXRATE;
	else
	{
		cap = in->sv_download_maxrate > 0 ? in->sv_download_maxrate : SV_DLPOLICY_DEFAULT_KPX_MAXRATE;
		if (cap < SV_DLPOLICY_MIN_KPX_MAXRATE)
			cap = SV_DLPOLICY_MIN_KPX_MAXRATE;
		if (cap > SV_DLPOLICY_MAX_KPX_MAXRATE)
			cap = SV_DLPOLICY_MAX_KPX_MAXRATE;
	}

	if (in->sv_bandwidth > 0)
	{
		bw = in->sv_bandwidth - in->reserved_player_kbps;
		c = in->total_downloaders > 0 ? in->total_downloaders : 1;
		cp = in->patched_downloaders;
		if (cp > c)
			cp = c;
		dlrate = bw / c;
		if (dlrate > SV_DLPOLICY_STOCK_MAXRATE && cp > 0)
			dlrate = (bw - (c - cp) * SV_DLPOLICY_STOCK_MAXRATE) / cp;
		if (dlrate > cap)
			dlrate = cap;
		if (dlrate < SV_DLPOLICY_MIN_RATE)
			dlrate = SV_DLPOLICY_MIN_RATE;
		return dlrate;
	}
	/* Wave 2 E-NEW-4: aggregate download egress cap protecting gameplay RTT when sv_bandwidth == 0 */
	if (in->sv_download_global_maxrate > 0)
	{
		int gcap = in->sv_download_global_maxrate;
		c = in->total_downloaders > 0 ? in->total_downloaders : 1;
		dlrate = gcap / c;
		if (dlrate > cap)
			dlrate = cap;
		if (dlrate < SV_DLPOLICY_MIN_RATE)
			dlrate = SV_DLPOLICY_MIN_RATE;
		return dlrate;
	}
	return cap;
}
