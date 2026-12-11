// SPDX-License-Identifier: MIT
#include <ntddk.h>
#pragma warning(push)
#pragma warning(disable: 4324)
#include <wdf.h>
#pragma warning(pop)
#include <gpioclx.h>
#include "uke_gpio_hw.h"

typedef struct _UKE_GPIO_CONTEXT {
    PHYSICAL_ADDRESS PhysBase;
    ULONG            MapLength;
    PUCHAR           MmioBase;
    uke_u32          TileOffset;
    LONG             IrqResourceIndex;
    KSPIN_LOCK       IoLock;
    ULONG64          ConnectedIoMask[UKE_TLMM_TOTAL_BANKS];
    USHORT           ConnectedIoRef[UKE_TLMM_TOTAL_PINS];
    ULONG64          TrackedIntrMask[UKE_TLMM_TOTAL_BANKS];
    ULONG64          SavedIntrMask[UKE_TLMM_TOTAL_BANKS];
    ULONG64          SavedIoMask[UKE_TLMM_TOTAL_BANKS];
    ULONG            SavedCtl[UKE_TLMM_TOTAL_PINS];
    ULONG            SavedIo[UKE_TLMM_TOTAL_PINS];
    ULONG            SavedIntrCfg[UKE_TLMM_TOTAL_PINS];
} UKE_GPIO_CONTEXT, *PUKE_GPIO_CONTEXT;

static BOOLEAN g_GpioClxRegistered = FALSE;

static __inline ULONG UkeGpioReadReg(
    _In_ PUKE_GPIO_CONTEXT ctx,
    _In_ ULONG offset
)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(ctx->MmioBase + offset));
}

static __inline VOID UkeGpioWriteReg(
    _In_ PUKE_GPIO_CONTEXT ctx,
    _In_ ULONG offset,
    _In_ ULONG value
)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->MmioBase + offset), value);
}

static UCHAR UkeGpioTranslateTrigger(_In_ KINTERRUPT_MODE mode)
{
    return (mode == Latched) ? UKE_TRIG_EDGE : UKE_TRIG_LEVEL;
}

static UCHAR UkeGpioTranslatePolarity(_In_ KINTERRUPT_POLARITY polarity)
{
    if (polarity == InterruptActiveBoth) {
        return UKE_POL_BOTH;
    }
    if (polarity == InterruptActiveLow) {
        return UKE_POL_LOW_OR_FALLING;
    }
    return UKE_POL_HIGH_OR_RISING;
}

static VOID UkeGpioApplyConnectPin(
    _In_ PUKE_GPIO_CONTEXT ctx,
    _In_ BANK_ID bankId,
    _In_ PIN_NUMBER pinNumber,
    _In_ BOOLEAN isOutput,
    _In_ UCHAR pullConfig,
    _In_ USHORT driveStrength
)
{
    uke_u32 ctlOff;
    ULONG oldCtl;
    ULONG newCtl;

    if (!UkeGpioPinOffset(ctx->TileOffset, bankId, pinNumber, UKE_TLMM_REG_CTL, &ctlOff)) {
        return;
    }

    oldCtl = UkeGpioReadReg(ctx, ctlOff);
    if (!isOutput &&
        pullConfig == UKE_ACPI_PULL_DEFAULT &&
        (oldCtl & UKE_TLMM_CTL_OE_BIT) == 0U) {
        /*
         * Read-only safe path for PullDefault inputs already configured with OE=0
         * (e.g. ADSP-monitored Hall GPIOs 99/100): avoid writing TLMM_CTL at all.
         */
        return;
    }
    newCtl = UkeGpioBuildCtlValue(
        oldCtl,
        isOutput ? 1U : 0U,
        pullConfig,
        driveStrength
    );
    if (newCtl != oldCtl) {
        UkeGpioWriteReg(ctx, ctlOff, newCtl);
    }
}

static VOID UkeGpioWriteDiagDword(
    _In_opt_ PUNICODE_STRING RegistryPath,
    _In_ PCWSTR ValueName,
    _In_ ULONG Value
);

static VOID UkeGpioWritePassiveDiag(
    _In_ PCWSTR ValueName,
    _In_ ULONG Value
)
{
    UNICODE_STRING svcPath;
    RtlInitUnicodeString(
        &svcPath,
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\uke_gpio"
    );
    UkeGpioWriteDiagDword(&svcPath, ValueName, Value);
}

