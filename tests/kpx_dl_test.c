#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
#include "server/sv_dlpolicy.h"
#undef ZEXPORT
#ifdef _WIN32
#include "zlib.h"
#else
#include <zlib.h>
#endif

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

static void TestShouldCompress (void)
{
	/* Compressible assets >= 16 KB */
	CHECK (SV_DownloadShouldCompress ("maps/kpdm2.bsp", 4 * 1024 * 1024), "4 MB .bsp compresses");
	CHECK (SV_DownloadShouldCompress ("maps/small.bsp", 16384), "16 KB .bsp compresses");
	CHECK (SV_DownloadShouldCompress ("@kpx/pak0.pak", 2 * 1024 * 1024), ".pak compresses (uncompressed archive)");
	CHECK (SV_DownloadShouldCompress ("textures/city/wall01.tga", 65536), "64 KB .tga compresses");
	CHECK (SV_DownloadShouldCompress ("models/weapons/v_shotgun.mdx", 32768), "32 KB .mdx compresses");
	CHECK (SV_DownloadShouldCompress ("pics/hud.pcx", 24000), "24 KB .pcx compresses");

	/* Too small (< 16 KB) skipped */
	CHECK (!SV_DownloadShouldCompress ("maps/tiny.bsp", 16383), "<16 KB skipped");
	CHECK (!SV_DownloadShouldCompress ("", 65536), "empty name skipped");

	/* Already-compressed / excluded formats skipped (case-insensitive) */
	CHECK (!SV_DownloadShouldCompress ("textures/sky/night.jpg", 500000), ".jpg skipped");
	CHECK (!SV_DownloadShouldCompress ("textures/sky/NIGHT.JPEG", 500000), ".JPEG skipped");
	CHECK (!SV_DownloadShouldCompress ("textures/city/sign.png", 500000), ".png skipped");
	CHECK (!SV_DownloadShouldCompress ("textures/city/sign.webp", 500000), ".webp skipped");
	CHECK (!SV_DownloadShouldCompress ("music/track02.ogg", 3000000), ".ogg skipped");
	CHECK (!SV_DownloadShouldCompress ("music/track03.MP3", 3000000), ".MP3 skipped");
	CHECK (!SV_DownloadShouldCompress ("sound/misc/boom.wav", 200000), ".wav skipped");
	CHECK (!SV_DownloadShouldCompress ("maps/pack.zip", 4000000), ".zip skipped");
	CHECK (!SV_DownloadShouldCompress ("maps/pack.pk3", 4000000), ".pk3 skipped");
	CHECK (!SV_DownloadShouldCompress ("video/intro.roq", 4000000), ".roq skipped");
	CHECK (!SV_DownloadShouldCompress ("video/intro.mp4", 4000000), ".mp4 skipped");

	/* Dot in directory name does not confuse extension check */
	CHECK (SV_DownloadShouldCompress ("maps/v1.jpg/kpdm2.bsp", 200000), "dir containing .jpg still compresses .bsp");
}

