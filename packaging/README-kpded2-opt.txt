kpded2-optimized (Tier 1 — Vanilla-Compatible Performance & Security Release)
=============================================================================

kpded2-optimized is a drop-in, wire-compatible update to Monkey Harris's kpded2
(and q2ded2) dedicated server. It keeps stock Kingpin 1.21 and Quake II protocol
compatibility, standard rate behavior, and existing configs untouched while
fixing upstream security vulnerabilities, DoS vectors, and hot-path CPU/RAM
bottlenecks.

Included binaries:
  Windows (x86):  kpded2.exe, q2ded2.exe
  Linux (x86):    kpded2, q2ded2  (32-bit x86; standard glibc, no LD_PRELOAD needed)


Key changes over upstream kpded2
--------------------------------

1. Security & anti-DoS hardening (zero false positives for legitimate players):
   - Fixed remote integer divide-by-zero in SV_ClientServerinfo_f (sinfo).
   - Fixed lrcon_password full-RCON privilege escalation, enforced word-boundary
     checks on lrconcmds, added constant-time password comparison, and ensured
     bad-RCON floods can never lock out a real admin.
   - Fixed 5-second cross-IP name-match ghost kick/hijack (same-IP ghost
     replacement is immediate; cross-IP timeout defaults to disabled).
   - Fixed short-skin out-of-bounds write in SV_UpdateUserinfo, blocked path
     traversal / Windows device names / NTFS streams in skins and downloads,
     and cached validated skins per client.
   - Replaced evictable challenge slots with stateless SipHash-2-4 challenge
     cookies (OS CSPRNG, 60-120s rotation window, 0 bytes allocated per
     getchallenge).
   - Hardened against connection-slot ("fillserver") floods: state-specific
     wall-clock handshake deadlines (paused during downloads, exempt for
     loopback/bots), deferred per-client heap buffers until verified `new`,
     stufftext nonce verification, and NAT-safe pending limits (up to 16
     clients behind a shared NAT router).
   - Fixed 1-client main-thread freeze during cached PAK download compression
     via cancellable background workers (max 2 on-demand threads, 0 idle) and
     an LRU memory cap.

2. Engine & hot-path efficiency:
   - Rational microsecond SV_Frame pacing with sub-millisecond WaitableTimer /
     ppoll sleeps (zero busy-spin by default) and non-blocking PID phase
     staggering for multi-server hosts.
   - Zero-allocation packet assembly, fast anti-wallhack PVS caching, O(1)
     hashed entity/cvar lookups, and shrunk per-client message rings (32 KB vs
     172 KB), lowering 32-player memory use by ~17-20% and 12-server 40 Hz CPU
     by up to ~59% on Windows.
   - Default socket buffers raised to 512 KB (net_rcvbuf / net_sndbuf 512) and
     headless Win32 mode (-headless) for silent automation/services.


New / updated cvars
-------------------

  sv_iplimit                 Max connections per IP (default: 16; NAT-friendly)
  sv_max_pending_per_ip      Max concurrent unverified connects per IP
                             (default: 8; bumped to 16 for 30s after boot)
  sv_ghost_name_timeout      Cross-IP name-match timeout in seconds
                             (default: 0 = same-IP replacement only)
  sv_connect_timeout         Wall-clock deadline (s) from connect to `new`
                             (default: 10; paused while downloading)
  sv_handshake_timeout       Wall-clock deadline (s) from `new` to `begin`
                             (default: 15; paused while downloading)
  sv_spawn_timeout           Wall-clock deadline (s) to finish spawning
                             (default: 90; paused while downloading)
  sv_download_stall_timeout  Download stall deadline in seconds (default: 45)
  sv_oob_max_kbps            Per-IP OOB rate budget in KB/s (default: 256)
  sv_max_connects_per_frame  Max connects processed per server frame (default: 32)
  sv_blackhole_ttl           Auto-blackhole expiry in seconds (default: 300;
                             IPs with active players or whitelist are exempt)
  sv_rcon_whitelist          Optional space/comma-separated IPv4/CIDR allowlist
                             for RCON (default: "" = any IP)
  sv_download_cache_maxmb    LRU RAM cap for compressed downloads in MB
                             (default: 24)
  sv_download_maxrate        Max per-client download packet rate (default: 1000)
  sv_spin_us                 Optional final microsecond busy-spin window
                             (default: 0 = zero busy-spin)
  net_rcvbuf / net_sndbuf    UDP socket buffer size in KB (default: 512)


License & upstream attribution
------------------------------

Licensed under the GNU General Public License v2 or later (see LICENSE).

Based on:
  - Quake II Engine (C) 1997-2001 id Software, Inc.
  - R1Q2 Dedicated Server (C) Richard "R1CH" Stanway
  - kpded2 (C) Monkey Harris
  - Performance & security hardening by The Boiler Room
