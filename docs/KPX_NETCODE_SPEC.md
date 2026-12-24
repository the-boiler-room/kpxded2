# KPX Netcode & Game-DLL Handoff Specification (Step 5a + Phase D Roadmap)

This specification defines the exact client-side (`C:\Repos\kpx`, session `5f218962-4524-4163-8fed-55ab9182f98a`), game-DLL (`monkey-mod`, `kingpin-joybots`, `crash`), and Phase D (`libkpnp`) wire contracts matching `kpxded2` Step 5a.

**Design discipline (enforced across server and client):**
- Zero server-side input delay jitter buffer (no artificial 8–60 ms input lag).
- Zero projectile time-warp (only hitscan weapons + moving `SOLID_BSP` bmodels rewind).
- Zero decoupled 10 Hz sim / 30 Hz snap hacks (`sv_fps` runs synchronously at native 10/20/30/40 Hz).
- Zero throwaway custom transport (`sv_codec_kpx2.c` is cut); Step 5a ships transport-independent wins over `sv_codec_kpx1.c`, and Phase D adopts frozen KPNP v1 (`libkpnp`) directly.

---

## 1. Step 5a — KPX Client Changes (`C:\Repos\kpx\deps\kingpin\src\engine\`)

### 1.1 Fix `CL_FpsPhysicsActive()` Instant-Shot Fast-Path (`client/cl_main.c:4956-5008`)

- **Problem:** When `CL_FpsPhysicsActive()` (`cl_main.c:4709`) is enabled, `CL_SendCmd` schedules moves strictly on fixed `plan.step_msec` boundaries (`cl_main.c:4956-5008`) and **bypasses** `CL_AsyncFirePressed()` (which only fires in the legacy `else` branch at `cl_main.c:5048`). This adds 0–12 ms click-to-send latency on shots.
- **Required Fix:**
  1. Right after `CL_AsyncInput()` inside the `if (CL_FpsPhysicsActive ())` block (`cl_main.c:4968`), check `qboolean fire_edge = CL_AsyncFirePressed ();`.
  2. When `fire_edge` is true and `plan.num_steps == 0` and `plan.idle_pad_msec == 0`, flush the banked partial physics time immediately via `CL_SendCmdFixed (flush_msec, false, false)` (clamping `flush_msec` to `>= 1` ms and resetting the scheduler bank by `flush_msec`, or piggybacking `BUTTON_ATTACK` on a 1 ms step without double-charging `cl_phys_sched`).
  3. Record the edge send in `cl_netstats.c` (`shot_send_p50_ms`) and verify `< 2 ms` click-to-UDP latency at `125..500` client FPS under `cl_fps_physics 1`.

### 1.2 Bit-Exact `pm_rules_mask` Sync via `kpxopts` (`qcommon/pmove.c`, `qcommon/pmove_rules.h`, `qcommon/kp_features.c`)

- **Shared Header:** Copy `qcommon/pmove_rules.h` verbatim from `kpxded2` into KPX (`qcommon/pmove_rules.h`):
  - `PMR_WATERLEVEL_FIX` (`0x01`): `sample1 = sample2 * 0.6f` in `PM_CatagorizePosition`, waterjump probes `+10/+22` in `PM_CheckSpecialMovement` (stock: `0.5f`, `+4/+16`).
  - `PMR_DEADHEIGHT_FIX` (`0x02`): `PM_DEAD` sets `maxs[2] = -4`, `viewheight = -8` (stock: sets `PMF_DUCKED`, `maxs[2] = 24`, `viewheight = 18`).
  - `PMR_SNAP_ORDER_FIX` (`0x04`): `PM_InitialSnapPosition` searches `{0, -1, 1}` (stock: `{1, 0, -1}`).
  - `PMR_FLYVIEW_36` (`0x08`): `PM_FlyMove` sets `viewheight = 36` (stock: `40`).
  - `PMR_ROUND_VELOCITY` (`0x10`): `PM_SnapPosition` rounds `velocity * 8` to nearest integer (`+ (v < 0 ? -0.5f : 0.5f)`) instead of truncating toward zero.