static void TestDownloadRatePolicy (void)
{
	sv_dlrate_in_t in;

	/* Unlimited bandwidth: KPX gets 4000, legacy MH gets 1000, stock 1.21 gets 200 */
	memset (&in, 0, sizeof(in));
	in.patched_or_xdl = true;
	in.kpx_fastdl = true;
	CHECK (SV_ComputeDownloadRate (&in) == 4000, "KPX default maxrate is 4000 (got %d)", SV_ComputeDownloadRate (&in));

	in.kpx_fastdl = false;
	CHECK (SV_ComputeDownloadRate (&in) == 1000, "legacy MH capped at 1000 (got %d)", SV_ComputeDownloadRate (&in));

	in.patched_or_xdl = false;
	CHECK (SV_ComputeDownloadRate (&in) == 200, "stock 1.21 capped at 200 (got %d)", SV_ComputeDownloadRate (&in));

	/* Admin sv_download_maxrate override & bounds clamping */
	in.patched_or_xdl = true;
	in.kpx_fastdl = true;
	in.sv_download_maxrate = 8000;
	CHECK (SV_ComputeDownloadRate (&in) == 8000, "sv_download_maxrate 8000 honored");
	in.sv_download_maxrate = 99999;
	CHECK (SV_ComputeDownloadRate (&in) == 20000, "sv_download_maxrate clamped at 20000");
	in.sv_download_maxrate = 10;
	CHECK (SV_ComputeDownloadRate (&in) == 60, "sv_download_maxrate floored at 60");

	/* Active players reserved FIRST when sv_bandwidth is configured */
	memset (&in, 0, sizeof(in));
	in.patched_or_xdl = true;
	in.kpx_fastdl = true;
	in.sv_bandwidth = 1000;
	in.reserved_player_kbps = 16 * 14;	// 16 active players @ 14 KB/s = 224 KB/s reserved
	in.total_downloaders = 2;
	in.patched_downloaders = 2;
	CHECK (SV_ComputeDownloadRate (&in) == (1000 - 224) / 2,
		"sv_bandwidth reserves active player bw first: got %d, want %d", SV_ComputeDownloadRate (&in), (1000 - 224) / 2);

	/* Mixed stock (200 KB/s) + KPX downloader: KPX gets leftover bandwidth cleanly */
	memset (&in, 0, sizeof(in));
	in.patched_or_xdl = true;
	in.kpx_fastdl = true;
	in.sv_bandwidth = 2000;
	in.reserved_player_kbps = 200;
	in.total_downloaders = 2;
	in.patched_downloaders = 1;
	CHECK (SV_ComputeDownloadRate (&in) == 1600, "KPX gets 2000-200-200=1600 KB/s (got %d)", SV_ComputeDownloadRate (&in));

	/* Heavily loaded server never drops below floor (30 KB/s) */
	in.sv_bandwidth = 300;
	in.reserved_player_kbps = 290;
	in.total_downloaders = 4;
	in.patched_downloaders = 4;
	CHECK (SV_ComputeDownloadRate (&in) == 30, "floor 30 KB/s holds under heavy load (got %d)", SV_ComputeDownloadRate (&in));
}

static void BenchmarkZlibBsp (void)
{
	const int	raw_len = 4 * 1024 * 1024;
	byte		*raw = (byte *)malloc (raw_len);
	byte		*comp = (byte *)malloc (raw_len);
	z_stream	zs;
#ifdef _WIN32
	LARGE_INTEGER freq, t0, t1;
#else
	struct timespec t0, t1;
#endif
	int			i, ret;
	double		ms;

	CHECK (raw != NULL && comp != NULL, "allocated 4 MB benchmark buffers");
	if (!raw || !comp)
		return;

	/* Synthetic BSP-like data: repeating structs/lightmaps/plane patterns (~35-45% compressed ratio) */
	for (i = 0; i < raw_len; i++)
		raw[i] = (byte)(((i & 63) < 40) ? ((i >> 2) ^ (i >> 9)) : (i * 17 + (i >> 6)));

#ifdef _WIN32
	QueryPerformanceFrequency (&freq);
	QueryPerformanceCounter (&t0);
#else
	clock_gettime (CLOCK_MONOTONIC, &t0);
#endif
	memset (&zs, 0, sizeof(zs));
	deflateInit2 (&zs, Z_BEST_SPEED, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
	zs.next_in = raw;
	zs.avail_in = raw_len;
	zs.next_out = comp;
	zs.avail_out = raw_len - 1;
	ret = deflate (&zs, Z_FINISH);
	deflateEnd (&zs);
#ifdef _WIN32
	QueryPerformanceCounter (&t1);
	ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
#else
	clock_gettime (CLOCK_MONOTONIC, &t1);
	ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1000000.0;
#endif
	printf ("kpded2 zlib level-1 benchmark (4 MB synthetic BSP): %lu -> %lu bytes (%.1f%%) in %.2f ms (%.0f MB/s)\n",
		(unsigned long)raw_len, (unsigned long)zs.total_out, 100.0 * zs.total_out / raw_len, ms,
		ms > 0.0 ? (raw_len / (1024.0 * 1024.0)) / (ms / 1000.0) : 0.0);
	CHECK (ret == Z_STREAM_END && zs.total_out > 0 && zs.total_out < (unsigned long)raw_len,
		"level-1 deflate succeeded (%d, %lu bytes)", ret, (unsigned long)zs.total_out);
	CHECK (ms < 500.0, "4 MB BSP compresses well under 500 ms (%.2f ms)", ms);

	free (raw);
	free (comp);
}

int main (void)
{
	TestShouldCompress ();
	TestDownloadRatePolicy ();
	BenchmarkZlibBsp ();
	printf ("kpx_dl_test: %d checks, %d failures\n", g_checks, g_fails);
	return g_fails ? 1 : 0;
}
