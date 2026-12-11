# uke-pen

**Status:** `ACCEPTED` (M80p baseline & P81c native stack live-verified on Pad 7 / Windows 11)  
**License:** MIT  
**Role:** Integrated native Windows 11 stylus digitizer (Focus Pen Pro P81c `0022:5081` & Focus Pen M80p `0022:4D80`)  
**Device IDs:** `ACPI\UKEP0001`, `BTHLEDEVICE\{00001812-0000-1000-8000-00805F9B34FB}_DEV_VID&010022_PID&5081`

## Verification

- Host tests pass under MSVC `/W4 /WX` (0 failures):
  - `uke_pen_host_test` (876 assertions: 444B composite HID descriptor structural check, 23B Report 1, onset history, confirmed lift, edge deferral, native gestures, radial dial, haptics queue)
  - `uke_pen_hand_test` (135 assertions incl. centi-degree tilt & CSOT/Tianma edge calibration)
  - `uke_pen_hidfix_test` (16 assertions)
  - `uke_bridge_host_test` (76 assertions)
  - `autopair_host_test` (480 assertions incl. P81c `0xFEF5` & dynamic dock MAC swap)
- ARM64 KMDF 1.33 drivers (`uke_touch_hid.sys` 1.0.0.16, `uke_battery.sys` 1.0.0.16, `uke_pen.sys` 1.0.0.11, `uke_pen_hidfix.sys` 1.0.0.8) & helpers (`UkePenBridge.exe`, `UkePanelCapture.exe`, windowless `UkePenAutoPair.exe`, windowless `UkePenProRadio.exe`) compiled, `InfVerif /v` passed, catalog-signed, and live-verified on Xiaomi Pad 7 (Windows 11 26H2 Build 26300):
  - All active ACPI/SPMI DevNodes running cleanly (`PnP status 0`, `need_reboot=False`); VHF `COL01` Pen (`InLen=23 OutLen=7 FeatLen=51`, Feature Report 4 returning all 12 Simple Haptics waveforms + duration table), `COL02` Keyboard, and `COL03` Radial Controller live.
  - Physical Focus Pen Pro (P81c `0022:5081`, FW `1.1.0`, `caps=0x0371`, 95% battery) verified end-to-end: magnetic dock MAC -> `UkePenAutoPair` silent BLE pairing (`protection_ok=1`) -> `uke_pen_hidfix` (`Xiaomi Focus Pen Pro BLE HID Device (Native Filter)`) -> `UkePenProRadio` (`FE10/FE11/FE12` radio init + `5C/5A/5F/63/59/5B/51` configuration).

## Architecture (Native Focus Pen Pro P81c + M80p)

- **`uke_pen_hidfix.sys` (1.0.0.8)**: Lower filter between `mshidumdf` and `WUDFRd` (`HidOverGatt`) for `VID 0x0022 / PID 0x5081` & `0x4D80`. Patches P81c's 137-byte Report Map and forwards Report 5 (pressure), Report 2 (body gestures), and Report 6 (motion) in-kernel directly to `\\.\UkePen` while suppressing raw Report 2/5 keyboard pollution.
- **`uke_pen.sys`**: Exposes a 444-byte Windows 11 native Pen (`0x0D/0x02`, 23-byte Input Report 1 w/ tilt, twist, timestamps, transducer metadata and button state), nested Simple Haptics Controller (`0x0E/0x01`, Feature 4 + Output 5), auxiliary keyboard (`0x01/0x06`, Report 2), and Radial Controller (`0x01/0x0E`, Report 3). It synchronizes panel mode and palm rejection with `uke_touch_hid`.
- **Focus Pen Pro side gestures (1.0.0.15)**: A squeeze holds the primary side button (`0x0D/0x44`) while the pen is in range. By default, double-tap pulses the secondary side button (`0x0D/0x5A`). Up/down slides use the radial dial by default. Existing double-tap settings for eraser or off are preserved. Older installations with the double-tap shortcut mode switch to the secondary button.
- **`UkePenProRadio.exe` & `UkePenAutoPair.exe`**: Resident WinRT BLE FE10/FE11/FE12 radio initializer, inverted-call `IOCTL_UKE_PEN_WAIT_HAPTIC` haptic bridge, dock/BLE battery & display-power sync, and `0xFEF5`/dock-assisted zero-hardcoded-MAC auto-pairing.
- **`Install-UkePenPro.ps1`**: Elevated Windows installer staging all 4 drivers (`uke_touch_hid`, `uke_battery`, `uke_pen`, `uke_pen_hidfix`), registry defaults (`PenSwitchState=3`, `PenPalmReject=1`), and logon helper tasks.

## Limits

Consumes 0x1D panel hand frames from uke-touch-hid and BLE pressure reports via UkePenBridge; requires ACPI\UKEP0001 and a paired Xiaomi Focus Pen.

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

Integrated stylus HID driver combining Novatek panel hand frames and BLE pressure via UkePenBridge.

## 中文摘要

集成手写笔 HID 驱动，融合 Novatek 触控面板手笔帧与 BLE 压感上报。