- **Sync Mechanism:**
  1. Add `sv_pmove_rules` (unsigned hex/decimal integer controlling `pm_rules_mask`, default `15` / `0x0F` = `PM_RULES_KPDED2_DEFAULT` when connected to `kpxded2`/`kpded2`, `0` / `0x00` = `PM_RULES_STOCK_121` on stock `kingpin.exe` servers, `31` / `0x1F` = `PM_RULES_KPX_5A` when both ends enable `PMR_ROUND_VELOCITY`) to `kpx_sync_opts[]` in `kp_features.c` and the `\x7Fp opts` sideband (`\x7Fp opts sv_pmove_rules=15;`).
  2. Wire all 5 `PMR_*` checks into KPX's `qcommon/pmove.c` matching `kpxded2/qcommon/pmove.c` bit-for-bit, resetting `pm_rules_mask` on disconnect / server change.
  3. **Verification:** Zero prediction misses (`cl_netstats` `pred_misses == 0`) while jumping across water edges, dying, noclipping/spectating, and moving diagonally under `cl_maxfps 60..250` on 10–40 Hz servers.

### 1.3 Adaptive Client Interp Smoothing (`cl_interp_auto`) & Exponential Prediction-Error Decay (`client/cl_pred.c`, `client/cl_main.c`)

- **`cl_interp_auto` (default `1`):**
  1. Track incoming snapshot inter-arrival jitter EWMA (`snap_jitter_ms`) and packet-loss fraction (`snap_loss_pct`) in `CL_ParseFrame` / `CL_ClockSync`.
  2. Compute target render delay smoothly in `[1.0 * frame_msec, 2.0 * frame_msec]`:
     - Clean LAN / low-jitter (`jitter < 2 ms`, `loss == 0`): slew toward `1.0 * frame_msec` (+ 2 ms safety floor).
     - Jittery / lossy Wi-Fi: slew toward `frame_msec + clamp(2.5 * snap_jitter_ms + loss_bonus, 0, frame_msec)`.
  3. Rate-limit `CL_ClockSync` target slew to `<= 0.5 ms` per rendered frame so transitions never pop or hitch entity interpolation.
- **Exponential Prediction-Error Decay (`client/cl_pred.c:205`, `client/cl_ents.c` `CL_CalcViewValues`):**
  1. Keep `VectorClear(cl.prediction_error)` for teleports / large errors matching KPX's exact `cl_pred.c:205` threshold (`len > 640`, i.e., `80` world units in `1/8`-unit Manhattan sum).
  2. For small mispredictions (`len <= 640`), perform the per-render-frame decay in `CL_CalcViewValues` (`client/cl_ents.c`) exponentially over wall render `cls.frametime` (`expf(-cls.frametime / 0.080f)`, ~80 ms time constant, zeroing below `0.05` u) instead of linear per-frame subtraction, eliminating micro-stutter on uneven client framerates.

### 1.4 Native HTTP/HTTPS FastDL (`\x7Fp httpdl`) with Anti-SSRF & Automatic UDP Fallback (`client/cl_xdl.c`, `client/cl_dlsched.c`)

- **Wire Protocol (emitted by `server/sv_httpdl.c`):**
  - Base URL announcement on connect/map load:
    `\x7Fp httpdl base <normalized_base_url>\n`
  - Per-file download directive (optional SHA-256 hex):
    `\x7Fp httpdl get <rel_path> <size_bytes> [<64_hex_sha256>]\n`
  - **Modstack `@moddir/<rel_path>` URL mapping:** When a KPX modstack download entry starts with `@<moddir>/<rel_path>`, both `<moddir>` (single path segment, `[A-Za-z0-9_-]+`, no `.` / `..` / `$` / device names) and `<rel_path>` are validated independently and mapped to `<normalized_base_url><moddir>/<rel_path>` (falling back to UDP if either segment fails validation or the mirror returns HTTP 404).
