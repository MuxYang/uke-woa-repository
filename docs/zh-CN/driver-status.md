[English](../driver-status.md) | 中文

# 驱动状态

状态：`ACCEPTED` 已有真机基线验证；`PARTIAL` 部分路径已验证；`DEPLOYED` 已在真机绑定但无专项验收矩阵；`OFFLINE` 仅主机/离线验证；`RESEARCHING` 已发布与设备无关的核心模块，待真机验证。

## 已发布驱动 - MIT

| 驱动 | 状态 | 说明 | 设备 ID | 验证 |
|---|---|---|---|---|
| `uke-ufs` | ACCEPTED | SM7675 UFS 主机控制器 miniport，Windows 启动存储路径。 | `ACPI\UKE0001`<br>`ACPI\QCOM24A5` | v1.0.0.4: 符合微软启动盘/dump 规范、只读 UFS WLUN 0xC4 RPMB 桥接（`"UKERPMB0"`），并新增仅限 GPT 元数据 LBA（LUN 0/1/2/4 的主 GPT LBA 1..5 与备 GPT 末尾 16 LBA）及 `bBootLunEn` 的双系统安全切槽 IOCTL（`"UKEGPT00"`，保持 LUN1~5 只读与 LUN0 写窗口隔离不变）；真机验证槽位 B Windows ↔ 槽位 A Android 完整往返切换。 |
| `uke-gpio` | ACCEPTED | SM7675 TLMM GPIO 控制器驱动。 | `ACPI\UKEG0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-qup-i2c` | ACCEPTED | QUPv3 GENI I2C 主机控制器驱动。 | `ACPI\UKEI0000`<br>`ACPI\UKEI0003`<br>`ACPI\UKEI000A` | Host tests pass; bus instances enumerate with PnP status 0 in the golden baseline（按 ADR-001，I2C9 由 `uke-audio` 独占）。 |
| `uke-qup-spi` | ACCEPTED | QUPv3 GENI SPI 主机控制器驱动。 | `ACPI\UKES0004` | v1.0.0.8: Host tests pass；PnP status 0；真机验证 SE 中断风暴 / `DPC_WATCHDOG_VIOLATION` 修复与持续 DMA 传输（`SpiD0SeIrqEn=0`、`DbgIsrFalseCount=0`）。 |
| `uke-qup-uart` | ACCEPTED | QUPv3 GENI UART 主机控制器驱动。 | `ACPI\UKEU0006` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-usb-phy` | ACCEPTED | SM7675 USB Type-C PHY 与切换 companion 驱动。 | `ACPI\UKEU0001` | Host tests pass; USB host gate passed; PnP status 0 in the golden baseline. |
| `uke-spmi` | ACCEPTED | SM7675 SPMI PMIC 仲裁器总线驱动。 | `ACPI\UKEM0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-spmi-buttons` | ACCEPTED | PMIC SPMI 硬件按键驱动。 | `ACPI\UKEB0001`<br>`UKE\SPMI_BUTTONS` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-pmic-rtc` | ACCEPTED | PMK8550 SPMI PMIC 实时时钟驱动。 | `UKE\SPMI_RTC` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-battery` | PARTIAL | PM7550BA 电池类驱动，使用 SPMI 与 GLINK 电源数据。 | `UKE\SPMI_BATTERY` | v1.0.0.16: Host tests pass（333 项断言）；PnP status 0；真机验证电池容量/SOC、磁吸笔充 MAC/SOC 广播（`PenDockPublisherVersion=1`）及 WPT 充电电压电流遥测。独立 VBUS/电流路径仍开放。 |
| `uke-backlight` | ACCEPTED | 双 KTZ8866 I2C 背光驱动，提供 WMI 亮度控制与现代待机熄屏背光管理。 | `ACPI\UKEL0001` | v1.0.0.3: Host tests pass（40 项断言）；真机验证 WMI 亮度调节（68 -> 40 -> 68）与 `GUID_CONSOLE_DISPLAY_STATE` 熄屏/变暗/恢复（仅关闭 `BL_EN` 保留面板偏置电压，`BkltDisplayOffCount=5`、`BkltDisplayOnCount=5`）；PnP status 0。 |
| `uke-tsens` | ACCEPTED | SM7675 TSENS v2 35 通道温度传感器驱动。 | `ACPI\UKET0002` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-wpss` | PARTIAL | QCA6750 Wi-Fi 6E WLAN 驱动（PIL、QMI、SMMU、WifiCx）。 | `ACPI\UKEW6750` | Host tests pass (3282 assertions); PnP status 0 (2.0.37.34); merged PR #41 (HE160) plus PR #44 (D3/skip-cal) build; 5 GHz HE160 2401 Mbps link and DFS/CSA handling including 160 MHz restart remain hardware-verified; 2.4 GHz A/B and multi-day soak tests remain open. |
| `uke-bt` | PARTIAL | WCN6750 蓝牙 UART 传输驱动。 | `ACPI\UKEB0002`<br>`ROOT\UKEBT6750` | Host tests pass; PnP status 0; a Bluetooth headset enumerated. Audio latency and input stability remain open. |
| `uke-kbd` | ACCEPTED | Nanosic Pogo 键盘/触控板 VHF 驱动。 | `ACPI\UKEK0001`<br>`ACPI\UKES0060` | v1.0.0.21: Host tests pass（49 项断言）；PnP status 0；真机验证 Pogo 热插拔、冷启动、按键、触控板、经由 `uke-qtee` 的单次 5 步净室双向认证（`AuthCompleted=1`、`LastAuthStep=5`，静置零重启/零重认证）、`ACPI\UKES0060`（`PNP0C60` -> `msgpiowin32`）Laptop/Slate 姿态切换（`ConvertibleSlateMode` `1`/`0`），以及 Windows 11 原生 HID 键盘背光灯（`0x0C/0x07`、系统“动态光效”/`BacklightServer` 滑块、默认 `Win+Ctrl+Up/Down` 及 `\DosDevices\UkeKbd` 用户态快捷键接管）调节。 |
| `uke-ir` | DEPLOYED | QUP0 SE1 SPI 红外发射驱动。 | `ACPI\UKEI0001`<br>`ROOT\UKEIR0` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-sensors` | ACCEPTED | ADSP SSC 传感器中枢驱动（QMI、TFTP、FastRPC）。 | `ACPI\UKES0005`<br>`ROOT\UKESENSORS0` | v1.0.0.20: Host tests pass (56 assertions + worker shutdown); PnP status 0; accelerometer, gyroscope, magnetometer, front ALS, rear SIP1328 ALS (ambient_light_back), and Windows auto-rotation verified on device. |
| `uke-touch-hid` | ACCEPTED | Novatek NT36532 SPI 触摸屏驱动，提供 VHF HID 上报。 | `ACPI\UKET0001` | v1.0.0.16: Host tests pass（391 项断言）；PnP status 0；真机验证持久化 `PenSwitchState=3` P81c 模式、`PenEnable=1`、`PenPalmReject=1`、`LcdIdValue=1`（CSOT）、`PenTornRetries=0` 与防误触/笔模式握手。 |
| `uke-hall` | ACCEPTED | 双霍尔传感器驱动（HID + Windows 原生 Lid Switch 合盖休眠/开盖唤醒）。 | `ACPI\UKEH0001` | v1.0.0.1: Host tests pass（60 项断言）；PnP status 0；真机验证原生 `GUID_DEVICE_SYS_BUTTON` / `GUID_DEVICE_LID` 盖子开关（100 ms 轮询 + 连续 2 次防抖，Kernel-Power 事件 506/507 `Reason: Lid`，`HallLidCloseCount=3`、`HallLidOpenCount=3`）。 |
| `uke-audio` | ACCEPTED | AudioReach 播放/采集驱动，含四路 FS19xx 功放与 WCD939x codec 配置。 | `ROOT\UKEAUDIO0`<br>`ACPI\UKEA0001` | Host tests pass (542 assertions); PnP status 0 (1.0.0.64); 4-speaker FS19xx playback (stock FSM_Volume=243), built-in WCD939x/TX_DEC5 microphone capture (+6 dB ADC3 / +18 dB TX_DEC5, exact 10 ms framing), and CoreAudio hardware volume/mute (hw=0x3) verified on device. |
| `uke-adsp` | PARTIAL | ADSP PIL/GLINK/GPR/QRTR 核心子系统驱动。 | `ROOT\UKEADSP0`<br>`ACPI\UKEA0000` | Host tests pass (94 assertions incl. 4-tier recovery & QRTR HELLO retry); PnP status 0 (1.0.0.19); live-verified GLINK, QRTR (13 remote services incl. SSC 5:20), sub-ms FastRPC, and concurrent audio + sensors streaming on Pad 7. Firmware version/hash reporting remains open. |
| `uke-soc-arb` | ACCEPTED | SM7675 共享 SoC 资源仲裁驱动（类型化 RPMh 聚合、7 不变量 SMMU 分配与 DMA 隔离、引用计数 GCC 时钟投票、QMP 与 TCSR3 串行化，并通过 VoteBcmByAddr 提供 MC4 DDR BCM 支持）。 | `ACPI\UKEARB00`<br>`ROOT\UKE_SOC_ARB` | Host tests pass (80 assertions); ARM64 KMDF 1.33 /GS /Brepro build + InfVerif + Inf2Cat pass; live-verified on Pad 7 (1.0.0.12, ArbReady=1, CmdDbBcmBound=7, ActiveClients=17, MC4 DDR BCM votes via VoteBcmByAddr under the shared RscLock). |
| `uke-ddrdcvs` | ACCEPTED | SM7675 DDR 带宽调频服务：读取 bwmon5 带宽，按三档滞回通过 uke-soc-arb 的 VoteBcmByAddr 投票 MC4 BCM，并带 MCCC 频率自愈。 | n/a | Host tests pass (28 assertions, /W4 /WX); ARM64 WDM /W4 /WX build pass; live-verified on Xiaomi Pad 7 (Windows ARM64): bwmon5 idle/1T/2T/4T selects 3194/3690/4237 MHz tiers with arbStatus=0 through uke_soc_arb VoteBcmByAddr; 4T COPY/READ/WRITE 32.30/28.60/37.58 -> 44.43/35.90/50.76 GB/s when MC4 is raised (prototype benchmark). |
| `uke-qtee` | ACCEPTED | 独立可复用的 QTEE / Mink SMCInvoke 传输驱动。 | `ACPI\UKEQTEE0`<br>`ROOT\UKE_QTEE` | v1.0.0.4: 52/52 host tests pass；ARM64 KMDF 1.33 `/W4 /WX` + InfVerif 通过；真机验证零 SMC 安全启动、自动注销 UEFI 遗留 RPMB `0x2000` 监听器、只读 UFS WLUN `0xC4` RPMB 监听器（`0x2000`）、内存态 `FILE_SERVICE`（`0x000A`）、`devauth` `0x2008`/`0x2003`（`"00000002"`）/`0x2020`（`TaSt=0`）以及 `uke-kbd` 5 步双向认证（`LastAuthStep=5`、`AuthSuccessCount=7`）。 |
| `uke-pen` | ACCEPTED | 集成 Focus Pen Pro (P81c `0022:5081`) 与 M80p (`0022:4D80`) 原生手写笔 HID 驱动及 BLE HID 过滤路由器。 | `ACPI\UKEP0001`<br>`ROOT\UKE_PEN` | v1.0.0.11 + `uke_pen_hidfix` 1.0.0.8：Host tests 全通过（876+135+16+76+480 项断言，`/W4 /WX`）；PnP status 0；已在 Pad 7 真机配合实体 Focus Pen Pro（`0022:5081`，FW `1.1.0`，`caps=0x0371`）验证磁吸无感配对、`uke_pen_hidfix` 内核过滤、`FE10/FE11/FE12` 射频初始化、23B Pen VHF `COL01` + Feature 4 12 波形触觉、`COL02` 快捷键、`COL03` Radial 旋钮及无窗口后台常驻助手。 |
| `uke-camera` | ACCEPTED | SM7675 双摄纯内核 AVStream (`ks.sys`) 驱动，单 ACPI 节点原生暴露后摄 OV13B10（1024×576@30fps NV12）与前摄 OV08D10（1600×1200@30fps NV12）Windows 相机接口。 | `ACPI\UKEC0001` | Host tests pass (1,505 assertions including pure-C RAW10->NV12 ISP and AE/AWB); PnP Class=Camera status 0 (2.0.0.4); live Windows 11 FrameServer / Media Foundation streaming verified at 29.93 fps for both Rear OV13B10 (1024x576 NV12, 297 ms startup) and Front OV08D10 (1600x1200 NV12, 328 ms startup) with seamless Rear/Front switching and zero timeouts. |
| `uke-gpu` | RESEARCHING | Adreno 732 WDDM GPU 核心（与设备无关的模块）。 | 无（本次不发布设备节点） | `UKE_GPU_HOST_TEST=PASS`（12 个 host 测试，/W4 /WX /std:c11；484 项断言）。仓库内核心仍为 `OFFLINE`，不做真机验证声明。另一个仓库外的 AGPL WDDM 移植已有平板 7 上的 `LIVE` 显示与 3D 验证记录，见 [gpu-port-status.md](gpu-port-status.md)。 |

## GPL 组件

| 组件 | 许可证 | 状态 | 说明 | 验证 |
|---|---|---|---|---|
| `uke-touch-thp` | GPL-3.0-or-later | OFFLINE | 离线 Novatek THP 帧解码组件（5432 字节帧、60x40 矩阵、几何校验、触点跟踪）。 | Host self-tests and offline replay checks. No physical touch validation. |

## 首版排除

| 驱动 | 状态 | 原因 |
|---|---|---|
| `uke-display` | FAILED_POST_START | KMDOD install failed with Problem 43; based on the Microsoft MS-PL KMDOD sample. Excluded from the first release; if published later, use a separate MS-PL directory and keep its notice. |
