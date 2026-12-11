// SPDX-License-Identifier: MIT
#include "uke_gpio_hw.h"

int UkeGpioResolvePinWindow(
    uke_u64 physStart,
    uke_u32 physLength,
    uke_u32 *outTileOffset
)
{
    uke_u32 tileOffset;

    if (outTileOffset == 0) {
        return 0;
    }

    if (physStart == UKE_TLMM_DEFAULT_PHYS_BASE) {
        tileOffset = UKE_TLMM_TILE_OFFSET;
    } else {
        tileOffset = 0U;
    }

    if (physLength < tileOffset || (physLength - tileOffset) < UKE_TLMM_MIN_PIN_SPAN) {
        return 0;
    }

    *outTileOffset = tileOffset;
    return 1;
}

uke_u16 UkeGpioBankPinCount(uke_u16 bankId)
{
    uke_u32 startPin;
    uke_u32 remaining;

    if (bankId >= UKE_TLMM_TOTAL_BANKS) {
        return 0U;
    }

    startPin = (uke_u32)bankId * UKE_TLMM_PINS_PER_BANK;
    if (startPin >= UKE_TLMM_TOTAL_PINS) {
        return 0U;
    }

    remaining = UKE_TLMM_TOTAL_PINS - startPin;
    if (remaining > UKE_TLMM_PINS_PER_BANK) {
        return (uke_u16)UKE_TLMM_PINS_PER_BANK;
    }

    return (uke_u16)remaining;
}

uke_u64 UkeGpioBankReservedMask(uke_u16 bankId)
{
    if (bankId == 0U) {
        return UKE_TLMM_BANK0_RESERVED_MASK;
    }
    if (bankId == 1U) {
        return UKE_TLMM_BANK1_RESERVED_MASK;
    }
    return 0ULL;
}

int UkeGpioIsPinReserved(uke_u32 globalPin)
{
    uke_u16 bankId;
    uke_u16 bankPin;

    if (globalPin >= UKE_TLMM_TOTAL_PINS) {
        return 1;
    }

    bankId = (uke_u16)(globalPin / UKE_TLMM_PINS_PER_BANK);
    bankPin = (uke_u16)(globalPin % UKE_TLMM_PINS_PER_BANK);
    return ((UkeGpioBankReservedMask(bankId) & (1ULL << bankPin)) != 0ULL) ? 1 : 0;
}

uke_u64 UkeGpioBankValidMask(uke_u16 bankId)
{
    uke_u16 count;
    uke_u64 rawMask;

    count = UkeGpioBankPinCount(bankId);
    if (count == 0U) {
        return 0ULL;
    }
    rawMask = (count >= 64U) ? ~0ULL : ((1ULL << count) - 1ULL);
    return rawMask & ~UkeGpioBankReservedMask(bankId);
}

int UkeGpioPinOffset(
    uke_u32 tileOffset,
    uke_u16 bankId,
    uke_u16 bankPin,
    uke_u32 regOffset,
    uke_u32 *outOffset
)
{
    uke_u16 bankCount;
    uke_u32 globalPin;

    if (outOffset == 0) {
        return 0;
    }

    bankCount = UkeGpioBankPinCount(bankId);
    if (bankCount == 0U || bankPin >= bankCount) {
        return 0;
    }

    if (regOffset > UKE_TLMM_REG_INTR_STATUS || (regOffset & 0x3U) != 0U) {
        return 0;
    }

    globalPin = ((uke_u32)bankId * UKE_TLMM_PINS_PER_BANK) + (uke_u32)bankPin;
    if (UkeGpioIsPinReserved(globalPin)) {
        return 0;
    }
    *outOffset = tileOffset + (globalPin * UKE_TLMM_PIN_STRIDE) + regOffset;
    return 1;
}

int UkeGpioMapAcpiPull(uke_u8 acpiPull, uke_u32 *outHwPull)
{
    if (outHwPull == 0) {
        return 0;
    }

    switch (acpiPull) {
    case UKE_ACPI_PULL_UP:
        *outHwPull = UKE_TLMM_PULL_UP;
        return 1;
    case UKE_ACPI_PULL_DOWN:
        *outHwPull = UKE_TLMM_PULL_DOWN;
        return 1;
    case UKE_ACPI_PULL_NONE:
        *outHwPull = UKE_TLMM_PULL_NONE;
        return 1;
    default:
        return 0;
    }
}

int UkeGpioMapDriveStrength(uke_u16 driveHundredthsMa, uke_u32 *outHwDrv)
{
    uke_u32 mA;

    if (outHwDrv == 0 || driveHundredthsMa == 0U) {
        return 0;
    }

    mA = ((uke_u32)driveHundredthsMa + 50U) / 100U;
    if (mA < 2U) {
        mA = 2U;
    } else if (mA > 16U) {
        mA = 16U;
    }
    if ((mA & 1U) != 0U) {
        mA &= ~1U;
    }

    *outHwDrv = (mA / 2U) - 1U;
    return 1;
}

