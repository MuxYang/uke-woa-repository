# uke-camera

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** Dual camera AVStream (ks.sys) driver (Rear OV13B10 + Front OV08D10)  
**Device IDs:** `ACPI\UKEC0001`

## Verification

Host tests pass (1,505 assertions including pure-C RAW10->NV12 ISP and AE/AWB); PnP Class=Camera status 0 (2.0.0.4); live Windows 11 FrameServer / Media Foundation streaming verified at 29.93 fps for both Rear OV13B10 (1024x576 NV12, 297 ms startup) and Front OV08D10 (1600x1200 NV12, 328 ms startup) with seamless Rear/Front switching and zero timeouts.

## Limits

Single ACPI\UKEC0001 PDO exposes dual Rear + Front AVStream filter factories serialized by a shared hardware event lock (one sensor streams at a time). Fixed preview resolutions (Rear 1024x576 NV12, Front 1600x1200 NV12) via pure-integer software ISP; hardware VFE/IFE ISP and autofocus VCM are not yet enabled.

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

SM7675 dual-camera pure-kernel AVStream (ks.sys) driver exposing native Windows Camera interfaces for Rear OV13B10 and Front OV08D10.

## 中文摘要

SM7675 双摄纯内核 AVStream (`ks.sys`) 驱动，单 ACPI 节点原生暴露后摄 OV13B10（1024×576@30fps NV12）与前摄 OV08D10（1600×1200@30fps NV12）Windows 相机接口。
