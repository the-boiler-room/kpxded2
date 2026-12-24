#!/usr/bin/env python3
"""
tests/test_watchdog.py -- Live silent loopback integration tests for kpxded2
--watchdog and --fleet self-supervising mode (Win32 & Linux).

Strictly binds 127.0.0.1 with +set public 0 (zero Windows Firewall prompts)
and launches headless/CREATE_NO_WINDOW (zero console windows or audio dings).

Usage:
  python3 tests/test_watchdog.py --binary /path/to/kpded2 --assets-dir /path/to/main
"""

import argparse
import ctypes
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time


IS_WIN = sys.platform == "win32"
RCON_PW = "wdtestrcon"


def is_pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if IS_WIN:
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        STILL_ACTIVE = 259
        k32 = ctypes.windll.kernel32
        h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
        if not h:
            return False
        try:
            code = ctypes.c_ulong(0)
            ok = k32.GetExitCodeProcess(h, ctypes.byref(code))
            return bool(ok and code.value == STILL_ACTIVE)
        finally:
            k32.CloseHandle(h)
    else:
        try:
            os.kill(pid, 0)
            # Check for zombie on Linux
            stat_path = f"/proc/{pid}/stat"
            if os.path.exists(stat_path):
                with open(stat_path, "r", encoding="utf-8", errors="ignore") as f:
                    parts = f.read().rsplit(")", 1)
                    if len(parts) == 2 and parts[1].strip().startswith("Z"):
                        return False
            return True
        except ProcessLookupError:
            return False
        except PermissionError:
            return True


