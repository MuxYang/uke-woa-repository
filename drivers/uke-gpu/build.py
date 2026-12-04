# SPDX-License-Identifier: MIT
"""Build and offline-verify the UKE clean-room Adreno 732 GPU core modules.

This driver publishes the device-independent core of the uke GPU WDDM stack:
SMMU address translation, GPU virtual-address management, context lifecycle,
unified GPU memory, and the WDDM alloc/fault/sched cores. All hardware bring-up,
firmware and kernel-only glue stay in the research tree and are not shipped.

The build runs the complete host test suite with the documented MSVC toolchain
under /W4 /WX /std:c11. No device is required. The ARM64 kernel link is not part
of this release: the driver core is published as RESEARCHING / OFFLINE until the
cold-boot chain is hardware-validated.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent
SRC = ROOT / "src"
OUT = ROOT / "out"
OUT_X64 = OUT / "x64"

# Locate the newest MSVC x64 toolset via vswhere, then the newest installed SDK.
VC = Path(os.environ.get("UKE_MSVC_DIR", ""))
if not VC.is_dir():
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not vswhere.is_file():
        raise SystemExit("MSVC x64 toolset not found: set UKE_MSVC_DIR")
    probe = subprocess.run(
        [str(vswhere), "-latest", "-products", "*",
         "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
         "-property", "installationPath"],
        capture_output=True, text=True,
    )
    vs = Path(probe.stdout.strip().splitlines()[0]) if probe.stdout.strip() else Path("")
    ver_file = vs / "VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt"
    if not ver_file.is_file():
        raise SystemExit("Unable to resolve MSVC toolset version")
    VC = vs / "VC/Tools/MSVC" / ver_file.read_text(encoding="utf-8").strip()

CL = VC / "bin/Hostx64/x64/cl.exe"
if not CL.is_file():
    raise SystemExit("cl.exe not found under %s" % VC)

SDK = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
sdk_versions = sorted(
    (p for p in (SDK / "Include").iterdir() if p.is_dir() and p.name.startswith("10.")),
    key=lambda p: p.name, reverse=True,
)
if not sdk_versions:
    raise SystemExit("Windows SDK not found under %s" % SDK)
VER = sdk_versions[0].name

ENV = os.environ.copy()
ENV["PATH"] = str(CL.parent) + os.pathsep + ENV.get("PATH", "")
ENV["INCLUDE"] = os.pathsep.join([
    str(VC / "include"),
    str(SDK / f"Include/{VER}/ucrt"),
    str(SDK / f"Include/{VER}/um"),
    str(SDK / f"Include/{VER}/shared"),
])
ENV["LIB"] = os.pathsep.join([
    str(VC / "lib/x64"),
    str(SDK / f"Lib/{VER}/ucrt/x64"),
    str(SDK / f"Lib/{VER}/um/x64"),
])

# Each entry: (test name, [defines], [include dirs relative to SRC], [source files relative to SRC], test source)
SMMU_MODULES = [
    "smmu/uke_smmu.c", "smmu/uke_smmu_map.c", "smmu/uke_smmu_unmap.c",
    "smmu/uke_smmu_tlb.c", "smmu/uke_smmu_hw_layout.c",
]
HAL_MODULES = [
    "va/uke_va.c", "smmu/uke_smmu.c", "smmu/uke_smmu_map.c",
    "smmu/uke_smmu_unmap.c", "smmu/uke_smmu_tlb.c", "smmu/uke_smmu_hw_layout.c",
    "context/uke_gpu_context.c", "hal_unified/uke_gpu_memory.c",
]
WDDM_MODULES = [
    "wddm/alloc/uke_alloc_core.c", "wddm/sched/uke_fence_core.c",
    "wddm/sched/uke_submit_core.c", "wddm/fault/uke_fault_core.c",
]
TESTS = [
    ("test_smmu_pte",       ["/DUKE_SMMU_HOST_TEST=1"],     ["smmu"],                         SMMU_MODULES,            "smmu/test/test_smmu_pte.c"),
    ("test_smmu_lifecycle", ["/DUKE_SMMU_HOST_TEST=1"],     ["smmu"],                         SMMU_MODULES,            "smmu/test/test_smmu_lifecycle.c"),
    ("test_smmu_hw_layout", ["/DUKE_SMMU_HOST_TEST=1"],     ["smmu"],                         SMMU_MODULES,            "smmu/test/test_smmu_hw_layout.c"),
    ("test_uke_va",         ["/DUKE_VA_HOST_TEST=1"],       ["va"],                           ["va/uke_va.c"],         "va/test/test_uke_va.c"),
    ("test_context_parity", ["/DUKE_CONTEXT_HOST_TEST=1"],  ["context"],                      ["context/uke_gpu_context.c"], "context/test/test_context_parity.c"),
    ("test_gpu_memory_integration", ["/DUKE_VA_HOST_TEST=1", "/DUKE_SMMU_HOST_TEST=1", "/DUKE_CONTEXT_HOST_TEST=1"],
                                    ["va", "smmu", "context", "hal_unified"], HAL_MODULES,     "hal_unified/test/test_gpu_memory_integration.c"),
    ("test_release_transaction",    ["/DUKE_VA_HOST_TEST=1", "/DUKE_SMMU_HOST_TEST=1", "/DUKE_CONTEXT_HOST_TEST=1"],
                                    ["va", "smmu", "context", "hal_unified"], HAL_MODULES,     "hal_unified/test/test_release_transaction.c"),
    ("test_alloc_core",     ["/DUKE_ALLOC_HOST_TEST=1"],    ["wddm/alloc"],                   ["wddm/alloc/uke_alloc_core.c"], "wddm/alloc/test/test_alloc_core.c"),
    ("test_fault_core",     ["/DUKE_FAULT_HOST_TEST=1"],    ["wddm/fault"],                   ["wddm/fault/uke_fault_core.c"], "wddm/fault/test/test_fault_core.c"),
    ("test_sched_core",     ["/DUKE_SCHED_HOST_TEST=1"],    ["wddm/sched"],                   ["wddm/sched/uke_fence_core.c", "wddm/sched/uke_submit_core.c"], "wddm/sched/test/test_sched_core.c"),
    ("test_wddm_integration", ["/DUKE_ALLOC_HOST_TEST=1", "/DUKE_SCHED_HOST_TEST=1", "/DUKE_FAULT_HOST_TEST=1"],
                              ["wddm/alloc", "wddm/sched", "wddm/fault"], WDDM_MODULES,        "wddm/integration/test/test_wddm_integration.c"),
    ("test_b9_5_core",      ["/DB9_5_HOST_TEST"],           ["b9_5"],                         ["b9_5/b9_5_core.c"],    "b9_5/test/test_b9_5_core.c"),
]


def sha(path: Path) -> str:
    with path.open("rb") as fh:
        return hashlib.file_digest(fh, "sha256").hexdigest()


def run(cmd: list[str], cwd: Path, log: Path) -> str:
    res = subprocess.run(cmd, cwd=cwd, env=ENV, capture_output=True)
    text = (res.stdout + res.stderr).decode("utf-8", errors="replace")
    log.write_text(text, encoding="utf-8")
    if res.returncode != 0:
        print(text)
        raise SystemExit("command failed (%d): %s" % (res.returncode, cmd[0]))
    return text


def main() -> int:
    if OUT.exists():
        shutil.rmtree(OUT)
    OUT_X64.mkdir(parents=True, exist_ok=True)

    results = []
    for name, defines, includes, modules, test_rel in TESTS:
        exe = OUT_X64 / (name + ".exe")
        # /wd4127: CHECK/assert macros compare compile-time constants by design
        # (verifying PTE bit encodings); C4127 is expected in those assertions.
        cmd = [str(CL), "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/wd4127", "/O2", *defines]
        cmd += ["/I" + str(SRC / inc) for inc in includes]
        cmd += ["/I" + str(SRC)]
        cmd += [str(SRC / mod) for mod in modules]
        test_src = SRC / test_rel
        cmd += [str(test_src), "/Fe" + str(exe)]
        run(cmd, OUT_X64, OUT_X64 / (name + ".build.log"))
        out = run([str(exe)], OUT_X64, OUT_X64 / (name + ".test.log")).strip()
        results.append({"test": name, "exit": 0, "output_tail": out.splitlines()[-1] if out else ""})
        print(name + ": PASS")

    print("UKE_GPU_HOST_TEST=PASS (%d host test binaries, /W4 /WX /std:c11)" % len(results))
    manifest = {
        "status": "OFFLINE VERIFIED; PHYSICAL GPU VALIDATION DEFERRED (RESEARCHING)",
        "host_tests_passed": len(results),
        "compiler_flags": ["/TC", "/std:c11", "/W4", "/WX", "/wd4127 (constant CHECK assertions)", "/O2"],
        "results": results,
    }
    (OUT / "build-manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
