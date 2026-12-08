# uke-gpu-a732 (AGPL-3.0-or-later)

**Status:** `LIVE` on Xiaomi Pad 7 (Windows 11 ARM64 build 26300)
**License:** `AGPL-3.0-or-later` - **not** MIT, **not** part of the `drivers/` set
**Role:** Adreno 732 (SM7675) WDDM 2.7 kernel-mode display and 3D driver (`Adreno732.sys`)

> This directory is deliberately kept outside `drivers/`. It is a derivative of the
> AGPL-3.0-or-later Adreno 740 KMD, so it cannot be published under the MIT terms that
> `CONTRIBUTING.md` requires for `drivers/`. Keeping it here keeps the MIT tree clean and
> makes the license boundary explicit in the path itself.

## Provenance

| Step | Source |
|---|---|
| Base driver | [`SharkyWoA/Adreno740-KMD`](https://github.com/SharkyWoA/Adreno740-KMD) - Adreno 740 / SM8550 WDDM 2.7 KMD, AGPL-3.0-or-later |
| UKE branch | `Allenwdk/Adreno740-KMD` branch `feat/uke-adreno732` - first SM7675 adaptation |
| This drop | `feat/uke-adreno732` + the fixes listed below, built and verified on hardware |

The full commit history is preserved in the fork this drop came from; see `NOTICE.md`.

## What this drop changes

| Symptom | Cause | Fix |
|---|---|---|
| Every `ScmCall64()` looked like a failure, bring-up died at HFI | `src/smc_arm64.S` is GNU syntax; `armasm64` cannot assemble it, so the "SMC" was a no-op and `regs[0]` kept the FID | `scripts/build_kmd_arm64.ps1` emits the ARMASM form of the SMCCC sequence and links it |
| Bring-up trapped into EL3 | Platform SMC does not implement `GPU_INIT_REGS` (`0x42002801`) | `SmcSkipFid` / `SmcSkipFid2` skip list read from the service `Parameters` key |
| CP start fell through to the shared `fail:` exit | SQE image was not staged | `gen71100_sqe.fw` loaded before CP start |
| Chain could not be localized | No instrumentation | `BcMark` / `BcStep` / `HwStopAt` breadcrumbs |

## Build

Requires Visual Studio with `Microsoft.VisualStudio.Component.VC.Tools.ARM64` and WDK
`10.0.26100.0`.

```powershell
powershell -ExecutionPolicy Bypass -File scripts/build_kmd_arm64.ps1 -OutDir out
```

With test signing:

```powershell
powershell -ExecutionPolicy Bypass -File scripts/build_kmd_arm64.ps1 -OutDir out -Sign -CertThumbprint <SHA1>
```

Output `out/Adreno732.sys`. The script is repo-relative; no absolute paths are required.

## What it still needs on the device

Nothing below is distributed here.

1. **Firmware** - Qualcomm material extracted from the device:

   ```
   C:\Windows\System32\drivers\adreno732\gen71100_gmu.bin
   C:\Windows\System32\drivers\adreno732\gen71100_sqe.fw
   C:\Windows\System32\drivers\adreno732\gen71100_zap.mbn
   ```

   Missing `gen71100_sqe.fw` takes the GPU down during SQE boot; missing `gmu.bin` or
   `zap.mbn` fails GMU / ZAP authentication earlier.

2. **Service parameters** - `HKLM\SYSTEM\CurrentControlSet\Services\Adreno732\Parameters`:

   | Value | Type | Data |
   |---|---|---|
   | `DisableHw3D` | DWORD | `0` |
   | `HwStopAt` | DWORD | `0` |
   | `SmcSkipFid` | DWORD | `0x42002801` |
   | `SmcSkipFid2` | DWORD | `0` |

   `SmcSkipFid` is not optional on SM7675.

3. **ACPI** - the boot image must expose `ACPI\QCOM0732\0` with `ConfigFlags = 0`.
   Without the node the driver never loads, regardless of how it was built.

4. **Signing** - test signing enabled, or a certificate trusted on the device.

## Verified on hardware

Xiaomi Pad 7, Windows 11 ARM64 build 26300:

- `PAS_INIT_IMAGE` / `PAS_MEM_SETUP` / `PAS_AUTH_RESET` all `r0=0`
- `Adreno 732 READY (CHIP_ID=43030b00 CB0(split-TTBR0/TTBR1)+CB2+GMU+SQE+ZAP hw_rings=4 preempt=on ...)`
- MDP zero-copy scanout, rising flip counter at 3200x2136
- D3D11 feature level 11_1: 4096 instanced cubes at 120 fps vsync-locked, ~205 fps unlocked
- GMU counter 21-66% busy, 950 MHz, 48 C under load

Driver log: `%PUBLIC%\adreno732.log`. A healthy bring-up contains the `READY`
line above. Breadcrumb trace, when enabled, lands in `C:\Windows\Temp\uke_bc.log`; the
`98.HwStart.fail` marker sits on the shared `fail:` exit, so it is not by itself a
failure indication.

## Limits

- Task Manager reports 0% GPU utilization and 0 MB dedicated memory. Submission goes
  over the MSM escape channel straight to the CP ring, so dxgkrnl never accumulates
  per-node running time. Real load is available from the GMU devfreq counter.
- Per-process GPU memory accounting is not exposed to WDDM.
- Validated on SM7675 / Adreno 732 only. The SM8550 path is untouched and stays behind
  `ADRENO_TARGET_UKE`.
- The breadcrumb instrumentation is verbose by design; it was the tool used to localize
  the bring-up chain. It can be reduced to a registry-gated switch if desired.