static VOID UkeGpioDumpHwDiag(_In_ PUKE_GPIO_CONTEXT ctx)
{
    ULONG pin;
    ULONG preEnCnt = 0U, preStsCnt = 0U, firstEnPin = 0xFFFFFFFFU, firstStsPin = 0xFFFFFFFFU;

    if (ctx->MmioBase != NULL) {
        for (pin = 0U; pin < UKE_TLMM_TOTAL_PINS; ++pin) {
            uke_u32 cfgOff, stsOff;
            ULONG cfg, sts;
            if (UkeGpioIsPinReserved(pin)) {
                continue;
            }
            cfgOff = ctx->TileOffset + (pin * UKE_TLMM_PIN_STRIDE) + UKE_TLMM_REG_INTR_CFG;
            stsOff = ctx->TileOffset + (pin * UKE_TLMM_PIN_STRIDE) + UKE_TLMM_REG_INTR_STATUS;
            cfg = UkeGpioReadReg(ctx, cfgOff);
            sts = UkeGpioReadReg(ctx, stsOff);
            if (pin == 54U) {
                UkeGpioWritePassiveDiag(L"Pin54Cfg", cfg);
                UkeGpioWritePassiveDiag(L"Pin54Sts", sts);
            } else if (pin == 116U) {
                UkeGpioWritePassiveDiag(L"Pin116Cfg", cfg);
                UkeGpioWritePassiveDiag(L"Pin116Sts", sts);
            }
            if ((cfg & UKE_TLMM_INTR_ENABLE_BIT) != 0U &&
                ((cfg & UKE_TLMM_INTR_TARGET_MASK) >> UKE_TLMM_INTR_TARGET_SHIFT) == UKE_TLMM_INTR_TARGET_KPSS) {
                preEnCnt++;
                if (firstEnPin == 0xFFFFFFFFU) {
                    firstEnPin = pin;
                }
                if ((sts & UKE_TLMM_INTR_STATUS_BIT) != 0U) {
                    preStsCnt++;
                    if (firstStsPin == 0xFFFFFFFFU) {
                        firstStsPin = pin;
                    }
                    /* Clear any stale KPSS interrupt latched prior to controller start */
                    UkeGpioWriteReg(ctx, stsOff, 0U);
                }
            }
        }
        UkeGpioWritePassiveDiag(L"PreKpssEnCount", preEnCnt);
        UkeGpioWritePassiveDiag(L"PreKpssStsCount", preStsCnt);
        UkeGpioWritePassiveDiag(L"PreFirstEnPin", firstEnPin);
        UkeGpioWritePassiveDiag(L"PreFirstStsPin", firstStsPin);
    }
}

