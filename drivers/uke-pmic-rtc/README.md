# uke-pmic-rtc

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** PMK8550 SPMI PMIC RTC  
**Device IDs:** `UKE\SPMI_RTC`

## Verification

Host tests pass; PnP status 0 in the golden baseline.

## Limits

`IOCTL_UKE_RTC_GET_ALARM_STATUS` reports APID, owner, IRQ assertion, and IRQ enable using read-only SPMI transactions. The stock Pad 7 DTB identifies PMK8550 SID 0, alarm peripheral `0x62`, IRQ bit 1. The driver needs verified alarm compare, enable and clear semantics, plus a Windows wake registration path, before it can program alarms.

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

PMK8550 SPMI PMIC real-time clock driver.

## 中文摘要

PMK8550 SPMI PMIC 实时时钟驱动。