- **Client Implementation:**
  1. **Transport:** Use WinHTTP on Win32 (zero OpenSSL dependency, native OS TLS trust store) and `libcurl` on Linux, running on a single background download thread with clean cancellation on disconnect / `ESC`.
  2. **Defense-in-Depth Client Validation (MANDATORY even though server validates):**
     - **No `$cvar` Macro Expansion:** Parse `\x7Fp httpdl` directly inside `CL_ParseStuffText` (never feed it through `Cbuf_Execute` `$cvar` expansion), AND explicitly reject `'$'` (`0x24`), quotes, `;`, `\`, and control characters in both `<normalized_base_url>` and `<rel_path>` so a rogue server cannot exfiltrate client cvars (`$rcon_password`, `$password`) via outbound HTTP GETs.
     - Enforce `http://` or `https://` scheme only; **disable HTTP redirects to non-HTTP(S) schemes or private/loopback IPs** (validate resolved IP post-DNS before connecting: reject `127/8`, `10/8`, `172.16/12`, `192.168/16`, `169.254/16`, `100.64/10`, `0/8`, `::1`, `fc00::/7`, `fe80::/10`, IPv4-mapped `::ffff:0:0/96`, IPv4-compatible `::/96`, NAT64 `64:ff9b::/96` / `64:ff9b:1::/48`, and 6to4 `2002::/16` embedded private IPv4 unless server itself is on a private LAN IP!).
     - Validate `<rel_path>` with `DLS_DownloadPathSafe()` (`cl_dlsched.c:438`) plus reject `$`, executable extensions (`.exe`, `.dll`, `.so`, `.bat`, `.sh`, `.cmd`, `.ps1`, `.msi`), and Windows device names (`con`, `nul`, `prn`, `aux`, `com1..9`, `lpt1..9`).
     - Enforce `Content-Length <= max_download_bytes` (e.g. 256 MB hard cap) and streaming byte count cap; verify SHA-256 when provided, writing to a `.tmp` file and atomically renaming only after full verification.
  3. **Automatic UDP Fallback:** On HTTP 404, TLS/DNS/connect error, timeout (5 s connect / 15 s stall), or SHA-256 mismatch, delete `.tmp` and immediately fall back to the existing UDP `download` / `svc_xdownload` / `svc_pushdownload` queue with zero user-visible failure.

### 1.5 KPX Dedicated-Server Launcher Preference

- Update KPX's local dedicated-server launcher search order to prefer **`kpxded2.exe`** (Win32) / **`kpxded2`** (Linux) first, falling back cleanly to `kpded2_kpx(.exe)` and then `kpded2(.exe)` if absent.

---

## 2. Step 5a — Game-DLL Changes (`monkey-mod`, `kingpin-joybots`, `crash`)

All three game DLLs remain 100% backward-compatible with stock `kpded2` (every extension is feature-gated on `sv_features`).

### 2.1 One-Line Stale-Angle Fix in `m_bbox.c:45`

- **Bug (`monkey-mod/m_bbox.c:45`, `kingpin-joybots/m_bbox.c:45`):**
  ```c
  bbox_cnt = 0;
  AngleVectors (mdx_bbox[bbox_cnt]->s.angles, forward, right, up); /* BUG: stale angles from previous victim! */
  ```
- **Fix:**
  ```c
  bbox_cnt = 0;
  AngleVectors (targ->s.angles, forward, right, up);
  ```
- **Impact:** Eliminates rotated/inverted locational hitboxes (`dm_locational_damage 1`) whenever consecutive hits land on different targets facing different directions.

### 2.2 `GMF_KPX_ANTILAG_SCOPE` Explicit Weapon-Fire Rewind Scope (`g_weapon.c`, `g_main.c`)

