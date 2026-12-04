# SPDX-License-Identifier: MIT
# build_tests.ps1 - Stage 7-B10: build & run unified GPU memory HAL integration tests.
param(
    [string]$MsvcToolsDir = $env:UKE_MSVC_TOOLS_DIR
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$hal  = Split-Path $here -Parent
$src  = Split-Path $hal -Parent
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
    (Join-Path $src 'va\uke_va.c'),
    (Join-Path $src 'smmu\uke_smmu.c'),
    (Join-Path $src 'smmu\uke_smmu_map.c'),
    (Join-Path $src 'smmu\uke_smmu_unmap.c'),
    (Join-Path $src 'smmu\uke_smmu_tlb.c'),
    (Join-Path $src 'smmu\uke_smmu_hw_layout.c'),
    (Join-Path $src 'context\uke_gpu_context.c'),
    (Join-Path $hal 'uke_gpu_memory.c')
)
$defs = @('/DUKE_VA_HOST_TEST=1', '/DUKE_SMMU_HOST_TEST=1', '/DUKE_CONTEXT_HOST_TEST=1')
$inc  = @("/I$src\va", "/I$src\smmu", "/I$src\context", "/I$hal", "/I$here")

$tests = @(
    @{ Name = 'test_gpu_memory_integration'; Src = (Join-Path $here 'test_gpu_memory_integration.c') },
    @{ Name = 'test_release_transaction';   Src = (Join-Path $here 'test_release_transaction.c') }
)
$overall = 0
foreach ($t in $tests) {
    $exe = Join-Path $out ($t.Name + '.exe')
    & $cl /nologo /W3 /WX /Oi /O2 /Zi @defs @inc "/Fe:$exe" "/Fd:$out\$($t.Name).pdb" @module $t.Src
    if ($LASTEXITCODE -ne 0) { throw "cl failed: $($t.Name) rc=$LASTEXITCODE" }
    Write-Host ("[build_tests] running " + $exe)
    & $exe
    $rc = $LASTEXITCODE
    Write-Host ("[build_tests] " + $t.Name + " exit=" + $rc)
    if ($rc -ne 0) { $overall = $rc }
}
Write-Host ("[build_tests] overall exit=" + $overall)
exit $overall
