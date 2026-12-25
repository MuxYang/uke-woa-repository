# uke-wpss

**Status:** `PARTIAL`  
**License:** MIT  
**Role:** QCA6750 Wi-Fi 6E  
**Device IDs:** `ACPI\UKEW6750`

## Verification

Host tests pass (3282 assertions); PnP status 0 (2.0.37.34); merged PR #41 (HE160) plus PR #44 (D3/skip-cal) build; 5 GHz HE160 2401 Mbps link and DFS/CSA handling including 160 MHz restart remain hardware-verified; 2.4 GHz A/B and multi-day soak tests remain open.

## 5 GHz HE160 / VHT160

The 5 GHz band advertises 20/40/80/160 MHz, includes channels 120/124/128 for the 100-128 MHz 160 MHz block, and raises the adapter link-layer ceiling to 2.401 Gbps. AP HT/VHT/HE Operation IEs are decoded for both common 160 MHz center encodings (`width=1` with primary-80 CCFS0 + 160 CCFS1, or `width=2` with 160 CCFS0). Connection, scan, VDEV restart, and CSA paths carry `CenterFreq2Mhz`; HE160 uses WMI phymode 20, canonical QCA peer flags (`80MHZ=0x04000000`, `160MHZ=0x40000000`), and two HE-MCS entries (80 MHz + 160 MHz).

## WPSS power lifecycle

Version 2.0.37.12 requests XO ON and CX/MX TURBO for each PAS boot. After SMP2P READY and HANDOVER, WPSS withdraws those client requests through `uke-soc-arb`. The SM7675 arbiter maintains XO at VLVL 0x80 and CX/MX at least 0x40, including any higher votes from other clients. The shared `smpb1`, `smpb2` and `smpb3` supplies stay voted through runtime and CPR updates. After a confirmed PAS stop, shutdown removes the WPSS votes through the arbiter's AlwaysOnProxy protection.

Check `WifiBootProxyMask` after boot and resume. It starts at 7 (XO, CX and MX in bits 0–2) and clears on successful handover. `WifiBootProxyError` records a withdrawal error. READY alone keeps the votes until the existing poll thread observes HANDOVER or the firmware stops. A failed release retains its bit for retry.

## Limits

Requires WCN6750 firmware supplied by the user from their own device; firmware is not in this repository.

## Build

Prerequisites: MSVC 14.51, WDK/SDK 10.0.26100, Python 3.11+.

```powershell
$env:UKE_MSVC_DIR = "C:\path\to\VC\Tools\MSVC\14.51.36231"
$env:UKE_WDK_ROOT = "C:\path\to\wdk-toolchain"
$env:UKE_SDK_DIR  = "C:\Program Files (x86)\Windows Kits\10"  # optional
python build.py
```

The build writes host tests to `out/x64`, the driver to `out/arm64`, and the package to `out/pkg`. Use `python build.py --no-catalog` to run InfVerif and Inf2Cat signability checks when catalog generation and signing happen separately.

## Scope

QCA6750 Wi-Fi 6E WLAN driver (PIL, QMI, SMMU, WifiCx).

## 中文摘要

QCA6750 Wi-Fi 6E WLAN 驱动（PIL、QMI、SMMU、WifiCx）。