- **Feature Bit:** `#define GMF_KPX_ANTILAG_SCOPE 0x1000` (defined in `game/game.h` and `server/sv_antilag_ext.h`).
- **Cross-DLL C ABI (`game/game.h` — Win32 `gamex86.dll` & Linux `gamei386.so`):**
  Because Win32 `gamex86.dll` cannot call unexported engine symbols directly, `kpxded2` appends `BeginFireScope` and `EndFireScope` right after `PmoveEx` on KPX's existing `GetGameAPIEx` `game_import_ex_t` (preserving exact `apiversion`/`struct_size`/`base`/`limits`/`PmoveEx` offsets so existing v4 `GetGameAPIEx` builds remain 100% binary-compatible):
  ```c
  typedef struct
  {
      int                 apiversion;
      int                 struct_size;
      game_import_t       base;
      kpx_game_limits_t   limits;
      void                (EXPORT *PmoveEx) (pmove_new_t *pmove, int origin32[3], int velocity32[3]);
      qboolean            (EXPORT *BeginFireScope) (edict_t *attacker, qboolean useping);
      void                (EXPORT *EndFireScope) (void);
  } game_import_ex_t;
  ```
  Game DLLs exporting `GetGameAPIEx` check `import->struct_size >= (int)(offsetof(game_import_ex_t, EndFireScope) + sizeof(void *))` (and `import->BeginFireScope && import->EndFireScope`) before caching the pointers, and inspect `sv_features & GMF_KPX_ANTILAG_SCOPE` before advertising `GMF_KPX_ANTILAG_SCOPE` in `g_features`.
- **Lifecycle Contract:**
  1. At `GetGameAPIEx` / `InitGame`, if `(sv_features & GMF_KPX_ANTILAG_SCOPE)` and the `struct_size` check passes, cache `import->BeginFireScope` / `import->EndFireScope` and advertise `GMF_KPX_ANTILAG_SCOPE` in `g_features`.
  2. In `fire_lead` / `fire_shotgun` (`g_weapon.c`), immediately before the hitscan `gi.trace` + `MDX_HitCheck` loop:
     - Call `gi_begin_fire_scope(self, false)`.
     - While inside the scope, **all** other linked players have their `(s.origin, s.angles, s.frame, mins, maxs)` rewound to the attacker's shot timestamp (with zero `SV_LinkEdict` calls), moving `SOLID_BSP` doors/lifts/trains are virtually rewound, and `SV_Trace` records `sv.antilag_lastclient` & `sv.antilag_lastdelta = live - virtual` on player hits (preserving them across `MDX_HitCheck` traces so `TE_BLOOD` shifts cleanly to the victim's live pose!).
     - `MDX_HitCheck(targ, ...)` reads the **rewound** `targ->s.origin`, `targ->s.angles`, and `targ->s.frame` directly, placing `mdx_bbox[]` in exact alignment with `tr.endpos`!
  3. **MANDATORY:** Call `gi_end_fire_scope()` **BEFORE** calling `T_Damage` / `killed` / `gi.linkentity` so knockback, death ragdolls, gibs, and entity relinks always execute on every player's true live position! (As a server-side fail-safe against early returns or `ERR_DROP`, `kpxded2` also auto-closes any open scope right after `ge->ClientThink`, after `ge->RunFrame`, and in `SV_Shutdown`.)
  4. **Backward Compatibility:** Unmodified v3/v4 game DLLs that do not set `GMF_KPX_ANTILAG_SCOPE` continue using `SV_Trace`'s per-trace virtual antilag (with `sv_thinking_client` preventing `MDX_HitCheck`'s victim-ping rewind bug).

### 2.3 Per-Map `SetLevelMode` P32 (2048) vs P33 (16384) `g_edicts` Sizing (`g_main.c`)

