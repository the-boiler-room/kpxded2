# Upstream PR Set for `MonkeyHarris/kpded2`

This document groups the Phase A (`kpded2-optimized`) changes into seven clean, self-contained pull requests designed for review and upstreaming back to `MonkeyHarris/kpded2`.

All changes preserve stock Kingpin 1.21 protocol compatibility, `q2ded2` (`#if !KINGPIN`) build parity, WinXP/MSVC project compatibility (`kpded2.vcxproj`, `msvcrt_winxp.obj`, stock `zlib/`), `rate` behavior across `4000..99000`, and zero KPX-specific features.

---

## PR 1 — Build, 64-bit Cleanliness, `q2ded2` & Platform I/O Hazard Fixes

- **Commits:** `1a0ea87`
- **Scope:** `Makefile`, `q2ded2.vcxproj`, `game/q_shared.h`, `server/sv_ents.c`, `server/sv_world.c`, `server/sv_send.c`, `qcommon/common.c`, `win32/sys_win.c`, `win32/q_shwin.c`, `win32/net_wins.c`, `linux/sys_linux.c`, `linux/net_udp.c`
- **Summary:**
  - Fixes the three upstream `q2ded2` build breaks (`sv_ents.c` missing `#if KINGPIN` around `RF2_FLAMETHROWER`, `sv_world.c` `FastVectorCopy` pointer dereference typo, and `sv_antilag.c` missing from `q2ded2.vcxproj`).
  - Adds `-D_FILE_OFFSET_BITS=64` (fixing 32-bit `stat()` `EOVERFLOW` on 64-bit inodes / WSL2 `/mnt/c`) and `-Wl,--no-as-needed -lm -Wl,--as-needed` (resolving `floor` in Linux `gamei386.so` under `RTLD_NOW`) to `Makefile`.
  - Eliminates strict-aliasing float bit-punning UB via `memcpy`-based `Q_FloatToInt32`/`Q_FloatToUInt32`, switches `STRUCT_FROM_LINK` to `offsetof`, fixes `StackWalk64` machine architecture, `ULARGE_INTEGER` alignment, `_setmaxstdio(2048)`, QPC monotonic clock (fixing 49.7-day `timeGetTime()` wrap), Linux `REG_EIP`/`pthread_t`/missing `return NULL`/async-signal-safe `Sys_KillServer`, and unsigned `(uint32)(sequence + challenge)` in `COM_BlockSequenceCheckByte`.
  - Fixes the 3-byte `CS_MODELSKINS` padding overflow in `sv_send.c` by writing padding before `MSG_EndWrite`, and prevents `WSAEMSGSIZE` from aborting the Win32 `NET_GetPacket` receive loop.

---

## PR 2 — Security Zero-Days & Client/RCON Input Hardening

- **Commits:** `2c189e6`
- **Scope:** `server/sv_main.c`, `server/sv_user.c`, `server/sv_ccmds.c`, `server/server.h`, `server/sv_security.h`, `server/sv_security.c`
- **Summary:**
  - Guards `CLSET_FPS`/`sv_fps == 0` division-by-zero in `SV_ClientServerinfo_f`.
  - Fixes `lrcon_password` privilege escalation in `SVC_RemoteCommand` (separating `auth` from loop index `k`, enforcing word-boundary matching on `lrconcmds`, rejecting newlines, bounding `setvar`, constant-time `SV_ConstTimeStrEqual`, and checking auth before bad-RCON throttling).
  - Hardens `SVC_DirectConnect` against ghost-name hijacking (`sv_ghost_name_timeout 0` default, same-IP reconnect preserved), fixes short-skin OOB writes in `SV_UpdateUserinfo`, adds `SV_IsSafeRelPath` traversal/Windows-device-name validation and per-client skin validation caching.
  - Enforces stringcmd length caps (`512` B `say`/`say_team`, `256` B other), fixes `\177` `MAX_STRINGCMDS` bypass, coalesces `clc_userinfo` (burst 8, refill 2/s, never kicks), rejects `> 100000` sequence jumps, tracks `sv_thinking_client` around `ge->ClientThink`, fixes `lastpakfile` NULL/shift UB and `SV_RunMultiMoves` `>> 5`, adds opt-in `sv_format_string_hack 3`, and fixes `SV_Broadcast_f` overflow and `SV_ServerRecord_f` dangling `demofile`.

---

## PR 3 — Async Download Cache, On-Demand Worker Pool & LRU Cap

