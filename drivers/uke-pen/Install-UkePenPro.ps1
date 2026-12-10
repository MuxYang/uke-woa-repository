# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
    Installs and configures the native Focus Pen Pro (P81c) / Focus Pen (M80p)
    driver stack and resident WinRT helpers on Xiaomi Pad 7 (WoA).

.PARAMETER BundleDir
    Directory containing the signed .inf/.cat/.sys/.exe artifacts. Defaults to
    the directory containing this script.

.PARAMETER SkipAutoPair
    Skip registering the UkePenAutoPair interactive task.

.PARAMETER EnableLegacyHook
    Pass --legacy-keyhook to UkePenProRadio.exe (disabled by default because
    uke_pen_hidfix.sys + uke_pen.sys handle gestures natively in-kernel).
#>
[CmdletBinding()]
param(
    [string]$BundleDir = $PSScriptRoot,
    [switch]$SkipAutoPair,
    [switch]$EnableLegacyHook
)

$ErrorActionPreference = 'Stop'

function Assert-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    if (-not $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "Install-UkePenPro.ps1 must be run from an elevated Administrator PowerShell."
    }
}

Assert-Admin

$binDest = Join-Path $env:ProgramFiles "UkeWoA\FocusPen"
New-Item -ItemType Directory -Force -Path $binDest | Out-Null

Write-Host "[1/5] Installing Focus Pen driver INFs from $BundleDir ..." -ForegroundColor Cyan
$infRelPaths = @(
    "uke_touch_hid\uke_touch_hid.inf",
    "uke_battery\uke_battery.inf",
    "uke_pen\uke_pen.inf",
    "uke_pen_hidfix\uke_pen_hidfix.inf"
)
foreach ($rel in $infRelPaths) {
    $candidate = Join-Path $BundleDir "drivers\$rel"
    if (-not (Test-Path $candidate)) {
        $candidate = Join-Path $BundleDir $rel
    }
    if (-not (Test-Path $candidate)) {
        $flat = Join-Path $BundleDir (Split-Path $rel -Leaf)
        if (Test-Path $flat) { $candidate = $flat }
    }
    if (Test-Path $candidate) {
        Write-Host "  pnputil /add-driver $candidate /install"
        & pnputil.exe /add-driver $candidate /install | Out-Host
    } else {
        Write-Warning "Driver INF not found (skipping): $rel"
    }
}

Write-Host "[2/5] Applying native P81c touch & pen defaults ..." -ForegroundColor Cyan
Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
    $_.HardwareID -match 'ACPI\\UKET0001|ACPI\\NVTK0001'
} | ForEach-Object {
    $devParam = "HKLM:\SYSTEM\CurrentControlSet\Enum\$($_.InstanceId)\Device Parameters"
    if (Test-Path $devParam) {
        Set-ItemProperty -Path $devParam -Name "PenEnable" -Type DWord -Value 1
        Set-ItemProperty -Path $devParam -Name "PenSwitchState" -Type DWord -Value 3
        Set-ItemProperty -Path $devParam -Name "PenPalmReject" -Type DWord -Value 1
    }
}

Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
    $_.HardwareID -match 'ACPI\\UKEP0001|ROOT\\UKE_PEN'
} | ForEach-Object {
    $devParam = "HKLM:\SYSTEM\CurrentControlSet\Enum\$($_.InstanceId)\Device Parameters"
    if (Test-Path $devParam) {
        Set-ItemProperty -Path $devParam -Name "PenPanelSource" -Type DWord -Value 1
        Set-ItemProperty -Path $devParam -Name "PenHandParse" -Type DWord -Value 1
        Set-ItemProperty -Path $devParam -Name "PenOnsetWait" -Type DWord -Value 1
        # Select the Windows pen shortcuts by default. Existing explicit
        # squeeze preferences survive reinstall and driver replacement.
        Set-ItemProperty -Path $devParam -Name "PenDoubleTapMode" -Type DWord -Value 3
        if ($null -eq (Get-ItemPropertyValue -Path $devParam -Name "PenSqueezeMode" -ErrorAction SilentlyContinue)) {
            Set-ItemProperty -Path $devParam -Name "PenSqueezeMode" -Type DWord -Value 1
        }
        Set-ItemProperty -Path $devParam -Name "PenSlideMode" -Type DWord -Value 0
        Set-ItemProperty -Path $devParam -Name "PenHapticsEnabled" -Type DWord -Value 1
    }
}

Write-Host "[3/5] Staging resident WinRT helpers to $binDest ..." -ForegroundColor Cyan
foreach ($exe in @("UkePenProRadio.exe", "UkePenAutoPair.exe", "UkePenBridge.exe", "UkePanelCapture.exe")) {
    $srcExe = Join-Path $BundleDir "tools\$exe"
    if (-not (Test-Path $srcExe)) {
        $alt = Join-Path $BundleDir $exe
        if (Test-Path $alt) { $srcExe = $alt }
    }
    if (Test-Path $srcExe) {
        Copy-Item -Force $srcExe (Join-Path $binDest $exe)
    }
}

function Register-LogonHelperTask {
    param(
        [string]$TaskName,
        [string]$ExePath,
        [string]$Arguments = ""
    )
    if (-not (Test-Path $ExePath)) {
        Write-Warning "Helper binary missing, skipping task $TaskName : $ExePath"
        return
    }
    $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
    $action = if ([string]::IsNullOrWhiteSpace($Arguments)) {
        New-ScheduledTaskAction -Execute $ExePath -WorkingDirectory (Split-Path $ExePath)
    } else {
        New-ScheduledTaskAction -Execute $ExePath -Argument $Arguments -WorkingDirectory (Split-Path $ExePath)
    }
    $trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
    $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds 0) -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 1)
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "  Scheduled and started task: $TaskName ($user)"
}

Write-Host "[4/5] Registering interactive helper tasks (BLE Radio + AutoPair) ..." -ForegroundColor Cyan
$radioArgs = "--log `"$binDest\UkePenProRadio.log`""
if ($EnableLegacyHook) { $radioArgs += " --legacy-keyhook" }
Register-LogonHelperTask -TaskName "UkePenProRadio" -ExePath (Join-Path $binDest "UkePenProRadio.exe") -Arguments $radioArgs

if (-not $SkipAutoPair) {
    $pairArgs = "--require-attach --log `"$binDest\UkePenAutoPair.log`""
    Register-LogonHelperTask -TaskName "UkePenAutoPair" -ExePath (Join-Path $binDest "UkePenAutoPair.exe") -Arguments $pairArgs
}

Write-Host "[5/5] Done. Re-dock or wake Focus Pen Pro to verify in Windows Ink / Journal." -ForegroundColor Green
