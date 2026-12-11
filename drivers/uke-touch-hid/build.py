# SPDX-License-Identifier: MIT
"""Build and offline-verify UKE clean-room NT36532 SPI + VHF Touchscreen driver."""
from pathlib import Path
import importlib.util
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parent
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

PKG_VERSION = re.search(r"(?im)^DriverVer[ \t]*=[ \t]*[^,\s]+,([\d.]+)", (ROOT / "uke_touch_hid.inf").read_text())[1]
OUT = ROOT / "out" / PKG_VERSION
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
OUT_PKG = OUT / "pkg"
for d in (OUT_X64, OUT_ARM64, OUT_PKG):
    d.mkdir(parents=True, exist_ok=True)


def run_step(cmd, cwd, env, log_path):
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True)
    text = (res.stdout + res.stderr).decode("utf-8", errors="replace")
    log_path.write_text(text, encoding="utf-8")
    if res.returncode != 0:
        print(text)
        raise SystemExit(res.returncode)
    return text


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def verify_wdf_bind(sys_path: Path) -> dict:
    data = sys_path.read_bytes()
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    num_sec = struct.unpack_from("<H", data, e_lfanew + 6)[0]
    opt_sz = struct.unpack_from("<H", data, e_lfanew + 20)[0]
    image_base = struct.unpack_from("<Q", data, e_lfanew + 24 + 24)[0]
    sec_off = e_lfanew + 24 + opt_sz
    secs = []
    for i in range(num_sec):
        s = data[sec_off + i * 40 : sec_off + (i + 1) * 40]
        secs.append((s[:8].rstrip(b"\x00").decode(errors="ignore"), *struct.unpack_from("<IIII", s, 8)))

    def raw_to_va(r: int):
        for _, _vs, va, _rs, ra in secs:
            if ra <= r < ra + _rs:
                return image_base + va + (r - ra)
        return None

    kmdf_res = None
    for m in re.finditer(re.escape("KmdfLibrary".encode("utf-16le")), data):
        va = raw_to_va(m.start())
        if va:
            for p in re.finditer(re.escape(struct.pack("<Q", va)), data):
                poff = p.start() - 8
                if poff >= 0:
                    sz, _pad, _ptr, maj, minv, bld, fc = struct.unpack_from("<IIQIIII", data, poff)
                    if sz in (0x50, 0x58):
                        kmdf_res = {"size": sz, "major": maj, "minor": minv, "build": bld, "func_count": fc}
    assert kmdf_res and kmdf_res["major"] == 1 and kmdf_res["minor"] == 33, f"Bad WdfBindInfo: {kmdf_res}"

    min_ver_ok = False
    for sname, _vs, _va, rs, ra in secs:
        if ra and rs and sname == ".data":
            sec_bytes = data[ra : ra + rs]
            for off in range(0, len(sec_bytes) - 4, 4):
                if struct.unpack_from("<I", sec_bytes, off)[0] == 0x21:
                    min_ver_ok = True
                    break
    assert min_ver_ok, "WdfMinimumVersionRequired (0x21) missing in .data"
    return {"kmdf": kmdf_res, "min_ver_0x21_present": min_ver_ok}


