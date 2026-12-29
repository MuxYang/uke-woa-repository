# uke-ufs

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** UFS StorPort miniport  
**Device IDs:** `ACPI\UKE0001`, `ACPI\QCOM24A5`

## v1.0.0.13

Normal I/O uses full-duplex StorPort synchronization. Slot publication, abort
lookup and reset capture share the interrupt lock. A failed stop still completes
all outstanding SRBs with `SRB_STATUS_BUS_RESET`. Adapter removal and S4 stop
drain requests and flush writable LUN 0. Sense data is bounded to 64 bytes.

The ISR acknowledges runtime interrupts before sampling the doorbell. Fatal
controller, UTP and UIC errors mask interrupts and queue a recovery DPC.
Single-lane and generic PA reports on a live link are tolerated until the
fourth UE in a one-second window. Multiple failing lanes, link loss on UE,
valid DL codes or network, transport and DME errors trigger immediate recovery.
Reset tries the configured gear, retries with AHIT off, then skips HS negotiation
for one PWM attempt. A fatal event with AHIT armed disables it for the boot.

In normal mode, send `SRB_IO_CONTROL` with signature `UKEDIAG0`, control code
`1`, standard header size and at least 256 payload bytes. The read-only
[`UDG0` v2 snapshot](src/uke_ufs_diag.h) contains live state, five non-destructive
register reads, 64-bit counters, the last fatal snapshot, and timeout/missed-IRQ
observability. The existing `KUFS` v2 registry record remains 128 bytes. Offline
tests cover the recovery policy, timeout escalation predicate, AHIT fallback, and
codec. Pad 7 fault injection and S4 cycles require hardware.

## v1.0.0.14

Timeout-driven logical-unit resets now snapshot HCS, IS, IE, UTRLRSR, UTRLDBR
and the software active-slot mask before task management. A reset escalates to a
full controller recovery when the run state, interrupt mask, completion/error
status, doorbell ownership, or prior timeout history is unhealthy. A normal ISR
completion clears the consecutive-timeout streak, while reset and abort slot
draining leave it sticky so a second timeout cannot return success after a missed
completion.

AHIT remains enabled at the 150 ms default for healthy Modern Standby power. Any
timeout or requested bus reset that finds AHIT armed latches the fallback off and
records the event before recovery, so the first recovery attempt uses `AHIT=0`.
This addresses the 2026-12-18 Pad 7 `0x154` incident, where nine successful
`RESET_LOGICAL_UNIT` responses over 4.5 minutes delayed a controller reset while
`MemCompression` encountered `STATUS_IN_PAGE_ERROR` / `STATUS_IO_DEVICE_ERROR`.
`StorPortInitializePoFxPower` remains a runtime-power assessment and roadmap
item. It is not enabled until controller idle, AHIT fallback, and dump recovery
telemetry are proven across S0/S3/S4 and Modern Standby cycles.

## v1.0.0.15 (Performance)

- **HS-G5 opt-in negotiation**: Allows `HighSpeedGearMode = 1..5` while keeping the safe default at `3` (`5` is opt-in via registry pending Rate-A/Rate-B validation across SKUs). Uses M-PHY `0x009F` (`RX_HS_ADAPT_INITIAL_CAPABILITY`) for `Gear >= 4` (removed erroneous `0x00A1` `RX_MODE` read), steps down `HS-G5 -> HS-G4 -> HS-G3` on link-change failure, and caps `IS.UPMS` wait to `50 ms` per gear while `InReset` is set so fallback fits inside the `250 ms` reset stall budget.
- **WriteBooster (opt-in)**: Adds `WriteBoosterEnable` (default `0`) and skips enablement when `ReadOnlyMode = 1` or in dump mode. When enabled, queries device/unit descriptors and sets `fWriteBoosterEn` (`0x0E`) plus `fWriteBoosterBufferFlushDuringHibernate` (`0x10`) only (leaving active-state flush `0x0F` off). Telemetry `ConfigFlags` bits 3–6 report support, enablement, shared type, and hibernate-flush state.
- **Interrupt aggregation (`UTRIACR`, opt-in)**: Adds `InterruptAggrCount` (default `0`, disabled) and `InterruptAggrTimeout` (default `1` × 40 µs) while setting `UTRD.Dw0[24]` (`I`) for queue-depth-1 commands when active. Telemetry `ConfigFlags` bit 7 reports `UTRIACR` active.
- **Transfer & host-side optimizations**: Expands `UFS_MAX_PRDT_ENTRIES` to `168` (`UFS_MAX_XFER_BYTES` to `1 MiB`, keeping `1,152 B` `TailPad` ≥ `1,032 B` for 64 UNMAP descriptors), adds `UkeUfsDmaWriteBarrier`/`UkeUfsDmaReadBarrier`/`UkeUfsSlotReleaseBarrier` ARM64 barriers, caches `StorPortGetScatterGatherList` in `HwBuildIo` (cleared symmetrically on completion/error/abort/reset), enables `STOR_PERF_DPC_REDIRECTION`, uses 64-bit aligned `uke_zero`, and trims UPIU zeroing in `UkeUfsEncodeCommand`.

`UKE_UFS_DUMP_DATA_VERSION` is bumped to `3` to reflect the new `UKE_UFS_CONFIG` fields. `UDG0` remains v2 from `1.0.0.14` (`#45`).

## Earlier verification

v1.0.0.5: Fixed DIRQL `UkeUfsInterrupt` W1C ordering (`UFS_REG_IS` cleared with full `__dsb(_ARM64_BARRIER_SY)` barrier before sampling `UFS_REG_UTRLDBR`, plus bounded drain loop), added `StorPortSynchronizeAccess` slot synchronization across `HwStorStartIo`/`Abort`/`ResetLun`/`ResetBus`, and moved slot release after response decode; live-verified on Pad 7 under concurrent 4-worker random 4K/64K write/flush/read + DVFS stress with 0 Event ID 129/153 stalls. Builds cleanly on v1.0.0.4 boot-drive & dump-mode compliance, strictly read-only WLUN `0xC4` RPMB bridge (`"UKERPMB0"`), and surgical GPT-metadata-only A/B slot switch (`"UKEGPT00"`).

## 休眠与写保护

v1.0.0.6 向 Storport 注册 dump pointers 能力，并在普通 miniport 与休眠 miniport 之间传递带版本的配置快照。休眠路径使用单槽同步完成 SCSI 请求，使用控制器支持的 DMA 地址宽度，并校验描述符、响应及实际传输长度。

安装默认值为 `ReadOnlyMode=1`。启用写入时，LUN 0 必须报告 4096 字节逻辑块，配置的闭区间必须位于 `32455424..61949946`。普通 I/O、休眠 I/O 和 UNMAP 共用写窗口。`UKEGPT00` 的块写入另行限制在已启用写入的 LUN 0 的 GPT 元数据范围。RPMB 仅允许只读请求。

`Parameters\Device\AutoHibern8IdleMs` 默认 150 ms，设为 0 可关闭。只有声明 Auto-Hibern8 支持的控制器才会写入 AHIT。休眠写入、控制器初始化和停机阶段关闭 AHIT。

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

SM7675 UFS host controller miniport used as the Windows boot storage path.

## 中文摘要

SM7675 UFS 主机控制器 miniport，Windows 启动存储路径。
