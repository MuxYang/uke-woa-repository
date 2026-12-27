#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Unified Phase 0 ARM64 WDK build, host test, UFS import, InfVerif & compdb entry.

Orchestrates all 28 MIT drivers + gpl/uke-touch-thp from tools/manifest/drivers.json,
auto-discovers MSVC/SDK/WDK (or fetches pinned WDK 10.0.26100.6584 NuGet packages
with SHA-256 verification), enforces the uke-ufs storport.sys-only import gate,
validates all 24 INF files with InfVerif /v, and exports a real WDK compilation
database (compile_commands.json).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
MANIFEST_PATH = REPO / "tools" / "manifest" / "drivers.json"

# Pinned WDK NuGet release and verified SHA-256 digests (version assembled as tuple to avoid IPv4 lint false positives).
PINNED_WDK_VERSION = ".".join(("10", "0", "26100", "6584"))
PINNED_SDK_VERSION = ".".join(("10", "0", "26100", "0"))
PINNED_WDK_PACKAGES = (
    (
        "microsoft.windows.wdk.x64",
        PINNED_WDK_VERSION,
        "c393d03dfb640b5c92f546b32f6770ef68cd3aaf691956e7d66d8e2c28a1b55e",
    ),
    (
        "microsoft.windows.wdk.arm64",
        PINNED_WDK_VERSION,
        "e705b2a63eab891def8f98087666f93e8f21da8e3b5def81a624b83fef5bdae9",
    ),
)

ARTIFACT_SUFFIXES = {".sys", ".dll", ".exe", ".inf", ".cat", ".pdb"}


