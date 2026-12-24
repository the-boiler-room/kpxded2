# KPX Client Error-Resilience Specification (Step 6 Companion)

**Target Consumer:** KPX Client session (`5f218962-4524-4163-8fed-55ab9182f98a`, `C:\Repos\kpx\deps\kingpin\src\engine\`)  
**Companion Server Change:** `kpxded2` Phase C Step 6 (`server/sv_watchdog.{h,c}`, `server/sv_watchdog_{win,linux}.c`)  
**Status:** Ready for KPX client implementation

---

## 1. Motivation & Server-Side Contract

With `kpxded2 --watchdog` / `--fleet` active on the server:

- **Tier A (`ERR_DROP` clean reload)** and **`--fleet` hot-reloads (`when_empty` / `immediate`)** broadcast `svc_reconnect` (`SV_Shutdown(..., true, false)`) before reloading the map or recycling the worker (`exit(42)` -> `0 ms` respawn).
- **Tier C (real `SIGSEGV` / access violation)** captures an out-of-process crash dump and respawns a pristine server worker on the exact same UDP port in **< 1 second** (200 ms initial backoff + map load).

On stock Kingpin / current KPX client, a brief server respawn or a single corrupted unreliable packet kicks the player back to the main menu/console—and a client-side fullscreen crash can leave `ClipCursor` / `ChangeDisplaySettings` locked. The five targeted client changes below close those gaps without altering any wire protocol compatibility with stock 1.21 servers.

---

## 2. Seamless Auto-Reconnect Banner & Backoff

### Verified Source Locations
- `client/cl_parse.c:2654` (`svc_reconnect` handler)
- `client/cl_main.c:1303-1315` (`CL_Reconnect_f`), `:3277`, `:3612` (`connect` -> `getchallenge` + `status`)

### Required Behavior
1. Add cvars:
   - `cl_autoreconnect` (default `"1"`, archived): enables automatic reconnect retries on `svc_reconnect` or sudden server timeout during a live match.
   - `cl_autoreconnect_max` (default `"3"`): maximum retry attempts (`2 s`, `4 s`, `6 s` backoff schedule).
2. When `svc_reconnect` arrives (`cl_parse.c:2654`) and `cl_autoreconnect->value`:
   - Transition to a non-fatal `ca_connecting` retry state instead of immediately dropping to an empty console if the first `getchallenge` times out while the server finishes respawning.
   - Schedule retries at **+2 s, +4 s, +6 s** (3 attempts total).
3. Draw a clean centered HUD / loading overlay during backoff:
   - `"Server restarting — reconnecting in %ds (attempt %d/%d, press ESC to cancel)..."`
4. Cancellation invariants:
   - Pressing `K_ESCAPE`, executing `disconnect`, or issuing a manual `connect <new_addr>` immediately clears the retry state and cancels all pending attempts.
   - Do **not** auto-reconnect after an explicit server kick/ban (`svc_disconnect` with kick reason) or client-initiated `disconnect`.

---

## 3. Downgrade Recoverable Unreliable Drops Instead of `ERR_DROP`

A single corrupted UDP frame or misbehaving Game DLL sound/direction byte should never boot a player out of an active match. Replace fatal `Com_Error(ERR_DROP, ...)` calls in unreliable parse paths with safe clamping/discarding plus rate-limited `KPLOG` warnings:

| Source Location | Current Behavior | Required Change |
|---|---|---|
| `client/cl_parse.c:2483, 2503` (`CL_ParseStartSoundPacket`) | `ent >= MAX_EDICTS` or `sound_num >= MAX_SOUNDS` calls `Com_Error(ERR_DROP, ...)` | Finish consuming the packet's fixed sound fields (preserving stream alignment), drop the invalid sound event, and log a rate-limited `KPLOG` warning (max 1 per 5 s). |
| `qcommon/common.c:725-731` (`MSG_ReadDir`) | `b >= NUMVERTEXNORMALS` (`162`) calls `Com_Error(ERR_DROP, "MSG_ReadDir: out of range")` | Clamp to `vec3_origin` (or `bytedirs[0]`), record a rate-limited `KPLOG` warning, and return normally so the remaining entity/temp-entity frame parses cleanly. |
| `client/cl_parse.c:2553-2558` (`svc_cpacket`) | Zlib `inflate()` error calls `Com_Error(ERR_DROP, ...)` | Discard the corrupted compressed payload, emit a `KPLOG` warning, and **once per connection** send reliable `cmd \177p cmp 0\n` to ask the server to disable packet compression for the remainder of the session so play continues uninterrupted. Only escalate to `ERR_DROP` if framing itself is unrecoverable (`msg->readcount > msg->cursize`). |

---

## 4. Win32 Fullscreen Crash Unlock

### Verified Source Location
- `win32/sys_crash.c:170-216` (`Sys_CrashReport`, `Sys_CrashFilter` at line `202`)

### Problem
If the KPX client crashes while running in exclusive fullscreen mode, `Sys_CrashFilter` generates a crash report and returns `EXCEPTION_CONTINUE_SEARCH` while Windows still holds the overridden display resolution, cursor clip rectangle, hidden cursor, and disabled Alt+Tab hook.

### Required Change
At the very start of `Sys_CrashFilter` (before writing crash reports or displaying any error UI), run a guarded display/input unlock sequence:
```c
static void Sys_CrashUnlockDisplay (void)
{
	ClipCursor (NULL);
	ShowCursor (TRUE);
	ChangeDisplaySettingsA (NULL, 0);
	WIN_EnableAltTab ();
}
```
- Protect `Sys_CrashUnlockDisplay()` with a re-entrancy guard (`InterlockedExchange`) and an inner `__try / __except(EXCEPTION_EXECUTE_HANDLER)` so a fault inside a broken GPU driver can never abort the subsequent crash report / minidump write.
- Keep crash dump retention capped at **20** files in `kpx_crash/` (pruning oldest files on startup or before writing).

---

## 5. Linux Client Crash Handler Parity

### Target File
- NEW `linux/sys_crash.c` (hooked from `linux/sys_linux.c` early startup, mirroring `kpxded2`'s `server/sv_watchdog_linux.c` Tier C handler).

### Required Design (Strictly Async-Signal-Safe)
1. Allocate a static 64 KiB alternate signal stack (`static unsigned char kpx_sigstack[65536];`) and register it via `sigaltstack(&ss, NULL)` so stack overflows still produce a complete crash report.
2. Register `SA_SIGINFO | SA_ONSTACK | SA_RESETHAND` handlers for `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL`, and `SIGABRT`. Before installing the handlers (at normal startup, outside signal context), call a 1-line warm-up `{ void *warm[2]; (void)backtrace(warm, 2); }` so glibc pre-loads `libgcc_s.so.1` and never calls `dlopen()` / `malloc()` inside a heap-corrupted crash handler.
3. Inside the signal handler, use **ONLY** async-signal-safe syscalls (`open`, `write`, `read`, `close`, `mkdir`, `getpid`, `backtrace`, `backtrace_symbols_fd`, `_exit`)—**zero** `malloc`, `free`, `snprintf`, `fprintf`, or `syslog` calls:
   - Write `kpx_crash/kpx-client-sig<N>-<pid>.txt`.
   - Record signal number, `si->si_addr`, x86 registers (`REG_EIP`, `REG_ESP`, `REG_EBP` from `ucontext_t`), the last 64 lines of the static `KPLOG` ring buffer, `backtrace_symbols_fd()` frames, and `/proc/self/maps`.
   - Exit immediately via `_exit(128 + (sig & 0x7f))` (no `siglongjmp` continuation).
4. On clean startup, prune `kpx_crash/kpx-client-*` down to the newest **20** files.

---

## 6. Client `Netchan_Process` Fragment Reassembly Hardening

### Verified Source Location
- `qcommon/net_chan.c:564-608` (`Netchan_Process` KPX fragmented message reassembly)

### Required Guards
1. **Header bounds check before reading:**
   Verify `msg->readcount + 6 <= msg->cursize` (or exact fragment header size) **before** calling `MSG_ReadShort` / `MSG_ReadLong` on fragment metadata so truncated packets cannot trigger `MSG_Read*` overreads.
2. **Overflow-safe offset/length validation:**
   Replace `frag_off + (unsigned)frag_len > (unsigned)chan->kpx_max_msglen` with overflow-proof subtraction:
   ```c
   unsigned max_len = (unsigned)chan->kpx_max_msglen;
   if (frag_len <= 0 || msg->readcount + frag_len > msg->cursize
       || frag_off > max_len || (unsigned)frag_len > max_len - frag_off)
   {
       /* discard malformed fragment, reset partial reassembly */
       chan->kpx_frag_recv_seq = 0;
       chan->kpx_frag_recv_len = 0;
       return false;
   }
   ```
3. **Fragment count cap & stale-reassembly timeout:**
   - Track a fragment counter per reassembly and reject/reset any fragmented message exceeding **64 fragments** (`kpx_frag_recv_count > 64`).
   - Record `kpx_frag_start_ms` when fragment 0 arrives; if a partial reassembly remains incomplete for **> 5000 ms** (`curtime - chan->kpx_frag_start_ms > 5000`), automatically discard it and reset `chan->kpx_frag_recv_seq = 0; chan->kpx_frag_recv_len = 0;` so packet loss across a server reload/restart cannot wedge subsequent fragmented frames.

---

## 7. Verification Checklist (KPX Client + `kpxded2 --watchdog`)

1. **Live Tier A reload:** Connect KPX client to `kpded2 --watchdog +set wd_allow_test_fault 1`, run `rcon <pw> wd_test_fault errdrop`, and verify the client displays the reconnect banner and re-enters the map automatically without dropping to the menu.
2. **Live Tier C respawn:** Run `rcon <pw> wd_test_fault segv`; verify `kpxded2` respawns in `< 1 s` and the KPX client reconnects cleanly on attempt 1 (`2 s` backoff) — and that pressing `ESC` during the countdown cancels cleanly.
3. **Fault-injection unit tests:** Feed out-of-range `svc_startsound`, `MSG_ReadDir` byte `255`, corrupted `svc_cpacket` zlib bytes, truncated 3-byte fragment header, `frag_off = 0xFFFF / frag_len = 0x0010`, and 65-fragment sequence into `CL_ParseServerMessage` / `Netchan_Process`; assert **0 `ERR_DROP` disconnects** and **0 out-of-bounds reads**.
4. **Crash UX check:** Trigger a test crash in Win32 fullscreen (`Sys_CrashFilter`) and verify desktop resolution + cursor unlock immediately while `.dmp`/`.txt` are saved; trigger `SIGSEGV` on Linux client and verify `kpx_crash/kpx-client-sig11-*.txt` contains EIP, backtrace, `/proc/self/maps`, and `KPLOG` tail.
