#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build, host-test, and package uke_soc_arb.sys (ARM64 KMDF 1.33)."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
COMMON = ROOT.parent / "common"
OUT_HOST = ROOT / "out" / "host"
OUT_ARM64 = ROOT / "out" / "arm64"
OUT_PKG = ROOT / "out" / "pkg"


def find_msvc() -> Path:
    env = os.environ.get("UKE_MSVC_DIR", "").strip()
    if env and Path(env).is_dir():
        return Path(env).resolve()
    vswhere = (
        Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
        / "Microsoft Visual Studio/Installer/vswhere.exe"
    )
    res = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"], capture_output=True, text=True, check=False)
    vers = sorted((Path(res.stdout.strip()) / "VC/Tools/MSVC").iterdir(), reverse=True)
    return vers[0].resolve()


def find_sdk() -> tuple[Path, str]:
    sdk = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10")).resolve()
    vers = sorted([p.name for p in (sdk / "Include").iterdir() if p.is_dir() and p.name.startswith("10.0.")], reverse=True)
    return sdk, ("10.0.26100.0" if "10.0.26100.0" in vers else vers[0])


def find_wdk() -> Path:
    env = os.environ.get("UKE_WDK_ROOT", "").strip()
    if env and Path(env).is_dir():
        return Path(env).resolve()
    raise SystemExit("UKE_WDK_ROOT is not set")


def run(cmd: list[str], env: dict[str, str], label: str) -> str:
    res = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if res.returncode != 0:
        sys.stderr.write(f"[uke-soc-arb] {label} FAILED (rc={res.returncode})\n{res.stdout}\n{res.stderr}\n")
        raise SystemExit(res.returncode)
    return res.stdout


