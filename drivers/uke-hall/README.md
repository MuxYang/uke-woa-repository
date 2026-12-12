# uke-hall

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** Dual hall sensor HID  
**Device IDs:** `ACPI\UKEH0001`

## Keyboard posture signal

Version 1.0.0.3 publishes the debounced GPIO 100 sample in the volatile
`Services\uke_hall\Parameters\Live\HallTabletMode` DWORD. A value of 1
suppresses folded Pogo input, 0 allows input and 2 invalidates the sample.
The driver invalidates on poll stop or four consecutive read failures.
The telemetry switch does not control this value. Verification is OFFLINE.

## Verification

v1.0.0.1: Host tests pass (60 assertions); PnP status 0; native Windows Lid Switch (`GUID_DEVICE_SYS_BUTTON` / `GUID_DEVICE_LID`, 100 ms poll + 2-sample stability debounce) verified end-to-end on device (Kernel-Power Event 506/507 `Reason: Lid`, `HallLidCloseCount=3`, `HallLidOpenCount=3`).

## Limits

Expects two GPIO interrupts and two GPIO I/O resources (GPIO99/100) from the ACPI node; the ASL is not part of this repository.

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

Dual hall sensor driver for lid and tablet-mode state, exposed as HID plus native Windows Lid Switch (`GUID_DEVICE_SYS_BUTTON` / `GUID_DEVICE_LID`).

## 中文摘要

双霍尔传感器驱动，上报翻盖与平板模式状态（HID）并实现 Windows 原生盖子开关（合盖休眠、开盖唤醒）。
