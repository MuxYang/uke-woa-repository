# uke-ppm-pep

**Status:** `ACCEPTED`  
**License:** MIT  
**Role:** Native Windows Processor Power Management PEP (`SM7675` EPSS)  
**Device IDs:** `ROOT\UKE_PPM_PEP`

## Windows 11 power modes

The v1.0.0.4 INF provisions processor settings for the Best Power Efficiency and Best Performance overlays on AC and battery power. Windows Settings exposes both modes alongside Balanced.

## Verification

v1.0.0.3: Pure WDM driver registering with `PoFxRegisterPlugin` (`StartType = 1`, `System Bus Extender`) and auto-enabling `AllowPepPerfStates = 1`. Decodes the three live Qualcomm EPSS hardware LUT domains (`D0` 0x17D91000 365–1901 MHz, `D1` 0x17D92000 480–2611 MHz, `D2` 0x17D93000 480–2803 MHz) into strictly descending discrete performance states, suppresses false thermal throttling on `+0x308`, and avoids hot-path periodic registry flushes. Live-verified on Pad 7: all 8 logical processors managed by `Power Engine Plugin` (`Kernel-Processor-Power` Event 55 × 8, Event 54 × 0), live DVFS clock & voltage scaling across Silver/Gold/Prime, and `PROCTHROTTLEMAX` cap compliance.

## Limits

Binds to `ROOT\UKE_PPM_PEP` with `DriverUnload = NULL` (Windows does not provide `PoFxUnregisterPlugin` on a live kernel). Provides discrete/continuous CPPC-style frequency scaling without custom platform idle state (LPI) overrides.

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

Native Windows `FxPPM` (`PoFxRegisterPlugin`) driver providing per-cluster EPSS DVFS for Xiaomi Pad 7 (SM7675).

## 中文摘要

SM7675 原生 Windows PPM PEP（`PoFxRegisterPlugin`）驱动，直接基于三簇硬件 EPSS LUT 提供 Silver/Gold/Prime 异构 DVFS 调频。

## Pad 7 平台空闲

| 阶段 | 路径 | 默认配置 |
| --- | --- | --- |
| 第 1 阶段 | PEP 提供 CPU WFI 与八核协调的平台状态 0。CPU0 发起，CPU1–7 依赖 WFI。可用现有固件进行 Windows 验证。 | `EnableWfiIdle=1`，`RequireRtcD3=0` |
| 第 2 阶段 | 常规固件使用 PEP PPM 空闲接口。`UKE_NATIVE_WFI_LPI` 可编译出各 CPU 的 FFH WFI，供单独验证 Windows ACPI 路径。RPMh 实验入口在 PASSIVE_LEVEL 编程 sleep 和 wake TCS。 | PEP 的 `EnableRpmhSleepSet=0`，仲裁器的 `EnableSleepSetVotes=0` |

PEP 返回 `OverrideLpiStates=FALSE`。置位该字段需要另行实现 `LPI_PROCESSOR_STATES` 和 `LPI_COORDINATED_STATES` 描述符，常规固件保持 `_LPI` 关闭以使用已实现的 PPM 协议。

配置和诊断位于对应服务的 `Parameters`。低功耗快路径只更新内存计数，工作项在系统电源通知和首次协调 WFI 后发布注册表快照。用 `PlatformStateResidencyUs`、`DripsEntryCount`、`DripsExitCount` 检查 PEP 协调状态活动。Windows 对 SW DRIPS、Directed DRIPS 和 HW DRIPS 的统计以 SleepStudy 为准。

`CsEnterCount` 和 `CsExitCount` 记录 PEP 收到的 S0 系统目标通知边沿。`SystemEnterCount` 和 `SystemResumeCount` 记录全部系统目标通知。DPM 为已知设备同步确认 D-state 通知。`RequireRtcD3=1` 对已注册的 RTC 增加 D3 条件，`ActiveDeviceVetoMask` 的 bit 2 表示 RTC 仍活跃。EPSS 请求继续由 Windows 性能策略管理。

Pad 7 DTB 的 `0x40000003`、`0x40000004` 和簇状态 `0x41000044`、`0x41001344`、`0x4100B344` 均为 PSCI 扩展格式的 power-down。CPU 状态带 `local-timer-stop`。为这些状态接入 Windows HAL 恢复入口、GIC／定时器恢复和已验证的 PDC 唤醒链后，才可发布深态。当前 `PsciCpuIdleAvailable=0`。

RPMh 初验仅将已通过 AMC 成功提交的 XO／CX／MX ARC 票镜像到两组 TCS。新的 AMC 事务会先撤销旧快照。默认保留 GCC `BootMask` 和客户端票的既有生命周期。
