[中文](zh-CN/driver-status.md) | English

# Driver status

Status values: `ACCEPTED` (hardware-verified baseline), `PARTIAL` (some paths verified, some open),
`DEPLOYED` (bound on device, no dedicated acceptance matrix), `OFFLINE` (host/offline only),
`RESEARCHING` (device-independent core published; hardware validation pending).

## Published drivers - MIT

| Driver | Status | Role | Device IDs | Verified |
|---|---|---|---|---|
| `uke-ufs` | ACCEPTED | UFS StorPort miniport | `ACPI\UKE0001`<br>`ACPI\QCOM24A5` | v1.0.0.4: Microsoft boot-drive & dump-mode compliant, strictly read-only UFS WLUN 0xC4 RPMB bridge (`"UKERPMB0"`), plus surgical GPT-metadata-only A/B slot switch & `bBootLunEn` miniport IOCTL (`"UKEGPT00"`, restricted to Primary LBA 1..5 / Backup last 16 LBAs on LUN 0/1/2/4 while keeping LUN1..5 Read-Only and LUN0 write-window intact); live-verified end-to-end Slot B Windows <-> Slot A Android switching. |
| `uke-gpio` | ACCEPTED | GPIOClx client driver | `ACPI\UKEG0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-qup-i2c` | ACCEPTED | QUPv3 GENI I2C controller | `ACPI\UKEI0000`<br>`ACPI\UKEI0003`<br>`ACPI\UKEI000A` | Host tests pass; bus instances enumerate with PnP status 0 in the golden baseline (I2C9 owned exclusively by `uke-audio` per ADR-001). |
| `uke-qup-spi` | ACCEPTED | QUPv3 GENI SPI controller | `ACPI\UKES0004` | v1.0.0.8: Host tests pass; PnP status 0; live-verified SE IRQ storm / `DPC_WATCHDOG_VIOLATION` fix with sustained DMA transfers (`SpiD0SeIrqEn=0`, `DbgIsrFalseCount=0`). |
| `uke-qup-uart` | ACCEPTED | QUPv3 GENI UART controller | `ACPI\UKEU0006` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-usb-phy` | ACCEPTED | USB Type-C PHY and switch companion | `ACPI\UKEU0001` | Host tests pass; USB host gate passed; PnP status 0 in the golden baseline. |
| `uke-spmi` | ACCEPTED | SPMI PMIC arbiter v7 bus | `ACPI\UKEM0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-spmi-buttons` | ACCEPTED | SPMI hardware buttons | `ACPI\UKEB0001`<br>`UKE\SPMI_BUTTONS` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-pmic-rtc` | ACCEPTED | PMK8550 SPMI PMIC RTC | `UKE\SPMI_RTC` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-battery` | PARTIAL | PM7550BA BCL battery | `UKE\SPMI_BATTERY` | v1.0.0.16: Host tests pass (333 assertions); PnP status 0; capacity/SOC, magnetic pen-dock charger/MAC/SOC (`PenDockPublisherVersion=1`), and WPT charge/voltage/current telemetry verified on device. Independent VBUS/current verification is still open. |
| `uke-backlight` | ACCEPTED | Dual KTZ8866 I2C backlight controller | `ACPI\UKEL0001` | v1.0.0.3: Host tests pass (40 assertions); WMI brightness control (68 -> 40 -> 68) and `GUID_CONSOLE_DISPLAY_STATE` Modern Standby LED off/dim/restore (`BL_EN` off without cutting LCD bias, `BkltDisplayOffCount=5`, `BkltDisplayOnCount=5`) verified on device; PnP status 0. |
| `uke-tsens` | ACCEPTED | TSENS v2 thermal sensor | `ACPI\UKET0002` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-wpss` | PARTIAL | QCA6750 Wi-Fi 6E | `ACPI\UKEW6750` | Host tests pass (3282 assertions); PnP status 0 (2.0.37.34); merged PR #41 (HE160) plus PR #44 (D3/skip-cal) build; 5 GHz HE160 2401 Mbps link and DFS/CSA handling including 160 MHz restart remain hardware-verified; 2.4 GHz A/B and multi-day soak tests remain open. |
| `uke-bt` | PARTIAL | WCN6750 Bluetooth UART BTHX bus | `ACPI\UKEB0002`<br>`ROOT\UKEBT6750` | Host tests pass; PnP status 0; a Bluetooth headset enumerated. Audio latency and input stability remain open. |
| `uke-kbd` | ACCEPTED | Nanosic Pogo keyboard and touchpad | `ACPI\UKEK0001`<br>`ACPI\UKES0060` | v1.0.0.21: Host tests pass (49 assertions); PnP status 0; Pogo hot-plug, cold boot, typing, touchpad, one-shot clean-room 5-step Nanosic mutual auth via `uke-qtee` (`AuthCompleted=1`, `LastAuthStep=5`, zero watchdog resets), Laptop/Slate posture sync via `ACPI\UKES0060` (`PNP0C60` -> `msgpiowin32`, `ConvertibleSlateMode` `1`/`0`), and native Windows 11 HID Keyboard Backlight (`0x0C/0x07`, Dynamic Lighting/`BacklightServer` slider + default `Win+Ctrl+Up/Down` with `\DosDevices\UkeKbd` user-mode handoff) verified on device. |
| `uke-ir` | DEPLOYED | SPI infrared blaster (QUP0 SE1) | `ACPI\UKEI0001`<br>`ROOT\UKEIR0` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-sensors` | ACCEPTED | ADSP SSC sensor hub | `ACPI\UKES0005`<br>`ROOT\UKESENSORS0` | v1.0.0.20: Host tests pass (56 assertions + worker shutdown); PnP status 0; accelerometer, gyroscope, magnetometer, front ALS, rear SIP1328 ALS (ambient_light_back), and Windows auto-rotation verified on device. |
| `uke-touch-hid` | ACCEPTED | Novatek NT36532 touchscreen (SPI + VHF) | `ACPI\UKET0001` | v1.0.0.16: Host tests pass (391 assertions); PnP status 0; live-verified persistent `PenSwitchState=3` P81c mode, `PenEnable=1`, `PenPalmReject=1`, `LcdIdValue=1` (CSOT), `PenTornRetries=0`, and `SET_PEN_MODE`/`SET_PEN_ACTIVE` handshake on device. |
| `uke-hall` | ACCEPTED | Dual hall sensor HID + native Lid Switch | `ACPI\UKEH0001` | v1.0.0.1: Host tests pass (60 assertions); PnP status 0; native Windows Lid Switch (`GUID_DEVICE_SYS_BUTTON` / `GUID_DEVICE_LID`, 100 ms poll + 2-sample debounce) verified end-to-end on device (Kernel-Power Event 506/507 `Reason: Lid`, `HallLidCloseCount=3`, `HallLidOpenCount=3`). |
| `uke-audio` | ACCEPTED | AudioReach + 4x FS19xx + WCD939x | `ROOT\UKEAUDIO0`<br>`ACPI\UKEA0001` | Host tests pass (542 assertions); PnP status 0 (1.0.0.64); 4-speaker FS19xx playback (stock FSM_Volume=243), built-in WCD939x/TX_DEC5 microphone capture (+6 dB ADC3 / +18 dB TX_DEC5, exact 10 ms framing), and CoreAudio hardware volume/mute (hw=0x3) verified on device. |
| `uke-adsp` | PARTIAL | ADSP core subsystem (PIL/GLINK/GPR/QRTR) | `ROOT\UKEADSP0`<br>`ACPI\UKEA0000` | Host tests pass (94 assertions incl. 4-tier recovery & QRTR HELLO retry); PnP status 0 (1.0.0.19); live-verified GLINK, QRTR (13 remote services incl. SSC 5:20), sub-ms FastRPC, and concurrent audio + sensors streaming on Pad 7. Firmware version/hash reporting remains open. |
| `uke-soc-arb` | ACCEPTED | SM7675 shared SoC resource arbiter | `ACPI\UKEARB00`<br>`ROOT\UKE_SOC_ARB` | Host tests pass (80 assertions); ARM64 KMDF 1.33 /GS /Brepro build + InfVerif + Inf2Cat pass; live-verified on Pad 7 (1.0.0.12, ArbReady=1, CmdDbBcmBound=7, ActiveClients=17, MC4 DDR BCM votes via VoteBcmByAddr under the shared RscLock). |
| `uke-ddrdcvs` | ACCEPTED | SM7675 DDR bandwidth governor (bwmon5 -> MC4 BCM) | n/a | Host tests pass (28 assertions, /W4 /WX); ARM64 WDM /W4 /WX build pass; live-verified on Xiaomi Pad 7 (Windows ARM64): bwmon5 idle/1T/2T/4T selects 3194/3690/4237 MHz tiers with arbStatus=0 through uke_soc_arb VoteBcmByAddr; 4T COPY/READ/WRITE 32.30/28.60/37.58 -> 44.43/35.90/50.76 GB/s when MC4 is raised (prototype benchmark). |
| `uke-qtee` | ACCEPTED | Standalone QTEE / Mink SMCInvoke transport driver | `ACPI\UKEQTEE0`<br>`ROOT\UKE_QTEE` | v1.0.0.4: 52/52 host tests pass; ARM64 KMDF 1.33 `/W4 /WX` + InfVerif pass; live-verified on Pad 7 (SM7675) with lazy zero-SMC boot, stale UEFI RPMB `0x2000` deregistration, read-only UFS WLUN `0xC4` RPMB listener (`0x2000`), RAM VFS `FILE_SERVICE` (`0x000A`), `devauth` `0x2008`/`0x2003` (`"00000002"`)/`0x2020` (`TaSt=0`), and `uke-kbd` 5-step mutual auth (`LastAuthStep=5`, `AuthSuccessCount=7`). |
| `uke-pen` | ACCEPTED | Integrated native stylus digitizer + BLE HID filter (P81c `0022:5081` & M80p `0022:4D80`) | `ACPI\UKEP0001`<br>`ROOT\UKE_PEN` | v1.0.0.11 + `uke_pen_hidfix` 1.0.0.8: Host tests pass (876+135+16+76+480 assertions, `/W4 /WX`); PnP status 0; live-verified on Pad 7 with physical Focus Pen Pro (`0022:5081`, FW `1.1.0`, `caps=0x0371`): magnetic dock auto-pair, `uke_pen_hidfix` filter, `FE10/FE11/FE12` radio init, 23B Pen VHF `COL01` + Feature 4 12-waveform Simple Haptics, `COL02` Keyboard, `COL03` Radial Controller, and windowless background helpers. |
| `uke-camera` | ACCEPTED | Dual camera AVStream (ks.sys) driver (Rear OV13B10 + Front OV08D10) | `ACPI\UKEC0001` | Host tests pass (1,505 assertions including pure-C RAW10->NV12 ISP and AE/AWB); PnP Class=Camera status 0 (2.0.0.4); live Windows 11 FrameServer / Media Foundation streaming verified at 29.93 fps for both Rear OV13B10 (1024x576 NV12, 297 ms startup) and Front OV08D10 (1600x1200 NV12, 328 ms startup) with seamless Rear/Front switching and zero timeouts. |
| `uke-gpu` | RESEARCHING | Adreno 732 WDDM GPU core (device-independent modules) | none (no device node published) | `UKE_GPU_HOST_TEST=PASS` (12 binaries, /W4 /WX /std:c11; 484 assertions). In-repo core stays `OFFLINE` with no physical validation claim. A separate external AGPL WDDM port has `LIVE` display + 3D evidence on Pad 7; see [gpu-port-status.md](gpu-port-status.md). |

## GPL component

| Component | License | Status | Role | Verified |
|---|---|---|---|---|
| `uke-touch-thp` | GPL-3.0-or-later | OFFLINE | Offline THP frame decoder / replay component | Host self-tests and offline replay checks. No physical touch validation. |

## Excluded from the first release

| Driver | Status | Reason |
|---|---|---|
| `uke-display` | FAILED_POST_START | KMDOD install failed with Problem 43; based on the Microsoft MS-PL KMDOD sample. Excluded from the first release; if published later, use a separate MS-PL directory and keep its notice. |
