#!/usr/bin/env python3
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

import json
import os
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
NUGET_WDK_PACKAGES = [
    ("microsoft.windows.wdk.x64", "10.0.26100.2454"),
]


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

    # Fetch official Microsoft WDK NuGet package (headers only, outside repo)
    wdk_dir = temp_root / "wdk"
    wdk_dir.mkdir(parents=True, exist_ok=True)
    for pkg_id, fallback_ver in NUGET_WDK_PACKAGES:
        try:
            idx_url = f"https://api.nuget.org/v3-flatcontainer/{pkg_id}/index.json"
            with urllib.request.urlopen(idx_url, timeout=30) as resp:
                versions = json.loads(resp.read().decode("utf-8"))["versions"]
            ver = next((v for v in reversed(versions) if v.startswith("10.0.26100.")), versions[-1])
        except Exception:
            ver = fallback_ver
        nupkg = wdk_dir / f"{pkg_id}.{ver}.nupkg"
        if not nupkg.is_file():
            url = f"https://api.nuget.org/v3-flatcontainer/{pkg_id}/{ver}/{pkg_id}.{ver}.nupkg"
            print(f"[codeql] Fetching {url}")
            urllib.request.urlretrieve(url, nupkg)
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
    if "<ntddk.h>" in txt or "<wdm.h>" in txt or "<wdf.h>" in txt or "<miniport.h>" in txt:
        return "km"
    if "<windows.h>" in txt or rel.startswith("gpl/"):
        return "um"
    return "pure"


def main() -> int:
    vc = find_msvc()
    sdk, sdk_ver = find_sdk()
    temp_root = Path(tempfile.gettempdir()) / "uke-codeql-build"
    obj_root = temp_root / "obj"
    obj_root.mkdir(parents=True, exist_ok=True)
    wdk, wdk_ver = ensure_wdk(temp_root)

    cl_x64 = vc / "bin/Hostx64/x64/cl.exe"
    if not cl_x64.is_file():
        raise SystemExit(f"cl.exe not found at {cl_x64}")

    base_env = os.environ.copy()
    base_env["PATH"] = str(cl_x64.parent) + os.pathsep + base_env.get("PATH", "")

    um_inc = [
        str(vc / "include"),
        str(sdk / f"Include/{sdk_ver}/ucrt"),
        str(sdk / f"Include/{sdk_ver}/shared"),
        str(sdk / f"Include/{sdk_ver}/um"),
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
    compiled = 0
    skipped = 0
    failed: list[tuple[str, str]] = []

    for src in sources:
        rel = src.relative_to(REPO).as_posix()
        if GPU_HOST_ONLY and src.name in GPU_KERNEL_GLUE and \
                rel.startswith("drivers/uke-gpu/"):
            skipped += 1
            continue
        kind = classify_file(src)
        is_cpp = src.suffix.lower() == ".cpp"
        obj_file = obj_root / (rel.replace("/", "_").replace("\\", "_") + ".obj")

        inc_dirs = [str(src.parent)]
        if kind == "gpuhost":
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
        if (src.parent / "vendor").is_dir():
            inc_dirs.append(str(src.parent / "vendor"))
        if src.parent.name == "vendor":
            inc_dirs.append(str(src.parent.parent))
        if "uke-sensors" in rel and (REPO / "drivers/uke-adsp/src").is_dir():
            inc_dirs.append(str(REPO / "drivers/uke-adsp/src"))
        for shared_sub in (
            "drivers/uke-adsp/src",
            "drivers/uke-qup-i2c/src",
            "drivers/uke-qup-uart/src",
            "drivers/uke-spmi/src",
            "drivers/uke-touch-hid/src",
            "drivers/uke-wpss/src",
        ):
            shared_dir = REPO / shared_sub
            if shared_dir.is_dir() and str(shared_dir) not in inc_dirs:
                inc_dirs.append(str(shared_dir))

        env = dict(base_env)
        env["INCLUDE"] = ""
        cmd = [str(cl_x64), "/nologo", "/c", "/W3", "/O2", f"/Fo{obj_file}"]
        sys_inc: list[str] = []

        if kind in ("km", "wificx"):
            if not km_inc:
                skipped += 1
                continue
            sys_inc = wificx_inc if kind == "wificx" else km_inc
            cmd.extend([
                "/kernel", "/GS-", "/D_AMD64_", "/DAMD64",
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
                "/D_AMD64_", "/DAMD64", "/DUMDF_VERSION_MAJOR=2", "/DUMDF_VERSION_MINOR=33",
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
        cmd.append(str(src))

        res = subprocess.run(cmd, cwd=src.parent, env=env, capture_output=True)
        if res.returncode == 0:
            compiled += 1
        else:
            out = (res.stdout + res.stderr).decode("utf-8", errors="replace").strip()
            failed.append((rel, out.splitlines()[-1] if out else f"rc={res.returncode}"))

    print(f"[codeql_build] compiled={compiled} skipped={skipped} failed={len(failed)} total={len(sources)}")
    for rel, msg in failed:
        print(f"  FAIL {rel}: {msg}")
    return 0 if compiled > 0 and not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
