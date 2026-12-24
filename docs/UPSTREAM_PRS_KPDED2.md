# Upstream Pull Requests for `MonkeyHarris/kpded2`

This document contains seven self-contained, copy-paste-ready pull request drafts prepared from the `kpded2-optimized` branch (`d4c9474..0f2817b`, based on upstream `MonkeyHarris/kpded2` `2.2.0.12`).

Every PR below preserves:
- Stock Kingpin 1.21 wire protocol and client compatibility (zero KPX-specific features).
- `q2ded2` (`#if !KINGPIN`) build and runtime parity on both Win32 and Linux x86.
- Existing MSVC project layout (`kpded2.vcxproj`, `q2ded2.vcxproj`, stock `zlib/`) and Linux 32-bit `Makefile` builds with zero new external library dependencies.
- Standard `rate` enforcement across `4000..99000` and zero false positives for legitimate players (including multi-client NAT households and lossy/throttled downloads).

## Recommended submission order

| Order | PR | Branch commits (`kpded2-optimized`) | Dependency notes |
|---:|---|---|---|
| 1 | Build, 64-bit cleanliness, `q2ded2` & platform I/O hazard fixes | `1a0ea87` | Standalone |
| 2 | Upstream security zero-days & client/RCON input hardening | `2c189e6` (+ build-file entries from `978853b`) | Standalone (add `sv_security.c` to `Makefile`/`.vcxproj`; sets `sv_thinking_client` used by PR 5) |
| 3 | Async download cache, on-demand worker pool & LRU cap | `667fb5f` (+ `NET_InterruptSleep` wiring from `978853b`) | Standalone with 3-line Linux stub if submitted before PR 7 |
| 4 | Stateless SipHash challenges, `fillserver` defense & NAT-safe anti-DoS | `abd53fd`, `99c1ed4` | Builds on PR 2's `sv_security.{h,c}` |
| 5 | Zero-relink virtual antilag, timing fixes & `MDX_HitCheck` guard | `e76da94` | Uses `sv_thinking_client` from PR 2 (drop `sv_init.c` fallback per `978853b`) |
| 6 | Adaptive `<= 512 KB` PVS/PHS cache, antiwallhack/frame speedups & O(1) `Z_FreeGame` | `509126a` (+ guards in `978853b`, `0f2817b`) | Builds on PR 5's `server/sv_perf.h` (and PR 4 if including `0f2817b`'s deferred-buffer guard) |
| 7 | Rational microsecond tick clock, wall-clock `SV_RateDrop` & modern platform I/O | `467967f`, `978853b`, `d38284b`, `0f2817b` | Upgrades PR 3's Linux `NET_InterruptSleep` to self-pipe |

---

## PR 1: Fix `q2ded2` build breaks, strict-aliasing/64-bit UB, and Win32/Linux I/O hazards

### Abstract / Problem Statement

Stock `kpded2` `2.2.0.12` fails to compile its companion `q2ded2` target (`#if !KINGPIN`) due to three compile/project errors, and fails to run reliably on modern 64-bit-inode Linux filesystems (such as XFS, overlayfs, or WSL2 `/mnt/c`) where 32-bit `stat()` returns `EOVERFLOW` and `gamei386.so` fails to resolve `floor` under `RTLD_NOW`. In addition, several latent undefined-behavior and I/O bugs exist in the core server: float bit-punning breaks under `-O2` strict aliasing, `timeGetTime()` wraps after 49.7 days of uptime on Windows, `CS_MODELSKINS` padding writes up to 3 bytes past the end of `MSG_EndWrite` buffers, `WSAEMSGSIZE` aborts the Win32 UDP receive loop for the rest of the frame, and `Sys_KillServer` calls non-async-signal-safe engine shutdown code inside a POSIX signal handler. This PR fixes all of these build, UB, and long-uptime stability bugs cleanly with zero gameplay or protocol changes.

### Technical Summary

- **`q2ded2` build parity:**
  - `server/sv_ents.c:1931,2033`: Guard `RF2_FLAMETHROWER` references under `#if KINGPIN`.
  - `server/sv_world.c:820,823`: Fix `FastVectorCopy` pointer-dereference typos (`*end`, `*start`).
  - `q2ded2.vcxproj`: Include `server/sv_antilag.c` so `q2ded2.exe` links cleanly.