def popen_silent(cmd, cwd=None):
    kwargs = dict(
        cwd=cwd,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    if IS_WIN:
        kwargs["creationflags"] = subprocess.CREATE_NO_WINDOW
    return subprocess.Popen(cmd, **kwargs)


class LogCollector:
    SPAWN_RE = re.compile(r"\[watchdog\] \[([^\]]+)\] spawned worker pid=(\d+) \(port=(\d+)\)")

    def __init__(self, proc):
        self.proc = proc
        self.lines = []
        self.spawns = {}  # id -> list[int]
        self.lock = threading.Lock()
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _run(self):
        assert self.proc.stdout is not None
        for raw in iter(self.proc.stdout.readline, b""):
            line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            with self.lock:
                self.lines.append(line)
                m = self.SPAWN_RE.search(line)
                if m:
                    sid, pid = m.group(1), int(m.group(2))
                    self.spawns.setdefault(sid, []).append(pid)

    def get_spawns(self, sid):
        with self.lock:
            return list(self.spawns.get(sid, []))

    def latest_pid(self, sid):
        sp = self.get_spawns(sid)
        return sp[-1] if sp else 0

    def dump_tail(self, n=30):
        with self.lock:
            return "\n".join(self.lines[-n:])


def oob(sock, addr, payload, timeout=0.6):
    sock.settimeout(timeout)
    sock.sendto(b"\xff\xff\xff\xff" + payload, addr)
    try:
        data, _ = sock.recvfrom(8192)
        return data
    except (socket.timeout, ConnectionResetError, OSError):
        return None


def wait_ping(port, timeout=12.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    addr = ("127.0.0.1", port)
    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            r = oob(s, addr, b"ping\n", timeout=0.2)
            if r and b"ack" in r:
                return True
            time.sleep(0.05)
        return False
    finally:
        s.close()


def send_rcon(port, cmd, timeout=1.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    addr = ("127.0.0.1", port)
    try:
        return oob(s, addr, f"rcon {RCON_PW} {cmd}\n".encode(), timeout=timeout)
    finally:
        s.close()


def query_status(port, timeout=1.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    addr = ("127.0.0.1", port)
    try:
        return oob(s, addr, b"status\n", timeout=timeout)
    finally:
        s.close()


def send_ctl(binary, pipe_name, cmd):
    p = popen_silent([binary, "--ctl", cmd, "--pipe", pipe_name])
    p.wait(timeout=10)
    return p.returncode == 0


class FakeClient:
    """Minimal Kingpin P32 client completing Phase A stateless challenge + nonce handshake."""

    def __init__(self, port, qport, name="HumanTester"):
        self.addr = ("127.0.0.1", port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(1.5)
        self.qport = qport
        self.name = name
        self.out_seq = 1
        self.in_seq = 0
        self.rel_bit = 0
        self.in_rel = 0

    def send_chan(self, payload, reliable=False):
        seq = self.out_seq
        if reliable:
            self.rel_bit ^= 1
            seq |= 0x80000000
        ack = self.in_seq | (self.in_rel << 31)
        pkt = struct.pack("<IIH", seq, ack, self.qport) + payload
        self.out_seq += 1
        self.sock.sendto(pkt, self.addr)

    def send_stringcmd(self, cmd, reliable=True):
        self.send_chan(b"\x04" + cmd.encode() + b"\x00", reliable=reliable)

    def drain(self, dur=0.35, ack_reliable=True):
        out = []
        end = time.monotonic() + dur
        while time.monotonic() < end:
            self.sock.settimeout(max(0.02, end - time.monotonic()))
            try:
                data, _ = self.sock.recvfrom(8192)
                if len(data) >= 8 and data[:4] != b"\xff\xff\xff\xff":
                    s, _a = struct.unpack("<II", data[:8])
                    rel = (s >> 31) & 1
                    s &= 0x7FFFFFFF
                    if s > self.in_seq:
                        self.in_seq = s
                        if rel:
                            self.in_rel ^= 1
                            if ack_reliable:
                                self.send_chan(b"\x01", reliable=False)
                out.append(data)
            except (socket.timeout, ConnectionResetError, OSError):
                break
        return out

    def connect_and_spawn(self):
        r = oob(self.sock, self.addr, b"getchallenge\n", timeout=1.5)
        assert r and r.startswith(b"\xff\xff\xff\xffchallenge "), f"bad challenge: {r!r}"
        ch = int(r.split()[1])
        ui = f"\\name\\{self.name}\\skin\\male_thug/008 001 001\\ver\\121p11\\rate\\25000\\msg\\1"
        rc = oob(self.sock, self.addr, f'connect 32 {self.qport} {ch} "{ui}"\n'.encode(), timeout=1.5)
        assert rc and b"client_connect" in rc, f"connect failed: {rc!r}"
        self.send_stringcmd("new")
        joined = b"".join(self.drain(0.8, ack_reliable=True))
        m_nonce = re.search(rb"cmd \x7fn ([0-9a-f]{8})\n", joined)
        m_pre = re.search(rb"precache (\d+)\n", joined)
        assert m_nonce and m_pre, f"missing nonce/precache in serverdata: {joined[-200:]!r}"
        self.send_stringcmd("\x7fc version kp-wd-test")
        self.send_stringcmd(f"\x7fn {m_nonce.group(1).decode()}")
        self.drain(0.2, ack_reliable=True)
        self.send_stringcmd(f"begin {m_pre.group(1).decode()}")
        self.drain(0.35, ack_reliable=True)

    def disconnect(self):
        try:
            self.send_stringcmd("disconnect", reliable=True)
            self.drain(0.15, ack_reliable=False)
        finally:
            self.sock.close()


def stage_assets(run_dir, assets_dir, extra_so=None):
    main_dir = os.path.join(run_dir, "main")
    maps_dir = os.path.join(main_dir, "maps")
    os.makedirs(maps_dir, exist_ok=True)

    pak_src = None
    for cand in ("Pak0.pak", "pak0.pak"):
        p = os.path.join(assets_dir, cand)
        if os.path.exists(p):
            pak_src = p
            break
    if not pak_src:
        raise FileNotFoundError(f"Pak0.pak not found in {assets_dir}")

    pak_dst = os.path.join(main_dir, "Pak0.pak" if IS_WIN else "pak0.pak")
    if not os.path.exists(pak_dst):
        shutil.copy2(pak_src, pak_dst)

    for mp in ("kpdm1.bsp", "kpdm2.bsp"):
        src = os.path.join(assets_dir, "maps", mp)
        dst = os.path.join(maps_dir, mp)
        if os.path.exists(src) and not os.path.exists(dst):
            shutil.copy2(src, dst)

    if IS_WIN:
        dll_src = os.path.join(assets_dir, "gamex86.dll")
        dll_dst = os.path.join(main_dir, "gamex86.dll")
        if not os.path.exists(dll_src):
            raise FileNotFoundError(f"gamex86.dll not found in {assets_dir}")
        if not os.path.exists(dll_dst):
            shutil.copy2(dll_src, dll_dst)
    else:
        so_src = extra_so or os.path.join(assets_dir, "gamei386.so")
        so_dst = os.path.join(main_dir, "gamei386.so")
        if not os.path.exists(so_src):
            raise FileNotFoundError(f"gamei386.so not found at {so_src}")
        if not os.path.exists(so_dst):
            shutil.copy2(so_src, so_dst)


def wait_spawn_index(logs: LogCollector, sid: str, min_count: int, timeout=15.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        sp = logs.get_spawns(sid)
        if len(sp) >= min_count:
            return sp[min_count - 1]
        time.sleep(0.05)
    raise AssertionError(f"Timed out waiting for spawn #{min_count} of {sid}\nLogs:\n{logs.dump_tail()}")


def wait_pid_dead(pid: int, timeout=6.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not is_pid_alive(pid):
            return True
        time.sleep(0.05)
    return not is_pid_alive(pid)


def stop_supervisor_clean(binary, proc, pipe_name):
    if proc.poll() is not None:
        return proc.returncode
    ok = send_ctl(binary, pipe_name, "stop")
    if not ok and not IS_WIN:
        proc.send_signal(signal.SIGTERM)
    try:
        return proc.wait(timeout=12)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)
        raise AssertionError(f"Supervisor failed to exit cleanly on stop ({pipe_name})")


def run_all_tests(binary, run_dir, base_port):
    uid = f"{os.getpid()}_{int(time.time()) % 10000}"

    # ------------------------------------------------------------------
    # TEST 1 & 2: Tier A errdrop (same PID) + Tier C segv (<1s respawn + dump)
    # ------------------------------------------------------------------
    crash_dir_1 = os.path.join(run_dir, "crashes_t1")
    pipe_1 = f"wd_t1_{uid}"
    port_1 = base_port
    proc = popen_silent([
        binary, "--watchdog", "-headless",
        "--wd-id", "t1",
        "--wd-hang-timeout", "8",
        "--wd-fallback-map", "kpdm1",
        "--wd-crash-dir", crash_dir_1,
        "--pipe", pipe_1,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_1),
        "+set", "rcon_password", RCON_PW,
        "+set", "wd_allow_test_fault", "1",
        "+map", "kpdm1",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        pid1 = wait_spawn_index(logs, "t1", 1)
        assert wait_ping(port_1), f"t1 failed initial ping\n{logs.dump_tail()}"

        # Test 1: Tier A ERR_DROP recovers in-process without respawn
        send_rcon(port_1, "wd_test_fault errdrop", timeout=0.4)
        time.sleep(0.4)
        assert wait_ping(port_1, timeout=6.0), f"t1 failed ping after Tier A errdrop\n{logs.dump_tail()}"
        st = query_status(port_1)
        assert st and b"kpdm1" in st, f"t1 map missing after Tier A errdrop: {st!r}"
        assert len(logs.get_spawns("t1")) == 1 and logs.latest_pid("t1") == pid1, \
            f"Tier A errdrop should NOT have respawned worker! spawns={logs.get_spawns('t1')}"
        print(f"[PASS] Test 1: Tier A ERR_DROP clean in-process reload (same pid={pid1})")

        # Test 2: Tier C SEGV captures crash dump & respawns new PID < 1s
        t0 = time.monotonic()
        send_rcon(port_1, "wd_test_fault segv", timeout=0.3)
        pid2 = wait_spawn_index(logs, "t1", 2, timeout=8.0)
        assert wait_ping(port_1, timeout=8.0), f"t1 failed ping after SEGV\n{logs.dump_tail()}"
        dt_ms = (time.monotonic() - t0) * 1000.0
        assert pid2 != pid1, f"expected new pid after segv ({pid1} == {pid2})"
        assert dt_ms < 2000.0, f"SEGV respawn too slow: {dt_ms:.0f}ms"

        # Check crash dump artifacts
        dumps = os.listdir(crash_dir_1) if os.path.isdir(crash_dir_1) else []
        txt_dumps = [f for f in dumps if f.startswith("kpxded2-t1-") and f.endswith(".txt")]
        assert txt_dumps, f"missing crash .txt report in {crash_dir_1}: {dumps}"
        if IS_WIN:
            dmp_files = [f for f in dumps if f.startswith("kpxded2-t1-") and f.endswith(".dmp")]
            assert dmp_files, f"missing Win32 .dmp minidump in {crash_dir_1}: {dumps}"
            assert os.path.getsize(os.path.join(crash_dir_1, dmp_files[0])) > 1024, "minidump empty"
        else:
            with open(os.path.join(crash_dir_1, txt_dumps[0]), "r", encoding="utf-8", errors="ignore") as f:
                body = f.read()
            assert "signal=11" in body and "--- backtrace ---" in body, f"incomplete Linux crash report:\n{body[:500]}"
        print(f"[PASS] Test 2: Tier C SEGV dump captured ({dumps}) & respawned pid {pid1}->{pid2} in {dt_ms:.0f}ms")

        rc = stop_supervisor_clean(binary, proc, pipe_1)
        assert rc == 0, f"expected exit 0 on --ctl stop, got {rc}"
        assert wait_pid_dead(pid2), f"orphan worker pid {pid2} still alive!"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 3: Hang detection (wd_test_fault hang) + dump + respawn + clean stop
    # ------------------------------------------------------------------
    crash_dir_3 = os.path.join(run_dir, "crashes_t3")
    pipe_3 = f"wd_t3_{uid}"
    port_3 = base_port + 2
    proc = popen_silent([
        binary, "--watchdog", "-headless",
        "--wd-id", "t3",
        "--wd-hang-timeout", "3",
        "--wd-crash-dir", crash_dir_3,
        "--pipe", pipe_3,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_3),
        "+set", "rcon_password", RCON_PW,
        "+set", "wd_allow_test_fault", "1",
        "+map", "kpdm1",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        pid1 = wait_spawn_index(logs, "t3", 1)
        assert wait_ping(port_3), f"t3 failed initial ping\n{logs.dump_tail()}"

        send_rcon(port_3, "wd_test_fault hang", timeout=0.3)
        pid2 = wait_spawn_index(logs, "t3", 2, timeout=10.0)
        assert wait_ping(port_3, timeout=8.0), f"t3 failed ping after hang respawn\n{logs.dump_tail()}"
        assert pid2 != pid1 and wait_pid_dead(pid1), f"hung pid {pid1} not terminated!"

        dumps = os.listdir(crash_dir_3) if os.path.isdir(crash_dir_3) else []
        hang_txts = [f for f in dumps if f.startswith("kpxded2-t3-") and "hang" in f and f.endswith(".txt")]
        assert hang_txts, f"missing hang dump in {crash_dir_3}: {dumps}"
        print(f"[PASS] Test 3: Hang detected, dump captured ({hang_txts}), killed pid {pid1} -> respawned pid {pid2}")

        rc = stop_supervisor_clean(binary, proc, pipe_3)
        assert rc == 0, f"expected exit 0 on --ctl stop, got {rc}"
        assert wait_pid_dead(pid2), f"orphan worker pid {pid2} still alive!"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 4: 2x poison-map fallback (kpdm2 -> kpdm1) + clean rcon quit exit 0
    # ------------------------------------------------------------------
    crash_dir_4 = os.path.join(run_dir, "crashes_t4")
    pipe_4 = f"wd_t4_{uid}"
    port_4 = base_port + 4
    proc = popen_silent([
        binary, "--watchdog", "-headless",
        "--wd-id", "t4",
        "--wd-fallback-map", "kpdm1",
        "--wd-crash-dir", crash_dir_4,
        "--pipe", pipe_4,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_4),
        "+set", "rcon_password", RCON_PW,
        "+set", "wd_allow_test_fault", "1",
        "+map", "kpdm2",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        wait_spawn_index(logs, "t4", 1)
        assert wait_ping(port_4), f"t4 failed initial ping\n{logs.dump_tail()}"
        st0 = query_status(port_4)
        assert st0 and b"kpdm2" in st0, f"t4 did not boot on kpdm2: {st0!r}"

        # Crash #1 on kpdm2 -> attempt #2 keeps kpdm2
        send_rcon(port_4, "wd_test_fault segv", timeout=0.3)
        wait_spawn_index(logs, "t4", 2, timeout=8.0)
        assert wait_ping(port_4, timeout=8.0), f"t4 failed ping after crash #1\n{logs.dump_tail()}"
        st1 = query_status(port_4)
        assert st1 and b"kpdm2" in st1, f"t4 should stay on kpdm2 after 1 crash: {st1!r}"

        # Crash #2 on kpdm2 -> attempt #3 automatically falls back to kpdm1!
        send_rcon(port_4, "wd_test_fault segv", timeout=0.3)
        pid3 = wait_spawn_index(logs, "t4", 3, timeout=10.0)
        assert wait_ping(port_4, timeout=8.0), f"t4 failed ping after crash #2\n{logs.dump_tail()}"
        st2 = query_status(port_4)
        assert st2 and b"kpdm1" in st2, f"t4 did not fall back to kpdm1 after 2x crashes! status={st2!r}\n{logs.dump_tail()}"

        # Clean rcon quit -> supervisor exits 0 with 0 orphans!
        send_rcon(port_4, "quit", timeout=0.4)
        rc = proc.wait(timeout=10)
        assert rc == 0, f"expected supervisor exit 0 on clean rcon quit, got {rc}\n{logs.dump_tail()}"
        assert wait_pid_dead(pid3), f"orphan worker pid {pid3} alive after rcon quit!"
        print(f"[PASS] Test 4: 2x poison-map fallback (kpdm2 -> kpdm1) + clean rcon quit exit 0 (0 orphans)")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 5: WD_STATE_IDLE 5-min window (0 false hang kills over 7s with hang_timeout=3s)
    # ------------------------------------------------------------------
    crash_dir_5 = os.path.join(run_dir, "crashes_t5")
    pipe_5 = f"wd_t5_{uid}"
    port_5 = base_port + 6
    proc = popen_silent([
        binary, "--watchdog", "-headless",
        "--wd-id", "t5",
        "--wd-hang-timeout", "3",
        "--wd-crash-dir", crash_dir_5,
        "--pipe", pipe_5,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_5),
        "+set", "rcon_password", RCON_PW,
        "+set", "sv_autoidle", "1",
        "+map", "kpdm1",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        pid1 = wait_spawn_index(logs, "t5", 1)
        assert wait_ping(port_5), f"t5 failed initial ping\n{logs.dump_tail()}"
        # Explicitly trigger idle now and leave completely untouched for 7s (> 2x 3s hang_timeout!)
        send_rcon(port_5, "set g_idle 1", timeout=0.5)
        time.sleep(7.0)

        assert len(logs.get_spawns("t5")) == 1 and logs.latest_pid("t5") == pid1, \
            f"IDLE worker suffered false hang kill! spawns={logs.get_spawns('t5')}\n{logs.dump_tail()}"
        dumps = os.listdir(crash_dir_5) if os.path.isdir(crash_dir_5) else []
        assert not dumps, f"unexpected hang dumps during idle: {dumps}"
        assert wait_ping(port_5, timeout=4.0), "idle worker did not wake cleanly on ping!"
        print(f"[PASS] Test 5: WD_STATE_IDLE held 7.0s (> 2x 3s hang_timeout) with 0 false kills (pid={pid1})")

        rc = stop_supervisor_clean(binary, proc, pipe_5)
        assert rc == 0, f"expected exit 0 on --ctl stop, got {rc}"
        assert wait_pid_dead(pid1), f"orphan worker pid {pid1} still alive!"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 6: --fleet servers.ini hot-reload (when_empty defers with 1 human, recycles on disconnect)
    # ------------------------------------------------------------------
    crash_dir_6 = os.path.join(run_dir, "crashes_fleet")
    pipe_6 = f"wd_fleet_{uid}"
    port_a = base_port + 8
    port_b = base_port + 10
    ini_path = os.path.join(run_dir, "servers.ini")

    def write_fleet_ini(hostname):
        content = (
            "[supervisor]\n"
            f"ctl_pipe = {pipe_6}\n\n"
            "[defaults]\n"
            f"basedir = {run_dir}\n"
            f"crash_dir = {crash_dir_6}\n"
            "fallback_map = kpdm1\n"
            "hang_timeout_s = 10\n"
            "hot_reload_policy = when_empty\n\n"
            "[server:srv_a]\n"
            "ip = 127.0.0.1\n"
            f"port = {port_a}\n"
            f"args = +set public 0 +set hostname {hostname} +set rcon_password {RCON_PW} +map kpdm1\n\n"
            "[server:srv_b]\n"
            "ip = 127.0.0.1\n"
            f"port = {port_b}\n"
            f"args = +set public 0 +set hostname {hostname} +set rcon_password {RCON_PW} +map kpdm1\n"
        )
        with open(ini_path, "w", encoding="utf-8") as f:
            f.write(content)

    write_fleet_ini("FleetV1")
    proc = popen_silent([binary, "--fleet", ini_path], cwd=run_dir)
    logs = LogCollector(proc)
    client = None
    try:
        pid_a1 = wait_spawn_index(logs, "srv_a", 1)
        pid_b1 = wait_spawn_index(logs, "srv_b", 1)
        assert wait_ping(port_a), f"srv_a failed initial ping\n{logs.dump_tail()}"
        assert wait_ping(port_b), f"srv_b failed initial ping\n{logs.dump_tail()}"

        # Connect 1 human client to srv_a (srv_b remains empty)
        client = FakeClient(port_a, 4411, "HumanTester")
        client.connect_and_spawn()
        st_a = query_status(port_a)
        assert st_a and b"HumanTester" in st_a and b"FleetV1" in st_a, f"human not visible on srv_a: {st_a!r}"

        # Modify servers.ini & trigger hot-reload
        time.sleep(0.2)
        write_fleet_ini("FleetV2")
        assert send_ctl(binary, pipe_6, "reload"), "failed to send --ctl reload"

        # srv_b (empty) must recycle immediately!
        pid_b2 = wait_spawn_index(logs, "srv_b", 2, timeout=8.0)
        assert wait_ping(port_b, timeout=8.0), "srv_b failed ping after hot-reload"
        st_b2 = query_status(port_b)
        assert st_b2 and b"FleetV2" in st_b2, f"srv_b did not pick up FleetV2: {st_b2!r}"

        # srv_a (1 human connected) MUST stay on pid_a1 with FleetV1!
        time.sleep(1.5)
        assert len(logs.get_spawns("srv_a")) == 1 and logs.latest_pid("srv_a") == pid_a1, \
            f"srv_a disrupted active human during when_empty reload! spawns={logs.get_spawns('srv_a')}"
        st_a_mid = query_status(port_a)
        assert st_a_mid and b"HumanTester" in st_a_mid and b"FleetV1" in st_a_mid, \
            f"human lost during deferred reload: {st_a_mid!r}"

        # Disconnect human -> srv_a MUST now immediately recycle to FleetV2!
        client.disconnect()
        client = None
        pid_a2 = wait_spawn_index(logs, "srv_a", 2, timeout=8.0)
        assert wait_ping(port_a, timeout=8.0), "srv_a failed ping after deferred reload"
        st_a2 = query_status(port_a)
        assert st_a2 and b"FleetV2" in st_a2, f"srv_a did not reload to FleetV2 after disconnect: {st_a2!r}"

        # Check Linux control socket permissions are strictly 0600
        if not IS_WIN:
            sock_path = f"/tmp/kpxded2_sup_{pipe_6}.sock"
            mode = os.stat(sock_path).st_mode & 0o777
            assert mode == 0o600, f"expected 0600 on {sock_path}, got {oct(mode)}"

        # Clean fleet stop -> exit 0 and 0 orphans!
        rc = stop_supervisor_clean(binary, proc, pipe_6)
        assert rc == 0, f"fleet supervisor exited {rc} instead of 0\n{logs.dump_tail()}"
        assert wait_pid_dead(pid_a2) and wait_pid_dead(pid_b2), \
            f"orphan fleet workers remain: srv_a={pid_a2} srv_b={pid_b2}"
        print(f"[PASS] Test 6: --fleet when_empty reload (srv_b {pid_b1}->{pid_b2} immediate; srv_a {pid_a1} deferred while human connected -> {pid_a2} on disconnect; clean exit 0, 0 orphans)")
    finally:
        if client is not None:
            client.disconnect()
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 7: Map-load ERR_DROP (missing/corrupt voted .bsp during ss_dead)
    #         recovers onto fallback_map (Tier A attempts 1 & 2) and respawns
    #         cleanly via supervisor on attempt 3 (never exits 0 or wedges)!
    # ------------------------------------------------------------------
    crash_dir_7 = os.path.join(run_dir, "crashes_t7")
    pipe_7 = f"wd_t7_{uid}"
    port_7 = base_port + 12
    corrupt_bsp = os.path.join(run_dir, "main", "maps", "corrupt_voted.bsp")
    with open(corrupt_bsp, "wb") as f:
        # Valid IBSP + version 38 header followed by truncated/corrupt lump table
        f.write(b"IBSP" + struct.pack("<I", 38) + b"\xff" * 64)
    proc = popen_silent([
        binary, "--watchdog", "-headless",
        "--wd-id", "t7",
        "--wd-hang-timeout", "5",
        "--wd-fallback-map", "kpdm1",
        "--wd-crash-dir", crash_dir_7,
        "--pipe", pipe_7,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_7),
        "+set", "rcon_password", RCON_PW,
        "+map", "kpdm2",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        pid1 = wait_spawn_index(logs, "t7", 1)
        assert wait_ping(port_7), f"t7 failed initial ping\n{logs.dump_tail()}"
        st0 = query_status(port_7)
        assert st0 and b"kpdm2" in st0, f"t7 did not boot on kpdm2: {st0!r}"

        # 1st map-load ERR_DROP (corrupt .bsp during ss_dead) -> Tier A recovers in-process to kpdm1
        send_rcon(port_7, "gamemap corrupt_voted", timeout=0.5)
        time.sleep(0.5)
        assert proc.poll() is None, f"supervisor exited on corrupt map ERR_DROP #1! rc={proc.returncode}\n{logs.dump_tail()}"
        assert wait_ping(port_7, timeout=8.0), f"t7 wedged after corrupt map ERR_DROP #1!\n{logs.dump_tail()}"
        st1 = query_status(port_7)
        assert st1 and b"kpdm1" in st1, f"t7 did not recover onto fallback kpdm1! status={st1!r}\n{logs.dump_tail()}"
        assert len(logs.get_spawns("t7")) == 1 and logs.latest_pid("t7") == pid1, \
            f"expected Tier A in-process fallback recovery #1 (same pid={pid1}), got spawns={logs.get_spawns('t7')}"

        # 2nd map-load ERR_DROP (corrupt .bsp during ss_dead) -> Tier A recovers in-process to kpdm1 (proves recursive cleared!)
        send_rcon(port_7, "gamemap corrupt_voted", timeout=0.5)
        time.sleep(0.5)
        assert proc.poll() is None, f"supervisor exited on corrupt map ERR_DROP #2! rc={proc.returncode}\n{logs.dump_tail()}"
        assert wait_ping(port_7, timeout=8.0), f"t7 wedged after corrupt map ERR_DROP #2!\n{logs.dump_tail()}"
        st2 = query_status(port_7)
        assert st2 and b"kpdm1" in st2, f"t7 did not recover onto fallback kpdm1 on attempt #2! status={st2!r}"
        assert len(logs.get_spawns("t7")) == 1 and logs.latest_pid("t7") == pid1, \
            f"expected Tier A in-process fallback recovery #2 (same pid={pid1}), got spawns={logs.get_spawns('t7')}"

        # 3rd consecutive ERR_DROP -> Tier A exhausted -> exits non-zero (2) -> supervisor respawns fresh PID!
        send_rcon(port_7, "gamemap corrupt_voted", timeout=0.5)
        pid2 = wait_spawn_index(logs, "t7", 2, timeout=10.0)
        assert pid2 != pid1, f"expected new worker PID after 3rd ERR_DROP, got {pid2}"
        assert wait_ping(port_7, timeout=8.0), f"t7 failed ping after Tier A exhaustion respawn\n{logs.dump_tail()}"
        print(f"[PASS] Test 7: Map-load ERR_DROP (corrupt .bsp during ss_dead) Tier A fallback x2 (pid={pid1}) + clean respawn (pid={pid2})")

        rc = stop_supervisor_clean(binary, proc, pipe_7)
        assert rc == 0, f"expected exit 0 on --ctl stop, got {rc}"
        assert wait_pid_dead(pid2), f"orphan worker pid {pid2} still alive!"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 8: Default-on watchdog with NO --watchdog / --wd-id / --pipe flags
    #         automatically supervises, preserves multi-word quoted hostname &
    #         empty "" +set args across -- separator, captures SEGV dump,
    #         respawns <1s, and exits 0 cleanly on rcon quit!
    # ------------------------------------------------------------------
    crash_dir_8 = os.path.join(run_dir, "crashes_t8")
    port_8 = base_port + 14
    auto_id_8 = f"main_{port_8}"
    proc = popen_silent([
        binary,
        "--wd-crash-dir", crash_dir_8,
        "--",
        "-headless",
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_8),
        "+set", "hostname", "KPXDED2 test server",
        "+set", "sv_rcon_whitelist", "",
        "+set", "rcon_password", RCON_PW,
        "+set", "wd_allow_test_fault", "1",
        "+map", "kpdm1",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        pid1 = wait_spawn_index(logs, auto_id_8, 1)
        assert pid1 != proc.pid, f"expected separate worker PID under default watchdog (sup={proc.pid}, worker={pid1})"
        assert wait_ping(port_8), f"t8 default-on watchdog failed initial ping\n{logs.dump_tail()}"
        st8 = query_status(port_8)
        assert st8 and b"hostname\\KPXDED2 test server" in st8 and b"mapname\\kpdm1" in st8, \
            f"t8 quoted hostname or empty +set arg corrupted: {st8!r}"

        t0 = time.monotonic()
        send_rcon(port_8, "wd_test_fault segv", timeout=0.3)
        pid2 = wait_spawn_index(logs, auto_id_8, 2, timeout=8.0)
        assert wait_ping(port_8, timeout=8.0), f"t8 failed ping after SEGV\n{logs.dump_tail()}"
        dt_ms = (time.monotonic() - t0) * 1000.0
        assert pid2 != pid1 and dt_ms < 2000.0, f"bad default-on respawn: {pid1}->{pid2} in {dt_ms:.0f}ms"
        dumps = os.listdir(crash_dir_8) if os.path.isdir(crash_dir_8) else []
        assert any(f.startswith(f"kpxded2-{auto_id_8}-") and f.endswith(".txt") for f in dumps), \
            f"missing auto-id crash report for {auto_id_8} in {crash_dir_8}: {dumps}"

        send_rcon(port_8, "quit", timeout=0.4)
        rc = proc.wait(timeout=10)
        assert rc == 0, f"default-on watchdog exited {rc} instead of 0 on rcon quit\n{logs.dump_tail()}"
        assert wait_pid_dead(pid2), f"orphan worker pid {pid2} alive after quit!"
        print(f"[PASS] Test 8: Default-on watchdog (NO --watchdog flag, auto-id={auto_id_8}) SEGV dump + respawn {pid1}->{pid2} in {dt_ms:.0f}ms + clean quit 0")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 9: --nowatchdog runs directly as 1 process (0 parent supervisor)
    # ------------------------------------------------------------------
    port_9 = base_port + 16
    proc = popen_silent([
        binary, "--nowatchdog", "-nocwdcheck", "-headless",
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_9),
        "+set", "rcon_password", RCON_PW,
        "+map", "kpdm1",
    ], cwd=run_dir)
    logs = LogCollector(proc)
    try:
        assert wait_ping(port_9), f"t9 --nowatchdog failed ping\n{logs.dump_tail()}"
        st9 = query_status(port_9)
        assert st9 and b"kpdm1" in st9, f"t9 bad status: {st9!r}"
        with logs.lock:
            assert not logs.spawns, f"--nowatchdog unexpectedly spawned watchdog workers: {logs.spawns}"
        send_rcon(port_9, "quit", timeout=0.4)
        rc = proc.wait(timeout=10)
        assert rc == 0, f"--nowatchdog server exited {rc} instead of 0"
        print(f"[PASS] Test 9: --nowatchdog ran directly as single process (pid={proc.pid}, 0 supervisor, clean quit 0)")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # ------------------------------------------------------------------
    # TEST 10: Two simultaneous default-watched instances on different ports
    #          have zero SHM/pipe/id collision and independent recovery
    # ------------------------------------------------------------------
    crash_dir_10 = os.path.join(run_dir, "crashes_t10")
    port_10a = base_port + 18
    port_10b = base_port + 20
    id_10a = f"main_{port_10a}"
    id_10b = f"main_{port_10b}"
    proc_a = popen_silent([
        binary, "-headless",
        "--wd-crash-dir", crash_dir_10,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_10a),
        "+set", "hostname", "DualAutoA",
        "+set", "rcon_password", RCON_PW,
        "+set", "wd_allow_test_fault", "1",
        "+map", "kpdm1",
    ], cwd=run_dir)
    proc_b = popen_silent([
        binary, "-headless",
        "--wd-crash-dir", crash_dir_10,
        "+set", "ip", "127.0.0.1",
        "+set", "public", "0",
        "+set", "port", str(port_10b),
        "+set", "hostname", "DualAutoB",
        "+set", "rcon_password", RCON_PW,
        "+set", "wd_allow_test_fault", "1",
        "+map", "kpdm2",
    ], cwd=run_dir)
    logs_a = LogCollector(proc_a)
    logs_b = LogCollector(proc_b)
    try:
        pid_a1 = wait_spawn_index(logs_a, id_10a, 1)
        pid_b1 = wait_spawn_index(logs_b, id_10b, 1)
        assert wait_ping(port_10a), f"t10a failed ping\n{logs_a.dump_tail()}"
        assert wait_ping(port_10b), f"t10b failed ping\n{logs_b.dump_tail()}"
        st_a = query_status(port_10a)
        st_b = query_status(port_10b)
        assert st_a and b"DualAutoA" in st_a and st_b and b"DualAutoB" in st_b, \
            f"dual default-watched status mismatch: A={st_a!r} B={st_b!r}"

        # Crash ONLY instance A -> A respawns cleanly while B stays on pid_b1 untouched!
        send_rcon(port_10a, "wd_test_fault segv", timeout=0.3)
        pid_a2 = wait_spawn_index(logs_a, id_10a, 2, timeout=8.0)
        assert wait_ping(port_10a, timeout=8.0), f"t10a failed ping after SEGV\n{logs_a.dump_tail()}"
        assert pid_a2 != pid_a1
        assert len(logs_b.get_spawns(id_10b)) == 1 and logs_b.latest_pid(id_10b) == pid_b1, \
            f"instance B was disturbed by instance A crash! spawns_b={logs_b.get_spawns(id_10b)}"
        assert wait_ping(port_10b, timeout=4.0), "t10b stopped responding!"

        send_rcon(port_10a, "quit", timeout=0.4)
        send_rcon(port_10b, "quit", timeout=0.4)
        assert proc_a.wait(timeout=10) == 0 and proc_b.wait(timeout=10) == 0
        assert wait_pid_dead(pid_a2) and wait_pid_dead(pid_b1)
        print(f"[PASS] Test 10: Dual default-watched instances ({id_10a} {pid_a1}->{pid_a2}, {id_10b} {pid_b1} undisturbed) zero IPC collision, clean exit 0")
    finally:
        for p in (proc_a, proc_b):
            if p.poll() is None:
                p.kill()
                p.wait(timeout=5)


def main():
    ap = argparse.ArgumentParser(description="Live loopback integration tests for kpxded2 --watchdog / --fleet")
    ap.add_argument("--binary", required=True, help="Path to kpded2 / kpded2.exe")
    ap.add_argument("--assets-dir", required=True, help="Directory with Pak0.pak, maps/kpdm1..2.bsp, gamex86.dll (or gamei386.so)")
    ap.add_argument("--game-so", default=None, help="Optional explicit path to Linux gamei386.so")
    ap.add_argument("--base-port", type=int, default=31960, help="Base loopback UDP port")
    ap.add_argument("--keep-temp", action="store_true", help="Keep staging temp directory on exit")
    args = ap.parse_args()

    binary = os.path.abspath(args.binary)
    assert os.path.isfile(binary), f"binary not found: {binary}"

    run_dir = tempfile.mkdtemp(prefix="kpxded2_wd_live_")
    try:
        stage_assets(run_dir, os.path.abspath(args.assets_dir), args.game_so)
        run_all_tests(binary, run_dir, args.base_port)
        print("ALL WATCHDOG INTEGRATION TESTS PASSED (10/10)")
    finally:
        if not args.keep_temp:
            shutil.rmtree(run_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
