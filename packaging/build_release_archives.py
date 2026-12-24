#!/usr/bin/env python3
"""
build_release_archives.py -- Dual-branded release packager for kpded2-optimized
and kpxded2 (Win32 .zip + Linux x86 .tar.gz + SHA256SUMS.txt).

Produces up to 4 archives in --out-dir:
  1. kpded2-opt-v<ver>-win32.zip
       kpded2.exe, q2ded2.exe, README-kpded2-opt.txt, LICENSE
  2. kpded2-opt-v<ver>-linux-x86.tar.gz
       kpded2, q2ded2, README-kpded2-opt.txt, LICENSE
  3. kpxded2-v<ver>-win32.zip
       kpxded2.exe, plugins/ragdoll/sv_plugin.dll, kpxded2.cfg.example,
       fleet.ini.example, README-kpxded2.txt, LICENSE
  4. kpxded2-v<ver>-linux-x86.tar.gz
       kpxded2, plugins/ragdoll/sv_plugin.so, kpxded2.cfg.example,
       fleet.ini.example, kpxded2-fleet.service, README-kpxded2.txt, LICENSE

Also writes SHA256SUMS.txt covering every generated archive.
"""

import argparse
import hashlib
import io
import os
import stat
import sys
import tarfile
import zipfile


KIT_DIR = os.path.dirname(os.path.abspath(__file__))


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def require_file(path: str, label: str) -> str:
    if not path or not os.path.isfile(path):
        raise FileNotFoundError(f"Missing required {label}: {path}")
    return os.path.abspath(path)


def write_zip(out_path: str, root_dir: str, entries: list[tuple[str, str, bool]]) -> None:
    """Create a deterministic Win32 .zip archive with entries=(arc_rel, src_path, is_exec)."""
    with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for arc_rel, src_path, is_exec in sorted(entries, key=lambda e: e[0]):
            arcname = f"{root_dir}/{arc_rel}".replace("\\", "/")
            data = open(src_path, "rb").read()
            zi = zipfile.ZipInfo(arcname)
            zi.date_time = (2026, 1, 1, 0, 0, 0)
            zi.compress_type = zipfile.ZIP_DEFLATED
            mode = 0o755 if is_exec else 0o644
            zi.external_attr = ((stat.S_IFREG | mode) << 16)
            zf.writestr(zi, data)


def write_tar_gz(out_path: str, root_dir: str, entries: list[tuple[str, str, bool]]) -> None:
    """Create a deterministic Linux .tar.gz archive preserving 0755 executable bits."""
    with tarfile.open(out_path, "w:gz", compresslevel=9) as tf:
        for arc_rel, src_path, is_exec in sorted(entries, key=lambda e: e[0]):
            arcname = f"{root_dir}/{arc_rel}".replace("\\", "/")
            data = open(src_path, "rb").read()
            # Normalize CRLF -> LF on text/config/service files for Linux packages
            if not is_exec and arc_rel.endswith((".txt", ".example", ".service", "LICENSE")):
                data = data.replace(b"\r\n", b"\n")
            ti = tarfile.TarInfo(name=arcname)
            ti.size = len(data)
            ti.mode = 0o755 if is_exec else 0o644
            ti.uid = 0
            ti.gid = 0
            ti.uname = "root"
            ti.gname = "root"
            ti.mtime = 1767225600  # 2026-01-01T00:00:00Z
            tf.addfile(ti, io.BytesIO(data))


