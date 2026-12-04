# SPDX-License-Identifier: MIT
# build_tests.ps1 - Stage 7 SMMU extension: build & run host unit tests (x64 MSVC).
# Pure host: no device, no kernel, no deployment.
param(
    [string]$MsvcToolsDir = $env:UKE_MSVC_TOOLS_DIR
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src  = Split-Path $here -Parent
$out  = Join-Path $here 'out'

if (-not $MsvcToolsDir) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1
    if (-not $vs) { throw "Visual Studio x64 tools not found" }
    $ver = (Get-Content (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -TotalCount 1).Trim()
    $MsvcToolsDir = Join-Path $vs ('VC\Tools\MSVC\' + $ver)
}
$cl = Join-Path $MsvcToolsDir 'bin\Hostx64\x64\cl.exe'
if (-not (Test-Path $cl)) { throw "cl.exe not found: $cl" }

$KitsRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10).KitsRoot10
$sdkVer = (Get-ChildItem (Join-Path $KitsRoot 'Include') -Directory |
           Where-Object { $_.Name -match '^10\.' } | Sort-Object Name -Descending |
           Select-Object -First 1).Name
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

$module = @(
    (Join-Path $src 'uke_smmu.c'),
    (Join-Path $src 'uke_smmu_map.c'),
    (Join-Path $src 'uke_smmu_unmap.c'),
    (Join-Path $src 'uke_smmu_tlb.c'),
    (Join-Path $src 'uke_smmu_hw_layout.c')
)
$tests = @(
    @{ Name = 'test_smmu_pte';       Src = (Join-Path $here 'test_smmu_pte.c') },
    @{ Name = 'test_smmu_lifecycle'; Src = (Join-Path $here 'test_smmu_lifecycle.c') },
    @{ Name = 'test_smmu_hw_layout'; Src = (Join-Path $here 'test_smmu_hw_layout.c') }
)

$overall = 0
foreach ($t in $tests) {
    $exe = Join-Path $out ($t.Name + '.exe')
    & $cl /nologo /W3 /WX /Oi /O2 /Zi /DUKE_SMMU_HOST_TEST=1 /I"$src" /I"$here" `
        "/Fe:$exe" "/Fd:$out\$($t.Name).pdb" @module $t.Src
    if ($LASTEXITCODE -ne 0) { throw "cl failed: $($t.Name) rc=$LASTEXITCODE" }
    Write-Host ("[build_tests] running " + $exe)
    & $exe
    $rc = $LASTEXITCODE
    Write-Host ("[build_tests] " + $t.Name + " exit=" + $rc)
    if ($rc -ne 0) { $overall = $rc }
}
Write-Host ("[build_tests] overall exit=" + $overall)
exit $overall