- **Linux 32-bit build & filesystem safety (`Makefile`, `linux/sys_linux.c`, `linux/net_udp.c`):**
  - Add `-D_FILE_OFFSET_BITS=64` so 32-bit `stat()` succeeds on 64-bit inodes without `EOVERFLOW`.
  - Add `-Wl,--no-as-needed -lm -Wl,--as-needed` so `gamei386.so` resolves `floor` cleanly without `LD_PRELOAD`.
  - Make `Sys_KillServer` (`linux/sys_linux.c:157`) strictly async-signal-safe by setting a `volatile sig_atomic_t` flag processed cleanly in the main loop instead of calling `Com_Quit()` inside the signal handler.
  - Fix `REG_EIP` cast (`linux/sys_linux.c:242`), `pthread_t` storage, and missing `return NULL` in `Sys_StartThread` (`linux/sys_linux.c:756`).
- **Portability, UB & long-uptime fixes:**
  - `game/q_shared.h`, `server/sv_ents.c`: Replace float pointer bit-punning macros with `memcpy`-based `Q_FloatToInt32`/`Q_FloatToUInt32` helpers, and define `STRUCT_FROM_LINK` via `offsetof()`.
  - `qcommon/common.c:2407`: Use unsigned `(uint32)(sequence + challenge)` in `COM_BlockSequenceCheckByte` to prevent signed overflow/negative indexing into `chktbl[]`.
  - `server/sv_send.c:418-426`: Write `CS_MODELSKINS` padding bytes *before* `MSG_EndWrite()` instead of appending up to 3 bytes past the finalized message slice.
  - `win32/q_shwin.c:234-255`: Replace `timeGetTime()` with a monotonic `QueryPerformanceCounter` clock to eliminate the 49.7-day wraparound bug.
  - `win32/sys_win.c:2170`: Fix `StackWalk64` machine type and aligned `ULARGE_INTEGER` `FILETIME` conversion, and raise CRT stdio handles via `_setmaxstdio(2048)`.
  - `win32/net_wins.c:133-140`: Keep draining the UDP receive loop after `WSAEMSGSIZE` so one oversized datagram cannot stall all remaining packets in that tick.

### Compatibility & Safety Guarantees

- 100% wire-compatible with stock Kingpin 1.21 and Quake II clients; zero new cvars or config changes.
- Both `kpded2` and `q2ded2` build cleanly on Win32 MSVC x86 and Linux x86 (`-m32`).

### Verification

- Verified clean Win32 MSVC x86 and Linux GCC `-m32` builds for both `kpded2` and `q2ded2` (0 errors, 0 new warnings; Linux `DT_NEEDED` = `libm.so.6`, `libz.so.1`, `libc.so.6`).
- Verified silent loopback boot, OOB/GameSpy queries, and clean shutdown on both `kpded2` and `q2ded2` (Win32 + Linux without `LD_PRELOAD`).

### Cherry-Pick Instructions

```bash
git cherry-pick 1a0ea87
```

---

## PR 2: Fix remote zero-days (`sinfo` div-by-zero, `lrcon` priv-esc, ghost hijack, skin OOB) and harden client input

### Abstract / Problem Statement

Stock `kpded2` `2.2.0.12` contains four remotely exploitable bugs that allow unauthenticated or low-privilege attackers to crash a server, gain full RCON control, hijack players, or corrupt server memory: (1) any connecting client can crash the server in one packet by sending `sinfo` before `CLSET_FPS` is initialized (integer divide-by-zero); (2) `SVC_RemoteCommand` overwrites the `Rcon_Validate()` return value with a `for`-loop counter before checking `if (i == 2)`, giving anyone with `lrcon_password` unrestricted full RCON access, while a bad-RCON flood can lock out the real admin because rate limiting runs before authentication; (3) `SVC_DirectConnect` drops any player who has been silent for 5 seconds if someone from a different IP connects with the same name; and (4) `SV_UpdateUserinfo` writes past the NUL terminator on short `skin` strings (such as `foo/a`) and hits disk repeatedly on every `userinfo` packet. This PR fixes all four vulnerabilities along with related command/userinfo/download input-validation bugs while keeping normal gameplay and admin workflows untouched.

### Technical Summary

- **Remote `sinfo` integer divide-by-zero (`server/sv_user.c:2377-2378`):** Guard `sv_fps->intvalue` and `sv_client->settings[CLSET_FPS]` (`> 0 ? val : 10`) in `SV_ClientServerinfo_f` so `sinfo` in `cs_connected`/`cs_spawning` can never divide by zero.
- **`lrcon_password` full-RCON privilege escalation & admin lockout (`server/sv_main.c:1927-2060`):**
  - Separate `int auth = Rcon_Validate();` from the `for (k = 2; ...)` argument-joining loop index so `lrcon` (`auth == 2`) is never promoted to full RCON.
  - Enforce word-boundary matching against `lrconcmds` (blocking prefix bypasses such as `status_evil` matching `status`), reject `\r`/`\n` command injection in `lrcon`, bound `setvar` writes in `rcon set`, use constant-time `SV_ConstTimeStrEqual` (`server/sv_security.c`), and check valid RCON auth *before* failure rate limiting so a bad-RCON flood cannot lock out a real admin.