static NTSTATUS UkeGpioPrepareController(
    _In_ WDFDEVICE Device,
    _In_ PVOID Context,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG count;
    ULONG i;
    BOOLEAN foundMem = FALSE;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc;

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(ResourcesRaw);

    UkeGpioWritePassiveDiag(L"DiagStep", 5U);

    RtlZeroMemory(ctx, sizeof(*ctx));
    KeInitializeSpinLock(&ctx->IoLock);
    ctx->IrqResourceIndex = -1;

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    UkeGpioWritePassiveDiag(L"PrepResCount", count);
    for (i = 0; i < count; i++) {
        desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) {
            continue;
        }

        if (desc->Type == CmResourceTypeMemory && !foundMem) {
            uke_u32 tileOffset = 0;
            UkeGpioWritePassiveDiag(L"PrepMemStartLo", desc->u.Memory.Start.LowPart);
            UkeGpioWritePassiveDiag(L"PrepMemLen", desc->u.Memory.Length);
            if (UkeGpioResolvePinWindow(
                    (uke_u64)desc->u.Memory.Start.QuadPart,
                    desc->u.Memory.Length,
                    &tileOffset)) {
                ctx->PhysBase = desc->u.Memory.Start;
                ctx->MapLength = desc->u.Memory.Length;
                ctx->TileOffset = tileOffset;
                foundMem = TRUE;
            }
        } else if (desc->Type == CmResourceTypeInterrupt && ctx->IrqResourceIndex < 0) {
            ctx->IrqResourceIndex = (LONG)i;
            UkeGpioWritePassiveDiag(L"PrepIrqVector", desc->u.Interrupt.Vector);
        }
    }

    if (!foundMem || ctx->IrqResourceIndex < 0) {
        UkeGpioWritePassiveDiag(L"PrepStatus", (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    ctx->MmioBase = (PUCHAR)MmMapIoSpaceEx(
        ctx->PhysBase,
        ctx->MapLength,
        PAGE_READWRITE | PAGE_NOCACHE
    );
    if (ctx->MmioBase == NULL) {
        UkeGpioWritePassiveDiag(L"PrepStatus", (ULONG)STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    UkeGpioDumpHwDiag(ctx);
    UkeGpioWritePassiveDiag(L"PrepStatus", (ULONG)STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioReleaseController(
    _In_ WDFDEVICE Device,
    _In_ PVOID Context
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;

    UNREFERENCED_PARAMETER(Device);

    if (ctx->MmioBase != NULL) {
        MmUnmapIoSpace(ctx->MmioBase, ctx->MapLength);
        ctx->MmioBase = NULL;
    }

    return STATUS_SUCCESS;
}

static VOID UkeGpioTransferInterruptContext(PUKE_GPIO_CONTEXT ctx, BOOLEAN Restore)
{
    for (BANK_ID bank = 0; bank < UKE_TLMM_TOTAL_BANKS; ++bank) {
        ULONG64 mask;
        GPIO_CLX_AcquireInterruptLock(ctx, bank);
        mask = ctx->TrackedIntrMask[bank] & UkeGpioBankValidMask(bank);
        if (Restore) {
            mask &= ctx->SavedIntrMask[bank];
        }
        for (PIN_NUMBER pin = 0; pin < UkeGpioBankPinCount(bank); ++pin) {
            uke_u32 ctlOffset, cfgOffset;
            ULONG globalPin = bank * UKE_TLMM_PINS_PER_BANK + pin;
            if ((mask & (1ULL << pin)) == 0ULL ||
                !UkeGpioPinOffset(ctx->TileOffset, bank, pin, UKE_TLMM_REG_CTL, &ctlOffset) ||
                !UkeGpioPinOffset(ctx->TileOffset, bank, pin, UKE_TLMM_REG_INTR_CFG, &cfgOffset)) {
                continue;
            }
            if (Restore) {
                ULONG ctl = UkeGpioReadReg(ctx, ctlOffset);
                ULONG cfg = UkeGpioReadReg(ctx, cfgOffset);
                ULONG newCtl = UkeGpioRestoreCtlValue(ctl, ctx->SavedCtl[globalPin]);
                ULONG newCfg = UkeGpioRestoreIntrCfgValue(cfg, ctx->SavedIntrCfg[globalPin]);
                if (ctl != newCtl) {
                    UkeGpioWriteReg(ctx, ctlOffset, newCtl);
                }
                if (cfg != newCfg) {
                    UkeGpioWriteReg(ctx, cfgOffset, newCfg);
                    (void)UkeGpioReadReg(ctx, cfgOffset);
                }
                /* INTR_STATUS may contain the edge that brought the CPU back. */
            } else {
                ctx->SavedCtl[globalPin] = UkeGpioReadReg(ctx, ctlOffset);
                ctx->SavedIntrCfg[globalPin] = UkeGpioReadReg(ctx, cfgOffset);
            }
        }
        ctx->SavedIntrMask[bank] = Restore ? 0ULL : mask;
        GPIO_CLX_ReleaseInterruptLock(ctx, bank);
    }
}

static VOID UkeGpioTransferIoContext(PUKE_GPIO_CONTEXT ctx, BOOLEAN Restore)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&ctx->IoLock, &oldIrql);
    for (BANK_ID bank = 0; bank < UKE_TLMM_TOTAL_BANKS; ++bank) {
        ULONG64 mask = ctx->ConnectedIoMask[bank] & UkeGpioBankValidMask(bank);
        if (Restore) {
            mask &= ctx->SavedIoMask[bank];
        }
        for (PIN_NUMBER pin = 0; pin < UkeGpioBankPinCount(bank); ++pin) {
            uke_u32 ctlOffset, ioOffset;
            ULONG globalPin = bank * UKE_TLMM_PINS_PER_BANK + pin;
            if ((mask & (1ULL << pin)) == 0ULL ||
                !UkeGpioPinOffset(ctx->TileOffset, bank, pin, UKE_TLMM_REG_CTL, &ctlOffset) ||
                !UkeGpioPinOffset(ctx->TileOffset, bank, pin, UKE_TLMM_REG_IO, &ioOffset)) {
                continue;
            }
            if (Restore) {
                ULONG savedCtl = ctx->SavedCtl[globalPin];
                if ((savedCtl & UKE_TLMM_CTL_OE_BIT) != 0U) {
                    ULONG ioVal = UkeGpioReadReg(ctx, ioOffset);
                    if ((ctx->SavedIo[globalPin] & UKE_TLMM_IO_OUT_BIT) != 0U) {
                        ioVal |= UKE_TLMM_IO_OUT_BIT;
                    } else {
                        ioVal &= ~UKE_TLMM_IO_OUT_BIT;
                    }
                    UkeGpioWriteReg(ctx, ioOffset, ioVal);
                }
                if (UkeGpioReadReg(ctx, ctlOffset) != savedCtl) {
                    UkeGpioWriteReg(ctx, ctlOffset, savedCtl);
                }
            } else {
                ctx->SavedCtl[globalPin] = UkeGpioReadReg(ctx, ctlOffset);
                ctx->SavedIo[globalPin] = UkeGpioReadReg(ctx, ioOffset);
            }
        }
        ctx->SavedIoMask[bank] = Restore ? 0ULL : mask;
    }
    KeReleaseSpinLock(&ctx->IoLock, oldIrql);
}

static NTSTATUS UkeGpioStartController(
    _In_ PVOID Context,
    _In_ BOOLEAN RestoreContext,
    _In_ WDF_POWER_DEVICE_STATE PreviousPowerState
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    UNREFERENCED_PARAMETER(PreviousPowerState);

    if (RestoreContext && ctx->MmioBase != NULL) {
        UkeGpioTransferIoContext(ctx, TRUE);
        UkeGpioTransferInterruptContext(ctx, TRUE);
    } else {
        RtlZeroMemory(ctx->SavedIoMask, sizeof(ctx->SavedIoMask));
        RtlZeroMemory(ctx->SavedIntrMask, sizeof(ctx->SavedIntrMask));
    }
    UkeGpioWritePassiveDiag(L"DiagStep", 7U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioStopController(
    _In_ PVOID Context,
    _In_ BOOLEAN SaveContext,
    _In_ WDF_POWER_DEVICE_STATE TargetState
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    UNREFERENCED_PARAMETER(TargetState);

    if (SaveContext && ctx->MmioBase != NULL) {
        UkeGpioTransferIoContext(ctx, FALSE);
        UkeGpioTransferInterruptContext(ctx, FALSE);
    } else {
        RtlZeroMemory(ctx->SavedIoMask, sizeof(ctx->SavedIoMask));
        RtlZeroMemory(ctx->SavedIntrMask, sizeof(ctx->SavedIntrMask));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioQueryControllerBasicInformation(
    _In_ PVOID Context,
    _Out_ PCLIENT_CONTROLLER_BASIC_INFORMATION Information
)
{
    UNREFERENCED_PARAMETER(Context);

    RtlZeroMemory(Information, sizeof(*Information));
    Information->Version = GPIO_CONTROLLER_BASIC_INFORMATION_VERSION;
    Information->Size = sizeof(*Information);
    Information->TotalPins = UKE_TLMM_TOTAL_PINS;
    Information->NumberOfPinsPerBank = UKE_TLMM_PINS_PER_BANK;
    Information->DeviceIdleTimeout = 0;
    Information->Flags.MemoryMappedController = 1;
    Information->Flags.FormatIoRequestsAsMasks = 1;
    Information->Flags.ActiveInterruptsAutoClearOnRead = 0;
    Information->Flags.EmulateDebouncing = 1;
    Information->Flags.EmulateActiveBoth = 0;
    Information->Flags.IndependentIoHwSupported = 1;
    UkeGpioWritePassiveDiag(L"DiagStep", 6U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioQuerySetControllerInformation(
    _In_ PVOID Context,
    _In_ PCLIENT_CONTROLLER_QUERY_SET_INFORMATION_INPUT InputBuffer,
    _Out_opt_ PCLIENT_CONTROLLER_QUERY_SET_INFORMATION_OUTPUT OutputBuffer
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    USHORT totalBanks;
    USHORT b;

    if (InputBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (InputBuffer->RequestType == QueryBankInterruptBindingInformation) {
        if (OutputBuffer == NULL || ctx->IrqResourceIndex < 0) {
            return STATUS_INVALID_PARAMETER;
        }

        totalBanks = InputBuffer->BankInterruptBinding.TotalBanks;
        if (totalBanks > UKE_TLMM_TOTAL_BANKS) {
            return STATUS_INVALID_PARAMETER;
        }

        OutputBuffer->Version = GPIO_BANK_INTERRUPT_BINDING_INFORMATION_OUTPUT_VERSION;
        OutputBuffer->Size = (USHORT)RTL_SIZEOF_THROUGH_FIELD(
            CLIENT_CONTROLLER_QUERY_SET_INFORMATION_OUTPUT,
            BankInterruptBinding
        );
        if (totalBanks > 1) {
            OutputBuffer->Size = (USHORT)(
                FIELD_OFFSET(CLIENT_CONTROLLER_QUERY_SET_INFORMATION_OUTPUT, BankInterruptBinding.ResourceMapping) +
                ((SIZE_T)totalBanks * sizeof(ULONG))
            );
        }

        for (b = 0; b < totalBanks; b++) {
            OutputBuffer->BankInterruptBinding.ResourceMapping[b] = (ULONG)ctx->IrqResourceIndex;
        }

        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS UkeGpioEnableInterrupt(
    _In_ PVOID Context,
    _In_ PGPIO_ENABLE_INTERRUPT_PARAMETERS EnableParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    uke_u32 cfgOff;
    uke_u32 statusOff;
    ULONG cfg;
    KIRQL oldIrql;

    if (EnableParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!UkeGpioPinOffset(
            ctx->TileOffset,
            EnableParameters->BankId,
            EnableParameters->PinNumber,
            UKE_TLMM_REG_INTR_CFG,
            &cfgOff) ||
        !UkeGpioPinOffset(
            ctx->TileOffset,
            EnableParameters->BankId,
            EnableParameters->PinNumber,
            UKE_TLMM_REG_INTR_STATUS,
            &statusOff)) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Configure pin as GPIO input with firmware pull before arming interrupt */
    KeAcquireSpinLock(&ctx->IoLock, &oldIrql);
    UkeGpioApplyConnectPin(
        ctx,
        EnableParameters->BankId,
        EnableParameters->PinNumber,
        FALSE,
        EnableParameters->PullConfiguration,
        0
    );
    KeReleaseSpinLock(&ctx->IoLock, oldIrql);

    GPIO_CLX_AcquireInterruptLock(ctx, EnableParameters->BankId);

    cfg = UkeGpioReadReg(ctx, cfgOff);
    cfg = UkeGpioBuildIntrCfgValue(
        cfg,
        UkeGpioTranslateTrigger(EnableParameters->InterruptMode),
        UkeGpioTranslatePolarity(EnableParameters->Polarity),
        1U
    );
    UkeGpioWriteReg(ctx, cfgOff, cfg);
    /* Clear any latched phantom interrupt on initial enable (pinctrl-msm.c L1186) */
    UkeGpioWriteReg(ctx, statusOff, 0U);
    (void)UkeGpioReadReg(ctx, statusOff);
    if (EnableParameters->BankId < UKE_TLMM_TOTAL_BANKS &&
        EnableParameters->PinNumber < UKE_TLMM_PINS_PER_BANK) {
        ctx->TrackedIntrMask[EnableParameters->BankId] |= (1ULL << EnableParameters->PinNumber);
    }

    GPIO_CLX_ReleaseInterruptLock(ctx, EnableParameters->BankId);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioDisableInterrupt(
    _In_ PVOID Context,
    _In_ PGPIO_DISABLE_INTERRUPT_PARAMETERS DisableParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    uke_u32 cfgOff;
    uke_u32 statusOff;
    ULONG cfg;

    if (DisableParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!UkeGpioPinOffset(
            ctx->TileOffset,
            DisableParameters->BankId,
            DisableParameters->PinNumber,
            UKE_TLMM_REG_INTR_CFG,
            &cfgOff) ||
        !UkeGpioPinOffset(
            ctx->TileOffset,
            DisableParameters->BankId,
            DisableParameters->PinNumber,
            UKE_TLMM_REG_INTR_STATUS,
            &statusOff)) {
        return STATUS_INVALID_PARAMETER;
    }

    GPIO_CLX_AcquireInterruptLock(ctx, DisableParameters->BankId);

    cfg = UkeGpioReadReg(ctx, cfgOff);
    cfg &= ~(UKE_TLMM_INTR_ENABLE_BIT | UKE_TLMM_INTR_RAW_STATUS_BIT | UKE_TLMM_INTR_WAKEUP_ENABLE_BIT);
    UkeGpioWriteReg(ctx, cfgOff, cfg);
    UkeGpioWriteReg(ctx, statusOff, 0U);
    (void)UkeGpioReadReg(ctx, statusOff);
    if (DisableParameters->BankId < UKE_TLMM_TOTAL_BANKS &&
        DisableParameters->PinNumber < UKE_TLMM_PINS_PER_BANK) {
        ctx->TrackedIntrMask[DisableParameters->BankId] &= ~(1ULL << DisableParameters->PinNumber);
    }

    GPIO_CLX_ReleaseInterruptLock(ctx, DisableParameters->BankId);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioMaskInterrupts(
    _In_ PVOID Context,
    _In_ PGPIO_MASK_INTERRUPT_PARAMETERS MaskParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG64 mask;
    ULONG64 validMask;
    USHORT pinCount;
    USHORT pin;

    if (MaskParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(MaskParameters->BankId);
    validMask = UkeGpioBankValidMask(MaskParameters->BankId);
    MaskParameters->FailedMask = MaskParameters->PinMask & ~validMask;
    mask = MaskParameters->PinMask & validMask;

    for (pin = 0; pin < pinCount; pin++) {
        uke_u32 cfgOff;
        ULONG oldCfg;
        ULONG newCfg;

        if ((mask & (1ULL << pin)) == 0ULL) {
            continue;
        }
        if (UkeGpioPinOffset(ctx->TileOffset, MaskParameters->BankId, pin, UKE_TLMM_REG_INTR_CFG, &cfgOff)) {
            oldCfg = UkeGpioReadReg(ctx, cfgOff);
            newCfg = UkeGpioMaskIntrCfgValue(oldCfg);
            if (newCfg != oldCfg) {
                UkeGpioWriteReg(ctx, cfgOff, newCfg);
                (void)UkeGpioReadReg(ctx, cfgOff);
            }
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioUnmaskInterrupt(
    _In_ PVOID Context,
    _In_ PGPIO_ENABLE_INTERRUPT_PARAMETERS InterruptParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    uke_u32 cfgOff;
    ULONG cfg;

    if (InterruptParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!UkeGpioPinOffset(
            ctx->TileOffset,
            InterruptParameters->BankId,
            InterruptParameters->PinNumber,
            UKE_TLMM_REG_INTR_CFG,
            &cfgOff)) {
        return STATUS_INVALID_PARAMETER;
    }

    cfg = UkeGpioReadReg(ctx, cfgOff);
    cfg = UkeGpioUnmaskIntrCfgValue(
        cfg,
        UkeGpioTranslateTrigger(InterruptParameters->InterruptMode),
        UkeGpioTranslatePolarity(InterruptParameters->Polarity)
    );
    UkeGpioWriteReg(ctx, cfgOff, cfg);
    (void)UkeGpioReadReg(ctx, cfgOff);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioQueryActiveInterrupts(
    _In_ PVOID Context,
    _In_ PGPIO_QUERY_ACTIVE_INTERRUPTS_PARAMETERS QueryActiveParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG64 enabled;
    ULONG64 active = 0ULL;
    USHORT pinCount;
    USHORT pin;

    if (QueryActiveParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(QueryActiveParameters->BankId);
    enabled = QueryActiveParameters->EnabledMask & UkeGpioBankValidMask(QueryActiveParameters->BankId);

    for (pin = 0; pin < pinCount; pin++) {
        uke_u32 statusOff;
        if ((enabled & (1ULL << pin)) == 0ULL) {
            continue;
        }
        if (UkeGpioPinOffset(ctx->TileOffset, QueryActiveParameters->BankId, pin, UKE_TLMM_REG_INTR_STATUS, &statusOff)) {
            if ((UkeGpioReadReg(ctx, statusOff) & UKE_TLMM_INTR_STATUS_BIT) != 0U) {
                active |= (1ULL << pin);
            }
        }
    }

    QueryActiveParameters->ActiveMask = active;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioClearActiveInterrupts(
    _In_ PVOID Context,
    _In_ PGPIO_CLEAR_ACTIVE_INTERRUPTS_PARAMETERS ClearParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG64 validMask;
    ULONG64 clearMask;
    USHORT pinCount;
    USHORT pin;

    if (ClearParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(ClearParameters->BankId);
    validMask = UkeGpioBankValidMask(ClearParameters->BankId);
    ClearParameters->FailedClearMask = ClearParameters->ClearActiveMask & ~validMask;
    clearMask = ClearParameters->ClearActiveMask & validMask;

    for (pin = 0; pin < pinCount; pin++) {
        uke_u32 statusOff;
        if ((clearMask & (1ULL << pin)) == 0ULL) {
            continue;
        }
        if (UkeGpioPinOffset(ctx->TileOffset, ClearParameters->BankId, pin, UKE_TLMM_REG_INTR_STATUS, &statusOff)) {
            UkeGpioWriteReg(ctx, statusOff, 0U);
            (void)UkeGpioReadReg(ctx, statusOff);
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioQueryEnabledInterrupts(
    _In_ PVOID Context,
    _In_ PGPIO_QUERY_ENABLED_INTERRUPTS_PARAMETERS QueryEnabledParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG64 enabled = 0ULL;
    ULONG64 trackedMask = 0ULL;
    USHORT pinCount;
    USHORT pin;

    if (QueryEnabledParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(QueryEnabledParameters->BankId);
    if (pinCount == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    if (QueryEnabledParameters->BankId < UKE_TLMM_TOTAL_BANKS) {
        trackedMask = ctx->TrackedIntrMask[QueryEnabledParameters->BankId] &
                      UkeGpioBankValidMask(QueryEnabledParameters->BankId);
    }

    for (pin = 0; pin < pinCount; pin++) {
        uke_u32 cfgOff;
        if ((trackedMask & (1ULL << pin)) == 0ULL) {
            continue;
        }
        if (UkeGpioPinOffset(ctx->TileOffset, QueryEnabledParameters->BankId, pin, UKE_TLMM_REG_INTR_CFG, &cfgOff)) {
            if ((UkeGpioReadReg(ctx, cfgOff) & UKE_TLMM_INTR_ENABLE_BIT) != 0U) {
                enabled |= (1ULL << pin);
            }
        }
    }

    QueryEnabledParameters->EnabledMask = enabled;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioReconfigureInterrupt(
    _In_ PVOID Context,
    _In_ PGPIO_RECONFIGURE_INTERRUPTS_PARAMETERS ReconfigureParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    uke_u32 cfgOff;
    uke_u32 statusOff;
    ULONG oldCfg;
    ULONG newCfg;

    if (ReconfigureParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!UkeGpioPinOffset(
            ctx->TileOffset,
            ReconfigureParameters->BankId,
            ReconfigureParameters->PinNumber,
            UKE_TLMM_REG_INTR_CFG,
            &cfgOff) ||
        !UkeGpioPinOffset(
            ctx->TileOffset,
            ReconfigureParameters->BankId,
            ReconfigureParameters->PinNumber,
            UKE_TLMM_REG_INTR_STATUS,
            &statusOff)) {
        return STATUS_INVALID_PARAMETER;
    }

    oldCfg = UkeGpioReadReg(ctx, cfgOff);
    newCfg = UkeGpioBuildIntrCfgValue(
        oldCfg,
        UkeGpioTranslateTrigger(ReconfigureParameters->InterruptMode),
        UkeGpioTranslatePolarity(ReconfigureParameters->Polarity),
        (oldCfg & UKE_TLMM_INTR_ENABLE_BIT) ? 1U : 0U
    );
    if (newCfg != oldCfg) {
        UkeGpioWriteReg(ctx, cfgOff, newCfg);
        UkeGpioWriteReg(ctx, statusOff, 0U);
        (void)UkeGpioReadReg(ctx, statusOff);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioConnectIoPins(
    _In_ PVOID Context,
    _In_ PGPIO_CONNECT_IO_PINS_PARAMETERS ConnectParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    BOOLEAN isOutput;
    USHORT pinCount;
    USHORT i;
    KIRQL oldIrql;

    if (ConnectParameters == NULL || ConnectParameters->PinNumberTable == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (ConnectParameters->ConnectMode != ConnectModeInput &&
        ConnectParameters->ConnectMode != ConnectModeOutput) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(ConnectParameters->BankId);
    if (pinCount == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    for (i = 0; i < ConnectParameters->PinCount; i++) {
        uke_u32 ctlOff;
        if (!UkeGpioPinOffset(
                ctx->TileOffset,
                ConnectParameters->BankId,
                ConnectParameters->PinNumberTable[i],
                UKE_TLMM_REG_CTL,
                &ctlOff)) {
            return STATUS_INVALID_PARAMETER;
        }
    }

    isOutput = (ConnectParameters->ConnectMode == ConnectModeOutput) ? TRUE : FALSE;

    KeAcquireSpinLock(&ctx->IoLock, &oldIrql);
    for (i = 0; i < ConnectParameters->PinCount; i++) {
        PIN_NUMBER p = ConnectParameters->PinNumberTable[i];
        ULONG globalPin = ((ULONG)ConnectParameters->BankId * UKE_TLMM_PINS_PER_BANK) + p;

        UkeGpioApplyConnectPin(
            ctx,
            ConnectParameters->BankId,
            p,
            isOutput,
            ConnectParameters->PullConfiguration,
            ConnectParameters->DriveStrength
        );
        if (ConnectParameters->BankId < UKE_TLMM_TOTAL_BANKS &&
            p < UKE_TLMM_PINS_PER_BANK &&
            globalPin < UKE_TLMM_TOTAL_PINS) {
            if (ctx->ConnectedIoRef[globalPin] < 0xFFFFU) {
                ctx->ConnectedIoRef[globalPin]++;
            }
            ctx->ConnectedIoMask[ConnectParameters->BankId] |= (1ULL << p);
        }
    }
    KeReleaseSpinLock(&ctx->IoLock, oldIrql);

    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioDisconnectIoPins(
    _In_ PVOID Context,
    _In_ PGPIO_DISCONNECT_IO_PINS_PARAMETERS DisconnectParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG i;
    USHORT pinCount;
    KIRQL oldIrql;

    if (DisconnectParameters == NULL || DisconnectParameters->PinNumberTable == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(DisconnectParameters->BankId);
    if (pinCount == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&ctx->IoLock, &oldIrql);
    for (i = 0; i < DisconnectParameters->PinCount; i++) {
        PIN_NUMBER p = DisconnectParameters->PinNumberTable[i];
        ULONG globalPin;

        if (p >= pinCount) {
            continue;
        }
        globalPin = ((ULONG)DisconnectParameters->BankId * UKE_TLMM_PINS_PER_BANK) + p;
        if (DisconnectParameters->BankId < UKE_TLMM_TOTAL_BANKS &&
            p < UKE_TLMM_PINS_PER_BANK &&
            globalPin < UKE_TLMM_TOTAL_PINS) {
            if (ctx->ConnectedIoRef[globalPin] > 0U) {
                ctx->ConnectedIoRef[globalPin]--;
            }
            if (ctx->ConnectedIoRef[globalPin] == 0U) {
                ctx->ConnectedIoMask[DisconnectParameters->BankId] &= ~(1ULL << p);
                if (!DisconnectParameters->DisconnectFlags.PreserveConfiguration &&
                    DisconnectParameters->DisconnectMode == ConnectModeOutput) {
                    uke_u32 ctlOff;
                    if (UkeGpioPinOffset(
                            ctx->TileOffset,
                            DisconnectParameters->BankId,
                            p,
                            UKE_TLMM_REG_CTL,
                            &ctlOff)) {
                        ULONG ctl = UkeGpioReadReg(ctx, ctlOff);
                        ctl &= ~UKE_TLMM_CTL_OE_BIT;
                        UkeGpioWriteReg(ctx, ctlOff, ctl);
                    }
                }
            }
        }
    }
    KeReleaseSpinLock(&ctx->IoLock, oldIrql);

    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioReadGpioPinsUsingMask(
    _In_ PVOID Context,
    _In_ PGPIO_READ_PINS_MASK_PARAMETERS ReadParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    USHORT pinCount;
    USHORT pin;
    ULONG64 values = 0ULL;
    ULONG64 readMask = 0ULL;
    ULONG bitMask;
    KIRQL oldIrql;

    if (ReadParameters == NULL || ReadParameters->PinValues == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(ReadParameters->BankId);
    if (pinCount == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    bitMask = ReadParameters->Flags.WriteConfiguredPins ? UKE_TLMM_IO_OUT_BIT : UKE_TLMM_IO_IN_BIT;

    KeAcquireSpinLock(&ctx->IoLock, &oldIrql);
    if (ReadParameters->BankId < UKE_TLMM_TOTAL_BANKS) {
        readMask = (ctx->ConnectedIoMask[ReadParameters->BankId] |
                    ctx->TrackedIntrMask[ReadParameters->BankId]) &
                   UkeGpioBankValidMask(ReadParameters->BankId);
    }
    for (pin = 0; pin < pinCount; pin++) {
        uke_u32 ioOff;
        if ((readMask & (1ULL << pin)) == 0ULL) {
            continue;
        }
        if (UkeGpioPinOffset(ctx->TileOffset, ReadParameters->BankId, pin, UKE_TLMM_REG_IO, &ioOff)) {
            if ((UkeGpioReadReg(ctx, ioOff) & bitMask) != 0U) {
                values |= (1ULL << pin);
            }
        }
    }
    KeReleaseSpinLock(&ctx->IoLock, oldIrql);

    *ReadParameters->PinValues = values;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioWriteGpioPinsUsingMask(
    _In_ PVOID Context,
    _In_ PGPIO_WRITE_PINS_MASK_PARAMETERS WriteParameters
)
{
    PUKE_GPIO_CONTEXT ctx = (PUKE_GPIO_CONTEXT)Context;
    ULONG64 validMask;
    ULONG64 touchedMask;
    USHORT pinCount;
    USHORT pin;
    KIRQL oldIrql;

    if (WriteParameters == NULL || ctx->MmioBase == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    pinCount = UkeGpioBankPinCount(WriteParameters->BankId);
    validMask = UkeGpioBankValidMask(WriteParameters->BankId);
    if (pinCount == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    touchedMask = (WriteParameters->SetMask | WriteParameters->ClearMask) & validMask;
    if (touchedMask == 0ULL) {
        return STATUS_SUCCESS;
    }

    KeAcquireSpinLock(&ctx->IoLock, &oldIrql);
    for (pin = 0; pin < pinCount; pin++) {
        ULONG64 bit = (1ULL << pin);
        uke_u32 ioOff;
        ULONG ioVal;

        if ((touchedMask & bit) == 0ULL) {
            continue;
        }
        if (UkeGpioPinOffset(ctx->TileOffset, WriteParameters->BankId, pin, UKE_TLMM_REG_IO, &ioOff)) {
            ioVal = UkeGpioReadReg(ctx, ioOff);
            if ((WriteParameters->SetMask & bit) != 0ULL) {
                ioVal |= UKE_TLMM_IO_OUT_BIT;
            } else {
                ioVal &= ~UKE_TLMM_IO_OUT_BIT;
            }
            UkeGpioWriteReg(ctx, ioOff, ioVal);
        }
    }
    KeReleaseSpinLock(&ctx->IoLock, oldIrql);

    return STATUS_SUCCESS;
}

static VOID UkeGpioWriteDiagDword(
    _In_opt_ PUNICODE_STRING RegistryPath,
    _In_ PCWSTR ValueName,
    _In_ ULONG Value
)
{
    HANDLE regKey = NULL;
    HANDLE paramKey = NULL;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING paramName;
    UNICODE_STRING valName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || RegistryPath == NULL || RegistryPath->Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oa, RegistryPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&regKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oa);
    if (!NT_SUCCESS(status)) {
        return;
    }

    RtlInitUnicodeString(&paramName, L"Parameters");
    InitializeObjectAttributes(&oa, &paramName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, regKey, NULL);
    status = ZwCreateKey(&paramKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        HANDLE diagKey = NULL;
        UNICODE_STRING diagName;
        OBJECT_ATTRIBUTES oaDiag;
        RtlInitUnicodeString(&diagName, L"Diag");
        InitializeObjectAttributes(&oaDiag, &diagName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramKey, NULL);
        if (NT_SUCCESS(ZwCreateKey(&diagKey, KEY_SET_VALUE, &oaDiag, 0, NULL, REG_OPTION_VOLATILE, NULL))) {
            RtlInitUnicodeString(&valName, ValueName);
            (void)ZwSetValueKey(diagKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
            ZwClose(diagKey);
        }
        ZwClose(paramKey);
    }

    ZwClose(regKey);
}

static NTSTATUS UkeGpioEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    NTSTATUS status;
    WDF_OBJECT_ATTRIBUTES fdoAttributes;
    WDFDEVICE device;

    WDF_OBJECT_ATTRIBUTES_INIT(&fdoAttributes);
    UkeGpioWritePassiveDiag(L"DiagStep", 4U);

    status = GPIO_CLX_ProcessAddDevicePreDeviceCreate(Driver, DeviceInit, &fdoAttributes);
    UkeGpioWritePassiveDiag(L"AddPreCreateStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfDeviceCreate(&DeviceInit, &fdoAttributes, &device);
    UkeGpioWritePassiveDiag(L"AddDevCreateStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = GPIO_CLX_ProcessAddDevicePostDeviceCreate(Driver, device);
    UkeGpioWritePassiveDiag(L"AddPostCreateStatus", (ULONG)status);
    return status;
}

static VOID UkeGpioEvtDriverUnload(_In_ WDFDRIVER Driver)
{
    if (g_GpioClxRegistered) {
        GPIO_CLX_UnregisterClient(Driver);
        g_GpioClxRegistered = FALSE;
    }
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    NTSTATUS status;
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    GPIO_CLIENT_REGISTRATION_PACKET packet;

    WDF_DRIVER_CONFIG_INIT(&config, UkeGpioEvtDeviceAdd);
    config.EvtDriverUnload = UkeGpioEvtDriverUnload;

    UkeGpioWriteDiagDword(RegistryPath, L"DiagStep", 1U);

    status = WdfDriverCreate(
        DriverObject,
        RegistryPath,
        WDF_NO_OBJECT_ATTRIBUTES,
        &config,
        &driver
    );
    UkeGpioWriteDiagDword(RegistryPath, L"WdfCreateStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeGpioWriteDiagDword(RegistryPath, L"DiagStep", 2U);

    RtlZeroMemory(&packet, sizeof(packet));
    packet.Version = GPIO_CLIENT_VERSION;
    packet.Size = sizeof(packet);
    packet.ControllerContextSize = sizeof(UKE_GPIO_CONTEXT);

    packet.CLIENT_PrepareController = UkeGpioPrepareController;
    packet.CLIENT_ReleaseController = UkeGpioReleaseController;
    packet.CLIENT_StartController = UkeGpioStartController;
    packet.CLIENT_StopController = UkeGpioStopController;
    packet.CLIENT_QueryControllerBasicInformation = UkeGpioQueryControllerBasicInformation;
    packet.CLIENT_QuerySetControllerInformation = UkeGpioQuerySetControllerInformation;

    packet.CLIENT_EnableInterrupt = UkeGpioEnableInterrupt;
    packet.CLIENT_DisableInterrupt = UkeGpioDisableInterrupt;
    packet.CLIENT_MaskInterrupts = UkeGpioMaskInterrupts;
    packet.CLIENT_UnmaskInterrupt = UkeGpioUnmaskInterrupt;
    packet.CLIENT_QueryActiveInterrupts = UkeGpioQueryActiveInterrupts;
    packet.CLIENT_ClearActiveInterrupts = UkeGpioClearActiveInterrupts;
    packet.CLIENT_QueryEnabledInterrupts = UkeGpioQueryEnabledInterrupts;
    packet.CLIENT_ReconfigureInterrupt = UkeGpioReconfigureInterrupt;

    packet.CLIENT_ConnectIoPins = UkeGpioConnectIoPins;
    packet.CLIENT_DisconnectIoPins = UkeGpioDisconnectIoPins;
    packet.CLIENT_ReadGpioPinsUsingMask = UkeGpioReadGpioPinsUsingMask;
    packet.CLIENT_WriteGpioPinsUsingMask = UkeGpioWriteGpioPinsUsingMask;

    status = GPIO_CLX_RegisterClient(driver, &packet, RegistryPath);
    UkeGpioWriteDiagDword(RegistryPath, L"GpioClxRegStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeGpioWriteDiagDword(RegistryPath, L"DiagStep", 3U);
    g_GpioClxRegistered = TRUE;
    return STATUS_SUCCESS;
}
