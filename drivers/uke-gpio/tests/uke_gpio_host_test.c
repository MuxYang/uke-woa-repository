// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "uke_gpio_hw.h"

static void test_window_and_banks(void)
{
    uke_u32 tile = 0xDEADBEEFU;
    uke_u32 off = 0;

    assert(UkeGpioResolvePinWindow(0x0F000000ULL, 0x01000000U, &tile) == 1);
    assert(tile == 0x00100000U);

    assert(UkeGpioResolvePinWindow(0x0F100000ULL, 0x000B3000U, &tile) == 1);
    assert(tile == 0U);

    assert(UkeGpioResolvePinWindow(0x0F000000ULL, 0x001B2FFFU, &tile) == 0);
    assert(UkeGpioResolvePinWindow(0x0F100000ULL, 0x000B2FFFU, &tile) == 0);

    assert(UkeGpioBankPinCount(0) == 32);
    assert(UkeGpioBankPinCount(4) == 32);
    assert(UkeGpioBankPinCount(5) == 19);
    assert(UkeGpioBankPinCount(6) == 0);

    assert(UkeGpioBankReservedMask(0) == 0x00000F00ULL);
    assert(UkeGpioBankReservedMask(1) == 0x1F000000ULL);
    assert(UkeGpioBankReservedMask(2) == 0ULL);
    assert(UkeGpioBankReservedMask(5) == 0ULL);
    assert(UkeGpioBankReservedMask(6) == 0ULL);

    assert(UkeGpioBankValidMask(0) == 0xFFFFF0FFULL);
    assert(UkeGpioBankValidMask(1) == 0xE0FFFFFFULL);
    assert(UkeGpioBankValidMask(3) == 0xFFFFFFFFULL);
    assert(UkeGpioBankValidMask(5) == 0x7FFFFULL);
    assert(UkeGpioBankValidMask(6) == 0ULL);

    /* TZ/XPU-reserved pins from qcom,gpios-reserved must be rejected; active HLOS pins allowed */
    {
        static const uke_u32 reservedPins[] = { 8U, 9U, 10U, 11U, 56U, 57U, 58U, 59U, 60U, 179U };
        static const uke_u32 allowedPins[] = { 0U, 7U, 12U, 26U, 31U, 32U, 54U, 55U, 61U, 63U, 98U, 116U, 127U, 128U, 178U };
        size_t i;

        for (i = 0; i < sizeof(reservedPins) / sizeof(reservedPins[0]); i++) {
            assert(UkeGpioIsPinReserved(reservedPins[i]) == 1);
        }
        for (i = 0; i < sizeof(allowedPins) / sizeof(allowedPins[0]); i++) {
            assert(UkeGpioIsPinReserved(allowedPins[i]) == 0);
        }
    }

    assert(UkeGpioPinOffset(0x00100000U, 0, 8, UKE_TLMM_REG_IO, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 0, 9, UKE_TLMM_REG_IO, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 0, 10, UKE_TLMM_REG_IO, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 0, 11, UKE_TLMM_REG_IO, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 1, 24, UKE_TLMM_REG_INTR_CFG, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 1, 25, UKE_TLMM_REG_INTR_CFG, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 1, 26, UKE_TLMM_REG_INTR_CFG, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 1, 27, UKE_TLMM_REG_INTR_CFG, &off) == 0);
    assert(UkeGpioPinOffset(0x00100000U, 1, 28, UKE_TLMM_REG_INTR_CFG, &off) == 0);

    /* GPIO 26 = Bank 0, Pin 26 -> offset 0x100000 + 26 * 0x1000 + 0x04 */
    assert(UkeGpioPinOffset(0x00100000U, 0, 26, UKE_TLMM_REG_IO, &off) == 1);
    assert(off == (0x00100000U + 26U * 0x1000U + 0x04U));

    /* GPIO 54 = Bank 1, Pin 22 -> offset 0x100000 + 54 * 0x1000 */
    assert(UkeGpioPinOffset(0x00100000U, 1, 22, UKE_TLMM_REG_INTR_CFG, &off) == 1);
    assert(off == (0x00100000U + 54U * 0x1000U + 0x08U));

    /* Last valid pin: GPIO 178 = Bank 5, Pin 18 */
    assert(UkeGpioPinOffset(0U, 5, 18, UKE_TLMM_REG_INTR_STATUS, &off) == 1);
    assert(off == (178U * 0x1000U + 0x0CU));

    /* Bank 5 Pin 19 is GPIO 179 (out of 0..178 range) */
    assert(UkeGpioPinOffset(0U, 5, 19, UKE_TLMM_REG_CTL, &off) == 0);
}

