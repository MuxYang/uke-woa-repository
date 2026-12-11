# SPDX-License-Identifier: MIT
"""Build, host-test, InfVerif-check, and catalog uke_ppm_pep.sys (ARM64 WDM)."""
from __future__ import annotations

from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--no-catalog", action="store_true", help="Check signability without generating a catalog")
args = parser.parse_args()
VC = Path(os.environ.get("UKE_MSVC_DIR", ""))
if not VC.is_dir():
    raise SystemExit("UKE_MSVC_DIR must point to the MSVC toolset directory")
SDK = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
WDK_ROOT = Path(os.environ.get("UKE_WDK_ROOT", ""))
if not WDK_ROOT.is_dir():
    raise SystemExit("UKE_WDK_ROOT must point to the extracted WDK toolchain root")
WDK_ARM64 = WDK_ROOT / "microsoft.windows.wdk.arm64/c"
WDK_X64 = WDK_ROOT / "microsoft.windows.wdk.x64/c"
VERSION = "10.0.26100.0"

OUT = ROOT / "out"
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
OUT_PKG = OUT / "pkg"
for d in (OUT_X64, OUT_ARM64, OUT_PKG):
    d.mkdir(parents=True, exist_ok=True)


def run_step(cmd: list[str], cwd: Path, env: dict[str, str], log_path: Path) -> str:
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True)
    text = (res.stdout + res.stderr).decode("utf-8", errors="replace")
    log_path.write_text(text, encoding="utf-8")
    if res.returncode != 0:
        print(text)
        raise SystemExit(res.returncode)
    return text


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_arm64_pe(sys_path: Path) -> dict[str, object]:
    data = sys_path.read_bytes()
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    machine = struct.unpack_from("<H", data, e_lfanew + 4)[0]
    if machine != 0xAA64:
        raise SystemExit(f"Expected ARM64 machine 0xAA64, got 0x{machine:04X}")
    subsys = struct.unpack_from("<H", data, e_lfanew + 24 + 68)[0]
    if subsys != 1:
        raise SystemExit(f"Expected NATIVE subsystem (1), got {subsys}")
    return {"machine": "0xAA64", "subsystem": "NATIVE", "bytes": len(data)}


# 1. Host x64 unit tests for SM7675 EPSS LUT decoding & selection
env_x64 = os.environ.copy()
env_x64["PATH"] = str(VC / "bin/Hostx64/x64") + os.pathsep + env_x64.get("PATH", "")
env_x64["INCLUDE"] = os.pathsep.join([
    str(ROOT / "src"),
    str(VC / "include"),
    str(SDK / f"Include/{VERSION}/ucrt"),
    str(SDK / f"Include/{VERSION}/shared"),
    str(SDK / f"Include/{VERSION}/um"),
])
env_x64["LIB"] = os.pathsep.join([
    str(VC / "lib/x64"),
    str(SDK / f"Lib/{VERSION}/ucrt/x64"),
    str(SDK / f"Lib/{VERSION}/um/x64"),
])
test_exe = OUT_X64 / "uke_ppm_pep_host_test.exe"
run_step(
    [
        str(VC / "bin/Hostx64/x64/cl.exe"),
        "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/O2",
        "/I" + str(ROOT / "src"),
        str(ROOT / "tests/uke_ppm_pep_host_test.c"),
        str(ROOT / "src/uke_epss_hw.c"),
        "/Fe" + str(test_exe),
    ],
    OUT_X64, env_x64, OUT_X64 / "build.log",
)
test_out = run_step([str(test_exe)], OUT_X64, env_x64, OUT_X64 / "test.log").strip()
print(test_out)

