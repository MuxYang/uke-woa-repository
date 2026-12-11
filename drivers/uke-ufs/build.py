# SPDX-License-Identifier: MIT
"""Build and offline-verify UKE clean-room SM7675 UFS StorPort miniport and driver package."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--no-catalog', action='store_true', help='Check signability without generating a catalog')
args = parser.parse_args()
VC = Path(os.environ.get("UKE_MSVC_DIR", ""))
if not VC.is_dir():
    raise SystemExit("UKE_MSVC_DIR must point to the MSVC toolset directory")
SDK = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
WDK_ROOT = Path(os.environ.get("UKE_WDK_ROOT", ""))
WDK_ARM64 = WDK_ROOT / 'microsoft.windows.wdk.arm64/c'
WDK_X64 = WDK_ROOT / 'microsoft.windows.wdk.x64/c'
if not WDK_ROOT.is_dir():
    raise SystemExit("UKE_WDK_ROOT must point to the extracted WDK toolchain root")
VERSION = '10.0.26100.0'

OUT = ROOT / 'out'
OUT_X64 = OUT / 'x64'
OUT_ARM64 = OUT / 'arm64'
OUT_PKG = OUT / 'pkg'
for d in (OUT_X64, OUT_ARM64, OUT_PKG):
    d.mkdir(parents=True, exist_ok=True)


def run_step(cmd, cwd, env, log_path):
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True)
    text = (res.stdout + res.stderr).decode('utf-8', errors='replace')
    log_path.write_text(text, encoding='utf-8')
    if res.returncode != 0:
        print(text)
        raise SystemExit(res.returncode)
    return text


def sha(p: Path) -> str:
    return hashlib.file_digest(p.open('rb'), 'sha256').hexdigest()


# 1. Host x64 unit tests for UFSHCI codec & structures
env_x64 = os.environ.copy()
env_x64['PATH'] = str(VC / 'bin/Hostx64/x64') + os.pathsep + env_x64['PATH']
env_x64['INCLUDE'] = os.pathsep.join([
    str(VC / 'include'),
    str(SDK / f'Include/{VERSION}/ucrt'),
    str(SDK / f'Include/{VERSION}/shared'),
    str(SDK / f'Include/{VERSION}/um'),
])
env_x64['LIB'] = os.pathsep.join([
    str(VC / 'lib/x64'),
    str(SDK / f'Lib/{VERSION}/ucrt/x64'),
    str(SDK / f'Lib/{VERSION}/um/x64'),
])
test_exe = OUT_X64 / 'uke_ufs_host_test.exe'
run_step(
    [
        str(VC / 'bin/Hostx64/x64/cl.exe'),
        '/nologo', '/TC', '/std:c11', '/W4', '/WX', '/O2',
        '/I' + str(ROOT / 'src'),
        str(ROOT / 'tests/uke_ufs_host_test.c'),
        str(ROOT / 'src/uke_ufs_codec.c'),
        '/Fe' + str(test_exe),
    ],
    OUT_X64, env_x64, OUT_X64 / 'build.log'
)
test_out = run_step([str(test_exe)], OUT_X64, env_x64, OUT_X64 / 'test.log').strip()
print(test_out)

# 2. ARM64 kernel miniport driver build
env_arm64 = os.environ.copy()
env_arm64['PATH'] = str(VC / 'bin/Hostx64/arm64') + os.pathsep + env_arm64['PATH']
env_arm64['INCLUDE'] = os.pathsep.join([
    str(VC / 'include'),
    str(WDK_ARM64 / f'Include/{VERSION}/km'),
    str(SDK / f'Include/{VERSION}/shared'),
    str(SDK / f'Include/{VERSION}/ucrt'),
])
env_arm64['LIB'] = str(WDK_ARM64 / f'Lib/{VERSION}/km/ARM64')
sys_unsigned = OUT_ARM64 / 'uke_ufs_unsigned.sys'
run_step(
    [
        str(VC / 'bin/Hostx64/arm64/cl.exe'),
        '/nologo', '/TC', '/W4', '/WX', '/O2', '/kernel', '/GS-', '/Zl',
        '/D_ARM64_', '/DARM64', '/DUKE_KERNEL_BUILD=1',
        '/DNTDDI_VERSION=0x0A00000C', '/D_WIN32_WINNT=0x0A00',
        '/I' + str(ROOT / 'src'),
        str(ROOT / 'src/uke_ufs_codec.c'),
        str(ROOT / 'src/uke_ufs_hwinit.c'),
        str(ROOT / 'src/uke_ufs_storport.c'),
        '/Fe' + str(sys_unsigned),
        '/link', '/driver', '/subsystem:native', '/entry:DriverEntry',
        '/nodefaultlib', '/incremental:no', '/integritycheck',
        'storport.lib',
    ],
    OUT_ARM64, env_arm64, OUT_ARM64 / 'build.log'
)

# 2b. Verify pure storport.sys-only imports (Microsoft boot-drive / dump-mode compliance)
imports_out = run_step(
    [str(VC / 'bin/Hostx64/arm64/dumpbin.exe'), '/imports', str(sys_unsigned)],
    OUT_ARM64, env_arm64, OUT_ARM64 / 'imports.log'
)
imported_dlls = [
    line.strip().lower()
    for line in imports_out.splitlines()
    if line.strip().lower().endswith(('.sys', '.dll', '.exe'))
    and not line.strip().lower().startswith('dump of file ')
]
assert imported_dlls == ['storport.sys'], f'Non-Storport imports found: {imported_dlls}'
print('IMPORTS_VERIFIED:', imported_dlls)

# 3. Package layout + InfVerif + Inf2Cat verification
pkg_sys = OUT_PKG / 'uke_ufs.sys'
pkg_inf = OUT_PKG / 'uke_ufs.inf'
shutil.copy2(sys_unsigned, pkg_sys)
shutil.copy2(ROOT / 'uke_ufs.inf', pkg_inf)

infverif = WDK_X64 / f'tools/{VERSION}/x64/infverif.exe'
infverif_out = run_step([str(infverif), '/v', str(pkg_inf)], OUT_PKG, os.environ.copy(), OUT_PKG / 'infverif.log')

inf2cat = WDK_X64 / f'bin/{VERSION}/x86/Inf2Cat.exe'
catalog_args = ['/nocat'] if args.no_catalog else []
run_step(
    [str(inf2cat), f'/driver:{OUT_PKG}', '/os:10_VB_ARM64', *catalog_args],
    OUT_PKG, os.environ.copy(), OUT_PKG / 'inf2cat.log'
)
pkg_cat = OUT_PKG / 'uke_ufs.cat'
if not args.no_catalog:
    assert pkg_cat.stat().st_size > 0, 'Inf2Cat did not produce a non-empty uke_ufs.cat'

manifest = {
    'status': 'OFFLINE BUILT & VERIFIED; PHYSICAL TEST DEFERRED',
    'physical_verified': False,
    'x64_unit_test_passed': True,
    'x64_unit_test_output': test_out,
    'arm64_sys_bytes': sys_unsigned.stat().st_size,
    'arm64_sys_sha256': sha(sys_unsigned),
    'inf_sha256': sha(pkg_inf),
    'catalog_generated': not args.no_catalog,
    'infverif_passed': True,
    'inf2cat_passed': True,
    'signing': 'unsigned',
}
if not args.no_catalog:
    manifest.update(cat_bytes=pkg_cat.stat().st_size, cat_sha256=sha(pkg_cat))
(OUT / 'build-manifest.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
print(json.dumps(manifest, indent=2))
