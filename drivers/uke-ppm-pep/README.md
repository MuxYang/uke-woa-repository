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

## Coordinated idle and SleepStudy

Version 1.0.0.11 recognizes `\_SB.CPU<n>`, `\_SB.CLUS.CPU<n>`, `ACPI\ACPI0007\<n>` and Qualcomm ARMv8 processor instances. In each form, `<n>` is a single digit from 0 through 7. The `ACPI0010` container itself is never claimed as a CPU.

Keep `EnableWfiIdle=1` for firmware stages 1–4. The PEP handles `PEP_NOTIFY_PPM_LPI_SUPPORTED` with `OverrideLpiStates=FALSE`. On ARM64 FxPPM 10.0.26100.9549, successful ACPI `_LPI` initialization selects native processor idle states and any accepted coordinated states. EPSS performance management, DPM and the PDC resiliency callback remain independent of that selection. Setting `EnableWfiIdle=0` also disables the PEP's SleepStudy subsystem provider.

For the PEP fallback, `QUERY_PLATFORM_STATES` reports a single platform state and `QUERY_IDLE_STATES_V2` describes one interruptible WFI state per CPU. Both platform interfaces use loose dependencies for all eight CPUs. Any CPU can initiate coordinated state 0. The legacy platform interface uses CPU0 as initiator. An armed WFI can be woken by an interrupt and cannot guarantee a stable halt. The first CPU reporting a platform exit in IDLE_COMPLETE closes the shared residency interval, including when the hypervisor handled entry.

SleepStudy reports the union of CPU registration and selected D3 veto intervals under `SM7675 / Platform WFI veto`. Each device has its own overlapping counter in 100 ns units. Monitor-only devices and unregistered devices do not veto. `DripsRequireD3Mask` defaults to zero. `RequireRtcD3=1` adds bit 2.

| Bits | Devices in ascending order |
| --- | --- |
| 0–4 | SPMI, buttons, RTC, GPIO, SoC arbiter |
| 5–9 | GPU, Iris, WPSS, Bluetooth, audio |
| 10–14 | Touch, keyboard, backlight, USB PHY, I2C0 |
| 15–19 | I2C3, I2CA, SPI4, UART6, IR |

The PDC idle resiliency callback serializes RPMh requests at PASSIVE_LEVEL. `EnableRpmhSleepSet` in the PEP and `EnableSleepSetVotes` in the arbiter must both be 1. Leave both disabled until firmware validates the sleep sequence. `SleepXoLevel`, `SleepCxLevel` and `SleepMxLevel` are arbiter CmdDb VLVL floors and default to zero. Check `ResiliencyEntries`, `ResiliencyExits`, `RpmhSleepSetArmCount`, and `RpmhSleepSetStatus` after exit. The status preserves an arm error through a successful disarm. A failed disarm takes precedence.

On the tablet, compare `PlatformTests`, `DripsEntryCount`, `DripsExitCount` and `PlatformStateResidencyUs` across a standby cycle, then check `powercfg /sleepstudy` for subsystem data and OS residency. The PEP counters describe coordinated WFI only. Hardware deep sleep still requires separate validation.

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
| 第 1 阶段 | PEP 提供 CPU WFI 与八核协调的平台状态 0。协调接口允许任一 CPU 发起，旧平台接口由 CPU0 发起。可用现有固件进行 Windows 验证。 | `EnableWfiIdle=1`，`RequireRtcD3=0` |
| 第 2 阶段 | PDC 空闲弹性通知在 PASSIVE_LEVEL 触发 RPMh sleep 和 wake TCS 编程。 | PEP 的 `EnableRpmhSleepSet=0`，仲裁器的 `EnableSleepSetVotes=0` |

UEFI 的 `UKE_LPI_STAGE` 为 1–4 时保留 `EnableWfiIdle=1` 和 `OverrideLpiStates=FALSE`。ARM64 FxPPM 10.0.26100.9549 成功初始化 ACPI `_LPI` 后优先使用原生空闲状态。PEP 的 WFI 路径保留作后备，相关计数器只统计该路径。关闭 `EnableWfiIdle` 还会禁用 PEP 的 SleepStudy 子系统统计。

配置和诊断位于对应服务的 `Parameters`。低功耗快路径只更新内存计数，系统进入通知只记内存计数。恢复时由 CPU0 请求一次被动级快照。用 `PlatformStateResidencyUs`、`DripsEntryCount`、`DripsExitCount` 检查 PEP 协调状态活动。Windows 对 SW DRIPS、Directed DRIPS 和 HW DRIPS 的统计以 SleepStudy 为准。

`CsEnterCount` 和 `CsExitCount` 记录 PEP 收到的 S0 系统目标通知边沿。`SystemEnterCount` 和 `SystemResumeCount` 记录全部系统目标通知。DPM 为已知设备同步确认 D-state 通知。`RequireRtcD3=1` 对已注册的 RTC 增加 D3 条件，`ActiveDeviceVetoMask` 的 bit 2 表示 RTC 仍活跃。EPSS 请求继续由 Windows 性能策略管理。

`LowestNonlinearFreqMhz` 与 `LowestFreqMhz` 对齐，且不再在电池熄屏时强制下发硬性频率上限；频率上下限交由 Windows FxPPM 与电源模式覆层管理，息屏功耗由 PSCI 深睡及设备 D3 控制。`PlatformQueries/Tests/Vetoes/Prepares/Rejected` 分别记录平台状态查询、测试、测试否决、准备和执行路径拒绝次数。上述计数均不表示已进入硬件深睡。

Pad 7 DTB 的 `0x40000003`、`0x40000004` 和簇状态 `0x41000044`、`0x41001344`、`0x4100B344` 均为 PSCI 扩展格式的 power-down。CPU 状态带 `local-timer-stop`。为这些状态接入 Windows HAL 恢复入口、GIC／定时器恢复和已验证的 PDC 唤醒链后，才可发布深态。当前 `PsciCpuIdleAvailable=0`。

RPMh 睡眠票按配置降低 ARC 和 BCM 请求，唤醒票恢复已提交的活动值。新的 AMC 事务会先撤销旧快照，成功后重新编程。保留 GCC `BootMask`。
