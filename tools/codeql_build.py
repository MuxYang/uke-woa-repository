#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile all C/C++ driver sources and host tests for CodeQL c-cpp analysis.

Compiles translation units with MSVC cl.exe (/c) into a temporary directory
outside the repository so GitHub CodeQL traces both user-mode host-testable
modules and Windows kernel/UMDF driver sources (KMDF, Storport, PortCls,
WiFiCx, UMDF2).

Environment overrides (optional):
  UKE_MSVC_DIR   Path to MSVC toolset (e.g. .../VC/Tools/MSVC/14.xx.xxxxx)
  UKE_SDK_DIR    Path to Windows Kits 10 root
  UKE_WDK_ROOT   Path to extracted WDK NuGet root (if unset, fetched from nuget.org)
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
PINNED_WDK_VERSION = ".".join(("10", "0", "26100", "6584"))
NUGET_WDK_PACKAGES = [
    (
        "microsoft.windows.wdk.x64",
        PINNED_WDK_VERSION,
        "c393d03dfb640b5c92f546b32f6770ef68cd3aaf691956e7d66d8e2c28a1b55e",
    ),
]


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
        raise SystemExit(f"Output path {raw_path!r} is outside allowed workspace/temp directories")
    return Path(resolved)


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def find_msvc() -> Path:
    env = os.environ.get("UKE_MSVC_DIR", "").strip()
    if env and Path(env).is_dir():
        return Path(env)
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
        "Microsoft Visual Studio/Installer/vswhere.exe"
    if vswhere.is_file():
        res = subprocess.run(
            [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
            capture_output=True, text=True, check=False,
        )
        inst = Path(res.stdout.strip())
        msvc_root = inst / "VC/Tools/MSVC"
        if msvc_root.is_dir():
            vers = sorted([p for p in msvc_root.iterdir() if p.is_dir()], reverse=True)
            if vers:
                return vers[0]
    raise SystemExit("Unable to locate MSVC toolset (set UKE_MSVC_DIR)")


def find_sdk() -> tuple[Path, str]:
    sdk = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
    inc_root = sdk / "Include"
    if not inc_root.is_dir():
        raise SystemExit(f"Windows SDK Include directory not found: {inc_root}")
    vers = sorted([p.name for p in inc_root.iterdir() if p.is_dir() and p.name.startswith("10.0.")], reverse=True)
    if not vers:
        raise SystemExit(f"No 10.0.* Windows SDK version found under {inc_root}")
    return sdk, vers[0]


def ensure_wdk(temp_root: Path) -> tuple[Path, str] | tuple[None, None]:
    env = os.environ.get("UKE_WDK_ROOT", "").strip()
    if env and Path(env).is_dir():
        root = Path(env)
        for sub in ("microsoft.windows.wdk.x64/c", "microsoft.windows.wdk.arm64/c", "c", "."):
            cand = root / sub
            if (cand / "Include").is_dir():
                for ver_dir in sorted((cand / "Include").iterdir(), reverse=True):
                    if (ver_dir / "km/ntddk.h").is_file():
                        return cand, ver_dir.name

    # Check if WDK is preinstalled inside Windows Kits 10
    sdk = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
    if (sdk / "Include").is_dir():
        for ver_dir in sorted((sdk / "Include").iterdir(), reverse=True):
            if (ver_dir / "km/ntddk.h").is_file() and (sdk / "Include/wdf/kmdf").is_dir():
                return sdk, ver_dir.name

    # Fetch pinned official Microsoft WDK NuGet package (headers only, outside repo)
    wdk_dir = temp_root / "wdk"
    wdk_dir.mkdir(parents=True, exist_ok=True)
    for pkg_id, ver, expected_sha256 in NUGET_WDK_PACKAGES:
        nupkg = wdk_dir / f"{pkg_id}.{ver}.nupkg"
        if not nupkg.is_file():
            url = f"https://api.nuget.org/v3-flatcontainer/{pkg_id}/{ver}/{pkg_id}.{ver}.nupkg"
            print(f"[codeql] Fetching pinned {url}")
            urllib.request.urlretrieve(url, nupkg)
        actual_sha256 = _sha256_file(nupkg)
        if actual_sha256 != expected_sha256:
            nupkg.unlink(missing_ok=True)
            raise SystemExit(
                f"SHA-256 mismatch for {nupkg.name}: expected {expected_sha256}, got {actual_sha256}"
            )
        extract_dir = wdk_dir / pkg_id
        if not (extract_dir / "c/Include").is_dir():
            with zipfile.ZipFile(nupkg, "r") as zf:
                members = [m for m in zf.namelist() if m.lower().startswith("c/include/")]
                zf.extractall(extract_dir, members=members)
        inc_root = extract_dir / "c/Include"
        vers = sorted([p.name for p in inc_root.iterdir() if p.is_dir() and p.name.startswith("10.0.")], reverse=True)
        if vers:
            return extract_dir / "c", vers[0]
    return None, None


def latest_subdir(parent: Path) -> Path | None:
    if not parent.is_dir():
        return None
    dirs = sorted([p for p in parent.iterdir() if p.is_dir()], reverse=True)
    return dirs[0] if dirs else None


# The uke-gpu core is published device-independent and host-only: every module
# selects its user-mode path via a *_HOST_TEST macro. The kernel glues below
# require frozen Stage 6 headers that are intentionally not published here.
GPU_HOST_ONLY = True
GPU_KERNEL_GLUE = {"uke_smmu_hw_backend.c", "uke_va_smmu_backend.c"}
GPU_HOST_DEFINES = [
    "/DUKE_SMMU_HOST_TEST=1", "/DUKE_VA_HOST_TEST=1", "/DUKE_CONTEXT_HOST_TEST=1",
    "/DUKE_ALLOC_HOST_TEST=1", "/DUKE_FAULT_HOST_TEST=1", "/DUKE_SCHED_HOST_TEST=1",
    "/DB9_5_HOST_TEST=1",
]


def classify_file(path: Path) -> str:
    txt = path.read_text(encoding="utf-8", errors="replace")
    rel = path.relative_to(REPO).as_posix().lower()
    if rel.startswith("drivers/uke-gpu/") and path.name in GPU_KERNEL_GLUE:
        return "km"
    if GPU_HOST_ONLY and rel.startswith("drivers/uke-gpu/"):
        return "gpuhost"
    if "tests/" in rel or rel.endswith("_host_test.c") or rel.endswith("_hand_test.c"):
        return "host"
    if "<wificx.h>" in txt or "wificx" in rel:
        return "wificx"
    if "<portcls.h>" in txt:
        return "km"
    if "<storport.h>" in txt or "uke_ufs" in rel and "codec" not in rel:
        return "km"
    if "<wdf.h>" in txt and "<windows.h>" in txt:
        return "umdf"
    if "<ntddk.h>" in txt or "<ntifs.h>" in txt or "<wdm.h>" in txt or "<wdf.h>" in txt or "<miniport.h>" in txt:
        return "km"
    if "<windows.h>" in txt or rel.startswith("gpl/"):
        return "um"
    return "pure"


MODULE_PREFIXES: dict[str, tuple[str, ...]] = {
    "core-bus": (
        "drivers/common/",
        "drivers/uke-ddrdcvs/",
        "drivers/uke-soc-arb/",
        "drivers/uke-qtee/",
        "drivers/uke-ppm-pep/",
        "drivers/uke-ufs/",
        "drivers/uke-gpio/",
        "drivers/uke-spmi/",
        "drivers/uke-spmi-buttons/",
        "drivers/uke-pmic-rtc/",
        "drivers/uke-qup-i2c/",
        "drivers/uke-qup-spi/",
        "drivers/uke-qup-uart/",
        "drivers/uke-usb-phy/",
        "drivers/uke-backlight/",
        "drivers/uke-tsens/",
        "drivers/uke-hall/",
        "drivers/uke-ir/",
        "drivers/uke-battery/",
    ),
    "wireless-dsp": (
        "drivers/uke-wpss/",
        "drivers/uke-adsp/",
        "drivers/uke-bt/",
    ),
    "media-gpu": (
        "drivers/uke-audio/",
        "drivers/uke-camera/",
        "drivers/uke-gpu/",
    ),
    "input-sensors": (
        "drivers/uke-touch-hid/",
        "drivers/uke-pen/",
        "drivers/uke-kbd/",
        "drivers/uke-sensors/",
        "gpl/uke-touch-thp/",
    ),
}


def main() -> int:
    ap = argparse.ArgumentParser(description="Compile C/C++ driver sources for CodeQL/Sonar and optionally emit compile_commands.json")
    ap.add_argument("--arch", choices=("x64", "arm64"), default="x64")
    ap.add_argument("--module", choices=("all", *MODULE_PREFIXES.keys()), default="all", help="Optional driver module shard to compile")
    ap.add_argument("--export-compile-commands", default="", help="Optional path to write compile_commands.json")
    ap.add_argument("--no-compile", action="store_true", help="Only emit compile_commands.json without invoking cl.exe")
    ap.add_argument("--analyze-sarif", default="", help="Optional directory to emit MSVC /analyze SARIF logs per TU")
    args = ap.parse_args()

    vc = find_msvc()
    sdk, sdk_ver = find_sdk()
    temp_root = Path(tempfile.gettempdir()) / ("uke-codeql-build-arm64" if args.arch == "arm64" else "uke-codeql-build-x64")
    arch = "arm64" if args.arch == "arm64" else "x64"
    obj_root = temp_root / "obj"
    obj_root.mkdir(parents=True, exist_ok=True)
    wdk, wdk_ver = ensure_wdk(temp_root)

    cl_exe = vc / ("bin/Hostx64/arm64/cl.exe" if arch == "arm64" else "bin/Hostx64/x64/cl.exe")
    if not cl_exe.is_file():
        raise SystemExit(f"cl.exe not found at {cl_exe}")

    base_env = os.environ.copy()
    base_env["PATH"] = str(cl_exe.parent) + os.pathsep + base_env.get("PATH", "")

    um_inc = [
        str(vc / "include"),
        str(sdk / f"Include/{sdk_ver}/ucrt"),
        str(sdk / f"Include/{sdk_ver}/shared"),
        str(sdk / f"Include/{sdk_ver}/um"),
        str(sdk / f"Include/{sdk_ver}/winrt"),
        str(sdk / f"Include/{sdk_ver}/cppwinrt"),
    ]

    km_inc: list[str] = []
    umdf_inc: list[str] = []
    wificx_inc: list[str] = []
    if wdk is not None and wdk_ver is not None:
        kmdf = latest_subdir(wdk / "Include/wdf/kmdf")
        umdf = latest_subdir(wdk / "Include/wdf/umdf")
        netadp = latest_subdir(wdk / f"Include/{wdk_ver}/km/netcx/kmdf/adapter")
        wificx = latest_subdir(wdk / f"Include/{wdk_ver}/km/wificx")
        wlan = latest_subdir(wdk / f"Include/{wdk_ver}/km/wlan")
        netcx_shared = latest_subdir(sdk / f"Include/{sdk_ver}/shared/netcx/shared") or \
            latest_subdir(wdk / f"Include/{wdk_ver}/shared/netcx/shared")
        spb = latest_subdir(wdk / f"Include/{wdk_ver}/km/spb")
        sercx = latest_subdir(wdk / f"Include/{wdk_ver}/km/sercx")
        km_inc = [
            str(wdk / f"Include/{wdk_ver}/km"),
            str(wdk / f"Include/{wdk_ver}/km/crt"),
            str(wdk / f"Include/{wdk_ver}/shared"),
            str(sdk / f"Include/{sdk_ver}/shared"),
        ]
        for extra in (kmdf, spb, sercx):
            if extra:
                km_inc.append(str(extra))
        km_inc.append(str(vc / "include"))
        wificx_inc = [
            str(wdk / f"Include/{wdk_ver}/km"),
            str(wdk / f"Include/{wdk_ver}/km/crt"),
        ]
        for extra in (netadp, wificx, wlan):
            if extra:
                wificx_inc.append(str(extra))
        wificx_inc.append(str(wdk / f"Include/{wdk_ver}/shared"))
        if kmdf:
            wificx_inc.append(str(kmdf))
        wificx_inc.append(str(sdk / f"Include/{sdk_ver}/shared"))
        if netcx_shared:
            wificx_inc.append(str(netcx_shared))
        umdf_inc = list(um_inc)
        if umdf:
            umdf_inc.insert(1, str(umdf))
        sensors_um = latest_subdir(wdk / f"Include/{wdk_ver}/um/sensors")
        if sensors_um:
            umdf_inc.insert(1, str(sensors_um))
        umdf_inc.insert(1, str(wdk / f"Include/{wdk_ver}/um"))
        umdf_inc.insert(1, str(wdk / f"Include/{wdk_ver}/shared"))

    sources = sorted(list(REPO.rglob("*.c")) + list(REPO.rglob("*.cpp")))
    if args.module != "all":
        prefixes = MODULE_PREFIXES[args.module]
        sources = [
            s for s in sources
            if s.relative_to(REPO).as_posix().startswith(prefixes)
        ]
    compiled = 0
    skipped = 0
    failed: list[tuple[str, str]] = []
    compdb: list[dict[str, object]] = []
    arch_defs = ["/D_ARM64_", "/DARM64"] if arch == "arm64" else ["/D_AMD64_", "/DAMD64"]

    sarif_dir: Path | None = None
    if args.analyze_sarif:
        sarif_dir = _validate_output_path(args.analyze_sarif)
        sarif_dir.mkdir(parents=True, exist_ok=True)
    sarif_warnings = 0

    for src in sources:
        rel = src.relative_to(REPO).as_posix()
        kind = classify_file(src)
        is_cpp = src.suffix.lower() == ".cpp"
        obj_file = obj_root / (rel.replace("/", "_").replace("\\", "_") + ".obj")

        inc_dirs = [str(src.parent)]
        if kind == "gpuhost" or rel.startswith("drivers/uke-gpu/"):
            # Every GPU module resolves its own and shared headers from src/.
            gpu_src = REPO / "drivers/uke-gpu/src"
            if gpu_src.is_dir() and str(gpu_src) not in inc_dirs:
                inc_dirs.append(str(gpu_src))
            # Tests use ../<module>/ and cross-module relative includes.
            if src.parent.name == "test":
                parent_src = src.parent.parent
                if parent_src.is_dir() and str(parent_src) not in inc_dirs:
                    inc_dirs.append(str(parent_src))
        # Include sibling src/ directory for tests/ and bridge/
        if (src.parent.parent / "src").is_dir():
            inc_dirs.append(str(src.parent.parent / "src"))
        if (src.parent.parent / "portable").is_dir():
            inc_dirs.append(str(src.parent.parent / "portable"))
        if (src.parent / "vendor").is_dir():
            inc_dirs.append(str(src.parent / "vendor"))
        if src.parent.name == "vendor":
            inc_dirs.append(str(src.parent.parent))
        if "uke-sensors" in rel and (REPO / "drivers/uke-adsp/src").is_dir():
            inc_dirs.append(str(REPO / "drivers/uke-adsp/src"))
        for shared_sub in (
            "drivers/common/include",
            "drivers/common",
            "drivers/uke-adsp/src",
            "drivers/uke-qup-i2c/src",
            "drivers/uke-qup-uart/src",
            "drivers/uke-spmi/src",
            "drivers/uke-pen/src",
            "drivers/uke-touch-hid/src",
            "drivers/uke-wpss/src",
        ):
            shared_dir = REPO / shared_sub
            if shared_dir.is_dir() and str(shared_dir) not in inc_dirs:
                inc_dirs.append(str(shared_dir))

        env = dict(base_env)
        env["INCLUDE"] = ""
        use_cl = cl_exe if kind in ("km", "wificx", "umdf") else (vc / "bin/Hostx64/x64/cl.exe")
        cmd = [str(use_cl), "/nologo", "/c", "/W3", "/O2", f"/Fo{obj_file}"]
        sys_inc: list[str] = []

        if kind in ("km", "wificx"):
            if not km_inc:
                skipped += 1
                continue
            sys_inc = wificx_inc if kind == "wificx" else km_inc
            cmd.extend([
                "/kernel", "/GS-", *arch_defs,
                "/DUKE_KERNEL_BUILD=1", "/DUNICODE", "/D_UNICODE",
                "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33",
            ])
            if kind == "wificx":
                cmd.extend([
                    "/DNET_VERSION_MAJOR=2", "/DNET_VERSION_MINOR=5",
                    "/DWIFI_VERSION_MAJOR=1", "/DWIFI_VERSION_MINOR=2",
                    "/DNDIS_WDM=1", "/DNDIS_SUPPORT_NDIS685=1", "/DNDIS685=1",
                ])
            else:
                cmd.extend([
                    "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00",
                    "/DWINVER=0x0A00",
                ])
            if is_cpp:
                cmd.extend(["/TP", "/Zc:wchar_t", "/EHs-c-", "/GR-", "/Zc:sizedDealloc-"])
            else:
                cmd.append("/TC")
        elif kind == "gpuhost":
            # Host-only device-independent core: no WDK/kernel headers needed.
            sys_inc = um_inc
            cmd.extend(["/D_CRT_SECURE_NO_WARNINGS", "/D_WIN32_WINNT=0x0A00", "/TC", "/std:c11"])
            cmd.extend(GPU_HOST_DEFINES)
            inc_dirs.append(str(REPO / "drivers/uke-gpu/src"))
        elif kind == "umdf":
            if not umdf_inc:
                skipped += 1
                continue
            sys_inc = umdf_inc
            cmd.extend([
                *arch_defs, "/DUMDF_VERSION_MAJOR=2", "/DUMDF_VERSION_MINOR=33",
                "/DUMDF_USING_NTSTATUS",
                "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00", "/DUNICODE", "/D_UNICODE",
            ])
            cmd.append("/TP" if is_cpp else "/TC")
        else:
            sys_inc = um_inc
            cmd.extend(["/D_CRT_SECURE_NO_WARNINGS", "/D_WIN32_WINNT=0x0A00"])
            if is_cpp:
                cmd.extend(["/TP", "/EHsc", "/std:c++20", "/permissive-", "/utf-8", "/DWIN32_LEAN_AND_MEAN", "/DNOMINMAX"])
            else:
                cmd.extend(["/TC", "/std:c11"])

        for inc in inc_dirs + sys_inc:
            cmd.append("/I" + inc)
        sarif_path: Path | None = None
        if sarif_dir is not None and not args.no_compile:
            sarif_name = rel.replace("/", "_").replace("\\", "_") + ".sarif"
            sarif_path = sarif_dir / sarif_name
            cmd.extend(["/analyze:quiet", "/analyze:autolog-", f"/analyze:log{sarif_path}"])
        cmd.append(str(src))

        compdb.append({
            "directory": str(src.parent),
            "file": str(src),
            "output": str(obj_file),
            "arguments": cmd,
        })
        if args.no_compile:
            compiled += 1
            continue

        res = subprocess.run(cmd, cwd=src.parent, env=env, capture_output=True)
        if res.returncode == 0:
            compiled += 1
            if sarif_path is not None and sarif_path.is_file():
                try:
                    sdata = json.loads(sarif_path.read_text(encoding="utf-8"))
                    for run in sdata.get("runs", []):
                        sarif_warnings += len(run.get("results", []))
                except (OSError, ValueError):
                    pass
        else:
            out = (res.stdout + res.stderr).decode("utf-8", errors="replace").strip()
            failed.append((rel, out.splitlines()[-1] if out else f"rc={res.returncode}"))

    if sarif_dir is not None:
        summary = {
            "arch": arch,
            "module": args.module,
            "compiled": compiled,
            "skipped": skipped,
            "failed": len(failed),
            "sarif_results": sarif_warnings,
        }
        (sarif_dir / "analyze-summary.json").write_text(
            json.dumps(summary, indent=2) + "\n", encoding="utf-8", newline="\n"
        )
        print(f"[codeql_build] /analyze SARIF dir={sarif_dir} results={sarif_warnings}")

    if args.export_compile_commands:
        out_db = _validate_output_path(args.export_compile_commands)
        out_db.parent.mkdir(parents=True, exist_ok=True)
        out_db.write_text(json.dumps(compdb, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"[codeql_build] wrote {len(compdb)} entries to {out_db}")

    print(f"[codeql_build] arch={arch} module={args.module} compiled={compiled} skipped={skipped} failed={len(failed)} total={len(sources)}")
    for rel, msg in failed:
        print(f"  FAIL {rel}: {msg}")
    return 0 if compiled > 0 and not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