def main() -> None:
    env_x64 = os.environ.copy()
    env_x64["PATH"] = str(VC / "bin/Hostx64/x64") + os.pathsep + env_x64["PATH"]
    env_x64["INCLUDE"] = os.pathsep.join([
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
    test_exe = OUT_X64 / "uke_touch_host_test.exe"
    run_step(
        [
            str(VC / "bin/Hostx64/x64/cl.exe"),
            "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/O2",
            "/I" + str(ROOT / "src"),
            str(ROOT / "tests/uke_touch_host_test.c"),
            str(ROOT / "src/uke_touch_proto.c"),
            "/Fe" + str(test_exe),
        ],
        OUT_X64, env_x64, OUT_X64 / "build.log",
    )
    test_out = run_step([str(test_exe)], ROOT, env_x64, OUT_X64 / "test.log").strip()
    print(test_out)

    env_arm64 = os.environ.copy()
    env_arm64["PATH"] = str(VC / "bin/Hostx64/arm64") + os.pathsep + env_arm64["PATH"]
    env_arm64["INCLUDE"] = os.pathsep.join([
        str(VC / "include"),
        str(WDK_ARM64 / f"Include/{VERSION}/km"),
        str(WDK_ARM64 / "Include/wdf/kmdf/1.33"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/ucrt"),
    ])
    env_arm64["LIB"] = os.pathsep.join([
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64"),
        str(WDK_ARM64 / "Lib/wdf/kmdf/ARM64/1.33"),
    ])
    sys_unsigned = OUT_ARM64 / "uke_touch_hid_unsigned.sys"
    run_step(
        [
            str(VC / "bin/Hostx64/arm64/cl.exe"),
            "/nologo", "/TC", "/W4", "/WX", "/O2", "/kernel", "/GS", "/Zl",
            "/D_ARM64_", "/DARM64", "/DUKE_KERNEL_BUILD=1",
            "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33",
            "/DKMDF_MINIMUM_VERSION_REQUIRED=33",
            "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00",
            "/I" + str(ROOT / "src"),
            str(ROOT / "src/uke_touch_proto.c"),
            str(ROOT / "src/uke_touch_hid.c"),
            "/Fe" + str(sys_unsigned),
            "/link", "/driver", "/subsystem:native", "/entry:FxDriverEntry",
            "/nodefaultlib", "/incremental:no", "/integritycheck",
            "bufferoverflowfastfailk.lib",
            "wdfdriverentry.lib", "wdfldr.lib", "vhfkm.lib", "libcntpr.lib",
            "ntoskrnl.lib", "hal.lib", "wdmsec.lib",
        ],
        OUT_ARM64, env_arm64, OUT_ARM64 / "build.log",
    )

    run_step(
        [str(VC / "bin/Hostx64/arm64/dumpbin.exe"), "/imports", str(sys_unsigned)],
        OUT_ARM64, env_arm64, OUT_ARM64 / "imports.log",
    )
    binds = verify_wdf_bind(sys_unsigned)
    print("Bind verification:", binds)

    pkg_sys = OUT_PKG / "uke_touch_hid.sys"
    pkg_inf = OUT_PKG / "uke_touch_hid.inf"
    shutil.copy2(sys_unsigned, pkg_sys)
    shutil.copy2(ROOT / "uke_touch_hid.inf", pkg_inf)

    infverif = WDK_X64 / f"tools/{VERSION}/x64/infverif.exe"
    run_step([str(infverif), "/v", str(pkg_inf)], OUT_PKG, os.environ.copy(), OUT_PKG / "infverif.log")

    inf2cat = WDK_X64 / f"bin/{VERSION}/x86/Inf2Cat.exe"
    run_step(
        [str(inf2cat), f"/driver:{OUT_PKG}", "/os:10_VB_ARM64"],
        OUT_PKG, os.environ.copy(), OUT_PKG / "inf2cat.log",
    )
    pkg_cat = OUT_PKG / "uke_touch_hid.cat"
    assert pkg_cat.exists(), "Inf2Cat did not produce uke_touch_hid.cat"

    pen_build_path = ROOT.parent / "uke-pen/build.py"
    spec = importlib.util.spec_from_file_location("uke_pen_build", pen_build_path)
    pen_build = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pen_build)
    pen_build.build_panel_capture(OUT)
    manifest = {
        "status": "OFFLINE BUILT & VERIFIED; PHYSICAL TEST DEFERRED",
        "physical_verified": False,
        "x64_unit_test_passed": True,
        "x64_unit_test_output": test_out,
        "binds": binds,
        "arm64_sys_bytes": sys_unsigned.stat().st_size,
        "arm64_sys_sha256": sha(sys_unsigned),
        "inf_sha256": sha(pkg_inf),
        "cat_bytes": pkg_cat.stat().st_size,
        "cat_sha256": sha(pkg_cat),
        "infverif_passed": True,
        "inf2cat_passed": True,
    }
    (OUT / "build-manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"Built {pkg_sys.name} ({pkg_sys.stat().st_size} B, sha256={sha(pkg_sys)})")


if __name__ == "__main__":
    main()
