# kpxded2

`kpxded2` is a dedicated server for **Kingpin: Life of Crime** and **Kingpin Extended (KPX)**, built on Monkey Harris's `kpded2` (and Richard Stanway's `R1Q2`). It is designed for multi-server VPS hosting, stock 1.21 and KPX mixed-client play, low-jitter 40 Hz matches, and unattended crash recovery.

Prebuilt Windows (x86) and Linux (32-bit x86) packages for both `kpxded2` and `kpded2-optimized` are published on the [Releases page](https://github.com/the-boiler-room/kpxded2/releases).

## Release tiers and branches

This repository maintains two active branches (while keeping `master` untouched as the upstream `kpded2` sync base):

| Branch | Target binaries | Intended audience |
|---|---|---|
| **`main` (`kpxded2`)** | `kpxded2` / `kpxded2.exe` + `plugins/ragdoll/sv_plugin.{so,dll}` | Flagship Kingpin / KPX server: 40 Hz default ticks, native KPX Layer A/B (`P32`/`P33`), `libkpnp` (`sv_kpnp`), 12-server near-free idle, single-binary `--watchdog` / `--fleet` supervisor, HTTP FastDL, enhanced antilag, and plugin shim. Stock 1.21 clients stay welcome on standard maps. |
| **`kpded2-optimized`** | `kpded2` / `kpded2.exe`, `q2ded2` / `q2ded2.exe` | Drop-in, wire-compatible upgrade for vanilla `kpded2` and `q2ded2` hosts: all upstream security fixes, stateless anti-DoS, download cache hardening, rational microsecond frame pacing, and hot-path CPU/RAM savings with zero KPX-specific changes. |

## Core capabilities

### Security and anti-DoS hardening
- Fixes upstream remote zero-days: `sinfo` integer divide-by-zero, `lrcon_password` full-RCON privilege escalation (with word-boundary enforcement and constant-time comparison), cross-IP name-match ghost hijacking, short-skin out-of-bounds writes, and download path traversal / Windows device names / NTFS streams.
- Replaces evictable challenge tables with stateless SipHash-2-4 challenge cookies (OS CSPRNG, 60–120 s rotation window, 0 bytes allocated on `getchallenge`).
- Defends against slot-exhaustion (`fillserver`) floods via state-specific wall-clock handshake deadlines (paused during downloads, exempt for loopback/bots), deferred per-client heap allocations, stufftext nonce proofs, and NAT-safe per-IP limits (`sv_iplimit 16`, `sv_max_pending_per_ip 8` / `16` post-boot) so LAN parties and shared-NAT households are never blocked.
- Replaces blocking download compression with cancellable on-demand worker threads (max 2 active, 0 idle) and a configurable LRU memory cap (`sv_download_cache_maxmb 24`).

### Engine efficiency and 12-server VPS idle
- Rational microsecond `SV_Frame` pacing with sub-millisecond `WaitableTimer` / `ppoll` sleeps (`sv_spin_us 0` by default) and non-blocking PID phase staggering.
- O(1) hashed lookups, fast anti-wallhack PVS caching, and compact 32 KB per-client message rings (down from 172 KB).
- On `kpxded2`, `sv_autoidle` defaults to `1` and `sv_fps` defaults to `40`: empty servers enter deep idle while answering OOB `status` and GameSpy queries without waking the game simulation, keeping a 12-server VPS fleet at near-0% CPU when idle.

### Native KPX, netcode, and `libkpnp`
- Full KPX Layer A (QBSP / BSPX, loose BSP overrides, stacked mod/pack directories) and Layer B (`PROTOCOL_KPX` P33, per-map P32/P33 negotiation, fragmented netchan hardening, `GetGameAPIEx` / `PmoveEx` Win32 & Linux parity, voting, download policy, and graceful vanilla fallbacks).
- Moving `SOLID_BSP` bmodel antilag, fair `sv_antilag_maxms` (default `250`), opt-in `sv_antilag_cover_grace_ms` (default `0`), `GMF_KPX_ANTILAG_SCOPE` (`0x1000`) weapon-fire rewind scope for MDX hitboxes, `pm_rules_mask` prediction parity, and optional HTTP/HTTPS FastDL (`sv_downloadurl`) with strict anti-SSRF validation and automatic UDP fallback.
- Integrated `libkpnp` (`kp-community/kp-network-protocol`, RFC 0003 v1) transport codec (`sv_kpnp 1`, `sv_kpnp_status`) coexisting on the same UDP socket with P32/P33 clients, strictly lazy-allocated (`0` bytes when idle or unused).

### Single-binary self-supervising watchdog and fleet manager
- Single-server supervision is **on by default** whenever you launch `kpxded2` (pass `--nowatchdog` to run directly without supervision; `--watchdog` remains accepted as a compatible alias), or run 12 or more servers on one VPS from a single supervisor process (`--fleet fleet.ini`) with zero external wrapper scripts.
- Unique per-instance watchdog IDs and control pipes/sockets are auto-derived from `game` + `port` (or PID fallback), so launching multiple default-watched servers on different ports never collides. On Windows, interactive desktop launches keep the normal server console window (or `-oldconsole`) visible while the lightweight supervisor stays hidden; pass `-headless` (or use `--fleet`) for silent background operation.
- **Tier A** clean in-process recovery for `ERR_DROP` faults (including corrupt or missing voted maps), and **Tier C** out-of-process crash dumps (Win32 `MiniDumpWriteDump` / Linux async-signal-safe `sigaltstack` backtrace, capped at 20 dumps per server) followed by `< 1 s` pristine respawn.
- 5-minute `WD_STATE_IDLE` heartbeat window prevents false hang kills without waking idle servers; 2 consecutive crashes on the same map fall back to `fallback_map`; `hot_reload_policy = when_empty` defers restarts while human players are connected.
- Zero orphan processes via Win32 Job Objects (`KILL_ON_JOB_CLOSE`) and Linux `PR_SET_PDEATHSIG` + zero-dependency `systemd` `Type=notify` (`NOTIFY_SOCKET`).

## Benchmark highlights

Headless 3-way benchmarks comparing upstream `kpded2` (`2.2.0.12`), `kpded2-optimized`, and `kpxded2` (full raw tables and multi-sheet workbook in [`docs/benchmarks/`](docs/benchmarks/)):

| Workload | Platform / Tick rate | Stock `kpded2` | `kpded2-optimized` | `kpxded2` | Change vs stock |
|---|---|---:|---:|---:|---|
| Idle (`0` players) | Win32 `40 Hz` wakeups | `45.2 /s` | `67.5 /s` | **`3.0 /s`** (`0.0%` CPU) | **93.4% fewer wakeups** |
| Idle (`0` players) | Linux `10 Hz` wakeups | `13.8 /s` (`0.2%` CPU) | `13.2 /s` | **`3.1 /s`** (`0.0%` CPU) | **77.5% fewer wakeups**, 0% CPU |
| 12-server VPS fleet (2 vCPUs) | Win32 `40 Hz` CPU | `10.31%` | `4.21%` | **`4.52%`** | **56.1% lower CPU** |
| 32-player heavy combat | Win32 `40 Hz` CPU / OOB p95 | `11.39%` / `2.52 ms` | `11.87%` / `1.95 ms` | **`9.06%` / `1.10 ms`** | **20.5% lower CPU**, **56.3% lower OOB p95** |
| 32-player heavy combat | Win32 `10 Hz` USS | `110.74 MB` | `88.84 MB` | **`92.29 MB`** | **16.7% lower RAM** |
| 32-player heavy combat | Linux `10 Hz` PSS / RTT p95 | `105.45 MB` / `51.25 ms` | `87.18 MB` / `45.50 ms` | **`90.53 MB` / `44.75 ms`** | **14.1% lower RAM**, **12.7% lower RTT p95** |
| 12-server VPS fleet (2 vCPUs) | Linux `40 Hz` (`monkey-mod`) | — | — | **`14.39%` CPU / `198.1 MB` PSS** | `25.85 ms` snap p95, `0.44 ms` OOB p95 |

## Quick start

Single server (self-supervised by default; pass `--nowatchdog` to disable):

```bash
# Linux
./kpxded2 +set port 31510 +exec kpxded2.cfg +map kpdm1

# Windows (interactive console; add -headless for silent background)
kpxded2.exe +set port 31510 +exec kpxded2.cfg +map kpdm1
```

Multi-server VPS fleet (see `fleet.ini.example` and `kpxded2-fleet.service`):

```bash
./kpxded2 --fleet /srv/kingpin/fleet.ini
./kpxded2 --ctl reload --pipe kpxded2_fleet   # hot-reload (when_empty safe)
./kpxded2 --ctl stop   --pipe kpxded2_fleet   # graceful stop, 0 orphans
```

## Building from source

### Linux (32-bit x86)
Requires 32-bit multilib GCC and `zlib` (`gcc-multilib zlib1g-dev:i386` on Debian/Ubuntu):

```bash
make -j$(nproc) all
```

### Windows (32-bit x86)
From an x86 Visual Studio Developer Command Prompt (`vcvars32.bat`), build `kpxded2.exe` and the bundled ragdoll server plugin (`plugins/ragdoll/sv_plugin.dll`) with `nmake`:

```bat
nmake /nologo -f kpx.mak all
nmake /nologo -f kpx.mak tests
```

`kpxded2` links `/MD` against standard UCRT and `zlib\zlib.lib` with zero extra runtime DLL dependencies.

## Testing

The `tests/` directory contains standalone C unit tests (compiled with MSVC `/W4 /WX` and GCC `-m32 -Wall -Wextra -Werror`) and silent loopback integration tests:

- `tests/test_sv_security.c` — SipHash challenge cookies, constant-time auth, path validation, NAT-safe rate limits & blackholes
- `tests/test_sv_perf.c` — rational microsecond tick clock, PVS caching, message rings
- `tests/test_sv_netcode5a.c` — MDX antilag scope, moving bmodels, HTTP FastDL anti-SSRF, `pm_rules_mask`
- `tests/test_watchdog.c` & `tests/test_watchdog.py` — backoff, 2x poison-map fallback, 5-min idle window, `when_empty` fleet reload, Tier A/C crash & hang recovery
- `tests/test_sv_kpnp.c` — `libkpnp` codec, extended KPX tables, table dedup, and 0-leak verification
- `tests/test_kpx_contract.c`, `tests/sv_vote_test.c`, `tests/kpx_qbsp_test.c`, `tests/kpx_net_test.c`, `tests/kpx_plugin_test.c`, `tests/kpx_dl_test.c`

## Documentation

- [`docs/KPX_NETCODE_SPEC.md`](docs/KPX_NETCODE_SPEC.md) — KPX client & Game DLL netcode integration contract
- [`docs/KPX_CLIENT_RESILIENCE_SPEC.md`](docs/KPX_CLIENT_RESILIENCE_SPEC.md) — KPX client reconnect & crash-resilience companion spec
- [`docs/KPNP_30P_BENCHMARK_EVIDENCE.md`](docs/KPNP_30P_BENCHMARK_EVIDENCE.md) — 30-player 40 Hz `libkpnp` & Zstd benchmark evidence
- [`docs/UPSTREAM_PRS_KPDED2.md`](docs/UPSTREAM_PRS_KPDED2.md) — Upstream `kpded2` PR breakdown
- `docs/benchmarks/` — Base vs `kpded2-optimized` vs `kpxded2` headless benchmark tables

## License and attributions

Licensed under the **GNU General Public License v2 or later** (see `LICENSE`).

- **Quake II Engine** — Copyright (C) 1997-2001 id Software, Inc.
- **R1Q2 Dedicated Server** — Copyright (C) Richard "R1CH" Stanway
- **kpded2** — Copyright (C) Monkey Harris
- **KPX** — Copyright (C) Steve Carratt and KPX contributors
- **libkpnp (`kp-community/kp-network-protocol`)** — Copyright (C) SilentDuck and contributors (public headers MIT, implementation GPL v2+)
- **kpxded2** — Maintained by The Boiler Room