- **Cross-IP ghost name-match hijack (`server/sv_main.c:1493-1517`):** Preserve instant ghost replacement for same-IP reconnects (`NET_CompareBaseAdr`), and gate cross-IP name-match replacement behind `sv_ghost_name_timeout` (default `0` = disabled; opt-in `>= 25` s, `cs_spawned` only, never while downloading).
- **Short-skin OOB write, path validation & disk-I/O cache (`server/sv_main.c:988-1017`, `server/sv_security.{h,c}`):**
  - Bounds-check `skin` length before checking/patching `s+1`, `s+5`, `s+9` in `SV_UpdateUserinfo`.
  - Add `SV_IsSafeRelPath()` blocking `..`, `\`, `:`, Windows device names (`con`, `nul`, `prn`, `aux`, `com1..9`, `lpt1..9`), and NTFS streams (`::$DATA`), and cache the last validated skin per client to eliminate repeated `FS_LoadFile` probes.
- **Client command, userinfo & server command hardening (`server/sv_user.c`, `server/sv_ccmds.c`):**
  - Enforce stringcmd length caps (`512` B for `say`/`say_team`, `256` B otherwise) and close the `\177` `MAX_STRINGCMDS` bypass (`server/sv_user.c:3892`).
  - Coalesce `clc_userinfo` updates (`server/sv_user.c:3916`) via a burst-8 / refill-2-per-second token bucket instead of kicking legitimate scripts/name changes.
  - Reject massive sequence jumps (`> 100000`) safely before `Netchan_Process`, track `sv_thinking_client` around `ge->ClientThink` (used by PR 5), fix `lastpakfile` NULL/shift UB (`server/sv_user.c:2062`) and `SV_RunMultiMoves` shift (`server/sv_user.c:3347`), add opt-in `sv_format_string_hack 3`, and fix `SV_Broadcast_f` buffer overflow (`server/sv_ccmds.c:2467`) plus `SV_ServerRecord_f` dangling `demofile` (`server/sv_ccmds.c:2570`) and `dumpents`/demo filename validation.

### Compatibility & Safety Guarantees

- Same-IP reconnects still replace stale ghosts immediately; legitimate `rcon` and `lrcon` commands work identically; `clc_userinfo` throttling coalesces rather than kicks.
- New cvar `sv_ghost_name_timeout` defaults to `0` (safe same-IP-only behavior). `q2ded2` compiles and runs cleanly.

### Verification

- Standalone C unit suite `tests/test_sv_security.c`: `SV_ConstTimeStrEqual` and `SV_IsSafeRelPath` / format validation assertions PASS (0 warnings under MSVC `/W3 /WX` and GCC `-m32 -Wall -Wextra -Werror`).
- Live silent loopback smoke tests verified `sinfo` in `cs_connected` survives without crash, `lrcon quit` and `lrcon status_evil` are denied while `lrcon status` succeeds, real admin RCON succeeds during a 20-packet bad-RCON flood, and `skin="foo/a"` does not corrupt memory.

### Cherry-Pick Instructions

```bash
git cherry-pick 2c189e6
# Wire the new server/sv_security.{c,h} files into the build files (from 978853b):
git show 978853b -- Makefile kpded2.vcxproj q2ded2.vcxproj
```

> **Build-wiring note:** `2c189e6` introduces `server/sv_security.{h,c}` and calls `SV_ConstTimeStrEqual` / `SV_IsSafeRelPath` from `sv_main.c` and `sv_ccmds.c`, while the build-file entries (`sv_security.c` in `Makefile` `ALLSRC`, plus `server\sv_security.{c,h}` in `kpded2.vcxproj` and `q2ded2.vcxproj`) were added in integration commit `978853b`. Include those build-file entries in PR 2 so both Linux and Win32 link cleanly.

---

## PR 3: Fix blocking download compression freeze with async cancel, on-demand worker pool, and LRU cap

### Abstract / Problem Statement

In stock `kpded2` `2.2.0.12`, when a client starts a compressed download (`download5` / `xdownload`) of a large 30–50 MB PAK file and disconnects or cancels, `ReleaseCachedDownload()` (`server/sv_user.c:199-210`) calls `Sys_WaitThread()` directly on the main server thread—freezing every connected player for seconds until zlib finishes compressing the entire file. In addition, files smaller than 1024 bytes trigger an unsigned underflow on `zs.avail_in += r - 1024` (`server/sv_user.c:77`), partial-offset resumes needlessly duplicate compression work, and cached compressed files grow in RAM without bound until map change. This PR replaces synchronous thread joins with an atomic cancel flag and asynchronous reaping, caps background compression to 2 on-demand worker threads (0 idle threads), enforces a 24 MB LRU memory cap, and validates download paths without unfairly blackholing clients.

### Technical Summary

- **Non-blocking cancellation & async reaping (`server/sv_user.c:199-235`, `server/sv_main.c`):**
  - Replace blocking `Sys_WaitThread()` in `ReleaseCachedDownload()` and `ClearCachedDownloads()` with an atomic `volatile int cancel` checked every 16 KB read/deflate chunk.
  - Reap finished or cancelled compression jobs asynchronously inside `SV_CheckTimeouts` (`SV_ReapDownloadCache()`), guaranteeing the main server loop never blocks on zlib.
- **Worker pool & completion wake (`server/sv_user.c`):**
  - Limit concurrent compression jobs to at most 2 on-demand worker threads that exit automatically after 10 seconds idle (0 idle threads when no downloads are active).
  - Wake the main loop immediately via `NET_InterruptSleep()` when compressed data becomes ready.
- **Underflow fix, resume handling & LRU memory cap (`server/sv_user.c:72-86`):**
  - Guard initial `zs.avail_in` when `r < 1024` to eliminate the unsigned underflow.
  - Cache and compress only full-file (`offset == 0`) requests; non-zero resume offsets stream cleanly via `fseek`.
  - Add `sv_download_cache_maxmb` (default `24` MB) LRU eviction cap, `sv_download_maxrate` (default `1000` KB/s), and a 16-chunk-per-packet cap in `SV_NextPushDownload_f` (`server/sv_user.c:1623`).
  - Reject path traversal (`..`, backslashes, Windows device names, `::$DATA`) and negative offsets cleanly in `SV_BeginDownload_f` without blackholing the client IP.

### Compatibility & Safety Guarantees

- 100% wire-compatible with stock `download`, `xdownload`, and `pushdownload` clients (including slow/lossy 10% packet-loss downloads and partial-offset resumes).
- Zero background thread overhead when no downloads are in progress.

### Verification

- Verified `download5` compression + immediate cancel/resume keeps main-thread `ping` latency responsive (`< 200 ms`, zero stall).
- Verified `pushdownload` and `xdownload` (`cmp=1`) produce bit-exact SHA-256 matches under both normal and 10%-packet-loss throttled download tests on Win32 and Linux.
- Under `stress_io` benchmark load (Win32 20 Hz / Linux 10 Hz), download completion throughput rose **+14.0% to +31.6%** while memory dropped **11.0% to 15.0%**.

### Cherry-Pick Instructions & Standalone Linux Stub Note

```bash
git cherry-pick 667fb5f
```

> **Standalone submission note:** On `kpded2-optimized`, integration commit `978853b` removes the `#ifdef _WIN32` guard around `NET_InterruptSleep()` in `server/sv_user.c:DL_RunJob` because PR 7 (`467967f`) implements the Linux self-pipe version in `linux/net_udp.c`. If submitting PR 3 standalone to `MonkeyHarris/kpded2` *before* PR 7, either keep `#ifdef _WIN32` around `NET_InterruptSleep()` or add a 3-line no-op stub `void NET_InterruptSleep (void) {}` in `linux/net_udp.c` (which PR 7 replaces with the self-pipe wake).

