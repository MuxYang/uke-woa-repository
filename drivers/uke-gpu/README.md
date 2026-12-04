# uke-gpu

**Status:** `RESEARCHING` (offline verified; physical GPU validation deferred)  
**License:** MIT  
**Role:** Adreno 732 (SM7675) WDDM GPU driver core (device-independent modules)  
**Device IDs:** `ROOT\DISPLAY\0000` (full WDDM miniport published separately, not in this release)

## Verification

`UKE_GPU_HOST_TEST=PASS (12 host test binaries, /W4 /WX /std:c11)`.

All 12 host test binaries pass under the documented MSVC toolchain with
`/W4 /WX /std:c11`. No device is required. Test coverage: SMMU PTE encoding,
SMMU domain lifecycle, SMMU hardware address layout, GPU VA allocation/reuse,
context lifecycle parity, unified GPU memory integration, release-transaction
parity, WDDM allocation lifecycle, fault/TDR state machine, fence/submit
scheduling, cross-module WDDM integration, and the B9-5 TLB-visibility state
machine. Full assertion count: 484 host assertions.

No hardware validation claim is made for this release. The cold-boot bring-up
chain (GPUCC/CX power, GMU firmware staging, HFI two-way communication) is
validated on device in the research tree but is not shipped here; see Known
limits.

## Scope

This driver publishes the device-independent core of the uke GPU WDDM stack:

- `src/smmu/` - stage-1 SMMU address translation: domain lifecycle, PTE
  encode/decode, map/unmap, TLB invalidation and hardware window layout.
- `src/va/` - GPU virtual-address reservation, mapping, first-fit reuse and
  whitelist enforcement.
- `src/context/` - GPU context lifecycle and hardware-state parity model.
- `src/hal_unified/` - unified GPU memory context spanning SMMU + VA + context.
- `src/wddm/alloc/` - WDDM allocation lifecycle (create/bind/unmap/cache/destroy).
- `src/wddm/fault/` - GPU fault/TDR generation state machine and records.
- `src/wddm/sched/` - fence and submit scheduling cores.
- `src/wddm/integration/` - cross-module integration host tests.
- `src/b9_5/` - device-independent TLB-visibility ordering state machine.

All kernel-only glue, firmware, probe chains and hardware register bring-up stay
in the research tree and are intentionally excluded from this release. No
firmware, calibration data, device serials, private IPs, keys or prebuilt images
are included.

## Build

Prerequisites: MSVC x64 toolset (via `UKE_MSVC_DIR` or `vswhere`), Windows SDK
10.0.26100 or later, Python 3.11+.

```powershell
$env:UKE_MSVC_DIR = "C:\path\to\VC\Tools\MSVC\14.51.36231"
python build.py
```

Output: `out/x64` (host test binaries and logs), `out/build-manifest.json`.
The build discovers the newest installed SDK automatically. An ARM64 kernel
link is not produced in this release (see Known limits).

## Limits

- Status is `RESEARCHING`, not `ACCEPTED`: the full WDDM miniport and display
  path are not part of this release, and no hardware acceptance matrix exists
  for this code drop.
- The device-independent modules here are compiled and tested on the host only.
  The ARM64 kernel build and on-device validation belong to the bring-up track
  and are published when that chain is complete.
- `uke-smmu` hardware window constants and the B9-5 PTE encoding (0x743) are
  board-specific to SM7675/uke and are kept inside this driver.
- Verification label: `OFFLINE`. No `LIVE` claim is made.

## Provenance

Clean-room implementation for the Xiaomi Pad 7 (uke) Windows on ARM port. Public
kernel, WoA and Mesa sources were used as behavior references only; no code was
copied. See `THIRD_PARTY_NOTICES.md` for the full reference and license record.

## 中文摘要

Adreno 732（SM7675）WDDM GPU 驱动核心模块：SMMU 地址翻译、GPU 虚拟地址管理、
上下文生命周期、统一 GPU 内存、WDDM 分配/故障/调度核心。全部为与设备无关的
纯逻辑模块，12 组 host 测试在 `/W4 /WX /std:c11` 下全部通过（484 项断言）。
状态为 `RESEARCHING`：真机 GPU bring-up 尚未随本次发布，故不做硬件验证声明。
