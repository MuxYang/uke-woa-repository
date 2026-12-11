# SPDX-License-Identifier: MIT
"""Build, test, verify, and package uke_battery.sys for ARM64 WinPE/WoA."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parent
PKG_VERSION = re.search(r"(?im)^DriverVer[ \t]*=[ \t]*[^,\s]+,([\d.]+)", (ROOT / "uke_battery.inf").read_text())[1]
OUT = ROOT / "out" / PKG_VERSION
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
OUT_PKG = OUT / "pkg"

VC = Path(os.environ.get("UKE_MSVC_DIR", ""))
if not VC.is_dir():
    raise SystemExit("UKE_MSVC_DIR must point to the MSVC toolset directory")
SDK = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
WDK_ROOT = Path(os.environ.get("UKE_WDK_ROOT", ""))
WDK_ARM64 = WDK_ROOT / "microsoft.windows.wdk.arm64/c"
WDK_X64 = WDK_ROOT / "microsoft.windows.wdk.x64/c"
if not WDK_ROOT.is_dir():
    raise SystemExit("UKE_WDK_ROOT must point to the extracted WDK toolchain root")
VERSION = "10.0.26100.0"
KMDF_VER = "1.33"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def run_step(cmd: list[str], cwd: Path, env: dict[str, str], log_path: Path | None = None) -> str:
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True)
    combined = (res.stdout or "") + (res.stderr or "")
    if log_path is not None:
        log_path.write_text(combined, encoding="utf-8")
    if res.returncode != 0:
        print(f"COMMAND FAILED ({res.returncode}): {' '.join(cmd)}")
        if combined.strip():
            print(combined)
        raise SystemExit(res.returncode)
    return combined


def make_x64_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PATH"] = str(VC / "bin/Hostx64/x64") + os.pathsep + env.get("PATH", "")
    env["INCLUDE"] = os.pathsep.join([
        str(ROOT / "src"),
        str(VC / "include"),
        str(SDK / f"Include/{VERSION}/ucrt"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/um"),
    ])
    env["LIB"] = os.pathsep.join([
        str(VC / "lib/x64"),
        str(SDK / f"Lib/{VERSION}/ucrt/x64"),
        str(SDK / f"Lib/{VERSION}/um/x64"),
    ])
    return env


def make_arm64_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PATH"] = os.pathsep.join([
        str(VC / "bin/Hostx64/arm64"),
        str(VC / "bin/Hostx64/x64"),
        env.get("PATH", ""),
    ])
    env["INCLUDE"] = os.pathsep.join([
        str(ROOT / "src"),
        str(ROOT.parent / "common/include"),
        str(WDK_ARM64 / f"Include/{VERSION}/km"),
        str(WDK_ARM64 / f"Include/{VERSION}/km/crt"),
        str(WDK_ARM64 / f"Include/{VERSION}/shared"),
        str(WDK_ARM64 / f"Include/wdf/kmdf/{KMDF_VER}"),
        str(SDK / f"Include/{VERSION}/shared"),
    ])
    env["LIB"] = os.pathsep.join([
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64"),
        str(WDK_ARM64 / f"Lib/wdf/kmdf/ARM64/{KMDF_VER}"),
    ])
    return env


def parse_pe_rva_map(pe_bytes: bytes) -> list[tuple[int, int, int, int, str, int]]:
    e_lfanew = struct.unpack_from("<I", pe_bytes, 0x3C)[0]
    if pe_bytes[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        raise ValueError("Invalid PE header")
    coff_off = e_lfanew + 4
    _, num_sections, _, _, _, opt_hdr_size, _ = struct.unpack_from("<HHIIIHH", pe_bytes, coff_off)
    opt_off = coff_off + 20
    image_base = struct.unpack_from("<Q", pe_bytes, opt_off + 24)[0]
    sec_off = opt_off + opt_hdr_size
    sections = []
    for idx in range(num_sections):
        off = sec_off + idx * 40
        raw_name = pe_bytes[off:off + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        vsize, va, raw_size, raw_ptr = struct.unpack_from("<IIII", pe_bytes, off + 8)
        sections.append((va, max(vsize, raw_size), raw_ptr, raw_size, raw_name, image_base))
    return sections


def va_to_file_offset(pe_bytes: bytes, abs_va: int) -> int:
    for sec_va, sec_span, raw_ptr, raw_size, _, image_base in parse_pe_rva_map(pe_bytes):
        rva = abs_va - image_base
        if sec_va <= rva < sec_va + min(sec_span, raw_size):
            return raw_ptr + (rva - sec_va)
    raise ValueError(f"VA 0x{abs_va:X} not backed by PE raw data")


def verify_wdf_bind(sys_path: Path, map_path: Path) -> dict:
    pe_bytes = sys_path.read_bytes()
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    sym_addrs: dict[str, int] = {}
    sym_re = re.compile(r"^\s*[0-9a-fA-F]+:[0-9a-fA-F]+\s+(\S+)\s+([0-9a-fA-F]{16})\s+")
    for line in map_text.splitlines():
        m = sym_re.match(line)
        if m:
            sym_addrs[m.group(1)] = int(m.group(2), 16)

    bind_off = va_to_file_offset(pe_bytes, sym_addrs["WdfBindInfo"])
    size, _pad, _comp, major, minor, build, func_count = struct.unpack_from("<IIQIIII", pe_bytes, bind_off)
    if (major, minor) != (1, 33):
        raise RuntimeError(f"Unexpected KMDF bind version {major}.{minor}, expected 1.33")
    min_ver = struct.unpack_from("<I", pe_bytes, va_to_file_offset(pe_bytes, sym_addrs["WdfMinimumVersionRequired"]))[0]
    if min_ver != 0x21:
        raise RuntimeError(f"Unexpected WdfMinimumVersionRequired=0x{min_ver:X}, expected 0x21")
    return {
        "kmdf": {"size": size, "major": major, "minor": minor, "build": build, "func_count": func_count},
        "min_ver_0x21_present": True,
        "min_ver_value": min_ver,
    }


def check_no_readme() -> None:
    readmes = [p for p in OUT_PKG.glob("*") if p.is_file() and p.name.lower().startswith("readme")]
    if readmes:
        raise RuntimeError(f"Forbidden README file(s) found: {readmes}")


def main() -> None:
    check_no_readme()
    for d in (OUT, OUT_X64, OUT_ARM64, OUT_PKG):
        d.mkdir(parents=True, exist_ok=True)

    x64_env = make_x64_env()
    host_exe = OUT_X64 / "uke_battery_host_test.exe"
    run_step(
        [
            str(VC / "bin/Hostx64/x64/cl.exe"),
            "/nologo", "/std:c11", "/O2", "/W4", "/WX",
            str(ROOT / "src/uke_battery_hw.c"),
            str(ROOT / "src/uke_batt_glink.c"),
            str(ROOT / "tests/uke_battery_host_test.c"),
            f"/Fo:{OUT_X64}/",
            f"/Fe:{host_exe}",
        ],
        cwd=OUT_X64,
        env=x64_env,
        log_path=OUT_X64 / "build.log",
    )
    test_out = run_step([str(host_exe)], cwd=OUT_X64, env=x64_env, log_path=OUT_X64 / "host_test.log")
    print(test_out.strip())

    arm_env = make_arm64_env()
    cl_arm64 = str(VC / "bin/Hostx64/arm64/cl.exe")
    link_arm64 = str(VC / "bin/Hostx64/arm64/link.exe")
    dumpbin = str(VC / "bin/Hostx64/arm64/dumpbin.exe")
    sys_path = OUT_ARM64 / "uke_battery.sys"
    map_path = OUT_ARM64 / "uke_battery.map"

    run_step(
        [
            cl_arm64,
            "/nologo", "/c", "/kernel", "/GS", "/Zl", "/O2", "/W4", "/WX",
            "/DUKE_KERNEL_BUILD=1", "/D_ARM64_=1", "/DUNICODE", "/D_UNICODE",
            "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33", "/DKMDF_MINIMUM_VERSION_REQUIRED=33",
            f"/Fo:{OUT_ARM64}/",
            str(ROOT / "src/uke_battery_hw.c"),
            str(ROOT / "src/uke_batt_glink.c"),
            str(ROOT / "src/uke_battery.c"),
        ],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "compile.log",
    )

    run_step(
        [
            link_arm64,
            "/nologo", "/DRIVER", "/SUBSYSTEM:NATIVE,10.00", "/MACHINE:ARM64",
            "/ENTRY:FxDriverEntry", "/NODEFAULTLIB", "/INTEGRITYCHECK", "/OPT:REF", "/OPT:ICF",
            f"/MAP:{map_path}", f"/OUT:{sys_path}",
            str(OUT_ARM64 / "uke_battery_hw.obj"),
            str(OUT_ARM64 / "uke_batt_glink.obj"),
            str(OUT_ARM64 / "uke_battery.obj"),
            "wdfdriverentry.lib", "wdfldr.lib", "battc.lib", "wmilib.lib",
            "libcntpr.lib", "bufferoverflowfastfailk.lib", "ntoskrnl.lib", "hal.lib", "wdmsec.lib",
        ],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "link.log",
    )

    imports_out = run_step(
        [dumpbin, "/imports", str(sys_path)],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "imports.log",
    )
    for req_imp in ("BATTC.SYS", "WMILIB.SYS", "WDFLDR.SYS"):
        if req_imp.lower() not in imports_out.lower():
            raise RuntimeError(f"Expected import {req_imp} missing in uke_battery.sys!")

    bind_info = verify_wdf_bind(sys_path, map_path)
    print(f"Bind verification: {bind_info}")

    pkg_sys = OUT_PKG / "uke_battery.sys"
    pkg_inf = OUT_PKG / "uke_battery.inf"
    shutil.copy2(sys_path, pkg_sys)
    shutil.copy2(ROOT / "uke_battery.inf", pkg_inf)

    infverif_exe = str(WDK_X64 / f"tools/{VERSION}/x64/infverif.exe")
    inf2cat_exe = str(WDK_X64 / f"bin/{VERSION}/x86/Inf2Cat.exe")
    run_step([infverif_exe, "/v", "/w", str(pkg_inf)], cwd=OUT_PKG, env=os.environ.copy(), log_path=OUT_PKG / "infverif.log")
    run_step([inf2cat_exe, f"/driver:{OUT_PKG}", "/os:10_VB_ARM64"], cwd=OUT_PKG, env=os.environ.copy(), log_path=OUT_PKG / "inf2cat.log")

    pkg_cat = OUT_PKG / "uke_battery.cat"
    assert pkg_cat.exists()
    manifest = {
        "driver": "uke_battery",
        "kmdf_version": KMDF_VER,
        "bind_verification": bind_info,
        "host_test": test_out.strip(),
        "imports_preview": [
            line.strip()
            for line in imports_out.splitlines()
            if not line.strip().startswith("Dump of file")
            and line.strip().lower().endswith((".sys", ".exe", ".dll"))
        ],
        "artifacts": {
            ext: {
                "path": str(OUT_PKG / f"uke_battery.{ext}"),
                "size": (OUT_PKG / f"uke_battery.{ext}").stat().st_size,
                "sha256": sha256_file(OUT_PKG / f"uke_battery.{ext}"),
            }
            for ext in ("sys", "inf", "cat")
        },
    }
    (OUT / "build-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    for ext in ("sys", "inf", "cat"):
        a = manifest["artifacts"][ext]
        print(f"uke_battery.{ext}: {a['size']} B, sha256={a['sha256']}")
    check_no_readme()


if __name__ == "__main__":
    main()
