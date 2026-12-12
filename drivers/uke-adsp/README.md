# uke-adsp

**Status:** `PARTIAL`  
**License:** MIT  
**Role:** ADSP core subsystem (PIL/GLINK/GPR/QRTR)  
**Device IDs:** `ROOT\UKEADSP0`, `ACPI\UKEA0000`

## Verification

Host tests pass; PnP status 0 (1.0.0.14); GLINK, QRTR, and concurrent FastRPC listener/peer open/close under active audio playback verified on device. Firmware version/hash reporting is still open.

## Telemetry

Version 1.0.0.24 (OFFLINE) adds `AdspArbResult` for the effective connection
result. An empty interface list or a missing registration callback can yield
a successful OS status while the client receives `STATUS_DEVICE_NOT_READY`.
Check the result together with the raw status and step.

`AdspArbFailStep` / `AdspArbStatus` record which `uke-soc-arb` handshake step failed and its NTSTATUS, so a boot-time `STATUS_DEVICE_NOT_READY` is diagnosable without a debugger: `0` = connected, `1` = `IoGetDeviceInterfaces`, `2` = `IoGetDeviceObjectPointer`, `3` = `IRP_MN_QUERY_INTERFACE`, `4` = `RegisterClient`.

## Limits

Requires the ADSP firmware image set from the user's own device; firmware is not in this repository.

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

ADSP PIL/GLINK/GPR/QRTR core subsystem driver.

## 中文摘要

ADSP PIL/GLINK/GPR/QRTR 核心子系统驱动。
