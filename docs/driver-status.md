[中文](zh-CN/driver-status.md) | English

# Driver status

Status values: `ACCEPTED` (hardware-verified baseline), `PARTIAL` (some paths verified, some open),
`DEPLOYED` (bound on device, no dedicated acceptance matrix), `OFFLINE` (host/offline only),
`RESEARCHING` (device-independent core published; hardware validation pending).

## Published drivers - MIT

| Driver | Status | Role | Device IDs | Verified |
|---|---|---|---|---|
| `uke-ufs` | ACCEPTED | UFS StorPort miniport | `ACPI\UKE0001`<br>`ACPI\QCOM24A5` | v1.0.0.2: Microsoft boot-drive & dump-mode compliant (dump=1/hiber=1, <=12 KiB dump pool, pure storport.sys imports, zero registry in dump mode); live-verified HS-G4 Rate-B 2-Lane boot with dump_uke_ufs.sys loaded in the crashdump stack. |
| `uke-gpio` | ACCEPTED | GPIOClx client driver | `ACPI\UKEG0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-qup-i2c` | ACCEPTED | QUPv3 GENI I2C controller | `ACPI\UKEI0000`<br>`ACPI\UKEI0003`<br>`ACPI\UKEI0009`<br>`ACPI\UKEI000A` | Host tests pass; bus instances enumerate with PnP status 0 in the golden baseline. |
| `uke-qup-spi` | ACCEPTED | QUPv3 GENI SPI controller | `ACPI\UKES0004` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-qup-uart` | ACCEPTED | QUPv3 GENI UART controller | `ACPI\UKEU0006` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-usb-phy` | ACCEPTED | USB Type-C PHY and switch companion | `ACPI\UKEU0001` | Host tests pass; USB host gate passed; PnP status 0 in the golden baseline. |
| `uke-spmi` | ACCEPTED | SPMI PMIC arbiter v7 bus | `ACPI\UKEM0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-spmi-buttons` | ACCEPTED | SPMI hardware buttons | `ACPI\UKEB0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-pmic-rtc` | ACCEPTED | PMK8550 SPMI PMIC RTC | `UKE\SPMI_RTC` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-battery` | PARTIAL | PM7550BA BCL battery | `UKE\SPMI_BATTERY` | Host tests pass (314 assertions); PnP status 0 (1.0.0.9); capacity/SOC and magnetic pen-dock charger/MAC/SOC properties verified on device. Independent VBUS/current verification is still open. |
| `uke-backlight` | ACCEPTED | Dual KTZ8866 I2C backlight controller | `ACPI\UKEL0001` | Host tests pass; WMI brightness control verified on device (68 -> 40 -> 68); PnP status 0. |
| `uke-tsens` | ACCEPTED | TSENS v2 thermal sensor | `ACPI\UKET0002` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-wpss` | PARTIAL | QCA6750 Wi-Fi 6E | `ACPI\UKEW6750` | Host tests pass; PnP status 0 (2.0.34.0); 5 GHz WPA3-Personal (H2E) 1201 Mbps link, DFS/CSA handling, and WDI scan/close lifecycle verified on device. 2.4 GHz A/B and multi-day soak tests remain open. |
| `uke-bt` | PARTIAL | WCN6750 Bluetooth UART BTHX bus | `ACPI\UKEB0002` | Host tests pass; PnP status 0; a Bluetooth headset enumerated. Audio latency and input stability remain open. |
| `uke-kbd` | ACCEPTED | Nanosic Pogo keyboard and touchpad | `ACPI\UKEK0001` | Host tests pass; PnP status 0 (1.0.0.9); Pogo hot-plug, cold boot, typing, and touchpad verified on device. |
| `uke-ir` | DEPLOYED | SPI infrared blaster (QUP0 SE1) | `ACPI\UKEI0001` | Host tests pass; PnP status 0 in the golden baseline. |
| `uke-sensors` | ACCEPTED | ADSP SSC sensor hub | `ACPI\UKES0005` | Host tests pass (56 assertions + worker shutdown); PnP status 0 (1.0.0.18); accelerometer, gyroscope, magnetometer, front ALS, rear SIP1328 ALS (ambient_light_back), and Windows auto-rotation verified on device. |
| `uke-touch-hid` | ACCEPTED | Novatek NT36532 touchscreen (SPI + VHF) | `ACPI\UKET0001` | Host tests pass (375 assertions); PnP status 0 (1.0.0.11); multi-touch input and 0x1D hand-frame capture IOCTL for integrated pen handoff verified on device. |
| `uke-hall` | ACCEPTED | Dual hall sensor HID | `ACPI\UKEH0001` | Host tests pass (47 assertions); PnP status 0 and problem CM_PROB_NONE in the golden baseline (device-resources.log:95). |
| `uke-audio` | ACCEPTED | AudioReach + 4x FS19xx + WCD939x | `ROOT\UKEAUDIO0`<br>`ACPI\UKEA0001` | Host tests pass (542 assertions); PnP status 0 (1.0.0.64); 4-speaker FS19xx playback (stock FSM_Volume=243), built-in WCD939x/TX_DEC5 microphone capture (+6 dB ADC3 / +18 dB TX_DEC5, exact 10 ms framing), and CoreAudio hardware volume/mute (hw=0x3) verified on device. |
| `uke-adsp` | PARTIAL | ADSP core subsystem (PIL/GLINK/GPR/QRTR) | `ROOT\UKEADSP0`<br>`ACPI\UKEA0000` | Host tests pass; PnP status 0 (1.0.0.14); GLINK, QRTR, and concurrent FastRPC listener/peer open/close under active audio playback verified on device. Firmware version/hash reporting is still open. |
| `uke-pen` | ACCEPTED | Integrated stylus digitizer (panel hand + BLE pressure) | `ACPI\UKEP0001` | Host tests pass (335+114 assertions + bridge 60 assertions); PnP status 0 (1.0.0.7); ~310 Hz high-resolution polling, sub-channel slope interpolation, real BLE pressure, hover/tip transitions, and hardened UkePenBridge verified on device. |
| `uke-camera` | PARTIAL | Dual camera control plane & Stage 1 MIPI CSI-2 RAW10 capture (Rear OV13B10 + Front OV08D10) | `ACPI\UKEC0001` | Host tests pass (448 assertions); PnP status 0 (1.0.0.12); native Windows bring-up and chip-ID reads verified for Rear OV13B10 (0x560D42) and Front OV08D10 (0x560847), plus live Rear OV13B10 Stage 1 MIPI CSI-2 4-lane D-PHY RAW10 DMA capture (2104x1184, CSIPHY1 -> CSID-Lite0 -> IFE-Lite0 Bus-WR WM0 -> CAMNOC CPAS Q-Channel -> apps_smmu, crc_err=0, stats_ecc=0, color-bar and real-scene frames) with consecutive capture/read-ID stability. Front OV08D10 streaming and AVStream camera interface remain open. |

| `uke-gpu` | RESEARCHING | Adreno 732 WDDM GPU core (device-independent modules) | none (no device node published) | `UKE_GPU_HOST_TEST=PASS` (12 binaries, /W4 /WX /std:c11; 484 assertions). No physical GPU validation claim. |
## GPL component

| Component | License | Status | Role | Verified |
|---|---|---|---|---|
| `uke-touch-thp` | GPL-3.0-or-later | OFFLINE | Offline THP frame decoder / replay component | Host self-tests and offline replay checks. No physical touch validation. |

## Excluded from the first release

| Driver | Status | Reason |
|---|---|---|
| `uke-display` | FAILED_POST_START | KMDOD install failed with Problem 43; based on the Microsoft MS-PL KMDOD sample. Excluded from the first release; if published later, use a separate MS-PL directory and keep its notice. |