- **Commits:** `667fb5f` (with cross-platform `NET_InterruptSleep()` wiring in `978853b`)
- **Scope:** `server/sv_user.c`, `server/sv_main.c`, `server/server.h`
- **Standalone Upstream Split Note:** On `kpded2-optimized`, `978853b` removes the `#ifdef _WIN32` guard around `NET_InterruptSleep()` in `server/sv_user.c:DL_RunJob` because PR 7 (`467967f`) adds the Linux self-pipe implementation in `linux/net_udp.c`. When submitting PR 3 standalone to `MonkeyHarris/kpded2` before PR 7, include a 3-line no-op `void NET_InterruptSleep (void) {}` stub in `linux/net_udp.c` (later upgraded to the self-pipe in PR 7).
- **Summary:**
  - Replaces blocking `Sys_WaitThread` on the main loop with an atomic `volatile int cancel` checked every 16 KB chunk plus asynchronous reaping (`SV_ReapDownloadCache`) in `SV_CheckTimeouts`.
  - Fixes `zs.avail_in` underflow (`r > 1024`), caches/compresses only full `offset == 0` files (resumes stream via `fseek`), introduces a 2-thread on-demand worker pool (0 idle threads; workers exit after 10 s idle) waking the main thread via `NET_InterruptSleep()` on both Win32 and Linux.
  - Adds `sv_download_cache_maxmb` (`24` MB) LRU memory cap, `sv_download_maxrate` (`1000` KB/s), 16-chunk/packet cap in `SV_NextPushDownload_f`, and clean path-traversal/device-name rejection without IP blackholing.

---

## PR 4 — Stateless SipHash Challenges, Fillserver Defense & NAT-Safe Anti-DoS

- **Commits:** `abd53fd`, `99c1ed4`
- **Scope:** `server/sv_security.h`, `server/sv_security.c`, `server/sv_main.c`, `server/sv_user.c`, `server/sv_ccmds.c`, `server/server.h`, `tests/test_sv_security.c`
- **Summary:**
  - Replaces stateful `challenges[]` with stateless rotating SipHash-2-4 challenge cookies (`BCryptGenRandom`/`RtlGenRandom` on Win32, `/dev/urandom` on Linux; 60 s rotation, 60–120 s validity window, 30-bit positive, 0 bytes allocated on `getchallenge`).
  - Adds four-part `fillserver` defense: wall-clock handshake deadlines (`sv_connect_timeout 10`, `sv_handshake_timeout 15`, `sv_spawn_timeout 90`, `sv_download_stall_timeout 45` — not reset by `clc_nop`, 100% exempt while downloading and for loopback/bots/demos, +2 s `client_connect` resend); deferred heap allocations (`messageListData`, `entities`/`lastlines`, `entity_state`) to `SV_New_f`; `cmd \177n <nonce>\n` verification keeping bare `\177n` a silent NOP; and NAT-safe `sv_iplimit` default `16` (`sv_max_pending_per_ip 8`, auto `16` for 30 s post-boot) with full-server-only priority eviction that never touches `cs_spawned`/verified/downloading players.
  - Adds static 1024-entry per-IP OOB/RCON token buckets, 250 ms status cache, `sv_oob_max_kbps 256`, 4096 B GameSpy cap, per-IP bad-RCON reply suppression after 2nd failure (`sv_rcon_whitelist`), per-client command/chat rate caps, and NAT-safe expiring auto-blackholes (`sv_blackhole_ttl 300`, 512 LRU cap, immune when an IP has an active `cs_spawned` player).
  - Verified by standalone C unit test suite `tests/test_sv_security.c` (2823 assertions, 0 warnings, 0 leaks).

---

## PR 5 — Zero-Relink Virtual Antilag, Timing Fixes & `MDX_HitCheck` Guard

- **Commits:** `e76da94`
- **Scope:** `server/sv_antilag.c`, `server/sv_world.c`, `server/sv_ents.c`, `server/sv_send.c`, `server/sv_init.c`, `server/sv_perf.h`, `server/server.h`, `q2ded2.vcxproj`
- **Summary:**
  - Eliminates per-hitscan `SV_LinkEdict`/`SV_UnlinkEdict` and `CM_BoxLeafnums` thrashing by storing per-client rewound bounds in `antilag_virtual[]` and testing them directly in `SV_ClipMoveToEntities` (honoring `history[j].time == 0` hide/skip and `sv_antilagspec`).
  - Gates `SV_Trace` antilag on `(!sv_thinking_client || passedict == sv_thinking_client->edict)` so hit-reaction `MDX_HitCheck` traces never trigger bogus victim-ping rewinds.
  - Scales `NUM_ANTILAG_HISTORY` to `128` (supporting 40+ Hz servers), unifies time clamping in the `sv.time` domain, guards `dt <= 0` NaN and `CLSET_FPS <= 0` div-by-zero, adds live-head interpolation, and restricts `sv.antilag_lastdelta` adjustment in `sv_send.c` strictly to `TE_BLOOD`.