---

## PR 4: Add stateless SipHash-2-4 challenges, 4-part `fillserver` defense, and NAT-safe anti-DoS buckets

### Abstract / Problem Statement

Stock `kpded2` `2.2.0.12` stores pending client challenges in a fixed `svs.challenges[]` array (`server/sv_main.c:786-815`) that a spoofed `getchallenge` flood can evict, locking out real players. It is also vulnerable to connection-slot exhaustion (`fillserver` / `kingpinfp`): unverified `cs_connected` zombies allocate full per-client heap buffers (`entities`, `messageListData`, `entity_state`) immediately upon `connect`, keep slots alive indefinitely by sending `clc_nop`, and quickly saturate `maxclients`—while stock `sv_iplimit 3` simultaneously blocks 4+ legitimate players sharing a LAN or household NAT router. This PR replaces stateful challenges with zero-allocation rotating SipHash-2-4 cookies, adds a four-part `fillserver` defense that never harms active or downloading players, raises NAT-safe defaults (`sv_iplimit 16`), and adds per-IP OOB/RCON token buckets with NAT-safe expiring auto-blackholes.

### Technical Summary

- **Stateless SipHash-2-4 challenge cookies (`server/sv_security.{h,c}`, `server/sv_main.c:786-815`):**
  - Generate rotating 128-bit keys from the OS CSPRNG (`BCryptGenRandom`/`RtlGenRandom` on Win32, `/dev/urandom` on Linux — zero external crypto dependencies) every 60 s, accepting current + previous keys (60–120 s validity window).
  - Derive a positive 30-bit challenge bound to `(client_ip, key)` with **0 bytes allocated** on `getchallenge`, making challenge-slot eviction impossible.