static void test_ctl_encoding(void)
{
    uke_u32 ctl;

    /* Preserve pull when DEFAULT(0), clear mux=0xA->0, claim egpio_enable when egpio_present set */
    ctl = UkeGpioBuildCtlValue(
        (2U << 0) | (0xAU << 2) | (1U << 11) | UKE_TLMM_CTL_OE_BIT,
        0U,
        UKE_ACPI_PULL_DEFAULT,
        0U
    );
    assert((ctl & UKE_TLMM_CTL_PULL_MASK) == 2U);
    assert((ctl & UKE_TLMM_CTL_MUX_MASK) == 0U);
    assert((ctl & UKE_TLMM_CTL_OE_BIT) == 0U);
    assert((ctl & UKE_TLMM_CTL_EGPIO_ENABLE) != 0U);

    /* Output mode with pull-up and 8mA drive strength */
    ctl = UkeGpioBuildCtlValue(0U, 1U, UKE_ACPI_PULL_UP, 800U);
    assert((ctl & UKE_TLMM_CTL_OE_BIT) != 0U);
    assert(((ctl & UKE_TLMM_CTL_PULL_MASK) >> UKE_TLMM_CTL_PULL_SHIFT) == UKE_TLMM_PULL_UP);
    assert(((ctl & UKE_TLMM_CTL_DRV_MASK) >> UKE_TLMM_CTL_DRV_SHIFT) == 3U);

    /* Clamping extremes: 1mA -> 2mA (0), 20mA -> 16mA (7) */
    ctl = UkeGpioBuildCtlValue(0U, 1U, UKE_ACPI_PULL_NONE, 100U);
    assert(((ctl & UKE_TLMM_CTL_DRV_MASK) >> UKE_TLMM_CTL_DRV_SHIFT) == 0U);
    ctl = UkeGpioBuildCtlValue(0U, 1U, UKE_ACPI_PULL_DOWN, 2000U);
    assert(((ctl & UKE_TLMM_CTL_DRV_MASK) >> UKE_TLMM_CTL_DRV_SHIFT) == 7U);
    assert(((ctl & UKE_TLMM_CTL_PULL_MASK) >> UKE_TLMM_CTL_PULL_SHIFT) == UKE_TLMM_PULL_DOWN);
}

