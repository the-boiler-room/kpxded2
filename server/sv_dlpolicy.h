#ifndef SV_DLPOLICY_H
#define SV_DLPOLICY_H

#include "../game/q_shared.h"

#define SV_DLPOLICY_MIN_COMPRESS_BYTES	16384
#define SV_DLPOLICY_DEFAULT_KPX_MAXRATE	4000
#define SV_DLPOLICY_MIN_KPX_MAXRATE		60
#define SV_DLPOLICY_MAX_KPX_MAXRATE		20000
#define SV_DLPOLICY_LEGACY_MH_MAXRATE	1000
#define SV_DLPOLICY_STOCK_MAXRATE		200
#define SV_DLPOLICY_MIN_RATE			30
#define SV_MAX_XDL_BURST				32

typedef struct
{
	qboolean	patched_or_xdl;
	qboolean	kpx_fastdl;
	int			sv_bandwidth;				// 0 = unlimited
	int			sv_download_maxrate;		// 0 = default 4000
	int			sv_download_global_maxrate;	// Wave 2 E-NEW-4: aggregate download cap KB/s (0 = uncapped)
	int			total_downloaders;
	int			patched_downloaders;
	int			reserved_player_kbps;
} sv_dlrate_in_t;

qboolean SV_DownloadShouldCompress (const char *name, int remaining_bytes);
int SV_ComputeDownloadRate (const sv_dlrate_in_t *in);

#endif