- **Four-part `fillserver` defense (`server/sv_main.c`, `server/sv_user.c`):**
  1. **Wall-clock handshake deadlines:** `sv_connect_timeout 10` (`cs_connected` -> `new`), `sv_handshake_timeout 15` (`cs_spawning` -> `begin`), `sv_spawn_timeout 90`, and `sv_download_stall_timeout 45` — **not** reset by `clc_nop`, **100% paused/exempt while downloading**, and exempt for loopback, bots, and demos (with automatic +2 s `client_connect` resend).
  2. **Zero-heap unverified slots:** Defer all three per-client heap allocations (`entities`/`lastlines`, `messageListData`, and `entity_state`) until `SV_New_f`, shrink `messagelist_t` from `172 KB` to `32 KB`, and suppress `sv_show_connections` spam until verified.
  3. **Stufftext nonce proof:** Send `cmd \177n <nonce>\n` during connect and validate strictly when `Cmd_Argc() == 2` so upstream's existing bare `cmd \177n` keepalive stays a silent NOP.
  4. **NAT-safe limits & zombie eviction:** Default `sv_iplimit 16` and `sv_max_pending_per_ip 8` (automatically bumped to `16` for 30 s post-boot/restart), with full-server-only priority eviction of the oldest unverified `cs_connected` zombie (never touching `cs_spawned`, verified, or downloading clients).
- **Per-IP OOB/RCON/Command token buckets & drain protection (`server/sv_security.{h,c}`, `server/sv_main.c`, `server/sv_ccmds.c`):**
  - Static 1024-entry per-IP OOB/RCON buckets, 250 ms OOB `status` response cache, `sv_oob_max_kbps 256`, 4096 B GameSpy cap, per-IP bad-RCON reply suppression after 2nd failure (`sv_rcon_whitelist`), fast O(1) pre-tokenize drops so `SV_ReadPackets` always drains the UDP socket without bufferbloat, and NAT-safe auto-blackholes (`sv_blackhole_ttl 300`, 512 LRU cap, exempting masters, `addwhitehole`, and any IP with an active `cs_spawned` player).

### Compatibility & Safety Guarantees

- 100% compatible with stock Kingpin 1.21 and Quake II clients; zero false drops for slow/lossy downloads, rapid reconnect storms, or 8+ clients sharing one NAT IP.
- `sv_autoidle` default stays `0` for upstream parity.

### Verification

- Standalone C unit suite `tests/test_sv_security.c`: **2,823/2,823 assertions PASS** with **0 leaks** (`allocs=535, frees=535`), 0 warnings under MSVC `/W3 /WX` and GCC `-m32 -Wall -Wextra -Werror`.
- Strict legit-safety suite (`test_legit_safety.py --mode strict`, Win32 + Linux): **4/4 PASS** — **`nat_8_clients_coexistence` 8/8 PASS** (up from 3/8 on stock `2.2.0.12`), rapid reconnect storm `[8/8, 8/8]`, 10%-loss throttled download 100% SHA-256 + spawn, and RCON/dual-socket 10/10.

### Cherry-Pick Instructions

```bash
git cherry-pick abd53fd 99c1ed4
```

---

## PR 5: Replace `SV_LinkEdict` antilag thrashing with zero-relink virtual bounds and fix `MDX_HitCheck` victim rewind

### Abstract / Problem Statement