uke_u32 UkeGpioBuildCtlValue(
    uke_u32 oldCtl,
    uke_u8  isOutput,
    uke_u8  acpiPull,
    uke_u16 driveHundredthsMa
)
{
    uke_u32 ctl;
    uke_u32 hwPull;
    uke_u32 hwDrv;

    ctl = oldCtl;
    ctl &= ~UKE_TLMM_CTL_MUX_MASK;
    ctl |= (UKE_TLMM_CTL_FUNC_GPIO << UKE_TLMM_CTL_MUX_SHIFT);

    if ((ctl & UKE_TLMM_CTL_EGPIO_PRESENT) != 0U) {
        ctl |= UKE_TLMM_CTL_EGPIO_ENABLE;
    }

    if (UkeGpioMapAcpiPull(acpiPull, &hwPull)) {
        ctl &= ~UKE_TLMM_CTL_PULL_MASK;
        ctl |= (hwPull & 0x3U) << UKE_TLMM_CTL_PULL_SHIFT;
    }

    if (isOutput) {
        if (UkeGpioMapDriveStrength(driveHundredthsMa, &hwDrv)) {
            ctl &= ~UKE_TLMM_CTL_DRV_MASK;
            ctl |= (hwDrv & 0x7U) << UKE_TLMM_CTL_DRV_SHIFT;
        }
        ctl |= UKE_TLMM_CTL_OE_BIT;
    } else {
        ctl &= ~UKE_TLMM_CTL_OE_BIT;
    }

    return ctl;
}

uke_u32 UkeGpioBuildIntrCfgValue(
    uke_u32 oldCfg,
    uke_u8  triggerMode,
    uke_u8  polarityMode,
    uke_u8  enableLine
)
{
    uke_u32 cfg;

    cfg = oldCfg;
    cfg &= ~UKE_TLMM_INTR_TARGET_MASK;
    cfg |= (UKE_TLMM_INTR_TARGET_KPSS << UKE_TLMM_INTR_TARGET_SHIFT);

    cfg &= ~(UKE_TLMM_INTR_DET_MASK | UKE_TLMM_INTR_POLARITY_BIT);

    if (triggerMode == UKE_TRIG_EDGE) {
        /* Per mainline pinctrl-msm.c width==2: all edge modes set polarity bit */
        cfg |= UKE_TLMM_INTR_POLARITY_BIT;
        if (polarityMode == UKE_POL_BOTH) {
            cfg |= (UKE_TLMM_INTR_DET_DUAL_EDGE << UKE_TLMM_INTR_DET_SHIFT);
        } else if (polarityMode == UKE_POL_LOW_OR_FALLING) {
            cfg |= (UKE_TLMM_INTR_DET_FALLING << UKE_TLMM_INTR_DET_SHIFT);
        } else {
            cfg |= (UKE_TLMM_INTR_DET_RISING << UKE_TLMM_INTR_DET_SHIFT);
        }
    } else {
        cfg |= (UKE_TLMM_INTR_DET_LEVEL << UKE_TLMM_INTR_DET_SHIFT);
        if (polarityMode == UKE_POL_HIGH_OR_RISING) {
            cfg |= UKE_TLMM_INTR_POLARITY_BIT;
        }
    }

    /* Preserve an existing route. GpioClx supplies no wake-arm flag here. */
    if (!enableLine) {
        cfg &= ~UKE_TLMM_INTR_WAKEUP_ENABLE_BIT;
    }

    if (enableLine) {
        cfg |= (UKE_TLMM_INTR_RAW_STATUS_BIT | UKE_TLMM_INTR_ENABLE_BIT);
    } else {
        cfg &= ~(UKE_TLMM_INTR_RAW_STATUS_BIT | UKE_TLMM_INTR_ENABLE_BIT);
    }

    return cfg;
}

uke_u32 UkeGpioRestoreCtlValue(uke_u32 current, uke_u32 saved)
{
    uke_u32 mask = UKE_TLMM_CTL_PULL_MASK | UKE_TLMM_CTL_MUX_MASK |
                   UKE_TLMM_CTL_DRV_MASK | UKE_TLMM_CTL_OE_BIT;
    if ((current & UKE_TLMM_CTL_EGPIO_PRESENT) != 0U) {
        mask |= UKE_TLMM_CTL_EGPIO_ENABLE;
    }
    return (current & ~mask) | (saved & mask);
}

uke_u32 UkeGpioRestoreIntrCfgValue(uke_u32 current, uke_u32 saved)
{
    const uke_u32 mask = UKE_TLMM_INTR_ENABLE_BIT | UKE_TLMM_INTR_POLARITY_BIT |
                         UKE_TLMM_INTR_DET_MASK | UKE_TLMM_INTR_RAW_STATUS_BIT |
                         UKE_TLMM_INTR_TARGET_MASK | UKE_TLMM_INTR_WAKEUP_ENABLE_BIT;
    if ((current & UKE_TLMM_INTR_WAKEUP_PRESENT_BIT) == 0U) {
        saved &= ~UKE_TLMM_INTR_WAKEUP_ENABLE_BIT;
    }
    return (current & ~mask) | (saved & mask);
}

uke_u32 UkeGpioMaskIntrCfgValue(uke_u32 oldCfg)
{
    uke_u32 cfg;

    cfg = oldCfg;
    if ((cfg & UKE_TLMM_INTR_DET_MASK) == (UKE_TLMM_INTR_DET_LEVEL << UKE_TLMM_INTR_DET_SHIFT)) {
        cfg &= ~UKE_TLMM_INTR_RAW_STATUS_BIT;
    }
    cfg &= ~UKE_TLMM_INTR_ENABLE_BIT;
    return cfg;
}

uke_u32 UkeGpioUnmaskIntrCfgValue(
    uke_u32 oldCfg,
    uke_u8  triggerMode,
    uke_u8  polarityMode
)
{
    return UkeGpioBuildIntrCfgValue(oldCfg, triggerMode, polarityMode, 1U);
}
