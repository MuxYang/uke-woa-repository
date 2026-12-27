[中文](README.zh-CN.md) | English

# uke-woa-repository

Windows on ARM drivers for the Xiaomi Pad 7 (`uke`, Qualcomm SM7675, Adreno 732).

> **WARNING: DEVELOPMENT PROJECT**
>
> This project is under active development. Drivers are incomplete, unsigned, and not production-ready. Use at your own risk.

## Device

| Item | Value |
|---|---|
| Model | Xiaomi Pad 7 |
| Codename | `uke` |
| SoC | Qualcomm SM7675 |
| GPU | Adreno 732 |
| OS target | Windows 11 ARM64, 25H2 / build 26200 series |

## Repository layout

| Path | Contents |
|---|---|
| `drivers/` | 28 MIT-licensed drivers |
| `gpl/uke-touch-thp/` | GPL-3.0-or-later offline THP decoder |
| `docs/` | Architecture, driver status, build, safety, references, firmware |
| `tools/` | `uke_build.py`, `verify_repo.py`, `gen_hw_db.py`, `gen_sbom.py`, `cut_release.py`, `sync_from_woa.py`, `apply_license.py` |
| `LICENSES/` | License texts |

## Related repositories

- **UEFI & ACPI ASL** (`BSD-2-Clause` / `BSD-2-Clause-Patent`): [MuxYang/Mu-Silicium-uke](https://github.com/MuxYang/Mu-Silicium-uke)
- **User-mode companion tools** (control center & auto-rotation helper, `MIT`): [MuxYang/uke-woa-tools](https://github.com/MuxYang/uke-woa-tools)
- **Adreno 732 WDDM 2.7 GPU driver companion** (`AGPL-3.0-or-later`, separate SharkyWoA-based fork, no AGPL code or firmware copied into this repository; see [docs/gpu-port-status.md](docs/gpu-port-status.md)): [MuxYang/uke-woa-adreno732](https://github.com/MuxYang/uke-woa-adreno732) (forked from [Allenwdk/Adreno740-KMD](https://github.com/Allenwdk/Adreno740-KMD/tree/feat/uke-adreno732-v2.17.1.9); packaging/UMD integration: [Allenwdk/SharkyWoA-uke](https://github.com/Allenwdk/SharkyWoA-uke/tree/feat/uke-26h2-integration))

## Driver status

| Driver | Status | Role |
|---|---|---|
| `uke-ufs` | ACCEPTED | SM7675 UFS host controller miniport used as the Windows boot storage path, with a strictly read-only UFS WLUN `0xC4` RPMB bridge. |
| `uke-gpio` | ACCEPTED | SM7675 TLMM GPIO controller driver. |
| `uke-qup-i2c` | ACCEPTED | QUPv3 GENI I2C host controller driver. |
| `uke-qup-spi` | ACCEPTED | QUPv3 GENI SPI host controller driver. |
| `uke-qup-uart` | ACCEPTED | QUPv3 GENI UART host controller driver. |
| `uke-usb-phy` | ACCEPTED | SM7675 USB Type-C PHY and switch companion driver. |
| `uke-spmi` | ACCEPTED | SM7675 SPMI PMIC arbiter bus driver. |
| `uke-spmi-buttons` | ACCEPTED | PMIC SPMI hardware button driver. |
| `uke-pmic-rtc` | ACCEPTED | PMK8550 SPMI PMIC real-time clock driver. |
| `uke-battery` | PARTIAL | PM7550BA battery class driver with SPMI and GLINK power-supply data. |
| `uke-backlight` | ACCEPTED | Dual KTZ8866 I2C backlight driver with WMI brightness control. |
| `uke-tsens` | ACCEPTED | SM7675 TSENS v2 35-channel thermal sensor driver. |
| `uke-wpss` | PARTIAL | QCA6750 Wi-Fi 6E WLAN driver (PIL, QMI, SMMU, WifiCx). |
| `uke-bt` | PARTIAL | WCN6750 Bluetooth UART transport driver. |
| `uke-kbd` | ACCEPTED | Nanosic Pogo keyboard/touchpad VHF driver with clean-room 5-step mutual authentication via `uke-qtee`. |
| `uke-ir` | DEPLOYED | QUP0 SE1 SPI infrared blaster driver. |
| `uke-sensors` | ACCEPTED | ADSP SSC sensor hub driver (QMI, TFTP, FastRPC). |
| `uke-touch-hid` | ACCEPTED | Novatek NT36532 SPI touchscreen driver with a VHF HID report path. |
| `uke-hall` | ACCEPTED | Dual hall sensor driver for lid and tablet-mode state, exposed as HID. |
| `uke-audio` | ACCEPTED | AudioReach playback/capture driver with four FS19xx amplifiers and WCD939x codec configuration. |
| `uke-adsp` | PARTIAL | ADSP PIL/GLINK/GPR/QRTR core subsystem driver. |
| `uke-pen` | ACCEPTED | Integrated stylus HID driver combining Novatek panel hand frames and BLE pressure via UkePenBridge. |
| `uke-camera` | ACCEPTED | SM7675 dual-camera pure-kernel AVStream (ks.sys) driver exposing native Windows Camera interfaces for Rear OV13B10 and Front OV08D10. |
| `uke-soc-arb` | ACCEPTED | SM7675 shared SoC resource arbiter (RPMh, apps_smmu, GCC clocks, AOSS QMP, TCSR3). |
| `uke-qtee` | ACCEPTED | Standalone Qualcomm QTEE / Mink SMCInvoke transport driver with read-only RPMB (`0x2000`) and RAM `FILE_SERVICE` (`0x000A`) listeners. |
| `uke-ppm-pep` | ACCEPTED | Native Windows PPM PEP (`PoFxRegisterPlugin`) driving SM7675 3-cluster EPSS DVFS across Silver, Gold, and Prime cores. |
| `uke-gpu` | RESEARCHING | Adreno 732 WDDM GPU core (SMMU, VA, context, memory, alloc/fault/sched); offline verified, no physical GPU validation claim. |
| `uke-touch-thp` | OFFLINE | Offline decoder for the 5432-byte Novatek THP frame format (60x40 matrix, geometry check, contact tracking). |


`ACCEPTED`: hardware-verified baseline. `PARTIAL`: some paths verified, some open. `DEPLOYED`: bound on device, no dedicated acceptance matrix. `OFFLINE`: host/offline only. `RESEARCHING`: device-independent core published, hardware validation pending. See `docs/driver-status.md`.

## Build

Prerequisites:

- Windows 10/11 x64 host
- MSVC 14.51 toolset
- Windows SDK / WDK 10.0.26100.0
- Python 3.11+

Set the toolchain paths:

```powershell
$env:UKE_MSVC_DIR = "C:\path\to\VC\Tools\MSVC\14.51.36231"
$env:UKE_WDK_ROOT = "C:\path\to\wdk-toolchain"
$env:UKE_SDK_DIR  = "C:\Program Files (x86)\Windows Kits\10"  # optional
```

Build one driver:

```powershell
cd drivers/uke-gpio
python build.py
```

`build.py` runs the host test and produces `out/x64`, `out/arm64`, and `out/pkg`.

## References

Public kernel, WoA, touch/pen, GPU, and tooling repositories used as behavior references. Full list with license evidence: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).


### Kernel and platform sources

_Kernel, DT, clock, power, SMMU, audio, camera and GPU behavior reference; no code copied._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [MiCode/Xiaomi_Kernel_OpenSource](https://github.com/MiCode/Xiaomi_Kernel_OpenSource) | GPL-2.0 | uke-v-oss DTS/clock/SCM/GPUCC | no |
| [MiCode/vendor_qcom_opensource_camera-kernel](https://github.com/MiCode/vendor_qcom_opensource_camera-kernel) | GPL-2.0 | camera CSIPHY/CSID/IFE | no |
| [MiCode/vendor_qcom_proprietary_camera-devicetree](https://github.com/MiCode/vendor_qcom_proprietary_camera-devicetree) | Proprietary | camera topology | no |
| [torvalds/linux](https://github.com/torvalds/linux) | GPL-2.0 | msm, sound, media, soc/qcom | no |
| [mainlining/linux](https://github.com/mainlining/linux) | GPL-2.0 | mainline platform reference | no |
| [sm7125-mainline/linux](https://github.com/sm7125-mainline/linux) | GPL-2.0 | mainline platform reference | no |
| [sm8450-mainline/linux](https://github.com/sm8450-mainline/linux) | GPL-2.0 | mainline platform reference | no |
| [alfaonyt/nuwa-mainline](https://github.com/alfaonyt/nuwa-mainline) | GPL-2.0 | mainline platform reference | no |
| [index986/sm8750-mainline](https://github.com/index986/sm8750-mainline) | GPL-2.0 | mainline platform reference | no |
| [jiganomegsdfdf/aston-mainline](https://github.com/jiganomegsdfdf/aston-mainline) | GPL-2.0 | mainline platform reference | no |
| [jiganomegsdfdf/ubuntu-oneplus-aston](https://github.com/jiganomegsdfdf/ubuntu-oneplus-aston) | GPL-2.0 (not recorded) | mainline platform reference | no |
| [renhiyama/pagani-kernel](https://github.com/renhiyama/pagani-kernel) | GPL-2.0 (not recorded) | kernel reference | no |
| [FantomTchi7/kaanapali-mainline-linux](https://github.com/FantomTchi7/kaanapali-mainline-linux) | GPL-2.0 | mainline platform reference | no |
| [MCC45TR/senemos-uke-kernel-mainline](https://github.com/MCC45TR/senemos-uke-kernel-mainline) | MIT (repo) / GPL-2.0 (kernel) | uke kernel reference | no |
| [MCC45TR/uke-linux](https://github.com/MCC45TR/uke-linux) | MIT (repo) / GPL-2.0 (kernel) | uke kernel reference | no |
| [MCC45TR/uke-project-aloha](https://github.com/MCC45TR/uke-project-aloha) | MIT | uke project reference | no |

### Windows on ARM drivers and board ports

_WoA board/driver reference; no code copied._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [AistopGit/windows_oem_samsung_gtaxllte](https://github.com/AistopGit/windows_oem_samsung_gtaxllte) | not recorded | WoA OEM reference | no |
| [AistopGit/windows_oem_xiaomi_lisa](https://github.com/AistopGit/windows_oem_xiaomi_lisa) | not recorded | WoA OEM reference | no |
| [AistopGit/windows_oem_xiaomi_nitrogen](https://github.com/AistopGit/windows_oem_xiaomi_nitrogen) | not recorded | WoA OEM reference | no |
| [Robotix22/windows_silicon_qcom_waipio](https://github.com/Robotix22/windows_silicon_qcom_waipio) | MIT | WoA silicon reference | no |
| [WOA-Project/Project-Croissant](https://github.com/WOA-Project/Project-Croissant) | MIT | WoA driver reference | no |
| [WOA-Project/Qualcomm-Reference-Drivers](https://github.com/WOA-Project/Qualcomm-Reference-Drivers) | not recorded | driver reference | no |
| [WOA-Project/windows_qcom_platforms](https://github.com/WOA-Project/windows_qcom_platforms) | MIT | WoA platform reference | no |
| [WOA-Project/windows_silicon_qcom_hana](https://github.com/WOA-Project/windows_silicon_qcom_hana) | MIT | WoA silicon reference | no |
| [WOA-Project/windows_silicon_qcom_kailua](https://github.com/WOA-Project/windows_silicon_qcom_kailua) | MIT | WoA silicon reference | no |
| [edk2-porting/WOA-Drivers](https://github.com/edk2-porting/WOA-Drivers) | not recorded | WoA driver reference | no |
| [woa-a52s/windows_oem_samsung_a52sxq](https://github.com/woa-a52s/windows_oem_samsung_a52sxq) | not recorded | WoA OEM reference | no |
| [woa-cedros/windows_silicon_qcom_cedros](https://github.com/woa-cedros/windows_silicon_qcom_cedros) | not recorded | WoA silicon reference | no |
| [woa-miatoll/Miatoll-Releases](https://github.com/woa-miatoll/Miatoll-Releases) | not recorded | release reference | no |
| [woa-vayu/POCOX3Pro-Releases](https://github.com/woa-vayu/POCOX3Pro-Releases) | not recorded | release reference | no |
| [orhunnx/beyond2lte-uefi](https://github.com/orhunnx/beyond2lte-uefi) | not recorded | UEFI reference | no |

### Touch, pen, and input

_Touch/pen protocol or driver reference; no code copied unless marked._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [ianchb/xiaomi-sheng-thp](https://github.com/ianchb/xiaomi-sheng-thp) | Apache-2.0 | vendor nvt_touch_core in gpl/uke-touch-thp | yes |
| [MCC45TR/uke-linux-hardware-support](https://github.com/MCC45TR/uke-linux-hardware-support) | MIT (repo) / GPL-2.0-or-later (files) | four patches and touch-thp-packet.hpp in gpl/uke-touch-thp | yes |
| [map220v/nt36532e_win](https://github.com/map220v/nt36532e_win) | MIT | NT36532 protocol comparison | no |
| [edk2-porting/nt36xxx_win](https://github.com/edk2-porting/nt36xxx_win) | MIT | Novatek touch reference | no |
| [gus33000/FocalTechTouch](https://github.com/gus33000/FocalTechTouch) | MIT | touch driver reference | no |
| [theR4K/SynapticsTouch](https://github.com/theR4K/SynapticsTouch) | not recorded | touch driver reference | no |
| [Allenwdk/NativeFocusPenPro](https://github.com/Allenwdk/NativeFocusPenPro) | BSD-2-Clause-Patent | pen report map reference | no |
| [Allenwdk/UniXNU-uke](https://github.com/Allenwdk/UniXNU-uke) | BSD-2-Clause-Patent | uke prior art | no |

### GPU and shader toolchain

_GPU ISA, command stream and shader compiler reference; no code copied in this release._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [mesa/mesa (gitlab.freedesktop.org)](https://gitlab.freedesktop.org/mesa/mesa) | MIT (file-level audit) | freedreno/ir3/a7xx reference | no |
| [llvm/llvm-project](https://github.com/llvm/llvm-project) | Apache-2.0 WITH LLVM-exception | shader/toolchain reference | no |

### Tools and libraries

_Build/verification tooling reference; no code copied into drivers._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [Microsoft/vcpkg](https://github.com/Microsoft/vcpkg) | MIT | build tooling reference | no |
| [PJK/libcbor](https://github.com/PJK/libcbor) | MIT | CBOR reference | no |
| [Yubico/libfido2](https://github.com/Yubico/libfido2) | BSD-2-Clause | security key reference | no |
| [madler/zlib](https://github.com/madler/zlib) | Zlib | compression reference | no |
| [PowerShell/Win32-OpenSSH](https://github.com/PowerShell/Win32-OpenSSH) | OpenSSH (BSD-style) | image provisioning tool (not in repo) | no |

### Microsoft references

_Sample/toolchain/DDI reference; the MS-PL sample is used only by the excluded display driver._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [microsoft/Windows-driver-samples](https://github.com/microsoft/Windows-driver-samples) | MS-PL | KMDOD sample used by excluded uke-display | no |
| [Microsoft WDK/SDK 10.0.26100.0](https://learn.microsoft.com/windows-hardware/drivers/) | Microsoft EULA | build toolchain and DDI headers | no |
| [Microsoft WDDM documentation](https://learn.microsoft.com/windows-hardware/drivers/) | docs | KMD/UMD architecture reference | no |

### Guides and prior art

_Bring-up guide or prior-art reference; no code copied._

| Repository | License | Use | Code copied |
|---|---|---|---|
| [Project-Silicium/Guides](https://github.com/Project-Silicium/Guides) | not recorded | WoA bring-up guide | no |
| [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) | BSD-2-Clause | UEFI reference | no |
| [erdilS/Port-Windows-11-Xiaomi-Pad-5](https://github.com/erdilS/Port-Windows-11-Xiaomi-Pad-5) | not recorded | Pad WoA prior art | no |
| [qaz6750/XiaoMi9-Drivers](https://github.com/qaz6750/XiaoMi9-Drivers) | MIT | WoA driver reference | no |


## Licensing

- `drivers/`: MIT. See [LICENSE](LICENSE).
- `gpl/uke-touch-thp/`: GPL-3.0-or-later. See `gpl/uke-touch-thp/COPYING.GPL-3.0` and `NOTICE.md`.
- `gpl/uke-touch-thp/vendor/`: Apache-2.0; four patches retain GPL-2.0-or-later provenance.

## Safety

- Test signing is required.
- A driver defect can bugcheck the device. Use a spare device and a known recovery path.
- `uke-ufs` is boot-critical. Do not write GPT, ESP, boot, or vendor partitions.
- Load only firmware extracted from your own device.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Report security issues per [SECURITY.md](SECURITY.md).
