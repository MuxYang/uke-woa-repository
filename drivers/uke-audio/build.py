# SPDX-License-Identifier: MIT
"""Build and offline-verify UKE clean-room SM7675 AudioReach + 4x FS19xx + WCD939x PortCls WaveRT driver."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent
WPSS_SRC = ROOT.parent / "uke-wpss/src"
ADSP_SRC = ROOT.parent / "uke-adsp/src"
I2C_SRC = ROOT.parent / "uke-qup-i2c/src"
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
PKG_VERSION = "1.0.0.67"

OUT = ROOT / "out"
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
# .50: never write into out/pkg, out/signed, or the active .42 package.
OUT_PKG = OUT / f"unsigned-{PKG_VERSION}"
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
    return hashlib.file_digest(p.open("rb"), "sha256").hexdigest()


def main() -> None:
    # 1. Host unit tests under /O2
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
    test_exe = OUT_X64 / "uke_audio_host_test.exe"
    run_step(
        [
            str(VC / "bin/Hostx64/x64/cl.exe"),
            "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/O2", "/D_CRT_SECURE_NO_WARNINGS",
            "/I" + str(ROOT / "src"),
            str(ROOT / "tests/uke_audio_host_test.c"),
            str(ROOT / "src/uke_audio_fs19xx_proto.c"),
            str(ROOT / "src/uke_audio_mic_proto.c"),
            str(ROOT / "src/uke_audio_ar_proto.c"),
            "/Fe" + str(test_exe),
        ],
        OUT_X64, env_x64, OUT_X64 / "build.log",
    )
    test_out = run_step([str(test_exe)], OUT_X64, env_x64, OUT_X64 / "test.log").strip()
    print(test_out)

    # 2. ARM64 PortCls WDM driver build
    env_arm64 = os.environ.copy()
    env_arm64["PATH"] = str(VC / "bin/Hostx64/arm64") + os.pathsep + env_arm64["PATH"]
    env_arm64["INCLUDE"] = os.pathsep.join([
        str(VC / "include"),
        str(WDK_ARM64 / f"Include/{VERSION}/km"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/ucrt"),
    ])
    env_arm64["LIB"] = os.pathsep.join([
        str(WDK_ARM64 / f"Lib/{VERSION}/km/arm64"),
        str(VC / "lib/arm64"),
    ])

    smc_obj = OUT_ARM64 / "uke_wpss_smc.obj"
    run_step(
        [
            str(VC / "bin/Hostx64/arm64/armasm64.exe"),
            "-nologo",
            str(ROOT.parent / "common/tier2_arch/uke_arm64_smc.asm"),
            "-o", str(smc_obj),
        ],
        OUT_ARM64, env_arm64, OUT_ARM64 / "uke_wpss_smc.log",
    )

    common_flags = [
        str(VC / "bin/Hostx64/arm64/cl.exe"),
        "/nologo", "/c", "/W4", "/WX", "/O2", "/Zi", "/Brepro", "/kernel", "/GS", "/Zl",
        "/D_ARM64_", "/DARM64", "/DUKE_KERNEL_BUILD=1",
        "/DWINNT=1", "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00",
        "/I" + str(ROOT / "src"),
        "/I" + str(ROOT.parent / "common/include"),
        "/I" + str(I2C_SRC),
        "/I" + str(WPSS_SRC),
    ]

    objs = [str(smc_obj)]
    for c_src in [
        ROOT / "src/uke_audio_fs19xx_proto.c",
        ROOT / "src/uke_audio_mic_proto.c",
        ROOT / "src/uke_audio_ar_proto.c",
        ROOT / "src/uke_audio_hw.c",
        I2C_SRC / "uke_qup_i2c_hw.c",
        WPSS_SRC / "uke_wpss_hw.c",
        WPSS_SRC / "uke_wpss_smmu.c",
    ]:
        obj = OUT_ARM64 / (c_src.stem + ".obj")
        run_step(common_flags + ["/TC", str(c_src), "/Fo" + str(obj)], OUT_ARM64, env_arm64, OUT_ARM64 / f"{c_src.stem}.log")
        objs.append(str(obj))

    cpp_src = ROOT / "src/uke_audio_portcls.cpp"
    cpp_obj = OUT_ARM64 / "uke_audio_portcls.obj"
    run_step(
        common_flags + ["/TP", "/EHs-c-", "/GR-", str(cpp_src), "/Fo" + str(cpp_obj)],
        OUT_ARM64, env_arm64, OUT_ARM64 / "uke_audio_portcls.log",
    )
    objs.append(str(cpp_obj))

    sys_out = OUT_ARM64 / "uke_audio.sys"
    run_step(
        [
            str(VC / "bin/Hostx64/arm64/link.exe"),
            "/nologo", "/DRIVER", "/SUBSYSTEM:NATIVE,10.00", "/MACHINE:ARM64",
            "/ENTRY:GsDriverEntry", "/MERGE:_TEXT=.text", "/INTEGRITYCHECK",
            "/Brepro", "/DEBUG", "/PDB:" + str(OUT_ARM64 / "uke_audio.pdb"),
            "/OPT:REF", "/OPT:ICF", "/NODEFAULTLIB",
            *objs,
            "portcls.lib", "stdunk.lib", "ks.lib", "libcntpr.lib", "ntoskrnl.lib", "hal.lib", "BufferOverflowFastFailK.lib",
            "/OUT:" + str(sys_out),
        ],
        OUT_ARM64, env_arm64, OUT_ARM64 / "link.log",
    )

    shutil.copy2(sys_out, OUT_PKG / "uke_audio.sys")
    shutil.copy2(OUT_ARM64 / "uke_audio.pdb", OUT_PKG / "uke_audio.pdb")
    shutil.copy2(ROOT / "uke_audio.inf", OUT_PKG / "uke_audio.inf")

    infverif = WDK_X64 / f"tools/{VERSION}/x64/infverif.exe"
    run_step([str(infverif), "/v", str(OUT_PKG / "uke_audio.inf")], OUT_PKG, os.environ.copy(), OUT_PKG / "infverif.log")
    inf2cat = WDK_X64 / f"bin/{VERSION}/x86/Inf2Cat.exe"
    run_step([str(inf2cat), f"/driver:{OUT_PKG}", "/os:10_VB_ARM64"], OUT_PKG, os.environ.copy(), OUT_PKG / "inf2cat.log")
    assert (OUT_PKG / "uke_audio.cat").exists(), "Inf2Cat did not produce uke_audio.cat"

    driver_ver = next(line.partition("=")[2].strip() for line in (OUT_PKG / "uke_audio.inf").read_text().splitlines()
                      if line.partition("=")[0].strip().casefold() == "driverver")
    inf_version = driver_ver.split(",", 1)[1].strip()
    assert inf_version == PKG_VERSION, f"INF DriverVer {inf_version} != build package {PKG_VERSION}"
    assertions = 0
    for line in test_out.splitlines():
        if line.startswith("UKE_AUDIO_HOST_TEST=PASS"):
            assertions = int(line.rsplit("(", 1)[1].split()[0])
    manifest = {
        "driver": "uke_audio",
        "version": inf_version,
        "package_dir": str(OUT_PKG),
        "status": "UNSIGNED; NOT INSTALLED",
        "host_test": test_out,
        "host_assertions": assertions,
        "sys_sha256": sha(OUT_PKG / "uke_audio.sys"),
        "sys_bytes": (OUT_PKG / "uke_audio.sys").stat().st_size,
        "inf_sha256": sha(OUT_PKG / "uke_audio.inf"),
        "inf_bytes": (OUT_PKG / "uke_audio.inf").stat().st_size,
        "cat_sha256": sha(OUT_PKG / "uke_audio.cat"),
        "cat_bytes": (OUT_PKG / "uke_audio.cat").stat().st_size,
        "pdb_sha256": sha(OUT_PKG / "uke_audio.pdb"),
        "pdb_bytes": (OUT_PKG / "uke_audio.pdb").stat().st_size,
    }
    (OUT_PKG / "build-manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"Built uke_audio.sys ({manifest['sys_bytes']} B, sha256={manifest['sys_sha256']}) "
          f"into {OUT_PKG}")


if __name__ == "__main__":
    main()