def verify_archive(path: str, expected_rel_paths: list[str], root_dir: str) -> None:
    expected = sorted(f"{root_dir}/{p}".replace("\\", "/") for p in expected_rel_paths)
    if path.endswith(".zip"):
        with zipfile.ZipFile(path, "r") as zf:
            bad = zf.testzip()
            if bad is not None:
                raise RuntimeError(f"Corrupt ZIP entry {bad} in {path}")
            actual = sorted(zf.namelist())
    else:
        with tarfile.open(path, "r:gz") as tf:
            actual = sorted(m.name for m in tf.getmembers())
    if actual != expected:
        raise RuntimeError(f"Archive member mismatch in {path}:\n  expected={expected}\n  actual={actual}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Build dual-branded kpded2-opt and kpxded2 release archives")
    ap.add_argument("--version", required=True, help="Version string without leading 'v' (e.g. 2.3.0)")
    ap.add_argument("--out-dir", required=True, help="Output directory for archives and SHA256SUMS.txt")
    ap.add_argument("--kit-dir", default=KIT_DIR, help="Directory holding READMEs, examples, service, LICENSE")
    ap.add_argument("--license", default=None, help="Override path to GPLv2 LICENSE file")

    # Tier 1: kpded2-optimized
    ap.add_argument("--opt-kp-win32", help="Path to Win32 kpded2.exe (optimized)")
    ap.add_argument("--opt-q2-win32", help="Path to Win32 q2ded2.exe (optimized)")
    ap.add_argument("--opt-kp-linux", help="Path to Linux x86 kpded2 (optimized)")
    ap.add_argument("--opt-q2-linux", help="Path to Linux x86 q2ded2 (optimized)")

    # Tier 2: kpxded2
    ap.add_argument("--kpx-win32", help="Path to Win32 kpxded2.exe")
    ap.add_argument("--kpx-plugin-win32", help="Path to Win32 plugins/ragdoll/sv_plugin.dll")
    ap.add_argument("--kpx-linux", help="Path to Linux x86 kpxded2")
    ap.add_argument("--kpx-plugin-linux", help="Path to Linux x86 plugins/ragdoll/sv_plugin.so")

    ap.add_argument("--require-all", action="store_true", help="Fail unless all 4 archives are built")
    args = ap.parse_args()

    ver = args.version.lstrip("v")
    kit = os.path.abspath(args.kit_dir)
    out_dir = os.path.abspath(args.out_dir)
    os.makedirs(out_dir, exist_ok=True)

    default_license = os.path.join(kit, "LICENSE")
    if not os.path.isfile(default_license):
        default_license = os.path.join(os.path.dirname(kit), "LICENSE")
    license_path = require_file(args.license or default_license, "LICENSE")
    readme_opt = require_file(os.path.join(kit, "README-kpded2-opt.txt"), "README-kpded2-opt.txt")
    readme_kpx = require_file(os.path.join(kit, "README-kpxded2.txt"), "README-kpxded2.txt")
    cfg_example = require_file(os.path.join(kit, "kpxded2.cfg.example"), "kpxded2.cfg.example")
    fleet_example = require_file(os.path.join(kit, "fleet.ini.example"), "fleet.ini.example")
    systemd_unit = require_file(os.path.join(kit, "kpxded2-fleet.service"), "kpxded2-fleet.service")

    built: list[str] = []

    # 1. kpded2-opt Win32
    if args.opt_kp_win32 or args.opt_q2_win32 or args.require_all:
        root = f"kpded2-opt-v{ver}-win32"
        out_path = os.path.join(out_dir, f"{root}.zip")
        entries = [
            ("kpded2.exe", require_file(args.opt_kp_win32, "opt Win32 kpded2.exe"), True),
            ("q2ded2.exe", require_file(args.opt_q2_win32, "opt Win32 q2ded2.exe"), True),
            ("README-kpded2-opt.txt", readme_opt, False),
            ("LICENSE", license_path, False),
        ]
        write_zip(out_path, root, entries)
        verify_archive(out_path, [e[0] for e in entries], root)
        built.append(out_path)

    # 2. kpded2-opt Linux x86
    if args.opt_kp_linux or args.opt_q2_linux or args.require_all:
        root = f"kpded2-opt-v{ver}-linux-x86"
        out_path = os.path.join(out_dir, f"{root}.tar.gz")
        entries = [
            ("kpded2", require_file(args.opt_kp_linux, "opt Linux kpded2"), True),
            ("q2ded2", require_file(args.opt_q2_linux, "opt Linux q2ded2"), True),
            ("README-kpded2-opt.txt", readme_opt, False),
            ("LICENSE", license_path, False),
        ]
        write_tar_gz(out_path, root, entries)
        verify_archive(out_path, [e[0] for e in entries], root)
        built.append(out_path)

    # 3. kpxded2 Win32
    if args.kpx_win32 or args.kpx_plugin_win32 or args.require_all:
        root = f"kpxded2-v{ver}-win32"
        out_path = os.path.join(out_dir, f"{root}.zip")
        entries = [
            ("kpxded2.exe", require_file(args.kpx_win32, "Win32 kpxded2.exe"), True),
            ("plugins/ragdoll/sv_plugin.dll", require_file(args.kpx_plugin_win32, "Win32 sv_plugin.dll"), True),
            ("kpxded2.cfg.example", cfg_example, False),
            ("fleet.ini.example", fleet_example, False),
            ("README-kpxded2.txt", readme_kpx, False),
            ("LICENSE", license_path, False),
        ]
        write_zip(out_path, root, entries)
        verify_archive(out_path, [e[0] for e in entries], root)
        built.append(out_path)

    # 4. kpxded2 Linux x86
    if args.kpx_linux or args.kpx_plugin_linux or args.require_all:
        root = f"kpxded2-v{ver}-linux-x86"
        out_path = os.path.join(out_dir, f"{root}.tar.gz")
        entries = [
            ("kpxded2", require_file(args.kpx_linux, "Linux kpxded2"), True),
            ("plugins/ragdoll/sv_plugin.so", require_file(args.kpx_plugin_linux, "Linux sv_plugin.so"), True),
            ("kpxded2.cfg.example", cfg_example, False),
            ("fleet.ini.example", fleet_example, False),
            ("kpxded2-fleet.service", systemd_unit, False),
            ("README-kpxded2.txt", readme_kpx, False),
            ("LICENSE", license_path, False),
        ]
        write_tar_gz(out_path, root, entries)
        verify_archive(out_path, [e[0] for e in entries], root)
        built.append(out_path)

    if not built:
        print("Error: no archive targets provided (pass binary paths or --require-all)", file=sys.stderr)
        return 1

    sums_path = os.path.join(out_dir, "SHA256SUMS.txt")
    with open(sums_path, "w", encoding="utf-8", newline="\n") as sf:
        for arc in built:
            digest = sha256_file(arc)
            name = os.path.basename(arc)
            sz = os.path.getsize(arc)
            sf.write(f"{digest}  {name}\n")
            print(f"[OK] {name} ({sz:,} bytes) sha256={digest}")

    print(f"[OK] Wrote {sums_path} ({len(built)} archives)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
