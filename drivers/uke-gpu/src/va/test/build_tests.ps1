# SPDX-License-Identifier: MIT
# build_tests.ps1 - Stage 7-B: build & run host unit tests for uke_va.c (x64 MSVC).
# No device, no kernel: safe (zero BSOD risk).
param(
    [string]$MsvcToolsDir = $env:UKE_MSVC_TOOLS_DIR
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src  = Split-Path $here -Parent
$out  = Join-Path $here 'out'

if (-not $MsvcToolsDir) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw "vswhere not found: $vswhere" }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1
    if (-not $vs) { throw "Visual Studio with x64 C++ tools not found" }
    $ver = (Get-Content (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -TotalCount 1).Trim()
    $MsvcToolsDir = Join-Path $vs ('VC\Tools\MSVC\' + $ver)
}
$cl = Join-Path $MsvcToolsDir 'bin\Hostx64\x64\cl.exe'
if (-not (Test-Path $cl)) { throw "cl.exe not found: $cl" }

# MSVC / Windows SDK include+lib paths (cl invoked directly, no vcvars)
$KitsRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10).KitsRoot10
$sdkVer = (Get-ChildItem (Join-Path $KitsRoot 'Include') -Directory | Where-Object { $_.Name -match '^10\.' } | Sort-Object Name -Descending | Select-Object -First 1).Name
if (-not $sdkVer) { throw 'Windows SDK include dir not found' }
$env:INCLUDE = (@(
    (Join-Path $MsvcToolsDir 'include'),
    (Join-Path $KitsRoot "Include\$sdkVer\ucrt"),
    (Join-Path $KitsRoot "Include\$sdkVer\um"),
    (Join-Path $KitsRoot "Include\$sdkVer\shared")
) -join ';')
$env:LIB = (@(
    (Join-Path $MsvcToolsDir 'lib\x64'),
    (Join-Path $KitsRoot "Lib\$sdkVer\ucrt\x64"),
    (Join-Path $KitsRoot "Lib\$sdkVer\um\x64")
) -join ';')

Remove-Item (Join-Path $out '*') -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $out | Out-Null

$exe = Join-Path $out 'test_uke_va.exe'
& $cl /nologo /W3 /WX /Oi /O2 /Zi /DUKE_VA_HOST_TEST=1 /I"$src" /I"$here" `
    "/Fe:$exe" "/Fd:$out\test_uke_va.pdb" `
    "$src\uke_va.c" "$here\test_uke_va.c"
if ($LASTEXITCODE -ne 0) { throw "cl failed rc=$LASTEXITCODE" }

Write-Host ("[build_tests] running " + $exe)
& $exe
$rc = $LASTEXITCODE
Write-Host ("[build_tests] exit=" + $rc)
exit $rc