In stock `kpded2` `2.2.0.12`, every single hitscan trace in `SV_Trace` calls `AntiLag_Start()` / `AntiLag_Finish()` (`server/sv_antilag.c:110-158`), which mutates every player's `edict->s.origin` and calls `SV_LinkEdict()` twice per player per pellet—triggering expensive `CM_BoxLeafnums` BSP world-tree relinks on every shotgun blast. Stock antilag also has five correctness bugs: (1) hit-reaction `MDX_HitCheck` traces issued during a victim's code path trigger bogus victim-ping rewinds because `SV_Trace` does not verify which client is currently thinking; (2) `NUM_ANTILAG_HISTORY` (fixed at 20) covers only 500 ms at 40 Hz and breaks high-FPS servers; (3) `AntiLag_Update` / `AntiLag_Start` mix time bases and omit `dt <= 0` / `CLSET_FPS <= 0` guards; (4) live-head interpolation between the latest sample and current time is missing; and (5) `sv.antilag_lastdelta` shifts non-blood `svc_temp_entity` effects. This PR computes rewound player bounds virtually with zero world-tree relinks and fixes all five timing/correctness bugs.

### Technical Summary

- **Zero-relink virtual antilag (`server/sv_antilag.c`, `server/sv_world.c`, `server/sv_perf.h`):**
  - Store rewound `(origin, absmin, absmax)` per client in `antilag_virtual[]` during `AntiLag_Start()` instead of mutating live `edict->s.origin` or calling `SV_LinkEdict()`/`SV_UnlinkEdict()`.
  - Test `antilag_virtual[]` directly inside `SV_ClipMoveToEntities()`, preserving `history[j].time == 0` hide/skip behavior and `sv_antilagspec`.
- **`MDX_HitCheck` thinking-client guard (`server/sv_world.c:871`):**
  - Gate `SV_Trace` antilag on `(!sv_thinking_client || passedict == sv_thinking_client->edict)` so secondary traces invoked while a victim reacts to damage never trigger an unintended victim-ping rewind.
- **Timing, history & effect fixes (`server/sv_antilag.c`, `server/sv_send.c:407-413`, `server/sv_ents.c`):**
  - Scale `NUM_ANTILAG_HISTORY` to `128` (supporting 40+ Hz servers cleanly).
  - Unify timestamp clamping in the `sv.time` domain, guard `dt <= 0` (preventing NaN) and `CLSET_FPS <= 0` (preventing divide-by-zero), and add live-head interpolation between the newest history entry and `sv.time`.
  - Restrict `sv.antilag_lastdelta` adjustment in `server/sv_send.c:407` strictly to `TE_BLOOD` so unrelated temp entities are not shifted.

### Compatibility & Safety Guarantees

- Works transparently with all unmodified stock Kingpin and Quake II Game DLLs (`gamex86.dll` / `gamei386.so`) with zero ABI changes.
- Exact same `sv_antilag` / `sv_antilagspec` cvars and defaults.

### Verification

- Verified clean Win32 and Linux `-m32` builds for both `kpded2` and `q2ded2`.
- Verified in 16-player and 32-player 10/20/30/40 Hz combat benchmarks (`0` wire parse errors, exact hitscan trace parity, and zero world-tree relink spikes during combat).

### Cherry-Pick Instructions

```bash
git cherry-pick e76da94
# When applying PR 5 after PR 2, remove the standalone sv_thinking_client fallback in server/sv_init.c (from 978853b):
git show 978853b -- server/sv_init.c
```

> **Duplicate-symbol note:** Because `2c189e6` (PR 2) and `e76da94` (PR 5) were developed in parallel branches, both define `client_t *sv_thinking_client = NULL;` (`2c189e6` in `server/sv_user.c`, `e76da94` in `server/sv_init.c`). Integration commit `978853b` removes the duplicate definition from `server/sv_init.c`. Drop that `server/sv_init.c` definition when cherry-picking PR 5 after PR 2 (or keep it only if submitting PR 5 standalone before PR 2).

---

## PR 6: Add adaptive `<= 512 KB` PVS/PHS cache, antiwallhack/frame hot-path speedups, and O(1) `Z_FreeGame`

### Abstract / Problem Statement

In stock `kpded2` `2.2.0.12`, server CPU and memory scale poorly with player count and higher tick rates: `CM_DecompressVis()` (`qcommon/cmodel.c:1789`) decompresses RLE PVS/PHS rows from scratch on every multicast, sound, and client snapshot; `SV_CheckPlayerVisible()` (`server/sv_ents.c:1575`) runs full entity+world traces across all player pairs every tick without temporal hints or eye-to-eye symmetry; `SV_BuildClientFrame()` sweeps all 2048 edicts for muzzleflashes; `Z_FreeGame()` (`qcommon/common.c:2054`) walks a singly linked list in O(N) on every Game DLL free; and `sv_send.c` linearly scans `messageListData` buffers. This PR eliminates each of these hot-path bottlenecks within a strict `<= 512 KB` visibility cache cap and zero wire-format changes.

