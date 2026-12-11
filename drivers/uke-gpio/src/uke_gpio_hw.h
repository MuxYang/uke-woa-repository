// SPDX-License-Identifier: MIT
#ifndef UKE_GPIO_HW_H
#define UKE_GPIO_HW_H

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8   uke_u8;
typedef UINT16  uke_u16;
typedef UINT32  uke_u32;
typedef UINT64  uke_u64;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
#endif

/*
 * SM7675 (cliffs) TLMM hardware constants verified against:
 *   - WoA/evidence/uke-cliffs7-board.dts (pinctrl@f000000: reg <0x0f000000 0x1000000>, IRQ GIC_SPI 0xD0 -> GSI 0xF0)
 *   - linux/drivers/pinctrl/qcom/pinctrl-cliffs.c (REG_BASE=0x100000, REG_SIZE=0x1000, ngpios=179, egpio_func=11)
 *   - linux/drivers/pinctrl/qcom/pinctrl-msm.c (polarity, 2-bit edge detection, W0C status clear, wakeup enable)
 */
#define UKE_TLMM_DEFAULT_PHYS_BASE   0x0F000000ULL
#define UKE_TLMM_TILE_OFFSET         0x00100000U
#define UKE_TLMM_DIRECT_PHYS_BASE    0x0F100000ULL
#define UKE_TLMM_PIN_STRIDE          0x00001000U
#define UKE_TLMM_TOTAL_PINS          179U
#define UKE_TLMM_PINS_PER_BANK       32U
#define UKE_TLMM_TOTAL_BANKS         6U
#define UKE_TLMM_MIN_PIN_SPAN        (UKE_TLMM_TOTAL_PINS * UKE_TLMM_PIN_STRIDE)

/*
 * TZ/XPU-reserved TLMM pins verified from WoA/evidence/uke-cliffs7-board.dts L8380:
 *   qcom,gpios-reserved = <0x08 0x09 0x0a 0x0b 0x38 0x39 0x3a 0x3b 0x3c>;
 * Bank 0: GPIO 8..11 (bits 8..11); Bank 1: GPIO 56..60 (bank pins 24..28 -> bits 24..28).
 */
#define UKE_TLMM_BANK0_RESERVED_MASK 0x00000F00ULL
#define UKE_TLMM_BANK1_RESERVED_MASK 0x1F000000ULL

/* Per-pin register offsets from (tileOffset + pin * UKE_TLMM_PIN_STRIDE) */
#define UKE_TLMM_REG_CTL             0x00U
#define UKE_TLMM_REG_IO              0x04U
#define UKE_TLMM_REG_INTR_CFG        0x08U
#define UKE_TLMM_REG_INTR_STATUS     0x0CU

/* CTL register bitfields */
#define UKE_TLMM_CTL_PULL_SHIFT      0U
#define UKE_TLMM_CTL_PULL_MASK       (0x3U << UKE_TLMM_CTL_PULL_SHIFT)
#define UKE_TLMM_PULL_NONE           0U
#define UKE_TLMM_PULL_DOWN           1U
#define UKE_TLMM_PULL_KEEPER         2U
#define UKE_TLMM_PULL_UP             3U

#define UKE_TLMM_CTL_MUX_SHIFT       2U
#define UKE_TLMM_CTL_MUX_MASK        (0xFU << UKE_TLMM_CTL_MUX_SHIFT)
#define UKE_TLMM_CTL_FUNC_GPIO       0U

#define UKE_TLMM_CTL_DRV_SHIFT       6U
#define UKE_TLMM_CTL_DRV_MASK        (0x7U << UKE_TLMM_CTL_DRV_SHIFT)

#define UKE_TLMM_CTL_OE_BIT          (1U << 9)
#define UKE_TLMM_CTL_EGPIO_PRESENT   (1U << 11)
#define UKE_TLMM_CTL_EGPIO_ENABLE    (1U << 12)

