# SPDX-License-Identifier: MIT
#Requires -RunAsAdministrator
[CmdletBinding()]
param(
    [string]$SysPath = (Join-Path $PSScriptRoot 'out\pkg\uke_ddrdcvs.sys')
)

$ErrorActionPreference = 'Stop'
$serviceName = 'uke_ddrdcvs'
$target = Join-Path $env:SystemRoot 'System32\drivers\uke_ddrdcvs.sys'

if (-not (Test-Path -LiteralPath $SysPath -PathType Leaf)) {
    throw "Signed driver not found: $SysPath"
}
if (Get-Service -Name $serviceName -ErrorAction SilentlyContinue) {
    throw "Service $serviceName already exists. Stop it (or reboot) before reinstalling this legacy driver."
}

Copy-Item -LiteralPath $SysPath -Destination $target -Force
& sc.exe create $serviceName 'type=' 'kernel' 'start=' 'auto' 'binPath=' $target | Out-Null
if ($LASTEXITCODE -ne 0) { throw "sc.exe create failed ($LASTEXITCODE)" }
& sc.exe start $serviceName | Out-Null
if ($LASTEXITCODE -ne 0) { throw "sc.exe start failed ($LASTEXITCODE)" }
Write-Output "Installed and started $serviceName from $target"
