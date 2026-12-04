# SPDX-License-Identifier: MIT
"""Build and offline-verify UKE Camera v2.0.0.1 (Pure Kernel AVStream Dual-Camera: Rear OV13B10 + Front OV08D10)."""
from pathlib import Path
import hashlib
import json
import os
import shutil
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

OUT = ROOT / "out"
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
OUT_PKG = OUT / "pkg-2.0.0.4-unsigned"
OUT_SYM = OUT / "symbols"
for d in (OUT_X64, OUT_ARM64, OUT_PKG, OUT_SYM):
    d.mkdir(parents=True, exist_ok=True)


def run_step(cmd, cwd, env, log_path):
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True)
    text = (res.stdout + res.stderr).decode("utf-8", errors="replace")
    log_path.write_text(text, encoding="utf-8")
    if res.returncode != 0:
        print(text.encode("ascii", "backslashreplace").decode("ascii"))
        raise SystemExit(res.returncode)
    return text


def sha(p: Path) -> str:
    return hashlib.file_digest(p.open("rb"), "sha256").hexdigest()


def env_x64() -> dict:
    e = os.environ.copy()
    e["PATH"] = str(VC / "bin/Hostx64/x64") + os.pathsep + e["PATH"]
    e["INCLUDE"] = os.pathsep.join([
        str(VC / "include"),
        str(SDK / f"Include/{VERSION}/ucrt"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/um"),
    ])
    e["LIB"] = os.pathsep.join([
        str(VC / "lib/x64"),
        str(SDK / f"Lib/{VERSION}/ucrt/x64"),
        str(SDK / f"Lib/{VERSION}/um/x64"),
    ])
    return e


def env_arm64() -> dict:
    e = os.environ.copy()
    e["PATH"] = str(VC / "bin/Hostx64/arm64") + os.pathsep + e["PATH"]
    e["INCLUDE"] = os.pathsep.join([
        str(WDK_ARM64 / f"Include/{VERSION}/km"),
        str(WDK_ARM64 / f"Include/{VERSION}/km/crt"),
        str(WDK_ARM64 / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(VC / "include"),
    ])
    e["LIB"] = os.pathsep.join([
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64"),
    ])
    return e


def env_arm64_user() -> dict:
    e = os.environ.copy()
    e["PATH"] = str(VC / "bin/Hostx64/arm64") + os.pathsep + e["PATH"]
    e["INCLUDE"] = os.pathsep.join([
        str(VC / "include"),
        str(SDK / f"Include/{VERSION}/ucrt"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/um"),
    ])
    e["LIB"] = os.pathsep.join([
        str(VC / "lib/arm64"),
        str(SDK / f"Lib/{VERSION}/ucrt/arm64"),
        str(SDK / f"Lib/{VERSION}/um/arm64"),
    ])
    return e


def main() -> None:
    e64 = env_x64()
    test_exe = OUT_X64 / "uke_camera_host_test.exe"
    run_step([
        str(VC / "bin/Hostx64/x64/cl.exe"),
        "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/O2", "/Brepro",
        "/D_CRT_SECURE_NO_WARNINGS",
        "/I" + str(ROOT / "src"),
        str(ROOT / "tests/uke_camera_host_test.c"),
        str(ROOT / "src/uke_camera_model.c"),
        str(ROOT / "src/uke_camera_hw.c"),
        str(ROOT / "src/uke_camera_isp.c"),
        "/Fe" + str(test_exe),
    ], OUT_X64, e64, OUT_X64 / "build.log")
    test_out = run_step([str(test_exe)], OUT_X64, e64, OUT_X64 / "test.log").strip()
    print(test_out)
    assert "UKE_CAMERA_HOST_TEST=PASS" in test_out, "Host tests failed!"

    mf_probe_arm64 = OUT_ARM64 / "UkeCameraMfProbe.exe"
    run_step([
        str(VC / "bin/Hostx64/arm64/cl.exe"),
        "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/O2", "/Brepro", "/MT",
        "/D_CRT_SECURE_NO_WARNINGS",
        str(ROOT / "src/UkeCameraMfProbe.c"),
        "/Fe" + str(mf_probe_arm64),
        "/link", "mfplat.lib", "mf.lib", "mfreadwrite.lib", "mfuuid.lib", "ole32.lib",
    ], OUT_ARM64, env_arm64_user(), OUT_ARM64 / "mf-probe-build.log")

    e = env_arm64()
    sys_unsigned = OUT_ARM64 / "uke_camera_unsigned.sys"
    run_step([
        str(VC / "bin/Hostx64/arm64/cl.exe"),
        "/nologo", "/TC", "/W4", "/WX", "/wd4324", "/O2", "/Brepro", "/Zi", "/kernel", "/GS-", "/Zl",
        "/D_ARM64_", "/DARM64", "/DUKE_KERNEL_BUILD=1",
        "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00",
        "/I" + str(ROOT / "src"),
        str(ROOT / "src/uke_camera_model.c"),
        str(ROOT / "src/uke_camera_hw.c"),
        str(ROOT / "src/uke_camera_isp.c"),
        str(ROOT / "src/uke_camera_avstream.c"),
        "/Fe" + str(sys_unsigned),
        "/link", "/driver", "/subsystem:native", "/entry:GsDriverEntry", "/DEBUG",
        "/nodefaultlib", "/incremental:no", "/integritycheck",
        "bufferoverflowfastfailk.lib",
        "ks.lib", "ksguid.lib", "libcntpr.lib",
        "ntoskrnl.lib", "hal.lib",
    ], OUT_ARM64, e, OUT_ARM64 / "build.log")

    headers = run_step([str(VC / "bin/Hostx64/arm64/dumpbin.exe"), "/headers", str(sys_unsigned)],
                       OUT_ARM64, e, OUT_ARM64 / "headers.log")
    imports = run_step([str(VC / "bin/Hostx64/arm64/dumpbin.exe"), "/imports", str(sys_unsigned)],
                       OUT_ARM64, e, OUT_ARM64 / "imports.log")
    assert "AA64" in headers, "Binary is not ARM64!"
    assert "ks.sys" in imports.lower(), "AVStream binary missing ks.sys import!"

    pdb_dst = OUT_SYM / "uke_camera.pdb"
    pdb_src = OUT_ARM64 / "uke_camera_unsigned.pdb"
    if pdb_src.exists():
        shutil.copy2(pdb_src, pdb_dst)

    pkg_sys = OUT_PKG / "uke_camera.sys"
    pkg_inf = OUT_PKG / "uke_camera.inf"
    shutil.copy2(sys_unsigned, pkg_sys)
    shutil.copy2(ROOT / "uke_camera.inf", pkg_inf)

    infverif = WDK_X64 / f"tools/{VERSION}/x64/infverif.exe"
    run_step([str(infverif), "/v", str(pkg_inf)], OUT_PKG,
             os.environ.copy(), OUT_PKG / "infverif.log")

    inf2cat = WDK_X64 / f"bin/{VERSION}/x86/Inf2Cat.exe"
    run_step([str(inf2cat), f"/driver:{OUT_PKG}", "/os:10_VB_ARM64"],
             OUT_PKG, os.environ.copy(), OUT_PKG / "inf2cat.log")
    pkg_cat = OUT_PKG / "uke_camera.cat"
    assert pkg_cat.exists(), "Inf2Cat did not produce uke_camera.cat"

    manifest = {
        "version": "2.0.0.4",
        "status": "OFFLINE BUILT & VERIFIED (Stage 2 AVStream Dual-Camera: Rear OV13B10 + Front OV08D10)",
        "physical_verified": False,
        "x64_unit_test_passed": "UKE_CAMERA_HOST_TEST=PASS" in test_out,
        "x64_unit_test_output": test_out,
        "ks_sys_imported": "ks.sys" in imports.lower(),
        "arm64_machine_aa64": "AA64" in headers,
        "pkg_dir": str(OUT_PKG),
        "arm64_sys_bytes": sys_unsigned.stat().st_size,
        "arm64_sys_sha256": sha(sys_unsigned),
        "pdb_sha256": sha(pdb_dst) if pdb_dst.exists() else None,
        "inf_sha256": sha(pkg_inf),
        "cat_bytes": pkg_cat.stat().st_size,
        "cat_sha256": sha(pkg_cat),
        "mf_probe_arm64_bytes": mf_probe_arm64.stat().st_size,
        "mf_probe_arm64_sha256": sha(mf_probe_arm64),
        "infverif_passed": True,
        "inf2cat_passed": True,
    }
    (OUT / "build-manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"Built {pkg_sys} ({pkg_sys.stat().st_size} B, sha256={sha(pkg_sys)})")
    print(f"Built {pkg_cat} ({pkg_cat.stat().st_size} B, sha256={sha(pkg_cat)})")
    print(f"Built {mf_probe_arm64} ({mf_probe_arm64.stat().st_size} B, sha256={sha(mf_probe_arm64)})")


if __name__ == "__main__":
    main()
