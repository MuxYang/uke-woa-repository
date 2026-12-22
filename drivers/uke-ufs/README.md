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
`1`, standard header size and at least 216 payload bytes. The read-only
[`UDG0` v1 snapshot](src/uke_ufs_diag.h) contains live state, five non-destructive
register reads, 64-bit counters and the last fatal snapshot. The existing
`KUFS` v2 registry record remains 128 bytes. Offline tests cover the recovery
policy and codec. Pad 7 fault injection and S4 cycles require hardware.

## v1.0.0.15 (Performance)

- **HS-G5 negotiation**: Default `HighSpeedGearMode` raised to `5`, reading `PA_TXHSADAPTTYPE` from M-PHY attribute `0x00A1` (`UFS_MIB_MPHY_RX_G5_ADAPT_CAP`) with fallback to `0x009F`, and stepping down cleanly `HS-G5 -> HS-G4 -> HS-G3` on link-change failure.
- **WriteBooster**: Queries device/unit descriptors and enables `fWriteBoosterEn` (shared UFS 4.0 or LU-dedicated UFS 3.1), hibernate flush, and runtime flush flags when supported. Telemetry `ConfigFlags` bits 3–6 report support, enablement, shared type, and flush state.
- **Interrupt aggregation (`UTRIACR`)**: Adds `InterruptAggrCount` (default `8`) and `InterruptAggrTimeout` (default `1` × 40 µs) while setting `UTRD.Dw0[24]` (`I`) for queue-depth-1 commands to avoid aggregation latency on Q1T1 I/O. Telemetry `ConfigFlags` bit 7 reports `UTRIACR` active.
- **Transfer & host-side optimizations**: Expands `UFS_MAX_PRDT_ENTRIES` to `192` (`UFS_MAX_XFER_BYTES` to `1 MiB`, keeping 768 B `TailPad`), adds `UkeUfsDmaWriteBarrier`/`UkeUfsDmaReadBarrier`/`UkeUfsSlotReleaseBarrier` ARM64 barriers, caches `StorPortGetScatterGatherList` in `HwBuildIo`, enables `STOR_PERF_DPC_REDIRECTION`, and trims UPIU zeroing in `UkeUfsEncodeCommand`.

`UKE_UFS_DUMP_DATA_VERSION` is bumped to `3` to reflect the new `UKE_UFS_CONFIG` fields. `UDG0` remains v1 on this branch (v2 is introduced in the sibling timeout-reset fix PR).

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
