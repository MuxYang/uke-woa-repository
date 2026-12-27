# uke-ddrdcvs

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** SM7675 DDR bandwidth governor (bwmon5 -> MC4 BCM vote)  
**Device:** `\\.\UkeDdrDcvs` (legacy kernel service `uke_ddrdcvs`; no PnP INF)

This driver samples the `qcom,bwmon5` DDR bandwidth monitor and raises/lowers
MC4 BCM votes for three verified DDR operating points:

| Tier | Vote request (kHz) | MCCC period | Measured clock |
|---|---:|---:|---:|
| 0 | 1,555,000 | 313 ps | 3194 MHz |
| 1 | 3,194,000 | 271 ps | 3690 MHz |
| 2 | 4,224,000 | 236 ps | 4237 MHz |

The requested frequency is not the final hardware frequency; the MCCC period
register is the source of truth. Requests below the platform floor are clamped
to 3194 MHz on Windows.

## Hardware / dependency contract

- AOP CmdDb: `0x81C60000` (64 KiB) for the MC4 entry and its 8-byte aux record
  (`unit=4200`, `width=16`).
- MCCC: `0x240BA000`, period at `+0x50`.
- bwmon5: `0x24091000`, MON3 50 ms window (`SW=960000`), zones sampled at
  `0x44..0x50`. The monitor is reprogrammed for each sample; interrupts stay
  disabled.
- `uke-soc-arb` must be version **1.0.0.12 or newer** (MC4 BCM spec and
  `UKE_RPMH_MAX_CLIENTS=24`). The driver obtains a client handle through
  `GUID_DEVINTERFACE_UKE_SOC_ARB` and sends MC4 votes via `VoteBcmByAddr`
  (CmdDb `0x00050058`). The arbiter holds its shared `RscLock` around the TCS
  update; this driver does not map or write APPS RSC registers.
- This is a legacy kernel service (`sc.exe create ... type= kernel`), not a
  PnP/Fx device. The README documents the contract because there is no INF.

## Control policy

- Every ~200 ms: configure MON3 -> wait 100 ms -> read `MON3_ZONE_MAX[0..3]`
  -> `MBps = ((maxCount + 1) << 16) * 20 / 1e6`.
- EMA: first sample raw, then `(previous + raw) / 2`.
- Hysteresis (MB/s, decimal):
  - enter tier 1 at >= 8,000; tier 1 -> tier 0 at <= 4,000
  - enter tier 2 at >= 40,000; tier 2 -> tier 1 below 32,000; tier 2 -> tier 0 at <= 4,000
- Two consecutive up samples or six down samples are required before a vote.
- Force mode: 0 auto, 1 tier 0, 2 tier 1, 3 tier 2.
- Self-heal: if the observed MCCC period differs from the expected period after
  the last successful vote for three consecutive polls, the current tier is
  re-voted. The `Reasserts` status field counts these repairs.
- Connection diagnostics: `ArbInitStatus` is the raw NTSTATUS from
  `UkeArbClientConnectEx`; `ArbInitFailStep` is 1..4 for interface discovery,
  device open, QUERY_INTERFACE, or RegisterClient respectively. A failed
  connect does not stop the sampling device from being created, so the status
  remains readable.

## IOCTLs

All are `CTL_CODE(FILE_DEVICE_UNKNOWN, function, METHOD_BUFFERED, FILE_ANY_ACCESS)`.

| Function | IOCTL | Purpose |
|---:|---:|---|
| 0x801 | `0x00222004` | GET_INFO: MC4 addr, aux unit/width/vcd, MCCC period |
| 0x802 | `0x00222008` | GET_STATUS: 72-byte `UKE_DDR_GOV_STATUS` |
| 0x803 | `0x0022200C` | SET_FORCE: ULONG mode |

`UKE_DDR_GOV_STATUS` (little-endian): `BandwidthMBps`, `BandwidthRawMBps`,
`State`, `ForceMode`, `Vote`, `PeriodPs`, `MHz`, `LastNtStatus`, `UpStreak`,
`DownStreak`, `Samples`, `Switches`, `Reasserts`, `Reserved0`,
`ArbInitStatus`, `ArbInitFailStep`, then 64-bit `Hz`.

