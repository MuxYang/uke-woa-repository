# NOTICE - uke-gpu-a732

This component is licensed `AGPL-3.0-or-later`. The full text is in `COPYING.AGPL-3.0`.
It is **not** covered by the MIT license that applies to `drivers/` in this repository,
and it must not be relinked or relicensed as MIT.

## Upstream

- Base project: [`SharkyWoA/Adreno740-KMD`](https://github.com/SharkyWoA/Adreno740-KMD)
  - Copyright the SharkyWoA Adreno740-KMD contributors
  - License: AGPL-3.0-or-later
  - Role: Adreno 740 (SM8550) WDDM 2.7 kernel-mode driver

## Intermediate

- [`Allenwdk/Adreno740-KMD`](https://github.com/Allenwdk/Adreno740-KMD) branch `feat/uke-adreno732`
  - Copyright the Adreno740-KMD UKE branch contributors
  - License: AGPL-3.0-or-later (inherited)
  - Role: first SM7675 / Adreno 732 adaptation, including the legacy physical-addressing
    display path and the UKE configuration split under `ADRENO_TARGET_UKE`

## Modifications in this drop

Changes made on top of the branch above, published under the same AGPL-3.0-or-later:

- ARMASM SMCCC entry point, because `armasm64` cannot assemble the GNU-syntax `smc_arm64.S`
- `SmcSkipFid` / `SmcSkipFid2` skip list for unimplemented platform SMC functions
- SQE firmware staging before CP start
- Breadcrumb instrumentation (`BcMark` / `BcStep` / `HwStopAt`)
- Build script and this documentation

## Not distributed

Qualcomm firmware images (`gen71100_gmu.bin`, `gen71100_sqe.fw`, `gen71100_zap.mbn`) are
proprietary and are extracted from the device by the user. They are not part of this
repository, and no calibration data, device serial number or signing key is included.