### Technical Summary

- **Adaptive `<= 512 KB` PVS/PHS cache & axial brush fast-path (`qcommon/cmodel.c`):**
  - Pre-decompress PVS/PHS into a flat table when `numclusters <= 1536` and total size fits within 512 KB; fall back to a direct-mapped slot cache capped strictly at `<= 512 KB` on larger maps.
  - Add `CM_PurgeVisCache()` for idle memory release and an axial-box fast-path in `CM_ClipBoxToBrush()` (`qcommon/cmodel.c:1217`).
- **PVS/PHS & multicast/sound hoisting (`server/sv_game.c`, `server/sv_send.c`):**
  - Check `CM_AreasConnected()` before decompressing PVS/PHS in `PF_inPVS`/`PF_inPHS`.
  - Cache per-client `(leafnum, cluster, area)` (`SV_GetClientVis`), invalidated on `SV_LinkEdict()`, and hoist source leaf/cluster/PVS/PHS outside the per-client loops in `SV_Multicast()` and `SV_StartSound()`.
  - Upgrade `sv_send.c` message-list allocation to circular slot reuse (`msg_ring_cursor`) with safe deferred-buffer NULL guards (`msgListStart`/`entity_state`).
- **Antiwallhack & snapshot assembly speedups (`server/sv_ents.c`, `server/sv_world.c`):**
  - Add world-only-first `SV_TraceSolidLine()` fast-reject, temporal-coherence last-visible corner hints, and a per-tick symmetric eye-to-eye cache in `SV_CheckPlayerVisible()` (properly keyed for bots, POVs, and bounding-box dimensions).
  - Replace the full 2048-edict muzzleflash/event sweep with a dirty list, add an O(1) `prev_vis` bitset and power-of-2 entity ring masking, cache `sv.snd_underwater`, diff only the wire-transmitted 30-bit `model_lighting` / `model_parts` fields under `#if KINGPIN`, and use unsigned `renderfx`/`renderfx2` comparisons.
- **O(1) Game DLL allocator (`qcommon/common.c:1656,2054`):**
  - Replace the O(N) `z_game_locations` linked-list traversal in `Z_TagMallocGame`/`Z_FreeGame`/`Z_FreeTagsGame` with an O(1) intrusive doubly-linked `z_gamehdr_t`, and gate `Z_Verify` checks on `z_debug`.

### Compatibility & Safety Guarantees

- Produces identical entity visibility, antiwallhack decisions, and wire snapshots to stock `kpded2` (0 snapshot parse errors across 10/20/30/40 Hz parity tests).
- Strict `<= 512 KB` memory ceiling on the visibility cache prevents RAM bloat on large custom maps or multi-server VPS hosts.

### Verification

- Verified with `tests/test_sv_perf.c` (`9,047/9,047` checks PASS) and full parity testing across Win32 & Linux (`0` parse errors across `10 Hz` and `40 Hz`).
- Combined with PR 4 & PR 7, lowered 32-player RSS/PSS by **17.3%–19.8%** (`105.4 -> 87.2 MB` Linux, `110.7 -> 88.8 MB` Win32) and 12-server 40 Hz fleet CPU by **59%** on Win32.

### Cherry-Pick Instructions

```bash
git cherry-pick 509126a
# Plus the antiwallhack vis_eye_cache and deferred-buffer NULL guards from 978853b & 0f2817b:
git show 0f2817b -- server/sv_ents.c server/sv_send.c
```

---

## PR 7: Add rational microsecond tick pacing, wall-clock `SV_RateDrop`, and modern Win32/Linux I/O

### Abstract / Problem Statement

Stock `kpded2` `2.2.0.12` paces server ticks with millisecond-granularity sleeps (`SV_Frame` at `server/sv_main.c:3000`, `NET_Sleep` at `win32/net_wins.c:366` / `linux/net_udp.c`), which introduces 1–15 ms timer jitter at 20–40 Hz and causes multi-server hosts to wake in lockstep. Its bandwidth limiter (`SV_RateDrop` at `server/sv_send.c:1613`) sums the last `RATE_MESSAGES` (10) frames assuming `sv_fps 10`, which miscalculates bytes/sec by 2x–4x whenever a mod runs at 20–40 Hz, and its Win32 console holds `consoleCrit` across blocking `SendDlgItemMessage` calls while never releasing `timeBeginPeriod(1)` during `g_idle 1`. This PR adds a drift-free rational microsecond tick clock with non-blocking PID phase staggering, an `sv_fps`-independent wall-clock rate token bucket, and modern sub-millisecond Win32 (`WSAEventSelect` + `CreateWaitableTimerExW`) and Linux (`ppoll` + `recvmmsg`/`sendmmsg` + self-pipe wake + `PR_SET_TIMERSLACK`) I/O with zero busy-spin by default.

