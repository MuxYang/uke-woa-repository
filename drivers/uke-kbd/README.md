# uke-kbd

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** Nanosic Pogo keyboard and touchpad  
**Device IDs:** `ACPI\UKEK0001`, `ACPI\UKES0060` (inbox `msgpiowin32.inf` binding)

## Verification

v1.0.0.21: Host tests pass (49 assertions); PnP status 0; Pogo hot-plug, cold boot, typing, touchpad, one-shot clean-room 5-step Nanosic mutual authentication via `uke-qtee` (`AuthCompleted=1`, `LastAuthStep=5`, `WatchdogPowerCycleCount=0`, `WatchdogFullResetCount=0`, zero idle re-auths/restarts), Laptop/Slate posture sync via `ACPI\UKES0060` (`PNP0C60` -> `msgpiowin32`, `ConvertibleSlateMode` `1`/`0`), and native Windows 11 HID Keyboard Backlight (`0x0C/0x07`, Dynamic Lighting / `BacklightServer` slider + default `Win+Ctrl+Up/Down` with user-mode hotkey handoff via `\DosDevices\UkeKbd`) verified on device.

Version 1.0.0.32 (OFFLINE) passed the host suite (82 reported checks, including the idle/DRIPS gate, the recovery-step truth table, the `0x24` REAUTH/INIT parse and the partial-reply settle table). The suite also exercises early Hall polls, one-second Slate retries and the three-second authentication gate.

HISTORICAL. On a single user device the explicit `0x24` INIT request was observed at boot and re-authenticated, and after blocking standby the link recovered (`PogoRawStatus` 0x23 -> 0x27, `AuthSuccessCount` 1 -> 11, `ReactivateCount` 1 -> 7, `VhfReportCount` 0 -> 87); it has not been re-verified by the maintainer.

## Limits

Requires the Nanosic MCU firmware from the user's own device (and `uke-qtee` + `devauth.mbn` for mutual authentication); firmware is not in this repository.

The gated idle/DRIPS recovery is independent of the `UkeKbdHealthTick()` state machine (which disarms without recent VHF input) and never probes. It arms only when the pogo is still reported connected with host init done, and either the Auth bit in `PogoRawStatus` stays clear for 3 s or no frame and no interrupt arrives for 10 s. It re-authenticates first and escalates to a single bounded MCU reset-pin pulse after two consecutive failed attempts, with a 15 s minimum interval; the one-shot diag timer is re-armed from `UkeKbdScheduleDeadlines()` for the silence threshold, the Auth-bit debounce, an in-flight attempt and an outstanding probe reply, so a silent link is checked at least once a second. The reset pulse is only queued by the DISPATCH_LEVEL diag timer and is executed in the read work item at PASSIVE_LEVEL under the read lock, because it performs synchronous GPIO I/O, registry writes and `KeDelayExecutionThread()`. A partial authentication reply that refreshes link activity without completing step 3 preserves the in-flight attempt and the failure streak, so repeated partial replies still reach the two-failure reset. An idle keyboard is never probed or power-cycled. Explicit `0x24` REAUTH (`0x64`) / INIT (`0x01`) requests from the MCU always re-authenticate, even when the driver still believes it is authenticated.

## Tablet posture

When the uke-hall driver publishes an active GPIO 100 state in
`Services\uke_hall\Parameters\Live\HallTabletMode`, uke-kbd requests Slate mode
through the existing ACPI UKES0060 indicator and suppresses Pogo input. It
releases any held inputs on entry. When the signal clears, the driver resumes
input and uses its existing Pogo connection and keyboard Hall state to select
the posture. GPIO 99 retains its existing lid behavior.

The live key is volatile and independent of diagnostic logging. Value 2
invalidates the sample on power exit. Four consecutive missing samples
release suppression. Authentication loss uses three elapsed seconds of
interrupt time, independent of the 250 ms posture polling interval. When
a Slate operation fails, the worker waits a full second before retrying
the same posture. The retry limit is 30 attempts.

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

### Local 1.0.0.34 replug test (2026-12-14)

After an explicit Pogo disconnect, the existing 250 ms timer schedules a serialized
status request every ~500 ms for 10 s, then every ~3 s while detached. A connected
report stops polling. Probes are suspended outside D0 and when folded. ReplugQueries
counts requests, ReplugReplies counts Pogo reports in immediate probe reads only,
and ReplugErrors counts failed transfers. Hardware validation pending.