---

## PR 6 — Adaptive `<= 512 KB` PVS/PHS Cache, Antiwallhack/Frame Speedups & O(1) `Z_FreeGame`

- **Commits:** `509126a` (with deferred `entity_state`/`msgListStart` NULL guards and `vis_eye_cache` bot/POV/bbox hardening in `978853b` and the Phase A gate-review fixup commit)
- **Scope:** `qcommon/cmodel.c`, `qcommon/common.c`, `server/server.h`, `server/sv_perf.h`, `server/sv_world.c`, `server/sv_game.c`, `server/sv_init.c`, `server/sv_send.c`, `server/sv_ents.c`
- **Summary:**
  - Adds an adaptive `<= 512 KB` PVS/PHS cache in `cmodel.c` (flat pre-decompressed table when `numclusters <= 1536` and within 512 KB; direct-mapped slot cache capped `<= 512 KB` on larger maps; `CM_PurgeVisCache()` for idle cleanup) and axial brush fast-path in `CM_ClipBoxToBrush`.
  - Checks `CM_AreasConnected` before PVS/PHS in `PF_inPVS`/`PF_inPHS`, caches per-client `(leafnum, cluster, area)` (`SV_GetClientVis`), hoists source leaf/cluster/PVS/PHS outside `SV_Multicast`/`SV_StartSound` client loops, and upgrades `sv_send.c` message list allocation to circular slot reuse (`msg_ring_cursor`).
  - Speeds up `SV_CheckPlayerVisible` via world-only `SV_TraceSolidLine` fast-reject, temporal-coherence last-visible corner hints, and per-tick symmetric eye-to-eye caching; replaces the 2048-edict muzzleflash sweep with a dirty list; adds O(1) `prev_vis` bitset, power-of-2 entity ring masking, `#if KINGPIN` wire-only `model_lighting`/`model_parts` diffing and unsigned `renderfx`/`renderfx2` comparisons; and upgrades `Z_TagMallocGame`/`Z_FreeGame` to an O(1) intrusive doubly-linked list.

---

## PR 7 — Rational Microsecond Tick Clock, Wall-Clock `SV_RateDrop` & Modern Platform I/O

- **Commits:** `467967f`, `978853b`, `d38284b` (plus the Phase A gate-review fixup commit preserving PID phase stagger and single-reset idle wakeup)
- **Scope:** `game/q_shared.h`, `qcommon/common.c`, `qcommon/net_common.c`, `server/server.h`, `server/sv_perf.h`, `server/sv_main.c`, `server/sv_init.c`, `server/sv_send.c`, `win32/sys_win.c`, `win32/net_wins.c`, `linux/sys_linux.c`, `linux/net_udp.c`, `tests/test_sv_perf.c`
- **Summary:**
  - Introduces monotonic `int64 Sys_Microseconds()`, fractional-µs frame deltas, conditional FPU control-word reload, rational zero-drift tick pacing (`sv_tick_clock_t`) for exact `10/20/30/40/60 Hz` cadence with non-blocking PID tick-phase staggering for multi-instance VPS fleets, and `sv_spin_us 0` (zero busy-spin default).
  - Replaces `RATE_MESSAGES=10` frame-count rate limiting with an `sv_fps`-independent wall-clock token bucket (`clamp(rate / 5, 1400, 4096)` burst + rolling 1 s EWMA for `packetdup`), fixes `rate / cfps` compression threshold in `sv_send.c`, and reuses `z_stream` in `q2ded2` `ZLibCompressChunk`.
  - **Win32:** Copies console buffer out of `consoleCrit` before RichEdit `SendDlgItemMessage`; upgrades to Winsock 2.2 `WSAEventSelect` + dynamically loaded `CreateWaitableTimerExW(HIGH_RESOLUTION)` across both `NS_SERVER` and `NS_SERVER_GS` with `SetEvent`-based `NET_InterruptSleep()`; releases `timeBeginPeriod(1)` and purges the vis cache on `g_idle 1`; defaults UDP buffers to `512 KB`; adds silent `-headless` mode and piped-stdin `-oldconsole` safety.
  - **Linux:** Adds `ppoll` sub-ms waiting, `recvmmsg`/`sendmmsg` UDP batching, async-signal-safe self-pipe `NET_InterruptSleep()` (wired into `Sys_KillServer` and async download workers), `PR_SET_TIMERSLACK` (`50 µs` active / `50 ms` idle), and `512 KB` default UDP buffers.
  - Verified by standalone C unit test suite `tests/test_sv_perf.c`.
