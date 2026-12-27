[English](README.md) | 中文

# uke-woa-repository

Xiaomi Pad 7（`uke`，Qualcomm SM7675，Adreno 732）的 Windows on ARM 驱动源码。

> **WARNING：开发阶段项目**
>
> 本项目仍在开发中，驱动不完整、未签名、非生产可用。使用风险自负。

## 设备

| 项 | 值 |
|---|---|
| 机型 | Xiaomi Pad 7 |
| 代号 | `uke` |
| SoC | Qualcomm SM7675 |
| GPU | Adreno 732 |
| 目标系统 | Windows 11 ARM64，25H2 / Build 26200 系列 |

## 目录

| 路径 | 内容 |
|---|---|
| `drivers/` | 28 个 MIT 驱动 |
| `gpl/uke-touch-thp/` | GPL-3.0-or-later 离线 THP 解码组件 |
| `docs/` | 架构、驱动状态、构建、安全、参考、固件 |
| `tools/` | `uke_build.py`、`verify_repo.py`、`gen_hw_db.py`、`gen_sbom.py`、`cut_release.py`、`sync_from_woa.py`、`apply_license.py` |
| `LICENSES/` | 许可证文本 |

## 配套仓库

- **UEFI 与 ACPI ASL 源码**（`BSD-2-Clause` / `BSD-2-Clause-Patent`）：[MuxYang/Mu-Silicium-uke](https://github.com/MuxYang/Mu-Silicium-uke)
- **用户态配套工具**（控制中心与屏幕自动旋转辅助服务，`MIT`）：[MuxYang/uke-woa-tools](https://github.com/MuxYang/uke-woa-tools)
- **Adreno 732 WDDM 2.7 GPU 独立伴生驱动仓库**（`AGPL-3.0-or-later`，基于 SharkyWoA 独立维护，未向本仓拷贝任何 AGPL 代码或固件；实机验证见 [docs/zh-CN/gpu-port-status.md](docs/zh-CN/gpu-port-status.md)）：[MuxYang/uke-woa-adreno732](https://github.com/MuxYang/uke-woa-adreno732)（fork 自 [Allenwdk/Adreno740-KMD](https://github.com/Allenwdk/Adreno740-KMD/tree/feat/uke-adreno732-v2.17.1.9)；打包与 UMD 集成参考 [Allenwdk/SharkyWoA-uke](https://github.com/Allenwdk/SharkyWoA-uke/tree/feat/uke-26h2-integration)）

## 驱动状态

| 驱动 | 状态 | 说明 |
|---|---|---|
| `uke-ufs` | ACCEPTED | SM7675 UFS 主机控制器 miniport（Windows 启动存储路径），内置只读 UFS WLUN `0xC4` RPMB 桥接。 |
| `uke-gpio` | ACCEPTED | SM7675 TLMM GPIO 控制器驱动。 |
| `uke-qup-i2c` | ACCEPTED | QUPv3 GENI I2C 主机控制器驱动。 |
| `uke-qup-spi` | ACCEPTED | QUPv3 GENI SPI 主机控制器驱动。 |
| `uke-qup-uart` | ACCEPTED | QUPv3 GENI UART 主机控制器驱动。 |
| `uke-usb-phy` | ACCEPTED | SM7675 USB Type-C PHY 与切换 companion 驱动。 |
| `uke-spmi` | ACCEPTED | SM7675 SPMI PMIC 仲裁器总线驱动。 |
| `uke-spmi-buttons` | ACCEPTED | PMIC SPMI 硬件按键驱动。 |
| `uke-pmic-rtc` | ACCEPTED | PMK8550 SPMI PMIC 实时时钟驱动。 |
| `uke-battery` | PARTIAL | PM7550BA 电池类驱动，使用 SPMI 与 GLINK 电源数据。 |
| `uke-backlight` | ACCEPTED | 双 KTZ8866 I2C 背光驱动，提供 WMI 亮度控制。 |
| `uke-tsens` | ACCEPTED | SM7675 TSENS v2 35 通道温度传感器驱动。 |
| `uke-wpss` | PARTIAL | QCA6750 Wi-Fi 6E WLAN 驱动（PIL、QMI、SMMU、WifiCx）。 |
| `uke-bt` | PARTIAL | WCN6750 蓝牙 UART 传输驱动。 |
| `uke-kbd` | ACCEPTED | Nanosic Pogo 键盘/触控板 VHF 驱动，经由 `uke-qtee` 完成 5 步净室双向认证。 |
| `uke-ir` | DEPLOYED | QUP0 SE1 SPI 红外发射驱动。 |
| `uke-sensors` | ACCEPTED | ADSP SSC 传感器中枢驱动（QMI、TFTP、FastRPC）。 |
| `uke-touch-hid` | ACCEPTED | Novatek NT36532 SPI 触摸屏驱动，提供 VHF HID 上报。 |
| `uke-hall` | ACCEPTED | 双霍尔传感器驱动，上报翻盖与平板模式状态（HID）。 |
| `uke-audio` | ACCEPTED | AudioReach 播放/采集驱动，含四路 FS19xx 功放与 WCD939x codec 配置。 |
| `uke-adsp` | PARTIAL | ADSP PIL/GLINK/GPR/QRTR 核心子系统驱动。 |
| `uke-pen` | ACCEPTED | 集成手写笔 HID 驱动，融合 Novatek 触控面板手笔帧与 BLE 压感上报。 |
| `uke-camera` | ACCEPTED | SM7675 双摄纯内核 AVStream (`ks.sys`) 驱动，单 ACPI 节点原生暴露后摄 OV13B10（1024×576@30fps NV12）与前摄 OV08D10（1600×1200@30fps NV12）Windows 相机接口。 |
| `uke-soc-arb` | ACCEPTED | SM7675 共享 SoC 资源仲裁驱动（RPMh、apps_smmu、GCC 时钟、AOSS QMP、TCSR3）。 |
| `uke-qtee` | ACCEPTED | 独立可复用的 SM7675 Qualcomm QTEE / Mink SMCInvoke 传输驱动，内置只读 RPMB（`0x2000`）与内存态 `FILE_SERVICE`（`0x000A`）监听器。 |
| `uke-ppm-pep` | ACCEPTED | 原生 Windows PPM PEP（`PoFxRegisterPlugin`）驱动，基于硬件 EPSS LUT 提供 Silver/Gold/Prime 三簇异构 DVFS 调频。 |
| `uke-gpu` | RESEARCHING | Adreno 732 WDDM GPU 核心（SMMU、VA、上下文、内存、分配/故障/调度）；离线已验证，不做真机 GPU 验证声明。 |
| `uke-touch-thp` | OFFLINE | 离线 Novatek THP 帧解码组件（5432 字节帧、60x40 矩阵、几何校验、触点跟踪）。 |


`ACCEPTED`：已有真机基线验证；`PARTIAL`：部分路径已验证；`DEPLOYED`：已在真机绑定，尚无专项验收矩阵；`OFFLINE`：仅主机/离线验证；`RESEARCHING`：已发布与设备无关的核心模块，待真机验证。详见 `docs/driver-status.md`。

## 构建

前置：

- Windows 10/11 x64 主机
- MSVC 14.51 工具集
- Windows SDK / WDK 10.0.26100.0
- Python 3.11+

设置工具链路径：

```powershell
$env:UKE_MSVC_DIR = "C:\path\to\VC\Tools\MSVC\14.51.36231"
$env:UKE_WDK_ROOT = "C:\path\to\wdk-toolchain"
$env:UKE_SDK_DIR  = "C:\Program Files (x86)\Windows Kits\10"  # 可选
```

构建单个驱动：

```powershell
cd drivers/uke-gpio
python build.py
```

`build.py` 会运行 host test，并生成 `out/x64`、`out/arm64`、`out/pkg`。

## 参考仓库

项目参考的公开内核、WoA、触摸/笔、GPU 与工具仓库。完整列表与许可证证据见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。


### 内核与平台源码

_内核、DT、时钟、电源、SMMU、音频、相机与 GPU 行为参考；未复制代码。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [MiCode/Xiaomi_Kernel_OpenSource](https://github.com/MiCode/Xiaomi_Kernel_OpenSource) | GPL-2.0 | uke-v-oss DTS/clock/SCM/GPUCC | 否 |
| [MiCode/vendor_qcom_opensource_camera-kernel](https://github.com/MiCode/vendor_qcom_opensource_camera-kernel) | GPL-2.0 | camera CSIPHY/CSID/IFE | 否 |
| [MiCode/vendor_qcom_proprietary_camera-devicetree](https://github.com/MiCode/vendor_qcom_proprietary_camera-devicetree) | Proprietary | camera topology | 否 |
| [torvalds/linux](https://github.com/torvalds/linux) | GPL-2.0 | msm, sound, media, soc/qcom | 否 |
| [mainlining/linux](https://github.com/mainlining/linux) | GPL-2.0 | mainline platform reference | 否 |
| [sm7125-mainline/linux](https://github.com/sm7125-mainline/linux) | GPL-2.0 | mainline platform reference | 否 |
| [sm8450-mainline/linux](https://github.com/sm8450-mainline/linux) | GPL-2.0 | mainline platform reference | 否 |
| [alfaonyt/nuwa-mainline](https://github.com/alfaonyt/nuwa-mainline) | GPL-2.0 | mainline platform reference | 否 |
| [index986/sm8750-mainline](https://github.com/index986/sm8750-mainline) | GPL-2.0 | mainline platform reference | 否 |
| [jiganomegsdfdf/aston-mainline](https://github.com/jiganomegsdfdf/aston-mainline) | GPL-2.0 | mainline platform reference | 否 |
| [jiganomegsdfdf/ubuntu-oneplus-aston](https://github.com/jiganomegsdfdf/ubuntu-oneplus-aston) | GPL-2.0 (not recorded) | mainline platform reference | 否 |
| [renhiyama/pagani-kernel](https://github.com/renhiyama/pagani-kernel) | GPL-2.0 (not recorded) | kernel reference | 否 |
| [FantomTchi7/kaanapali-mainline-linux](https://github.com/FantomTchi7/kaanapali-mainline-linux) | GPL-2.0 | mainline platform reference | 否 |
| [MCC45TR/senemos-uke-kernel-mainline](https://github.com/MCC45TR/senemos-uke-kernel-mainline) | MIT (repo) / GPL-2.0 (kernel) | uke kernel reference | 否 |
| [MCC45TR/uke-linux](https://github.com/MCC45TR/uke-linux) | MIT (repo) / GPL-2.0 (kernel) | uke kernel reference | 否 |
| [MCC45TR/uke-project-aloha](https://github.com/MCC45TR/uke-project-aloha) | MIT | uke project reference | 否 |

### Windows on ARM 驱动与板级移植

_WoA 板级/驱动参考；未复制代码。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [AistopGit/windows_oem_samsung_gtaxllte](https://github.com/AistopGit/windows_oem_samsung_gtaxllte) | not recorded | WoA OEM reference | 否 |
| [AistopGit/windows_oem_xiaomi_lisa](https://github.com/AistopGit/windows_oem_xiaomi_lisa) | not recorded | WoA OEM reference | 否 |
| [AistopGit/windows_oem_xiaomi_nitrogen](https://github.com/AistopGit/windows_oem_xiaomi_nitrogen) | not recorded | WoA OEM reference | 否 |
| [Robotix22/windows_silicon_qcom_waipio](https://github.com/Robotix22/windows_silicon_qcom_waipio) | MIT | WoA silicon reference | 否 |
| [WOA-Project/Project-Croissant](https://github.com/WOA-Project/Project-Croissant) | MIT | WoA driver reference | 否 |
| [WOA-Project/Qualcomm-Reference-Drivers](https://github.com/WOA-Project/Qualcomm-Reference-Drivers) | not recorded | driver reference | 否 |
| [WOA-Project/windows_qcom_platforms](https://github.com/WOA-Project/windows_qcom_platforms) | MIT | WoA platform reference | 否 |
| [WOA-Project/windows_silicon_qcom_hana](https://github.com/WOA-Project/windows_silicon_qcom_hana) | MIT | WoA silicon reference | 否 |
| [WOA-Project/windows_silicon_qcom_kailua](https://github.com/WOA-Project/windows_silicon_qcom_kailua) | MIT | WoA silicon reference | 否 |
| [edk2-porting/WOA-Drivers](https://github.com/edk2-porting/WOA-Drivers) | not recorded | WoA driver reference | 否 |
| [woa-a52s/windows_oem_samsung_a52sxq](https://github.com/woa-a52s/windows_oem_samsung_a52sxq) | not recorded | WoA OEM reference | 否 |
| [woa-cedros/windows_silicon_qcom_cedros](https://github.com/woa-cedros/windows_silicon_qcom_cedros) | not recorded | WoA silicon reference | 否 |
| [woa-miatoll/Miatoll-Releases](https://github.com/woa-miatoll/Miatoll-Releases) | not recorded | release reference | 否 |
| [woa-vayu/POCOX3Pro-Releases](https://github.com/woa-vayu/POCOX3Pro-Releases) | not recorded | release reference | 否 |
| [orhunnx/beyond2lte-uefi](https://github.com/orhunnx/beyond2lte-uefi) | not recorded | UEFI reference | 否 |

### 触摸、笔与输入

_触摸/笔协议或驱动参考；除标注外未复制代码。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [ianchb/xiaomi-sheng-thp](https://github.com/ianchb/xiaomi-sheng-thp) | Apache-2.0 | vendor nvt_touch_core in gpl/uke-touch-thp | 是 |
| [MCC45TR/uke-linux-hardware-support](https://github.com/MCC45TR/uke-linux-hardware-support) | MIT (repo) / GPL-2.0-or-later (files) | four patches and touch-thp-packet.hpp in gpl/uke-touch-thp | 是 |
| [map220v/nt36532e_win](https://github.com/map220v/nt36532e_win) | MIT | NT36532 protocol comparison | 否 |
| [edk2-porting/nt36xxx_win](https://github.com/edk2-porting/nt36xxx_win) | MIT | Novatek touch reference | 否 |
| [gus33000/FocalTechTouch](https://github.com/gus33000/FocalTechTouch) | MIT | touch driver reference | 否 |
| [theR4K/SynapticsTouch](https://github.com/theR4K/SynapticsTouch) | not recorded | touch driver reference | 否 |
| [Allenwdk/NativeFocusPenPro](https://github.com/Allenwdk/NativeFocusPenPro) | BSD-2-Clause-Patent | pen report map reference | 否 |
| [Allenwdk/UniXNU-uke](https://github.com/Allenwdk/UniXNU-uke) | BSD-2-Clause-Patent | uke prior art | 否 |

### GPU 与着色器工具链

_GPU ISA、命令流与着色器编译器参考；本版本未复制代码。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [mesa/mesa (gitlab.freedesktop.org)](https://gitlab.freedesktop.org/mesa/mesa) | MIT (file-level audit) | freedreno/ir3/a7xx reference | 否 |
| [llvm/llvm-project](https://github.com/llvm/llvm-project) | Apache-2.0 WITH LLVM-exception | shader/toolchain reference | 否 |

### 工具与库

_构建/验证工具参考；未复制进驱动。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [Microsoft/vcpkg](https://github.com/Microsoft/vcpkg) | MIT | build tooling reference | 否 |
| [PJK/libcbor](https://github.com/PJK/libcbor) | MIT | CBOR reference | 否 |
| [Yubico/libfido2](https://github.com/Yubico/libfido2) | BSD-2-Clause | security key reference | 否 |
| [madler/zlib](https://github.com/madler/zlib) | Zlib | compression reference | 否 |
| [PowerShell/Win32-OpenSSH](https://github.com/PowerShell/Win32-OpenSSH) | OpenSSH (BSD-style) | image provisioning tool (not in repo) | 否 |

### Microsoft 参考

_示例/工具链/DDI 参考；MS-PL 示例仅用于已排除的显示驱动。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [microsoft/Windows-driver-samples](https://github.com/microsoft/Windows-driver-samples) | MS-PL | KMDOD sample used by excluded uke-display | 否 |
| [Microsoft WDK/SDK 10.0.26100.0](https://learn.microsoft.com/windows-hardware/drivers/) | Microsoft EULA | build toolchain and DDI headers | 否 |
| [Microsoft WDDM documentation](https://learn.microsoft.com/windows-hardware/drivers/) | docs | KMD/UMD architecture reference | 否 |

### 指南与先例

_Bring-up 指南或先例参考；未复制代码。_

| Repository | License | Use | Code copied |
|---|---|---|---|
| [Project-Silicium/Guides](https://github.com/Project-Silicium/Guides) | not recorded | WoA bring-up guide | 否 |
| [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) | BSD-2-Clause | UEFI reference | 否 |
| [erdilS/Port-Windows-11-Xiaomi-Pad-5](https://github.com/erdilS/Port-Windows-11-Xiaomi-Pad-5) | not recorded | Pad WoA prior art | 否 |
| [qaz6750/XiaoMi9-Drivers](https://github.com/qaz6750/XiaoMi9-Drivers) | MIT | WoA driver reference | 否 |


## 许可证

- `drivers/`：MIT，见 [LICENSE](LICENSE)。
- `gpl/uke-touch-thp/`：GPL-3.0-or-later，见 `gpl/uke-touch-thp/COPYING.GPL-3.0` 与 `NOTICE.md`。
- `gpl/uke-touch-thp/vendor/`：Apache-2.0；四个 patch 保留 GPL-2.0-or-later 归因。

## 安全

- 需要测试签名。
- 驱动缺陷可能导致蓝屏。使用备用设备并准备恢复路径。
- `uke-ufs` 是启动关键驱动；不要写 GPT、ESP、boot 或厂商分区。
- 只加载从自有设备提取的固件。

## 参与

见 [CONTRIBUTING.md](CONTRIBUTING.md)。安全问题按 [SECURITY.md](SECURITY.md) 报告。
