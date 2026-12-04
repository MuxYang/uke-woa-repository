[English](../driver-status.md) | 中文

# 驱动状态

状态：`ACCEPTED` 已有真机基线验证；`PARTIAL` 部分路径已验证；`DEPLOYED` 已在真机绑定但无专项验收矩阵；`OFFLINE` 仅主机/离线验证；`RESEARCHING` 已发布与设备无关的核心模块，待真机验证。

## 已发布驱动 - MIT

| 驱动 | 状态 | 说明 | 设备 ID | 验证 |
|---|---|---|---|---|
| `uke-ufs` | ACCEPTED | SM7675 UFS 主机控制器 miniport，Windows 启动存储路径。 | `ACPI\UKE0001`<br>`ACPI\QCOM24A5` | v1.0.0.2: Microsoft boot-drive & dump-mode compliant (dump=1/hiber=1, <=12 KiB dump pool, pure storport.sys imports, zero registry in dump mode); live-verified HS-G4 Rate-B 2-Lane boot with dump_uke_ufs.sys loaded in the crashdump stack. |
| `uke-gpio` | ACCEPTED | SM7675 TLMM GPIO 控制器驱动。 | `ACPI\UKEG0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-qup-i2c` | ACCEPTED | QUPv3 GENI I2C 主机控制器驱动。 | `ACPI\UKEI0000`<br>`ACPI\UKEI0003`<br>`ACPI\UKEI0009`<br>`ACPI\UKEI000A` | Host tests pass; bus instances enumerate with PnP status 0 in the golden baseline. |
| `uke-qup-spi` | ACCEPTED | QUPv3 GENI SPI 主机控制器驱动。 | `ACPI\UKES0004` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-qup-uart` | ACCEPTED | QUPv3 GENI UART 主机控制器驱动。 | `ACPI\UKEU0006` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-usb-phy` | ACCEPTED | SM7675 USB Type-C PHY 与切换 companion 驱动。 | `ACPI\UKEU0001` | Host tests pass; USB host gate passed; PnP status 0 in the golden baseline. |
| `uke-spmi` | ACCEPTED | SM7675 SPMI PMIC 仲裁器总线驱动。 | `ACPI\UKEM0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-spmi-buttons` | ACCEPTED | PMIC SPMI 硬件按键驱动。 | `ACPI\UKEB0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-pmic-rtc` | ACCEPTED | PMK8550 SPMI PMIC 实时时钟驱动。 | `UKE\SPMI_RTC` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-battery` | PARTIAL | PM7550BA 电池类驱动，使用 SPMI 与 GLINK 电源数据。 | `UKE\SPMI_BATTERY` | Host tests pass (314 assertions); PnP status 0 (1.0.0.9); capacity/SOC and magnetic pen-dock charger/MAC/SOC properties verified on device. Independent VBUS/current verification is still open. |
| `uke-backlight` | ACCEPTED | 双 KTZ8866 I2C 背光驱动，提供 WMI 亮度控制。 | `ACPI\UKEL0001` | Host tests pass; WMI brightness control verified on device (68 -> 40 -> 68); PnP status 0. |
| `uke-tsens` | ACCEPTED | SM7675 TSENS v2 35 通道温度传感器驱动。 | `ACPI\UKET0002` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-wpss` | PARTIAL | QCA6750 Wi-Fi 6E WLAN 驱动（PIL、QMI、SMMU、WifiCx）。 | `ACPI\UKEW6750` | Host tests pass; PnP status 0 (2.0.34.0); 5 GHz WPA3-Personal (H2E) 1201 Mbps link, DFS/CSA handling, and WDI scan/close lifecycle verified on device. 2.4 GHz A/B and multi-day soak tests remain open. |
| `uke-bt` | PARTIAL | WCN6750 蓝牙 UART 传输驱动。 | `ACPI\UKEB0002` | Host tests pass; PnP status 0; a Bluetooth headset enumerated. Audio latency and input stability remain open. |
| `uke-kbd` | ACCEPTED | Nanosic Pogo 键盘/触控板 VHF 驱动。 | `ACPI\UKEK0001` | Host tests pass; PnP status 0 (1.0.0.9); Pogo hot-plug, cold boot, typing, and touchpad verified on device. |
| `uke-ir` | DEPLOYED | QUP0 SE1 SPI 红外发射驱动。 | `ACPI\UKEI0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-sensors` | ACCEPTED | ADSP SSC 传感器中枢驱动（QMI、TFTP、FastRPC）。 | `ACPI\UKES0005` | Host tests pass (56 assertions + worker shutdown); PnP status 0 (1.0.0.18); accelerometer, gyroscope, magnetometer, front ALS, rear SIP1328 ALS (ambient_light_back), and Windows auto-rotation verified on device. |
| `uke-touch-hid` | ACCEPTED | Novatek NT36532 SPI 触摸屏驱动，提供 VHF HID 上报。 | `ACPI\UKET0001` | Host tests pass (375 assertions); PnP status 0 (1.0.0.11); multi-touch input and 0x1D hand-frame capture IOCTL for integrated pen handoff verified on device. |
| `uke-hall` | ACCEPTED | 双霍尔传感器驱动，上报翻盖与平板模式状态（HID）。 | `ACPI\UKEH0001` | Host tests pass (47 assertions); PnP status 0 and problem CM_PROB_NONE in the golden baseline (device-resources.log:95). |
| `uke-audio` | ACCEPTED | AudioReach 播放/采集驱动，含四路 FS19xx 功放与 WCD939x codec 配置。 | `ROOT\UKEAUDIO0`<br>`ACPI\UKEA0001` | Host tests pass (542 assertions); PnP status 0 (1.0.0.64); 4-speaker FS19xx playback (stock FSM_Volume=243), built-in WCD939x/TX_DEC5 microphone capture (+6 dB ADC3 / +18 dB TX_DEC5, exact 10 ms framing), and CoreAudio hardware volume/mute (hw=0x3) verified on device. |
| `uke-adsp` | PARTIAL | ADSP PIL/GLINK/GPR/QRTR 核心子系统驱动。 | `ROOT\UKEADSP0`<br>`ACPI\UKEA0000` | Host tests pass; PnP status 0 (1.0.0.14); GLINK, QRTR, and concurrent FastRPC listener/peer open/close under active audio playback verified on device. Firmware version/hash reporting is still open. |
| `uke-pen` | ACCEPTED | 集成手写笔 HID 驱动，融合 Novatek 触控面板手笔帧与 BLE 压感上报。 | `ACPI\UKEP0001` | Host tests pass (335+114 assertions + bridge 60 assertions); PnP status 0 (1.0.0.7); ~310 Hz high-resolution polling, sub-channel slope interpolation, real BLE pressure, hover/tip transitions, and hardened UkePenBridge verified on device. |
| `uke-camera` | PARTIAL | SM7675 双摄 KMDF 驱动，支持后摄 OV13B10 与前摄 OV08D10 原生上电读 ID 及后摄 Stage 1 MIPI CSI-2 RAW10 实机抓帧。 | `ACPI\UKEC0001` | Host tests pass (448 assertions); PnP status 0 (1.0.0.12); native Windows bring-up and chip-ID reads verified for Rear OV13B10 (0x560D42) and Front OV08D10 (0x560847), plus live Rear OV13B10 Stage 1 MIPI CSI-2 4-lane D-PHY RAW10 DMA capture (2104x1184, CSIPHY1 -> CSID-Lite0 -> IFE-Lite0 Bus-WR WM0 -> CAMNOC CPAS Q-Channel -> apps_smmu, crc_err=0, stats_ecc=0, color-bar and real-scene frames) with consecutive capture/read-ID stability. Front OV08D10 streaming and AVStream camera interface remain open. |

| `uke-gpu` | RESEARCHING | Adreno 732 WDDM GPU 核心（与设备无关的模块）。 | 无（本次不发布设备节点） | `UKE_GPU_HOST_TEST=PASS`（12 个 host 测试，/W4 /WX /std:c11；484 项断言）。不做真机 GPU 验证声明。 |
## GPL 组件

| 组件 | 许可证 | 状态 | 说明 | 验证 |
|---|---|---|---|---|
| `uke-touch-thp` | GPL-3.0-or-later | OFFLINE | 离线 Novatek THP 帧解码组件（5432 字节帧、60x40 矩阵、几何校验、触点跟踪）。 | Host self-tests and offline replay checks. No physical touch validation. |

## 首版排除

| 驱动 | 状态 | 原因 |
|---|---|---|
| `uke-display` | FAILED_POST_START | KMDOD install failed with Problem 43; based on the Microsoft MS-PL KMDOD sample. Excluded from the first release; if published later, use a separate MS-PL directory and keep its notice. |
