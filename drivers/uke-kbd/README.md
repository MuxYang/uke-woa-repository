# uke-kbd

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** Nanosic Pogo keyboard and touchpad  
**Device IDs:** `ACPI\UKEK0001`, `ACPI\UKES0060` (inbox `msgpiowin32.inf` binding)

## Verification

v1.0.0.21: Host tests pass (49 assertions); PnP status 0; Pogo hot-plug, cold boot, typing, touchpad, one-shot clean-room 5-step Nanosic mutual authentication via `uke-qtee` (`AuthCompleted=1`, `LastAuthStep=5`, `WatchdogPowerCycleCount=0`, `WatchdogFullResetCount=0`, zero idle re-auths/restarts), Laptop/Slate posture sync via `ACPI\UKES0060` (`PNP0C60` -> `msgpiowin32`, `ConvertibleSlateMode` `1`/`0`), and native Windows 11 HID Keyboard Backlight (`0x0C/0x07`, Dynamic Lighting / `BacklightServer` slider + default `Win+Ctrl+Up/Down` with user-mode hotkey handoff via `\DosDevices\UkeKbd`) verified on device.

## Limits

Requires the Nanosic MCU firmware from the user's own device (and `uke-qtee` + `devauth.mbn` for mutual authentication); firmware is not in this repository.

## Tablet posture

When the uke-hall driver publishes an active GPIO 100 state in
`Services\uke_hall\Parameters\HallTabletMode`, uke-kbd requests Slate mode
through the existing ACPI UKES0060 indicator and suppresses Pogo input. It
releases any held inputs on entry. When the signal clears, the driver resumes
input and uses its existing Pogo connection and keyboard Hall state to select
the posture. GPIO 99 retains its existing lid behavior.

## Build

Prerequisites: MSVC 14.51, WDK/SDK 10.0.26100, Python 3.11+.

```powershell
$env:UKE_MSVC_DIR = "C:\path\to\VC\Tools\MSVC\14.51.36231"
$env:UKE_WDK_ROOT = "C:\path\to\wdk-toolchain"
$env:UKE_SDK_DIR  = "C:\Program Files (x86)\Windows Kits\10"  # optional
python build.py
```

Outputs: `out/x64` (host tests), `out/arm64` (driver), `out/pkg` (INF/CAT).

## Scope

Nanosic Pogo keyboard/touchpad VHF driver.

## 中文摘要

Nanosic Pogo 键盘/触控板 VHF 驱动。