# 2. ARM64 WDM PEP driver build
env_arm64 = os.environ.copy()
env_arm64["PATH"] = str(VC / "bin/Hostx64/arm64") + os.pathsep + env_arm64.get("PATH", "")
env_arm64["INCLUDE"] = os.pathsep.join([
    str(ROOT / "src"),
    str(VC / "include"),
    str(WDK_ARM64 / f"Include/{VERSION}/km"),
    str(WDK_ARM64 / f"Include/{VERSION}/shared"),
    str(SDK / f"Include/{VERSION}/shared"),
    str(SDK / f"Include/{VERSION}/ucrt"),
])
env_arm64["LIB"] = str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64")
sys_out = OUT_ARM64 / "uke_ppm_pep.sys"
run_step(
    [
        str(VC / "bin/Hostx64/arm64/cl.exe"),
        "/nologo", "/TC", "/W4", "/WX", "/O2", "/Oi", "/kernel", "/GS", "/Zl",
        "/D_ARM64_", "/DARM64", "/DUKE_KERNEL_BUILD=1",
        "/DUNICODE", "/D_UNICODE",
        "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00", "/DWINVER=0x0A00",
        "/I" + str(ROOT / "src"),
        str(ROOT / "src/uke_epss_hw.c"),
        str(ROOT / "src/uke_ppm_pep.c"),
        "/Fe" + str(sys_out),
        "/link",
        "/DRIVER:WDM", "/SUBSYSTEM:NATIVE,10.00", "/MACHINE:ARM64",
        "/ENTRY:GsDriverEntry", "/NODEFAULTLIB", "/INCREMENTAL:NO",
        "/INTEGRITYCHECK", "/OPT:REF", "/OPT:ICF",
        "bufferoverflowfastfailk.lib", "libcntpr.lib", "ntoskrnl.lib", "hal.lib",
    ],
    OUT_ARM64, env_arm64, OUT_ARM64 / "build.log",
)

pe_info = verify_arm64_pe(sys_out)
imports_out = run_step(
    [str(VC / "bin/Hostx64/arm64/dumpbin.exe"), "/imports", str(sys_out)],
    OUT_ARM64, env_arm64, OUT_ARM64 / "imports.log",
)
if "PoFxRegisterPlugin" not in imports_out:
    raise SystemExit("PoFxRegisterPlugin missing from uke_ppm_pep.sys import table")
print("PE_VERIFIED:", pe_info)

# 3. Package + InfVerif + Inf2Cat verification
pkg_sys = OUT_PKG / "uke_ppm_pep.sys"
pkg_inf = OUT_PKG / "uke_ppm_pep.inf"
shutil.copy2(sys_out, pkg_sys)
shutil.copy2(ROOT / "uke_ppm_pep.inf", pkg_inf)
driver_ver = re.search(r"^DriverVer\s*=\s*[^,\r\n]+,\s*(\d+\.\d+\.\d+\.\d+)\s*$",
                       pkg_inf.read_text(encoding="utf-8"), re.IGNORECASE | re.MULTILINE)
if driver_ver is None:
    raise SystemExit("Invalid DriverVer in packaged INF")

infverif = WDK_X64 / f"tools/{VERSION}/x64/infverif.exe"
run_step([str(infverif), "/v", str(pkg_inf)], OUT_PKG, os.environ.copy(), OUT_PKG / "infverif.log")

inf2cat = WDK_X64 / f"bin/{VERSION}/x86/Inf2Cat.exe"
catalog_args = ["/nocat"] if args.no_catalog else []
run_step([str(inf2cat), f"/driver:{OUT_PKG}", "/os:10_VB_ARM64", *catalog_args],
         OUT_PKG, os.environ.copy(), OUT_PKG / "inf2cat.log")
pkg_cat = OUT_PKG / "uke_ppm_pep.cat"
if not args.no_catalog:
    assert pkg_cat.stat().st_size > 0, "Inf2Cat did not produce a non-empty uke_ppm_pep.cat"

manifest = {
    "driver": "uke_ppm_pep",
    "version": driver_ver[1],
    "x64_unit_test_passed": True,
    "x64_unit_test_output": test_out,
    "pe": pe_info,
    "sys_bytes": pkg_sys.stat().st_size,
    "sys_sha256": sha256_file(pkg_sys),
    "inf_sha256": sha256_file(pkg_inf),
    "catalog_generated": not args.no_catalog,
}
if not args.no_catalog:
    manifest.update(cat_bytes=pkg_cat.stat().st_size, cat_sha256=sha256_file(pkg_cat))
(OUT / "build-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
print(json.dumps(manifest, indent=2))
