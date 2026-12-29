# kpxded2

`kpxded2` is an upgraded dedicated server for **Kingpin: Life of Crime** and **Kingpin Extended (KPX)**, built on Monkey Harris's `kpded2` and Richard Stanway's `R1Q2`. It is a drop-in replacement designed for smoother matches, lower server bills on multi-server hosts, built-in crash recovery, and full support for both stock Kingpin 1.21 and KPX players on the same server.

Prebuilt Windows (x86) and Linux (32-bit x86) releases are available on the [Releases page](https://github.com/the-boiler-room/kpxded2/releases).

![kpxded2 dedicated server console running KPX Game DLL v4 and the ragdoll server plugin](docs/images/kpxded2-console.png)

## What kpxded2 does

- **Smoother, more responsive netcode for everyone:** Runs at 40 Hz by default with microsecond frame pacing, lerp-aware lag compensation (including moving platforms, doors, and animated player hitboxes), adaptive spaced packet duplication that rescues Wi-Fi/4G packet drops without wasting bandwidth on clean connections, hitch-tolerant movement timing, and peeker-fair anti-wallhack lookahead. KPX clients also automatically negotiate expanded 64-snapshot delta history, sub-tick hit registration, combat-event redundancy, crosshair hit confirmation, and compact binary Crash radar updates.
- **Stock 1.21, KPX, and C.R.A.S.H. compatibility:** Standard Kingpin 1.21 and MonkeyMod clients connect normally on standard maps alongside KPX clients (including silent armor sparks, automatic stock rate upgrades, and non-KPX text voting), and C.R.A.S.H. servers hand off antilag and mode rules automatically. When a server loads an extended KPX map, KPX clients get full extended world limits while stock clients get a clear explanation instead of crashing.
- **Built-in crash recovery and multi-server fleet management:** Every `kpxded2` server supervises itself automatically (pass `--nowatchdog` to opt out). If a map fails to load or the server crashes, it saves a crash dump, falls back to a safe map if the same map crashes twice in a row, and restarts in under a second. You can also manage 12 or more servers from a single supervisor process with zero-downtime reloads that wait until active players leave.
- **Near-zero CPU when empty:** Empty servers automatically drop into deep idle while continuing to answer server browser and status queries immediately, letting a modest VPS host a full lineup of servers without burning CPU while nobody is playing.
- **Faster downloads without stalling gameplay:** Serves compressed downloads in the background without freezing the server, and supports optional HTTPS FastDL (`sv_downloadurl`) for KPX clients with automatic UDP fallback for stock clients.
- **Hardened for public hosting:** Protects servers against common crash attempts, connection floods, and unauthorized admin access while keeping generous per-IP limits so LAN parties and players sharing a home router are never blocked.
- **Built-in KPX extras and plugin support:** Includes server-side map and option voting (`sv_allow_vote`, covering match limits, game mode, DM flags, physics, respawn timers, and mod options for both KPX F4 menus and non-KPX console menus), optional automatic server demo recording (`sv_autorecord`, off by default), optional next-generation `libkpnp` transport support (`sv_kpnp 1`, zero memory used when idle), and a server plugin loader with the bundled `ragdoll_srv` plugin.

## Release tiers and branches

This repository maintains two active branches while keeping `master` untouched as the original upstream `kpded2` base:

| Branch | Target binaries | Intended audience |
|---|---|---|
| **`main` (`kpxded2`)** | `kpxded2` / `kpxded2.exe` + `plugins/ragdoll/sv_plugin.{so,dll}` | Full Kingpin and KPX dedicated server with 40 Hz default ticks, native KPX extended maps and protocol support, `libkpnp` coexistence, near-free multi-server idle, built-in watchdog and fleet supervisor, HTTPS FastDL, enhanced antilag, and server plugins. Stock 1.21 clients remain welcome on standard maps. |
| **`kpded2-optimized`** | `kpded2` / `kpded2.exe`, `q2ded2` / `q2ded2.exe` | Drop-in, wire-compatible upgrade for vanilla `kpded2` and `q2ded2` hosts with all security hardening, background download compression, precise frame pacing, and CPU/RAM optimizations, with no KPX-specific additions. |

## Quick start

Run a single self-supervised server (add `--nowatchdog` to disable supervision, or `-headless` on Windows to run silently in the background):

```bash
# Linux
./kpxded2 +set port 31510 +exec kpxded2.cfg +map kpdm1

# Windows
kpxded2.exe +set port 31510 +exec kpxded2.cfg +map kpdm1
```

Run a multi-server VPS fleet from one supervisor process (see [`packaging/fleet.ini.example`](packaging/fleet.ini.example) and [`packaging/kpxded2-fleet.service`](packaging/kpxded2-fleet.service)):

```bash
./kpxded2 --fleet /srv/kingpin/fleet.ini
./kpxded2 --ctl reload --pipe kpxded2_fleet   # hot-reload (waits until empty by default)
./kpxded2 --ctl stop   --pipe kpxded2_fleet   # graceful stop with no orphan processes
```

Annotated configuration templates are included in [`packaging/kpxded2.cfg.example`](packaging/kpxded2.cfg.example) and [`packaging/fleet.ini.example`](packaging/fleet.ini.example).

## Benchmark highlights

Cycle-accurate 292-trial benchmarks (`QueryProcessCycleTime` on Win32, `/proc/<pid>/schedstat` on Linux, paired identical game libraries) comparing stock `kpded2` (`2.2.0.12`), `kpded2-optimized`, `kpxded2` Wave 1 (`v2.3.x`), and `kpxded2` Wave 2 (`v2.4.0`) — full raw tables and 6-sheet workbook in [`docs/benchmarks/`](docs/benchmarks/):

| Workload | Platform & metric | Stock `kpded2` | `kpded2-optimized` | `kpxded2` v2.4.0 | Change vs stock |
|---|---|---:|---:|---:|---|
| Empty idle server (`40 Hz`) | Win32 (`Mcyc/s`) | `10.54` | `30.33` | **`0.75`** | **92.9% less idle CPU** |
| Empty idle server (`40 Hz`) | Linux (`% core`) | `0.425%` | `1.041%` | **`0.021%`** | **95.1% less idle CPU** |
| 16-player calm match (`40 Hz`) | Win32 (`Mcyc/s`) | `116.59` | `121.83` | **`114.21`** | **2.0% less CPU** (9.7% less vs v2.3) |
| 16-player calm match (`10 Hz`) | Linux (`% core`) | `1.275%` | `1.422%` | **`1.243%`** | **2.5% less CPU** (8.3% less vs v2.3) |
| 32-player heavy combat (`10 Hz`) | Win32 (`Mcyc/s`) | `60.37` | `64.68` | **`57.82`** | **4.2% less CPU** (11.0% less vs v2.3) |
| 32-player heavy combat (`40 Hz`) | Win32 (`Mcyc/s`) | `184.50` | `185.99` | **`183.56`** | **0.5% less CPU** (8.2% less vs v2.3) |
| 32-player heavy combat (`10 Hz`) | Linux (`% core`) | `1.927%` | `1.974%` | **`1.869%`** | **3.0% less CPU** (8.4% less vs v2.3) |
| FastDL (`sv_download_maxrate 4000`, 4 workers) | Win32 & Linux | `3.9–4.0 MB/s` | — | **`15.2–15.8 MB/s`** | **3.9–4.0× faster** (`25–26 ms` snap p95) |

In 113-run 40 Hz network impairment tests (32-player mixed KPX/MH/Stock lobby with live downloaders, AU 250 ms ping, poor Wi-Fi/4G packet loss, and client frame hitches), `kpxded2` v2.4.0 cut server-to-client bandwidth by **18.2%**, clean-connection duplicate waste by **98.5%**, p95 prediction error by **50.6%**, reliable stall p95 by **43.5%** vs stock, and single-tick hitch warps by **81.5%**.

## Technical notes

- **Watchdog and fleet control:** Per-instance IDs and control pipes/sockets are derived automatically from `game` and `port`, so multiple supervised servers on one host never collide. Recovers in-process from recoverable `ERR_DROP` errors, writes bounded crash dumps (capped at 20 per server) via Win32 `MiniDumpWriteDump` or Linux `sigaltstack` backtraces before respawning, uses a 5-minute idle heartbeat window so empty servers are never falsely killed, and prevents orphan processes via Win32 Job Objects (`KILL_ON_JOB_CLOSE`) and Linux `PR_SET_PDEATHSIG` + `systemd` `Type=notify`.
- **KPX protocol, C.R.A.S.H., and Wave 2 netcode:** Supports KPX Layer A (QBSP/BSPX, loose BSP overrides, stacked mod/pack directories) and Layer B (`PROTOCOL_KPX` P33 with per-map P32/P33 negotiation, `GetGameAPIEx` / `PmoveEx` Win32 and Linux parity, `GMF_KPX_ANTILAG_SCOPE` fire-scope hitbox rewind, lerp-aware `sv_antilag_maxms` default `300` ms strictly clamped to the newest sent snapshot, adaptive half-tick spaced `sv_packetdup`, `sv_enforcetime_burst 220`, wall-clipped `sv_antiwallhack` lookahead, global download pacing `sv_download_global_maxrate`, `pm_rules_mask` prediction parity with KPX-only `sv_easy_ladders`, silent legacy `SPLASH_SPARKS_P` armor sparks, and `sv_downloadurl` HTTPS FastDL with anti-SSRF validation). Negotiated `kpxnet` extensions (`0x77`) add 64-slot delta rings, `clc_move_ext` sub-tick fire, `svc_evred` combat-event redundancy, `svc_hitconfirm`, and binary `svc_cradar`. Includes full C.R.A.S.H. mod compatibility (automatic antilag handoff, Crash voting safeguards, and `crash` / `joybots_crash` mode detection).
- **`libkpnp` coexistence:** Integrates `kp-community/kp-network-protocol` (RFC 0003 v1) on the same UDP port as P32/P33 clients (`sv_kpnp 1`, `sv_kpnp_status`), strictly lazy-allocated so it uses `0` bytes when unused or idle.

## Building from source

### Linux (32-bit x86)

Requires 32-bit multilib GCC and `zlib` (`gcc-multilib zlib1g-dev:i386` on Debian/Ubuntu):

```bash
make -j$(nproc) all
```

### Windows (32-bit x86)

From an x86 Visual Studio Developer Command Prompt (`vcvars32.bat`), build `kpxded2.exe`, the bundled ragdoll server plugin (`plugins/ragdoll/sv_plugin.dll`), and the C unit test suite with `nmake`:

```bat
nmake /nologo -f kpx.mak all
nmake /nologo -f kpx.mak tests
```

`kpxded2` links `/MD` against standard UCRT and `zlib\zlib.lib` with no extra runtime DLL dependencies.

## Testing

The `tests/` directory contains standalone C unit tests and silent loopback integration suites:

- `tests/test_sv_security.c` — stateless challenge cookies, authentication checks, path safety, and NAT-friendly connection limits
- `tests/test_sv_perf.c` — rational microsecond tick clock, visibility caching, virtual antilag bounds, and message rings
- `tests/test_sv_netcode5a.c` — MDX antilag fire scopes, all-octant virtual bounds, moving bmodels, FastDL URL validation, and `pm_rules_mask` parity
- `tests/test_watchdog.c` and `tests/test_watchdog.py` — backoff, consecutive crash map fallback, idle heartbeat window, `when_empty` reloads, and crash/hang recovery
- `tests/test_sv_kpnp.c` — `libkpnp` codec, extended KPX tables, table deduplication, and leak checks
- `tests/test_kpx_contract.c`, `tests/sv_vote_test.c`, `tests/kpx_qbsp_test.c`, `tests/kpx_net_test.c`, `tests/kpx_plugin_test.c`, `tests/kpx_dl_test.c`

## Documentation

- [`docs/KPX_NETCODE_SPEC.md`](docs/KPX_NETCODE_SPEC.md) — KPX client and Game DLL netcode integration contract
- [`docs/KPX_CLIENT_RESILIENCE_SPEC.md`](docs/KPX_CLIENT_RESILIENCE_SPEC.md) — KPX client reconnect and crash-resilience spec
- [`docs/KPNP_30P_BENCHMARK_EVIDENCE.md`](docs/KPNP_30P_BENCHMARK_EVIDENCE.md) — 30-player 40 Hz `libkpnp` and Zstd benchmark evidence
- [`docs/benchmarks/`](docs/benchmarks/) — Stock `kpded2` vs `kpded2-optimized` vs `kpxded2` benchmark workbook and CSV data

## License and attributions

Licensed under the **GNU General Public License v2 or later** (see [`LICENSE`](LICENSE)).

- **Quake II Engine** — Copyright (C) 1997-2001 id Software, Inc.
- **R1Q2 Dedicated Server** — Copyright (C) Richard "R1CH" Stanway
- **kpded2** — Copyright (C) Monkey Harris
- **KPX** — Copyright (C) Steve Carratt and KPX contributors
- **libkpnp (`kp-community/kp-network-protocol`)** — Copyright (C) Steve Carratt and contributors (public headers MIT, implementation GPL v2+)
- **kpxded2** — Maintained by The Boiler Room