static void test_intr_encoding(void)
{
    uke_u32 cfg;
    uke_u32 masked;

    /* Capability alone does not arm wake: det=2, polarity=1, target=3. */
    cfg = UkeGpioBuildIntrCfgValue(
        UKE_TLMM_INTR_WAKEUP_PRESENT_BIT,
        UKE_TRIG_EDGE,
        UKE_POL_LOW_OR_FALLING,
        1U
    );
    assert((cfg & UKE_TLMM_INTR_POLARITY_BIT) != 0U);
    assert(((cfg & UKE_TLMM_INTR_DET_MASK) >> UKE_TLMM_INTR_DET_SHIFT) == UKE_TLMM_INTR_DET_FALLING);
    assert(((cfg & UKE_TLMM_INTR_TARGET_MASK) >> UKE_TLMM_INTR_TARGET_SHIFT) == UKE_TLMM_INTR_TARGET_KPSS);
    assert((cfg & UKE_TLMM_INTR_WAKEUP_ENABLE_BIT) == 0U);
    assert((cfg & UKE_TLMM_INTR_RAW_STATUS_BIT) != 0U);
    assert((cfg & UKE_TLMM_INTR_ENABLE_BIT) != 0U);

    /* Masking an edge IRQ leaves RAW_STATUS enabled and clears ENABLE */
    masked = UkeGpioMaskIntrCfgValue(cfg);
    assert((masked & UKE_TLMM_INTR_ENABLE_BIT) == 0U);
    assert((masked & UKE_TLMM_INTR_RAW_STATUS_BIT) != 0U);

    /* Level low -> det=0, polarity=0; masking clears both ENABLE and RAW_STATUS */
    cfg = UkeGpioBuildIntrCfgValue(0U, UKE_TRIG_LEVEL, UKE_POL_LOW_OR_FALLING, 1U);
    assert((cfg & UKE_TLMM_INTR_POLARITY_BIT) == 0U);
    assert((cfg & UKE_TLMM_INTR_DET_MASK) == 0U);
    masked = UkeGpioMaskIntrCfgValue(cfg);
    assert((masked & UKE_TLMM_INTR_ENABLE_BIT) == 0U);
    assert((masked & UKE_TLMM_INTR_RAW_STATUS_BIT) == 0U);

    /* Level high -> det=0, polarity=1; Dual edge -> det=3, polarity=1 */
    cfg = UkeGpioBuildIntrCfgValue(0U, UKE_TRIG_LEVEL, UKE_POL_HIGH_OR_RISING, 1U);
    assert((cfg & UKE_TLMM_INTR_POLARITY_BIT) != 0U);
    assert((cfg & UKE_TLMM_INTR_DET_MASK) == 0U);

    cfg = UkeGpioBuildIntrCfgValue(0U, UKE_TRIG_EDGE, UKE_POL_BOTH, 1U);
    assert((cfg & UKE_TLMM_INTR_POLARITY_BIT) != 0U);
    assert(((cfg & UKE_TLMM_INTR_DET_MASK) >> UKE_TLMM_INTR_DET_SHIFT) == UKE_TLMM_INTR_DET_DUAL_EDGE);
}

static void test_restore_context(void)
{
    const uke_u32 vendor = 1U << 31U;
    const uke_u32 armed = UKE_TLMM_INTR_WAKEUP_PRESENT_BIT | UKE_TLMM_INTR_WAKEUP_ENABLE_BIT;
    uke_u32 cfg = UkeGpioBuildIntrCfgValue(armed, UKE_TRIG_EDGE, UKE_POL_BOTH, 1U);
    uke_u32 masked = UkeGpioMaskIntrCfgValue(cfg);

    assert(UkeGpioRestoreIntrCfgValue(vendor | UKE_TLMM_INTR_WAKEUP_PRESENT_BIT, cfg) == (vendor | cfg));
    assert(UkeGpioRestoreIntrCfgValue(vendor | UKE_TLMM_INTR_WAKEUP_PRESENT_BIT, masked) ==
           (vendor | masked));
    assert(UkeGpioRestoreIntrCfgValue(0U, cfg) == (cfg & ~armed));
    assert(UkeGpioRestoreIntrCfgValue(cfg, cfg) == cfg);
    assert((UkeGpioMaskIntrCfgValue(cfg) & UKE_TLMM_INTR_WAKEUP_ENABLE_BIT) != 0U);
    assert((UkeGpioUnmaskIntrCfgValue(masked, UKE_TRIG_EDGE, UKE_POL_BOTH) &
            UKE_TLMM_INTR_WAKEUP_ENABLE_BIT) != 0U);
    assert(UkeGpioRestoreCtlValue(vendor, UKE_TLMM_CTL_OE_BIT | UKE_TLMM_PULL_UP) ==
           (vendor | UKE_TLMM_CTL_OE_BIT | UKE_TLMM_PULL_UP));
    assert(UkeGpioRestoreCtlValue(vendor, UKE_TLMM_CTL_EGPIO_ENABLE) == vendor);
    assert(UkeGpioRestoreCtlValue(vendor | UKE_TLMM_CTL_EGPIO_PRESENT, UKE_TLMM_CTL_EGPIO_ENABLE) ==
           (vendor | UKE_TLMM_CTL_EGPIO_PRESENT | UKE_TLMM_CTL_EGPIO_ENABLE));
}

int main(void)
{
    test_window_and_banks();
    test_ctl_encoding();
    test_intr_encoding();
    test_restore_context();
    printf("UKE GPIO TLMM register encoding unit tests PASSED.\n");
    return 0;
}
