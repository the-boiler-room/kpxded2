kpxded2 — Kingpin Extended Dedicated Server
===========================================

kpxded2 is the flagship dedicated server for Kingpin: Life of Crime and Kingpin
Extended (KPX). It combines all performance and security work from
kpded2-optimized with native KPX engine support, self-supervising single-server
and multi-server fleet management, HTTP FastDL, enhanced antilag, and near-zero
CPU idle for high-density VPS hosting.

Stock 1.21 Kingpin clients remain welcome alongside KPX clients on standard
maps, with automatic per-client protocol negotiation and clear fallback messages
when a map requires KPX extended world limits.


Included files
--------------

  Windows (x86):
    kpxded2.exe                   Main server & watchdog/fleet supervisor binary
    plugins/ragdoll/sv_plugin.dll Optional server-side ragdoll sync plugin
    kpxded2.cfg.example           Annotated single-server config template
    fleet.ini.example             12-server VPS fleet layout template
    README-kpxded2.txt            This file
    LICENSE                       GNU General Public License v2

  Linux (x86, 32-bit):
    kpxded2                       Main server & watchdog/fleet supervisor binary
    plugins/ragdoll/sv_plugin.so  Optional server-side ragdoll sync plugin
    kpxded2.cfg.example           Annotated single-server config template
    fleet.ini.example             12-server VPS fleet layout template
    kpxded2-fleet.service         systemd Type=notify service unit
    README-kpxded2.txt            This file
    LICENSE                       GNU General Public License v2


Highlights
----------

1. Native KPX support & graceful vanilla fallbacks:
   - Layer A extended world/map support (QBSP / BSPX awareness, loose BSP
     overrides, stacked mod/pack directories via kp_packdirs and kp_profile).
   - Layer B PROTOCOL_KPX (P33) with automatic per-map P32/P33 selection,
     fragmented netchan hardening, PmoveEx / GetGameAPIEx (Win32 & Linux
     parity), server-side map/server voting (sv_allow_vote), and download
     policy enforcement.
   - Vanilla 1.21 clients connect normally on standard maps; if a map requires
     KPX extended limits (or sv_require_kpx 1 is set), stock clients receive a
     plain explanation instead of crashing or silently failing.

2. 40 Hz default tick rate & 12-server near-free idle:
   - Defaults to smooth 40 Hz server ticks (sv_fps 40) with rational
     microsecond pacing and PID phase staggering.
   - sv_autoidle defaults to 1: empty servers enter deep idle after a short
     grace period (preserving JoyBots/active downloads), releasing transient
     buffers and answering OOB status/GameSpy queries without waking the game
     simulation—allowing a 12-server VPS fleet to sit at near-0% CPU while idle.

3. Single-binary self-supervising watchdog & fleet manager:
   - Single server (watchdog is ON by default; pass --nowatchdog to opt out;
     --watchdog remains accepted as a compatible alias; on Windows the normal
     console GUI stays visible unless -headless is passed):
       kpxded2 +set port 31510 +exec kpxded2.cfg +map kpdm1
   - Multi-server fleet (12+ servers from one supervisor):
       kpxded2 --fleet fleet.ini
   - Runtime control (graceful reload or stop with 0 orphan processes):
       kpxded2 --ctl reload --pipe kpxded2_fleet
       kpxded2 --ctl stop   --pipe kpxded2_fleet
   - Tier A clean in-process recovery for recoverable ERR_DROP faults (including
     corrupt/missing voted maps), and Tier C out-of-process crash dumps
     (Win32 MiniDumpWriteDump / Linux async-signal-safe sigaltstack backtrace,
     capped at 20 dumps per server) with < 1 second pristine respawn.
   - 5-minute idle heartbeat window prevents false hang kills without waking
     idle servers; 2x consecutive crashes on the same map automatically fall
     back to fallback_map; hot_reload_policy=when_empty defers restarts until
     connected human players leave.
   - Win32 Job Object (KILL_ON_JOB_CLOSE) and Linux PR_SET_PDEATHSIG + systemd
     Type=notify (NOTIFY_SOCKET, zero libsystemd dependency).