def main() -> int:
    vc = find_msvc()
    sdk, sdk_ver = find_sdk()
    wdk = find_wdk()

    # Ensure common Tier-1 static lib exists
    proto_lib = COMMON / "out/arm64/libuke_proto.lib"
    if not proto_lib.is_file():
        run([sys.executable, str(COMMON / "build.py")], os.environ.copy(), "build drivers/common")

    OUT_HOST.mkdir(parents=True, exist_ok=True)
    OUT_ARM64.mkdir(parents=True, exist_ok=True)
    OUT_PKG.mkdir(parents=True, exist_ok=True)

    # 1. Host unit tests (x64)
    cl_x64 = vc / "bin/Hostx64/x64/cl.exe"
    env_x64 = os.environ.copy()
    env_x64["PATH"] = str(cl_x64.parent) + os.pathsep + env_x64.get("PATH", "")
    env_x64["INCLUDE"] = os.pathsep.join([
        str(vc / "include"),
        str(sdk / f"Include/{sdk_ver}/ucrt"),
        str(sdk / f"Include/{sdk_ver}/shared"),
        str(sdk / f"Include/{sdk_ver}/um"),
    ])
    env_x64["LIB"] = os.pathsep.join([
        str(vc / "lib/x64"),
        str(sdk / f"Lib/{sdk_ver}/ucrt/x64"),
        str(sdk / f"Lib/{sdk_ver}/um/x64"),
    ])
    test_exe = OUT_HOST / "uke_soc_arb_host_test.exe"
    run(
        [
            str(cl_x64), "/nologo", "/W4", "/WX", "/O2",
            f"/Fo{OUT_HOST}\\", f"/Fe{test_exe}",
            str(ROOT / "test/uke_soc_arb_host_test.c"),
            str(ROOT / "src/uke_soc_arb_hw.c"),
            str(COMMON / "tier1_proto/uke_rpmh_agg.c"),
        ],
        env_x64,
        "compile host test",
    )
    print(run([str(test_exe)], env_x64, "run host test").strip())

    # 2. ARM64 KMDF 1.33 driver build (/GS enabled!)
    wdk_a64 = wdk / "microsoft.windows.wdk.arm64/c"
    wdk_x64 = wdk / "microsoft.windows.wdk.x64/c"
    cl_a64 = vc / "bin/Hostx64/arm64/cl.exe"
    link_a64 = vc / "bin/Hostx64/arm64/link.exe"

    env_a64 = os.environ.copy()
    env_a64["PATH"] = str(cl_a64.parent) + os.pathsep + env_a64.get("PATH", "")
    inc_a64 = [
        str(ROOT / "src"),
        str(COMMON / "include"),
        str(wdk_a64 / f"Include/{sdk_ver}/km"),
        str(wdk_a64 / f"Include/{sdk_ver}/km/crt"),
        str(wdk_a64 / f"Include/{sdk_ver}/shared"),
        str(wdk_a64 / "Include/wdf/kmdf/1.33"),
        str(sdk / f"Include/{sdk_ver}/shared"),
        str(vc / "include"),
    ]
    lib_a64 = [
        str(wdk_a64 / f"Lib/{sdk_ver}/km/arm64"),
        str(wdk_a64 / "Lib/wdf/kmdf/arm64/1.33"),
    ]
    env_a64["INCLUDE"] = os.pathsep.join(inc_a64)
    env_a64["LIB"] = os.pathsep.join(lib_a64)

    objs = []
    for src in (ROOT / "src/uke_soc_arb_hw.c", ROOT / "src/uke_soc_arb.c"):
        obj = OUT_ARM64 / (src.stem + ".obj")
        run(
            [
                str(cl_a64), "/nologo", "/c", "/kernel", "/W4", "/WX", "/wd4324", "/wd4201", "/wd4214", "/utf-8", "/O2", "/Oi", "/GS", "/Zi",
                "/D_ARM64_", "/DARM64", "/DUKE_KERNEL_BUILD=1",
                "/DUNICODE", "/D_UNICODE",
                "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33",
                "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00", "/DWINVER=0x0A00",
                f"/Fd{OUT_ARM64 / 'uke_soc_arb.pdb'}",
                f"/Fo{obj}",
                str(src),
            ],
            env_a64,
            f"compile {src.name}",
        )
        objs.append(obj)

    sys_path = OUT_ARM64 / "uke_soc_arb.sys"
    run(
        [
            str(link_a64), "/nologo", "/DRIVER:WDM", "/SUBSYSTEM:NATIVE,10.00",
            "/MACHINE:ARM64", "/ENTRY:FxDriverEntry", "/NODEFAULTLIB",
            "/INTEGRITYCHECK", "/OPT:REF", "/OPT:ICF", "/DEBUG",
            f"/OUT:{sys_path}",
            f"/PDB:{OUT_ARM64 / 'uke_soc_arb.pdb'}",
            *(str(o) for o in objs),
            str(proto_lib),
            "BufferOverflowFastFailK.lib",
            "libcntpr.lib",
            "wdfdriverentry.lib",
            "wdfldr.lib",
            "ntoskrnl.lib",
            "hal.lib",
        ],
        env_a64,
        "link uke_soc_arb.sys",
    )

    # 3. Package & validate INF + catalog
    shutil.copy2(sys_path, OUT_PKG / "uke_soc_arb.sys")
    shutil.copy2(ROOT / "inf/uke_soc_arb.inf", OUT_PKG / "uke_soc_arb.inf")

    infverif = wdk_x64 / f"tools/{sdk_ver}/x64/infverif.exe"
    if infverif.is_file():
        run([str(infverif), "/v", str(OUT_PKG / "uke_soc_arb.inf")], env_a64, "InfVerif")

    inf2cat = wdk_x64 / f"bin/{sdk_ver}/x86/Inf2Cat.exe"
    if inf2cat.is_file():
        run([str(inf2cat), f"/driver:{OUT_PKG}", "/os:10_VB_ARM64"], env_a64, "Inf2Cat")

    print(f"Built uke_soc_arb.sys ({sys_path.stat().st_size} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