- **Cross-DLL C ABI (`game/game.h`):**
  Appended right after `client_pmove_ex_offset` on KPX's existing `game_export_ex_t` (`GAME_API_VERSION_KPX == 4`, guarded by `ge_ex->struct_size >= (int)(offsetof(game_export_ex_t, SetLevelMode) + sizeof(void *))` so existing v4 `GetGameAPIEx` DLLs remain 100% binary-compatible):
  ```c
  typedef struct
  {
      int                 apiversion;
      int                 struct_size;
      game_export_t       base;
      unsigned int        kpx_flags;
      int                 client_pmove_ex_offset;
      void                (EXPORT *SetLevelMode) (qboolean kpx_level_active, const kpx_game_limits_t *limits);
  } game_export_ex_t;
  ```
- When `kpxded2` invokes `ge_ex->SetLevelMode(kpx_level_active, limits)` before `SpawnEntities`:
  - `kpx_level_active == false` (P32 standard map): allocate `g_edicts` for `limits->max_edicts` (**`2048`** edicts, `~2.4 MB` instead of `~20 MB`), keeping idle/P32 servers under `10–16 MB` PSS across a 12-server VPS fleet.
  - `kpx_level_active == true` (P33 KPX extended map): allocate `g_edicts` for `limits->max_edicts` (**`16384`** edicts, `globals.max_edicts = 16384`).
- Never retain stale `edict_t *` pointers across `SetLevelMode` / `SpawnEntities` transitions.

---

## 3. Step 5b / Phase D Roadmap — `libkpnp` (KPNP v1) Alignment

Aligned with `kp-community/kp-network-protocol` (`libkpnp`) and SilentDuck's upstream feedback:

1. **Frozen KPNP v1 Adoption via `sv_codec_kpnp.c`:**
   - Adopt `libkpnp` cleanly behind `sv_codec_t` once KP-RFC 0003 v1 freezes (or behind opt-in `sv_kpnp 1` once a draft-revision handshake guard prevents silent wire mismatches between rolling drafts).
   - Zero-cost bypass when `active_kpnp_clients == 0`, releasing per-connection state immediately on disconnect / `g_idle 1`.
   - **Note on `kpnp_arena`:** `libkpnp`'s `kpnp_arena` is already lazy-allocated per demand — **no arena-allocation PR is needed** upstream!
2. **Upstream `kpnp_compressor` PR (Evidence-Gated):**
   - Before proposing a `kpnp_compressor` callback port (`KP_ZSTD_1`, hooked prior to `kpnp_snapenc_parts` MTU splitting and Stream 1 `FILEDATA` framing), capture real **24–32 player @ 40 Hz combat** wire-size and packet-split evidence using `kpxded2`'s headless benchmark harness (`bench_suite.py`) and contribute the capture to `tools/kpnp_lab.py` so any compression hook PR is backed by concrete busy-server telemetry rather than synthetic single-client numbers.
3. **KPX Named Extensions over KPNP (Zero Squatting, `KPX_*` Namespace):**
   - **`KPX_SUBTICK_V1`:** Extends `kp.usercmd` with `KPX_render_frame`, `KPX_render_lerp` (q12), `KPX_subtick_frac`, `KPX_fire_pitch`, and `KPX_fire_yaw`, feeding exact client shot-time and aim angles directly into `AntiLagExt_BeginFireScope`.
   - **`KPX_PRED_V1`:** Uses KPNP's native `form=1` exact binary32 floats for `pm.origin` / `pm.velocity` plus `KPX_pm_rules` (`pm_rules_mask`), `KPX_ground_ent`, and `KPX_base_vel.{x,y,z}` on `kp.player`, combined with KPNP's native `SNAP.input` ack and `EVENT.cmd` dedup for zero-error prediction at any tickrate.
   - **Sideband & Mirror Bridge:** Map KPX `\x7Fp` (`opts`/`itm`/`rgt`/`vote`/`httpdl`) onto typed KPNP `EVENT`/`CEVENT`/`TABLEDEF` classes while keeping KPNP's strict stuffed-text allowlist intact, and support both `KP_DRAFT_HASHFETCH_1` (SHA-256 CDN) and path-based HTTP FastDL (`sv_downloadurl`) with automatic Stream 1 fallback.