4. Wave 2 Netcode & FastDL upgrades (v2.4.0 / v2.4.1):
   - Adaptive, half-tick spaced packet duplication (sv_packetdup_adaptive) that
     rescues real Wi-Fi/4G packet drops while eliminating duplicate waste on
     clean connections, plus reliable-channel protection under rate limits.
   - Moving SOLID_BSP bmodel antilag, lerp-aware sv_antilag_maxms (default
     300 ms for international fairness) strictly clamped to the newest sent
     snapshot (no unseen live-head extrapolation), explicit
     GMF_KPX_ANTILAG_SCOPE weapon-fire pose scope, hitch-tolerant
     sv_enforcetime_burst (default 220 ms), and wall-clipped sv_antiwallhack
     peeker lookahead.
   - Negotiated KPX client extensions (kpxnet 0x77): 64-slot delta ring for
     high-ping 40 Hz resilience, clc_move_ext sub-tick hitreg, svc_evred
     combat-event redundancy, svc_hitconfirm crosshair flash, and binary
     svc_cradar updates.
   - Optional HTTP/HTTPS FastDL (sv_downloadurl) with strict anti-SSRF and
     path validation, global download pacing (sv_download_global_maxrate) so
     active players never experience download bufferbloat, and automatic UDP
     fallback for stock clients.
   - Configurable pmove rule bitmask (pm_rules_mask) with KPX/bot-scoped
     sv_easy_ladders, silent legacy SPLASH_SPARKS_P armor sparks, and expanded
     server-side Vote-O-Matic options (match limits, teamplay, dmflags,
     physics, respawn delays, and mod settings).

5. Native KPNP v1 (`libkpnp`) next-gen transport codec (Phase D):
   - Integrates `kp-community/kp-network-protocol` (`libkpnp`, RFC 0003 v1)
     directly on the same UDP port alongside vanilla P32 and KPX P33 clients
     (`sv_kpnp 1`, advertising `\kpnp\1`, with `sv_kpnp_status` diagnostics).
   - Strictly lazy-allocated: 0 bytes of `libkpnp` memory and 0 CPU cost when
     idle or when no KPNP clients are connected; automatically scales table
     capacities for extended KPX maps (`4096` models/sounds/images/skins/flares,
     `16384` juniors).
   - Includes full 30-player 40 Hz empirical combat benchmark analysis in
     `docs/KPNP_30P_BENCHMARK_EVIDENCE.md`.

6. Server plugin shim (sv_plugin.dll / sv_plugin.so):
   - Auto-loads plugins/<name>/sv_plugin.{dll,so} when sv_plugins_autoload 1 is
     enabled (or via explicit sv_plugins list), including the bundled ragdoll
     tuning sync plugin (sv_ragdoll_tuning).


Quick start
-----------

Single server (self-supervised by default; pass --nowatchdog to disable):
  Linux:   ./kpxded2 +set port 31510 +exec kpxded2.cfg +map kpdm1
  Windows: kpxded2.exe +set port 31510 +exec kpxded2.cfg +map kpdm1

12-server VPS fleet:
  1. Copy fleet.ini.example to fleet.ini and adjust basedir, ip, ports, and
     shared GeoLite2-Country.mmdb path.
  2. Test in foreground: ./kpxded2 --fleet fleet.ini
  3. On Linux systemd, install kpxded2-fleet.service to /etc/systemd/system/,
     adjust paths/User, then run:
       sudo systemctl daemon-reload
       sudo systemctl enable --now kpxded2-fleet


License & attribution
---------------------

Licensed under the GNU General Public License v2 or later (see LICENSE).

Attributions:
  - Quake II Engine (C) 1997-2001 id Software, Inc.
  - R1Q2 Dedicated Server (C) Richard "R1CH" Stanway
  - kpded2 (C) Monkey Harris
  - KPX extensions & contributions (C) Steve Carratt & KPX contributors
  - libkpnp (RFC 0003 / kp-community/kp-network-protocol) (C) Steve Carratt &
    contributors (MIT public headers, GPL v2+ implementation)
  - kpxded2 architecture, watchdog, security, netcode & KPNP integration by
    The Boiler Room
