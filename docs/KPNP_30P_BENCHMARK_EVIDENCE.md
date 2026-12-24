# KPNP v1 (`libkpnp`) 30-Player 40 Hz Benchmark & Adoption Evidence

This document records empirical measurements driving `kpxded2`'s Phase D `libkpnp` (`kp-community/kp-network-protocol`, `0.1.0` / API `v1 rev 0`) adoption and our evidence-based position on optional snapshot compression (`KP_ZSTD_1`).

---

## 1. Cross-Platform Toolchain Verification

| Target | Toolchain | Build Result | Test Result | Integration Notes |
|---|---|---|---|---|
| **Win32 x86 (`/MT`)** | MSVC 19.39 (`vcvars32.bat`), Ninja, CMake 4.3.1, `/W4 /WX`, 4-byte pointers | 103 TUs, **0 errors / 0 warnings** | **320 / 321 `ctest` PASS** (100% of C/unit/API/codec/perf/sim/peer/fuzz-smoke tests) | Sole failure: upstream Python check `#121 fuzz.seeds.tool` (missing `fuzz/dict/demolive.txt`). |
| **Win32 x86 (`/MD`)** | MSVC 19.39 via CMake `add_subdirectory()` | `kpnp.lib` + executable, **0 errors / 0 warnings** | Linked & ran full 36-cell combat matrix (`VCRUNTIME140.dll`) | Standalone `CMakeLists.txt:29` forces `/MT` when `PROJECT_IS_TOP_LEVEL`; embedding as subproject or MSBuild `/MD` target links cleanly with `kpxded2.exe` (`/MD`). |
| **Linux x86 (`-m32`)** | Ubuntu 22.04 GCC `-m32 -std=c11 -O2 -ffp-contract=off -Wall -Wextra` | `libkpnp.a` (`800,644 B`, ELF 32-bit i386), **0 errors / 1 warning** | **6 / 6 suites PASS** (`test_arena`, `test_pacing`, `test_snapdec`, `test_snapenc`, `test_tick_memory`, `test_snap_cost`) + byte-identical combat stats vs Win32 | Sole warning: `src/codec/kpnp_bind.c:59` `-Wtype-limits` on 32-bit `size_t`. Ubuntu 22.04 CMake (`3.22.1`) < required `3.25`; direct `Makefile` build works cleanly. |

---

## 2. Real `kpnp_allocator` Memory Profile & 12-Server VPS Fleet Cost

Measured with an exact C11 tracking allocator (`max_connections=32`, RFC Sec 16 schemas, 11 tables, 135 static entity baselines, default library budgets):

- **Idle 0-player `kpnp_server`:** **`515.0 KB`** (Win32) / **`509.6 KB`** (Linux `-m32`) — confirming `kpnp_arena` is strictly lazy-allocated (**no upstream arena PR needed**). With `SV_CodecKPNP_OnIdle()` tearing down `kpnp_server` during `g_idle 1`, idle overhead drops to **`0 bytes`**.
- **Active 16p @ 40 Hz:** **`11.86 MB`** server (`1.2 MB` client peak).
- **Active 30p @ 40 Hz:** **`20.59 MB`** server (`1.5–1.7 MB` client peak; `24.4–26.5 MB` when `rate 25000` hold-back keeps older entity rows pinned).
- **`libkpnp` arena footprint across a 12-Server VPS Fleet (10 idle + 1×16p + 1×30p):** **`~37.5 MB`** total `libkpnp` allocator RAM (or **`32.5 MB`** with `SV_CodecKPNP_OnIdle()`, separate from base OS/engine RSS).

---

## 3. Uncompressed 40 Hz Combat Matrix (`50 ms` RTT, Real UDP Loss)

All scenarios use RFC Sec 16 frequency-sorted field ordering, `E_DELTA` origins, and realistic structured Kingpin `model_parts` & `model_lighting` payloads over 200 steady-state ticks (5.0 s @ 40 Hz):

| Scenario | Dynamic Movers / Tick | MTU | `rate` (B/s) | Loss | Wire Mean (p95) | Parts `[1 / 2]` | Client Egress | Completed Snaps | `snaps_incomplete` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `16p_bagman` | 32 | 1200/1390 | 100,000 | 0% / 5% | `660 B` (`723`) | `100.0% / 0.0%` | `26.4 KB/s` | `100.0%` / `94.2%` | `0` |
| `16p_bagman` | 32 | 1390 | 25,000 | 0% | `625 B` (`660`) | `100.0% / 0.0%` | `25.0 KB/s` | `100.0%` | `0` (~5% hold-back) |
| `30p_bagman` | 52 | 1200 | 100,000 | 0% / 5% | `1,087 B` (`1,175`) | **`99.5% / 0.5%`** | `43.5 KB/s` | `100.0%` / `95.0%` | `0` / `8` |
| `30p_bagman` | 52 | 1390 | 100,000 | 0% / 5% | `1,087 B` (`1,176`) | **`100.0% / 0.0%`** | `43.5 KB/s` | `100.0%` / `94.6%` | `0` / `0` |
| `30p_bagman` | 52 | 1390 | 25,000 | 0% | `625 B` (`670`) | `100.0% / 0.0%` | `25.0 KB/s` | `100.0%` | `0` (**~43% entities held back**) |
| **`30p_chaos`** | **80** | **1200** | **100,000** | **0% / 2% / 5%** | **`1,817 B`** (`1,939`) | **`0.0% / 100.0%`** | **`74.2 KB/s`** | `100%` / **`95.8%`** / **`89.6%`** | `0` / **`250`** / **`604`** |
| **`30p_chaos`** | **80** | **1390** | **100,000** | **0% / 2% / 5%** | **`1,817 B`** (`1,939`) | **`0.0% / 100.0%`** | **`74.2 KB/s`** | `100%` / **`95.8%`** / **`90.6%`** | `0` / **`253`** / **`547`** |
| `30p_chaos` | 80 | 1390 | 25,000 | 0% | `625 B` (`675`) | `100.0% / 0.0%` | `25.0 KB/s` | `100.0%` | `0` (**~66% entities held back**) |

