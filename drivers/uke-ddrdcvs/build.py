#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the uke-ddrdcvs bandwidth governor and its x64 host test."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
REPO = ROOT.parents[1]
COMMON = REPO / "drivers" / "common"
VC = Path(os.environ.get("UKE_MSVC_DIR", ""))
WDK_ROOT = Path(os.environ.get("UKE_WDK_ROOT", ""))
SDK = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
OUT = ROOT / "out"
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
OUT_PKG = OUT / "pkg"
WDK = WDK_ROOT / "microsoft.windows.wdk.arm64/c"
SDK_VER = "10.0.26100.0"


def run(cmd: list[str], env: dict[str, str], label: str) -> str:
    res = subprocess.run(
        cmd, env=env, capture_output=True, encoding="utf-8", errors="replace")
    if res.returncode != 0:
        sys.stderr.write(f"[uke-ddrdcvs] {label} FAILED (rc={res.returncode})\n")
        sys.stderr.write(res.stdout or "")
        sys.stderr.write(res.stderr or "")
        raise SystemExit(res.returncode)
    return res.stdout


def main() -> int:
    if not VC.is_dir():
        raise SystemExit("UKE_MSVC_DIR must point to the MSVC toolset directory")
    if not WDK_ROOT.is_dir():
        raise SystemExit("UKE_WDK_ROOT must point to the extracted WDK toolchain root")

    for out_dir in (OUT_X64, OUT_ARM64, OUT_PKG):
        out_dir.mkdir(parents=True, exist_ok=True)

    # Host test: pure bwmon conversion, EMA and three-tier hysteresis policy.
    cl_x64 = VC / "bin/Hostx64/x64/cl.exe"
    env_x64 = os.environ.copy()
    env_x64["PATH"] = str(cl_x64.parent) + os.pathsep + env_x64.get("PATH", "")
    env_x64["INCLUDE"] = os.pathsep.join([
        str(VC / "include"),
        str(SDK / f"Include/{SDK_VER}/ucrt"),
        str(SDK / f"Include/{SDK_VER}/shared"),
        str(SDK / f"Include/{SDK_VER}/um"),
    ])
    env_x64["LIB"] = os.pathsep.join([
        str(VC / "lib/x64"),
        str(SDK / f"Lib/{SDK_VER}/ucrt/x64"),
        str(SDK / f"Lib/{SDK_VER}/um/x64"),
    ])
    host_test = OUT_X64 / "uke_ddr_dcvs_host_test.exe"
    run(
        [
            str(cl_x64), "/nologo", "/W4", "/WX", "/O2",
            f"/Fo{OUT_X64}\\", f"/Fe{host_test}",
            str(ROOT / "tests/uke_ddr_dcvs_host_test.c"),
        ],
        env_x64,
        "compile host test",
    )
    host_out = run([str(host_test)], env_x64, "run host test")
    print(host_out.strip())
    if "UKE_DDR_DCVS_HOST_TEST=PASS" not in host_out:
        raise SystemExit("host test did not report PASS")

    # ARM64 WDM driver. It is a legacy kernel service (no PnP INF); see README.
    cl_arm64 = VC / "bin/Hostx64/arm64/cl.exe"
    env_arm64 = os.environ.copy()
    env_arm64["PATH"] = str(cl_arm64.parent) + os.pathsep + env_arm64.get("PATH", "")
    env_arm64["INCLUDE"] = os.pathsep.join([
        str(ROOT / "src"),
        str(COMMON / "tier3_km"),
        str(COMMON / "include"),
        str(VC / "include"),
        str(WDK / f"Include/{SDK_VER}/km"),
        str(WDK / f"Include/{SDK_VER}/shared"),
        str(SDK / f"Include/{SDK_VER}/shared"),
        str(SDK / f"Include/{SDK_VER}/ucrt"),
    ])
    env_arm64["LIB"] = os.pathsep.join([
        str(WDK / f"Lib/{SDK_VER}/km/ARM64"),
        str(VC / "lib/arm64"),
    ])
    sys_path = OUT_ARM64 / "uke_ddrdcvs.sys"
    run(
        [
            str(cl_arm64), "/nologo", "/TC", "/W4", "/WX",
            "/O2", "/Oi", "/kernel", "/GS", "/Zl",
            "/D_ARM64_", "/DARM64", "/DUKE_KERNEL_BUILD=1",
            "/DUNICODE", "/D_UNICODE",
            "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00", "/DWINVER=0x0A00",
            f"/Fo{OUT_ARM64}\\", str(ROOT / "src/uke_ddr_dcvs.c"),
            f"/Fe{sys_path}", "/link",
            "/DRIVER:WDM", "/SUBSYSTEM:NATIVE,10.00", "/MACHINE:ARM64",
            "/ENTRY:GsDriverEntry", "/NODEFAULTLIB", "/INCREMENTAL:NO",
            "/INTEGRITYCHECK", "/OPT:REF", "/OPT:ICF",
            "bufferoverflowfastfailk.lib", "libcntpr.lib", "ntoskrnl.lib", "hal.lib",
        ],
        env_arm64,
        "compile uke_ddrdcvs.sys",
    )
    shutil.copy2(sys_path, OUT_PKG / "uke_ddrdcvs.sys")
    print(f"Built uke_ddrdcvs.sys ({sys_path.stat().st_size} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