/* IO register bitfields */
#define UKE_TLMM_IO_IN_BIT           (1U << 0)
#define UKE_TLMM_IO_OUT_BIT          (1U << 1)

/* INTR_CFG register bitfields */
#define UKE_TLMM_INTR_ENABLE_BIT          (1U << 0)
#define UKE_TLMM_INTR_POLARITY_BIT        (1U << 1)
#define UKE_TLMM_INTR_DET_SHIFT           2U
#define UKE_TLMM_INTR_DET_MASK            (0x3U << UKE_TLMM_INTR_DET_SHIFT)
#define UKE_TLMM_INTR_DET_LEVEL           0U
#define UKE_TLMM_INTR_DET_RISING          1U
#define UKE_TLMM_INTR_DET_FALLING         2U
#define UKE_TLMM_INTR_DET_DUAL_EDGE       3U
#define UKE_TLMM_INTR_RAW_STATUS_BIT      (1U << 4)
#define UKE_TLMM_INTR_WAKEUP_PRESENT_BIT  (1U << 6)
#define UKE_TLMM_INTR_WAKEUP_ENABLE_BIT   (1U << 7)
#define UKE_TLMM_INTR_TARGET_SHIFT        8U
#define UKE_TLMM_INTR_TARGET_MASK         (0x7U << UKE_TLMM_INTR_TARGET_SHIFT)
#define UKE_TLMM_INTR_TARGET_KPSS         3U

/* INTR_STATUS register */
#define UKE_TLMM_INTR_STATUS_BIT     (1U << 0)

/* ACPI GPIO pull encodings (match gpioclx.h GPIO_PIN_PULL_CONFIGURATION_*) */
#define UKE_ACPI_PULL_DEFAULT        0U
#define UKE_ACPI_PULL_UP             1U
#define UKE_ACPI_PULL_DOWN           2U
#define UKE_ACPI_PULL_NONE           3U

/* Portable interrupt trigger & polarity abstractions matching NT KINTERRUPT_MODE / POLARITY */
#define UKE_TRIG_LEVEL               0U
#define UKE_TRIG_EDGE                1U

#define UKE_POL_HIGH_OR_RISING       0U
#define UKE_POL_LOW_OR_FALLING       1U
#define UKE_POL_BOTH                 2U

int UkeGpioResolvePinWindow(
    uke_u64 physStart,
    uke_u32 physLength,
    uke_u32 *outTileOffset
);

uke_u16 UkeGpioBankPinCount(uke_u16 bankId);

uke_u64 UkeGpioBankReservedMask(uke_u16 bankId);

int UkeGpioIsPinReserved(uke_u32 globalPin);

uke_u64 UkeGpioBankValidMask(uke_u16 bankId);

int UkeGpioPinOffset(
    uke_u32 tileOffset,
    uke_u16 bankId,
    uke_u16 bankPin,
    uke_u32 regOffset,
    uke_u32 *outOffset
);

int UkeGpioMapAcpiPull(uke_u8 acpiPull, uke_u32 *outHwPull);

int UkeGpioMapDriveStrength(uke_u16 driveHundredthsMa, uke_u32 *outHwDrv);

uke_u32 UkeGpioBuildCtlValue(
    uke_u32 oldCtl,
    uke_u8  isOutput,
    uke_u8  acpiPull,
    uke_u16 driveHundredthsMa
);

uke_u32 UkeGpioBuildIntrCfgValue(
    uke_u32 oldCfg,
    uke_u8  triggerMode,
    uke_u8  polarityMode,
    uke_u8  enableLine
);

uke_u32 UkeGpioRestoreCtlValue(uke_u32 current, uke_u32 saved);
uke_u32 UkeGpioRestoreIntrCfgValue(uke_u32 current, uke_u32 saved);

uke_u32 UkeGpioMaskIntrCfgValue(uke_u32 oldCfg);

uke_u32 UkeGpioUnmaskIntrCfgValue(
    uke_u32 oldCfg,
    uke_u8  triggerMode,
    uke_u8  polarityMode
);

#endif