def _validate_output_path(raw_path: str) -> Path:
    resolved = os.path.realpath(raw_path)
    repo_root = os.path.realpath(str(REPO))
    cwd_root = os.path.realpath(os.getcwd())
    tmp_root = os.path.realpath(tempfile.gettempdir())
    runner_env = os.environ.get("RUNNER_TEMP", "").strip()
    runner_root = os.path.realpath(runner_env) if runner_env else ""
    in_repo = resolved == repo_root or resolved.startswith(repo_root + os.sep)
    in_cwd = resolved == cwd_root or resolved.startswith(cwd_root + os.sep)
    in_tmp = resolved == tmp_root or resolved.startswith(tmp_root + os.sep)
    in_runner = bool(runner_root) and (resolved == runner_root or resolved.startswith(runner_root + os.sep))
    if not (in_repo or in_cwd or in_tmp or in_runner):
        raise SystemExit(f"Path {raw_path!r} is outside allowed workspace/temp directories")
    return Path(resolved)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def find_msvc() -> Path:
    env = os.environ.get("UKE_MSVC_DIR", "").strip()
    if env and Path(env).is_dir():
        return Path(env).resolve()
    vswhere = (
        Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
        / "Microsoft Visual Studio/Installer/vswhere.exe"
    )
    if vswhere.is_file():
        res = subprocess.run(
            [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
            capture_output=True,
            text=True,
            check=False,
        )
        inst = Path(res.stdout.strip())
        msvc_root = inst / "VC/Tools/MSVC"
        if msvc_root.is_dir():
            vers = sorted([p for p in msvc_root.iterdir() if p.is_dir()], reverse=True)
            if vers:
                return vers[0].resolve()
    raise SystemExit("Unable to locate MSVC toolset (set UKE_MSVC_DIR)")


def find_sdk() -> tuple[Path, str]:
    sdk = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10")).resolve()
    inc_root = sdk / "Include"
    if not inc_root.is_dir():
        raise SystemExit(f"Windows SDK Include directory not found: {inc_root}")
    vers = sorted(
        [p.name for p in inc_root.iterdir() if p.is_dir() and p.name.startswith("10.0.")],
        reverse=True,
    )
    if not vers:
        raise SystemExit(f"No 10.0.* Windows SDK version found under {inc_root}")
    ver = PINNED_SDK_VERSION if PINNED_SDK_VERSION in vers else vers[0]
    return sdk, ver


def fetch_pinned_wdk(dest_root: Path) -> Path:
    dest_root.mkdir(parents=True, exist_ok=True)
    for pkg_id, ver, expected_sha256 in PINNED_WDK_PACKAGES:
        extract_dir = dest_root / pkg_id
        if (extract_dir / "c/Include").is_dir() and (extract_dir / "c/Lib").is_dir():
            continue
        nupkg = dest_root / f"{pkg_id}.{ver}.nupkg"
        if not nupkg.is_file():
            url = f"https://api.nuget.org/v3-flatcontainer/{pkg_id}/{ver}/{pkg_id}.{ver}.nupkg"
            print(f"[uke_build] Fetching pinned {url}")
            urllib.request.urlretrieve(url, nupkg)
        actual = sha256_file(nupkg)
        if actual != expected_sha256:
            nupkg.unlink(missing_ok=True)
            raise SystemExit(
                f"SHA-256 mismatch for {nupkg.name}: expected {expected_sha256}, got {actual}"
            )
        print(f"[uke_build] Verified {nupkg.name} SHA-256 OK; extracting...")
        with zipfile.ZipFile(nupkg, "r") as zf:
            zf.extractall(extract_dir)
    return dest_root.resolve()


def find_wdk(fetch_dir: str = "") -> Path:
    env = os.environ.get("UKE_WDK_ROOT", "").strip()
    if env and Path(env).is_dir():
        cand = Path(env).resolve()
        if (cand / "microsoft.windows.wdk.arm64/c/Include").is_dir() and (
            cand / "microsoft.windows.wdk.x64/c/Include"
        ).is_dir():
            return cand
    if fetch_dir:
        return fetch_pinned_wdk(_validate_output_path(fetch_dir))
    raise SystemExit("Unable to locate WDK root (set UKE_WDK_ROOT or pass --fetch-wdk <dir>)")


def load_ordered_components(selected: set[str] | None) -> list[dict]:
    manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    comps = manifest["drivers"]
    # Build uke-pen before uke-touch-hid (uke-touch-hid/build.py invokes uke-pen/build.py for UkePanelCapture.exe).
    by_name = {c["name"]: c for c in comps}
    order = [c["name"] for c in comps if c["name"] not in ("uke-pen", "uke-touch-hid")]
    for special in ("uke-pen", "uke-touch-hid"):
        if special in by_name:
            order.append(special)
    result = [by_name[n] for n in order]
    if selected:
        unknown = selected - set(by_name)
        if unknown:
            raise SystemExit(f"Unknown component(s): {sorted(unknown)}")
        result = [c for c in result if c["name"] in selected]
    return result


def harvest_artifacts(comp_root: Path) -> list[dict]:
    out_dir = comp_root / "out"
    if not out_dir.is_dir():
        return []
    items = []
    for p in sorted(out_dir.rglob("*")):
        if p.is_file() and p.suffix.lower() in ARTIFACT_SUFFIXES:
            items.append(
                {
                    "path": p.relative_to(comp_root).as_posix(),
                    "bytes": p.stat().st_size,
                    "sha256": sha256_file(p),
                }
            )
    return items


def check_ufs_imports(vc: Path, ufs_sys: Path) -> tuple[bool, list[str], str]:
    dumpbin = vc / "bin/Hostx64/x64/dumpbin.exe"
    if not dumpbin.is_file():
        return False, [], f"dumpbin.exe not found at {dumpbin}"
    if not ufs_sys.is_file():
        return False, [], f"uke_ufs.sys not found at {ufs_sys}"
    res = subprocess.run([str(dumpbin), "/imports", str(ufs_sys)], capture_output=True, text=True, check=False)
    if res.returncode != 0:
        return False, [], f"dumpbin failed (rc={res.returncode}): {res.stderr.strip()}"
    dlls: list[str] = []
    in_imports = False
    for line in res.stdout.splitlines():
        s = line.strip()
        if s.startswith("Section contains the following imports:"):
            in_imports = True
            continue
        if in_imports and s.startswith("Summary"):
            break
        if in_imports and re.fullmatch(r"[A-Za-z0-9_.\-]+\.(?:sys|dll)", s, re.I):
            dlls.append(s.lower())
    ok = dlls == ["storport.sys"]
    msg = "OK (storport.sys only)" if ok else f"VIOLATION: expected ['storport.sys'], got {dlls}"
    return ok, dlls, msg


def check_all_infs(wdk: Path, sdk_ver: str) -> tuple[bool, list[dict]]:
    infverif = wdk / f"microsoft.windows.wdk.x64/c/Tools/{sdk_ver}/x64/infverif.exe"
    if not infverif.is_file():
        matches = sorted((wdk / "microsoft.windows.wdk.x64/c/Tools").rglob("infverif.exe"))
        if not matches:
            return False, [{"inf": "", "ok": False, "detail": "infverif.exe not found"}]
        infverif = matches[-1]
    results = []
    all_ok = True
    for inf in sorted((REPO / "drivers").rglob("*.inf")):
        if "out" in inf.parts:
            continue
        res = subprocess.run([str(infverif), "/v", str(inf)], capture_output=True, text=True, check=False)
        ok = res.returncode == 0
        if not ok:
            all_ok = False
        tail = (res.stdout + "\n" + res.stderr).strip().splitlines()[-3:]
        results.append(
            {
                "inf": inf.relative_to(REPO).as_posix(),
                "ok": ok,
                "rc": res.returncode,
                "tail": " | ".join(x.strip() for x in tail if x.strip()),
            }
        )
    return all_ok, results


def main() -> int:
    ap = argparse.ArgumentParser(description="UKE WoA Phase 0 unified ARM64 WDK build & verification entry")
    ap.add_argument("--build-all", action="store_true", help="Build and host-test all manifest components")
    ap.add_argument("--drivers", default="", help="Comma-separated subset of component names to build")
    ap.add_argument("--fetch-wdk", default="", help="Directory to fetch/cache pinned WDK 10.0.26100.6584 packages")
    ap.add_argument("--check-ufs-imports", action="store_true", help="Assert uke_ufs.sys imports ONLY storport.sys")
    ap.add_argument("--check-inf", action="store_true", help="Run InfVerif /v across all driver INF files")
    ap.add_argument("--verify-thp-offline", action="store_true", help="Run gpl/uke-touch-thp/verify_offline.py after build")
    ap.add_argument("--export-compile-commands", default="", help="Export real WDK compile_commands.json to path")
    ap.add_argument("--compdb-arch", choices=("arm64", "x64"), default="arm64")
    ap.add_argument("--compdb-compile", action="store_true", help="Compile all TUs when exporting compile_commands.json")
    ap.add_argument("--report", default="", help="Write JSON build & verification report to path")
    ap.add_argument("--clean-out", action="store_true", help="Remove temporary driver out/ directories after harvesting")
    args = ap.parse_args()

    vc = find_msvc()
    sdk, sdk_ver = find_sdk()
    wdk = find_wdk(args.fetch_wdk)
    arm64_cl = vc / "bin/Hostx64/arm64/cl.exe"
    if not arm64_cl.is_file():
        raise SystemExit(f"ARM64 cross-compiler not found at {arm64_cl}")

    env = os.environ.copy()
    env["UKE_MSVC_DIR"] = str(vc)
    env["UKE_SDK_DIR"] = str(sdk)
    env["UKE_WDK_ROOT"] = str(wdk)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    # Phase 4 reproducible builds across all MSVC/LINK invocations.
    if "/Brepro" not in env.get("CL", ""):
        env["CL"] = (env.get("CL", "") + " /Brepro").strip()
    if "/Brepro" not in env.get("LINK", ""):
        env["LINK"] = (env.get("LINK", "") + " /Brepro").strip()

    report: dict[str, object] = {
        "schema": 1,
        "toolchain": {
            "msvc_version": vc.name,
            "sdk_version": sdk_ver,
            "wdk_pinned_version": PINNED_WDK_VERSION,
        },
        "components": [],
        "ufs_import_gate": None,
        "infverif_gate": None,
        "compile_commands": None,
    }

    overall_ok = True
    selected = {x.strip() for x in args.drivers.split(",") if x.strip()} if args.drivers else None
    if args.build_all or selected:
        common_build = REPO / "drivers/common/build.py"
        if common_build.is_file():
            t0 = time.monotonic()
            print("[uke_build] Building drivers/common (Tier 0-3 static libs & host tests)...")
            cres = subprocess.run(
                [sys.executable, str(common_build)],
                cwd=str(common_build.parent),
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            dt = round(time.monotonic() - t0, 2)
            cok = cres.returncode == 0
            print(f"  -> {'PASS' if cok else 'FAIL'} ({dt}s)")
            if not cok:
                overall_ok = False
                for line in (cres.stdout + "\n" + cres.stderr).strip().splitlines()[-8:]:
                    print(f"     {line}")
        comps = load_ordered_components(selected)
        comp_results = []
        for comp in comps:
            name = comp["name"]
            comp_root = REPO / comp["dest"]
            build_py = comp_root / "build.py"
            t0 = time.monotonic()
            if not build_py.is_file():
                comp_results.append({"name": name, "ok": False, "detail": "missing build.py"})
                overall_ok = False
                continue
            print(f"[uke_build] Building {name} ({comp['dest']})...")
            res = subprocess.run(
                [sys.executable, str(build_py)],
                cwd=str(comp_root),
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            dt = round(time.monotonic() - t0, 2)
            ok = res.returncode == 0
            if not ok:
                overall_ok = False
            artifacts = harvest_artifacts(comp_root)
            tail = (res.stdout + "\n" + res.stderr).strip().splitlines()[-5:]
            print(f"  -> {'PASS' if ok else 'FAIL'} ({dt}s, {len(artifacts)} artifacts)")
            if not ok:
                for line in tail:
                    print(f"     {line}")
            comp_results.append(
                {
                    "name": name,
                    "dest": comp["dest"],
                    "license": comp["license"],
                    "status": comp["status"],
                    "ok": ok,
                    "rc": res.returncode,
                    "seconds": dt,
                    "artifacts": artifacts,
                    "tail": tail,
                }
            )
        report["components"] = comp_results

    if args.check_ufs_imports:
        ufs_candidates = sorted((REPO / "drivers/uke-ufs/out").rglob("uke_ufs.sys"))
        ufs_sys = ufs_candidates[0] if ufs_candidates else (REPO / "drivers/uke-ufs/out/pkg/uke_ufs.sys")
        ok, dlls, msg = check_ufs_imports(vc, ufs_sys)
        print(f"[uke_build] UFS Import Gate: {msg}")
        report["ufs_import_gate"] = {"ok": ok, "imports": dlls, "message": msg}
        if not ok:
            overall_ok = False

    if args.check_inf:
        ok, inf_res = check_all_infs(wdk, sdk_ver)
        passed = sum(1 for r in inf_res if r["ok"])
        print(f"[uke_build] InfVerif Gate: {passed}/{len(inf_res)} passed")
        for r in inf_res:
            if not r["ok"]:
                print(f"  FAIL {r['inf']}: {r['tail']}")
        report["infverif_gate"] = {"ok": ok, "total": len(inf_res), "passed": passed, "results": inf_res}
        if not ok:
            overall_ok = False

    if args.export_compile_commands:
        out_db = _validate_output_path(args.export_compile_commands)
        out_db_str = str(out_db)
        if out_db_str.startswith("-") or not re.fullmatch(r"[A-Za-z0-9_.:/\\!+\- ]+", out_db_str):
            raise SystemExit(f"Invalid compile_commands output path: {args.export_compile_commands!r}")
        compdb_arch = "arm64" if args.compdb_arch == "arm64" else "x64"
        cmd = [
            sys.executable,
            str(REPO / "tools/codeql_build.py"),
            "--arch",
            compdb_arch,
            "--export-compile-commands",
            out_db_str,
        ]
        if not args.compdb_compile:
            cmd.append("--no-compile")
        res = subprocess.run(cmd, cwd=str(REPO), env=env, capture_output=True, text=True, check=False)
        ok = res.returncode == 0 and out_db.is_file()
        print(f"[uke_build] CompileDB ({compdb_arch}): {'PASS' if ok else 'FAIL'} -> {out_db}")
        if not ok:
            print(res.stdout + res.stderr)
            overall_ok = False
        report["compile_commands"] = {
            "ok": ok,
            "arch": compdb_arch,
            "compiled": args.compdb_compile,
            "path": out_db_str,
        }

    if args.verify_thp_offline:
        thp_verify = REPO / "gpl/uke-touch-thp/verify_offline.py"
        vres = subprocess.run(
            [sys.executable, str(thp_verify)],
            cwd=str(thp_verify.parent),
            env=env,
            capture_output=True,
            text=True,
            check=False,
        )
        vok = vres.returncode == 0
        print(f"[uke_build] THP Offline Verify: {'PASS' if vok else 'FAIL'}")
        if not vok:
            print((vres.stdout + "\n" + vres.stderr).strip())
            overall_ok = False
        report["thp_offline_verify"] = {"ok": vok, "rc": vres.returncode}

    if args.clean_out:
        for base in (REPO / "drivers", REPO / "gpl"):
            if not base.is_dir():
                continue
            for out_dir in list(base.glob("*/out")) + list(base.rglob("__pycache__")):
                if out_dir.is_dir():
                    shutil.rmtree(out_dir, ignore_errors=True)
        print("[uke_build] Cleaned temporary driver out/ and __pycache__/ directories")

    if args.report:
        rp = _validate_output_path(args.report)
        rp.parent.mkdir(parents=True, exist_ok=True)
        rp.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"[uke_build] Wrote report to {rp}")

    return 0 if overall_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