**Multi-Part Loss Amplification (`src/sm/kpnp_snapdec.c:691-755`):** `kpnp_snapdec` requires all `K` parts to complete a snapshot and discards incomplete snapshots via `gave_up` when `S+1` arrives, giving completion rate `(1 - p)^K`. In `30p_chaos`, 2-part splitting doubles effective snapshot loss (`5%` UDP loss -> `9.4%–10.4%` snapshot loss).

---

## 4. Real `libzstd` vs `zlib` Compression Benchmark (Train `seed=1` -> Blind Eval `seed=2`)

Whole-SNAP logical payload compressed **prior to** MTU splitting (`1,180 B` / `1,370 B` 1-datagram limits):

| Scenario | Codec | Mean (p95) | Savings | 1-dgram @1200 | 1-dgram @1390 | Wire B/s @1390 | Enc / Dec (`us`) | 30-Cli CPU | Comp @5% Loss (@1200 / @1390) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `16p_bagman` | Uncompressed | `629 B` (`689`) | `0.0%` | `100.0%` | `100.0%` | `25,839` | `0.0 / 0.0` | `0.00 ms` | `95.0% / 95.0%` |
| `16p_bagman` | **Zstd L1 + 16K dict** | **`468 B`** (`505`) | **`-25.6%`** | `100.0%` | `100.0%` | **`19,530`** | **`4.6 / 2.8`** | **`0.14 ms`** | `95.0% / 95.0%` |
| `30p_bagman` | Uncompressed | `1,053 B` (`1,139`) | `0.0%` | `99.5%` | `100.0%` | `42,794` | `0.0 / 0.0` | `0.00 ms` | `95.0% / 95.0%` |
| `30p_bagman` | Zstd L3 + 32K dict | `711 B` (`762`) | `-32.5%` | `100.0%` | `100.0%` | `29,237` | `8.8 / 3.7` | `0.27 ms` | `95.0% / 95.0%` |
| `30p_chaos` | Uncompressed | `1,777 B` (`1,899`) | `0.0%` | **`0.0%`** | **`0.0%`** | **`72,445`** | `0.0 / 0.0` | `0.00 ms` | **`90.3% / 90.3%`** |
| `30p_chaos` | `zlib L1 (raw)` | `1,142 B` (`1,199`) | `-35.8%` | `88.9%` | `100.0%` | `46,460` | `53.5 / 11.4` | `1.60 ms` | `94.5% / 95.0%` |
| **`30p_chaos`** | **`Zstd L3 (no dict)`** | **`1,135 B`** (`1,195`) | **`-36.1%`** | **`90.6%`** | **`100.0%`** | **`46,199`** | **`14.5 / 6.9`** | **`0.44 ms`** | **`94.6% / 95.0%`** |
| **`30p_chaos`** | **`Zstd L3 + 32K dict`** | **`1,109 B`** (`1,167`) | **`-37.6%`** | **`97.4%`** | **`100.0%`** | **`45,170`** | **`12.3 / 5.1`** | **`0.37 ms`** | **`94.9% / 95.0%`** |

*Per-datagram check:* Compressing already-split parts saves `-32% to -35%` bandwidth, **but keeps `k = 2.00` parts/snap and fails to remove `(1-p)^2` multi-part loss.**

---

## 5. Actionable Conclusions

1. **Adopt frozen KPNP v1 as-is without blocking v1 on compression:** Standard `16p` (`629 B`) and typical `30p` Bagman (`1,053 B`) already achieve `99.5%–100.0%` 1-datagram fit uncompressed. Defaulting KPNP clients to `rate 60000+` eliminates `rate 25000` hold-back with zero protocol changes.
2. **Propose an opt-in `KP_ZSTD_1` (`kpnp_compressor` port) extension for KPNP v1.x post-freeze:** Compressing logical `SNAP` bodies **before `kpnp_snapenc_parts` splitting** (even without a dictionary!) collapses `30p_chaos` from `0% -> 100%` 1-datagram fit @ MTU 1390 (`90.6%` @ MTU 1200; `97.4%` with 32 KB dict), halves 5%-loss snapshot drops (`10.4% -> 5.1%`), and cuts 30-client server egress `17.4 -> 10.8 Mbps` (`-37.6%`) for `0.37–0.44 ms` per tick (`< 1.8%` of a 25 ms tick).
