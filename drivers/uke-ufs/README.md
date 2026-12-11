# uke-ufs

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** UFS StorPort miniport  
**Device IDs:** `ACPI\UKE0001`, `ACPI\QCOM24A5`

## Verification

v1.0.0.5: Fixed DIRQL `UkeUfsInterrupt` W1C ordering (`UFS_REG_IS` cleared with full `__dsb(_ARM64_BARRIER_SY)` barrier before sampling `UFS_REG_UTRLDBR`, plus bounded drain loop), added `StorPortSynchronizeAccess` slot synchronization across `HwStorStartIo`/`Abort`/`ResetLun`/`ResetBus`, and moved slot release after response decode; live-verified on Pad 7 under concurrent 4-worker random 4K/64K write/flush/read + DVFS stress with 0 Event ID 129/153 stalls. Builds cleanly on v1.0.0.4 boot-drive & dump-mode compliance, strictly read-only WLUN `0xC4` RPMB bridge (`"UKERPMB0"`), and surgical GPT-metadata-only A/B slot switch (`"UKEGPT00"`).

## 休眠与写保护

v1.0.0.6 向 Storport 注册 dump pointers 能力，并在普通 miniport 与休眠 miniport 之间传递带版本的配置快照。休眠路径使用单槽同步完成 SCSI 请求，使用控制器支持的 DMA 地址宽度，并校验描述符、响应及实际传输长度。

安装默认值为 `ReadOnlyMode=1`。启用写入时，LUN 0 必须报告 4096 字节逻辑块，配置的闭区间必须位于 `32455424..61949946`。普通 I/O、休眠 I/O、UNMAP 和 GPT IOCTL 共用写窗口。原本绕过此窗口的 GPT 元数据写入将返回拒绝。RPMB 保留只读请求。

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