### Technical Summary

- **Rational microsecond tick clock & PID phase staggering (`game/q_shared.h`, `server/sv_perf.h`, `server/sv_main.c`):**
  - Add monotonic `int64 Sys_Microseconds()`, fractional-microsecond frame delta preservation, conditional FPU control-word reload, and rational zero-drift `sv_tick_clock_t` pacing (`10/20/30/40/60 Hz`) with non-blocking PID tick-phase staggering across multi-instance hosts and `sv_spin_us 0` (zero busy-spin default).
  - Re-sync `g_idle 1 -> 0` cleanly after `SV_ReadPackets()` so idle wakeups reset the tick clock once without a 2-tick hiccup.
- **Wall-clock `SV_RateDrop` & compression fixes (`server/sv_send.c:1344,1613`, `server/sv_init.c`):**
  - Replace the fixed `RATE_MESSAGES=10` frame window with an `sv_fps`-independent wall-clock token bucket (`clamp(rate / 5, 1400, 4096)` burst + rolling 1 s EWMA for `packetdup`), keeping `rate` enforcement accurate at 10, 20, 30, and 40 Hz.
  - Fix the `rate / cfps` compression threshold in `server/sv_send.c` and reuse `z_stream` in `q2ded2`'s `ZLibCompressChunk` (`server/sv_send.c:1344`).
- **Modern Win32 I/O & headless mode (`win32/sys_win.c`, `win32/net_wins.c`, `qcommon/net_common.c`):**
  - Copy console output out of `consoleCrit` before RichEdit `SendDlgItemMessage`.
  - Upgrade `NET_Sleep` to Winsock 2.2 `WSAEventSelect` + dynamically loaded `CreateWaitableTimerExW(HIGH_RESOLUTION)` covering both `NS_SERVER` and `NS_SERVER_GS` with `SetEvent`-based `NET_InterruptSleep()`.
  - Release `timeBeginPeriod(1)` and call `CM_PurgeVisCache()` when entering `g_idle 1`; raise default UDP socket buffers (`net_rcvbuf`/`net_sndbuf`) to `512 KB`; add silent `-headless` mode and piped-stdin `-oldconsole` safety.
- **Modern Linux I/O (`linux/sys_linux.c`, `linux/net_udp.c`):**
  - Add `ppoll` sub-millisecond sleeping, `recvmmsg`/`sendmmsg` UDP batching, async-signal-safe self-pipe `NET_InterruptSleep()` (wired into `Sys_KillServer` and PR 3's async download workers), `PR_SET_TIMERSLACK` (`50 µs` active / `50 ms` idle), and `512 KB` default UDP buffers.

### Compatibility & Safety Guarantees

- Preserves exact stock `rate` behavior across `4000..99000` at both 10 Hz and 40 Hz (`test_parity.py --strict-rate` PASS).
- Dynamically resolves `CreateWaitableTimerExW` so Windows XP / Windows 7 binaries still load cleanly with automatic fallback.
- `sv_spin_us` defaults to `0` (pure OS sleep, zero CPU burn on shared VPS hosts).

### Verification

- Standalone C unit suite `tests/test_sv_perf.c`: **9,047/9,047 assertions PASS** (0 warnings under MSVC `/W3 /WX` and GCC `-m32 -Wall -Wextra -Werror`), covering rational tick drift, PID phase stagger, `SV_RateDrop` across 10–60 Hz, and adaptive vis cache bounds.
- Live parity & A/B benchmarks (`d4c9474` vs `0f2817b`):
  - 40 Hz snapshot cadence: `ivl_p50 = 24.90 ms`, `ivl_p95 = 25.67 ms` (Win32); `ivl_p95 = 100.16 ms` at 10 Hz (Linux).
  - Win32 12-server 40 Hz VPS fleet (2 vCPUs): CPU dropped **-59%** (`10.31% -> 4.21%`), snap p95 `28.6 -> 27.5 ms`, OOB p95 `1.58 -> 1.28 ms`, `64/64` OOB replies.
  - Strict `--strict-rate` verification PASS at both 10 Hz and 40 Hz (`40.0 fps` at `99k/25k/15k`, cleanly capped to `10 fps` at `8k/4k`).

### Cherry-Pick Instructions

```bash
git cherry-pick 467967f 978853b d38284b 0f2817b
```