## Build

Set `UKE_MSVC_DIR`, `UKE_WDK_ROOT`, and optionally `UKE_SDK_DIR` as documented
in [docs/build.md](../../docs/build.md), then:

```powershell
cd drivers/uke-ddrdcvs
python build.py
```

Outputs: `out/x64/uke_ddrdcvs_host_test.exe`, `out/arm64/uke_ddrdcvs.sys`,
and `out/pkg/uke_ddrdcvs.sys`. Sign the SYS with your own test certificate
before installing on a test device.

Installation is a legacy kernel service; see `Install-UkeDdrDcvs.ps1` or:

```text
copy out\pkg\uke_ddrdcvs.sys C:\Windows\System32\drivers\uke_ddrdcvs.sys
sc.exe create uke_ddrdcvs type= kernel start= auto binPath= C:\Windows\System32\drivers\uke_ddrdcvs.sys
sc.exe start uke_ddrdcvs
```

Updating an already loaded instance requires a reboot (no unload callback).
Use `sc.exe config uke_ddrdcvs start= demand` before a maintenance reboot if
the driver should not auto-load.

## Verification

Verification label: **LIVE** (Xiaomi Pad 7, SM7675, Windows ARM64).

- Host test: `UKE_DDR_DCVS_HOST_TEST=PASS (pass=28 fail=0)` — covers bwmon count
  conversion, EMA first/smoothed samples, and all hysteresis boundaries.
- ARM64 WDM build: `/W4 /WX` clean.
- Live bandwidth-tier transitions (2026-12-27), with `uke_soc_arb` 1.0.0.12:
  - idle: state 0, 3194 MHz (`bwmon` ~0.7-3 GB/s)
  - 1T membw: state 1, 3690 MHz (vote 12167; ~27-36 GB/s)
  - 2T membw: state 2, 4237 MHz (vote 16091; ~43-45 GB/s)
  - 4T membw: state 2, 4237 MHz (~43-44 GB/s)
  - post-load: back to state 0 at 3194 MHz; `reasserts` remains unchanged in steady state.
  - `ArbInitStatus=0`, `ArbInitFailStep=0`; `CmdDbBcmBound=7`, `ActiveClients=17`.
- Bandwidth benchmark used for the MC4 raise (native ARM64 `membw`, 4 threads,
  128 MiB/thread, 20 loops, 3 repetitions; 1 GB/s = 1e9 byte/s, COPY counts
  read+write):

| 4T metric | 3194 MHz | 4237 MHz | Change |
|---|---:|---:|---:|
| COPY | 32.30 GB/s | 44.43 GB/s | +37.5% |
| READ | 28.60 GB/s | 35.90 GB/s | +25.5% |
| WRITE | 37.58 GB/s | 50.76 GB/s | +35.1% |

The bandwidth benchmark was measured with the MC4 vote prototype; the dynamic
governor was then verified to select the same 3194/3690/4237 points from
bwmon5 readings.

## Limits

- `camera` and `wpss` still write APPS RSC TCS registers directly; this driver
  is serialized with `uke-soc-arb` clients (including MC4) through its RSC
  lock, but a global lock across those two legacy paths is not implemented.
- The Windows DDR floor (3194 MHz) is not lowered by this driver.
- The legacy service has no unload path; a reboot is needed to replace it.

## 中文摘要

`uke-ddrdcvs` 是 Windows on ARM64 的 SM7675 DDR 带宽调频服务：每 ~200ms 读取
`bwmon5` 的真实 DDR 带宽，按三档滞回控制 MC4 BCM vote（3194 / 3690 / 4237 MHz），
通过 `uke-soc-arb` 的 `VoteBcmByAddr` 共享 RSC 锁投票，并带 MCCC period 自愈。
实测 4T COPY/READ/WRITE 由 32.30/28.60/37.58 提升到 44.43/35.90/50.76 GB/s。
本包为 legacy kernel service，无 PnP INF；依赖 `uke_soc_arb` 1.0.0.12+。
`camera`/`wpss` 仍直接写 RSC TCS，未纳入同一把锁；低于 3194 MHz 的平台 floor 未改变。
