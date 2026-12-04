# SPDX-License-Identifier: MIT
# build_tests.ps1 - Stage 7-C5: cross-module integration tests (host).
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$wddm = Split-Path (Split-Path $here -Parent) -Parent   # stage7/src/wddm
$out  = Join-Path $here 'out'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1
if (-not $vs) { throw "Visual Studio x64 tools not found" }
$ver = (Get-Content (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -TotalCount 1).Trim()
$cl = Join-Path $vs ('VC\Tools\MSVC\' + $ver + '\bin\Hostx64\x64\cl.exe')
$KitsRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10).KitsRoot10
$sdk = (Get-ChildItem (Join-Path $KitsRoot 'Include') -Directory | Where-Object { $_.Name -match '^10\.' } | Sort-Object Name -Descending | Select-Object -First 1).Name
$env:INCLUDE = (@((Join-Path $vs ('VC\Tools\MSVC\' + $ver + '\include')),
    (Join-Path $KitsRoot "Include\$sdk\ucrt"), (Join-Path $KitsRoot "Include\$sdk\um"),
    (Join-Path $KitsRoot "Include\$sdk\shared")) -join ';')
$env:LIB = (@((Join-Path $vs ('VC\Tools\MSVC\' + $ver + '\lib\x64')),
    (Join-Path $KitsRoot "Lib\$sdk\ucrt\x64"), (Join-Path $KitsRoot "Lib\$sdk\um\x64")) -join ';')
Remove-Item (Join-Path $out '*') -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $out | Out-Null
$defs = @('/DUKE_ALLOC_HOST_TEST=1', '/DUKE_SCHED_HOST_TEST=1', '/DUKE_FAULT_HOST_TEST=1')
$inc = @("/I$wddm\alloc", "/I$wddm\sched", "/I$wddm\fault", "/I$here")
$exe = Join-Path $out 'test_wddm_integration.exe'
& $cl /nologo /W3 /WX /Oi /O2 /Zi @defs @inc "/Fe:$exe" "/Fd:$out\test.pdb" `
    (Join-Path $wddm 'alloc\uke_alloc_core.c') `
    (Join-Path $wddm 'sched\uke_fence_core.c') (Join-Path $wddm 'sched\uke_submit_core.c') `
    (Join-Path $wddm 'fault\uke_fault_core.c') `
    (Join-Path $here 'test_wddm_integration.c')
if ($LASTEXITCODE -ne 0) { throw "cl failed rc=$LASTEXITCODE" }
Write-Host ("[build_tests] running " + $exe)
& $exe
$rc = $LASTEXITCODE
Write-Host ("[build_tests] exit=" + $rc)
exit $rc
