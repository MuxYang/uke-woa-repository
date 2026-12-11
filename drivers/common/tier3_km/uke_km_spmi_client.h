// SPDX-License-Identifier: MIT
#pragma once

/*
 * Tier 3 Kernel-Mode Client Helper for uke-spmi (UKE_SPMI_BUS_INTERFACE_V2).
 * Connects via GUID_DEVINTERFACE_UKE_SPMI_BUS so peer drivers (uke-usb-phy,
 * uke-wpss) serialize all SPMI reads/writes under uke-spmi's BusLock (H7),
 * eliminating direct 0x0C400000..0x0C500000 MMIO collisions with uke-battery.
 */

#include <ntddk.h>
#include "../include/uke/spmi_bus_if.h"

typedef struct _UKE_SPMI_CLIENT_SESSION {
    PFILE_OBJECT              FileObj;
    PDEVICE_OBJECT            TargetDevObj;
    UKE_SPMI_BUS_INTERFACE_V2 If;
    BOOLEAN                   Connected;
} UKE_SPMI_CLIENT_SESSION, *PUKE_SPMI_CLIENT_SESSION;

static NTSTATUS UkeSpmiQueryIfComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_reads_opt_(_Inexpressible_("varies")) PVOID Context
)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    if (Context != NULL) {
        KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static inline NTSTATUS UkeSpmiClientQueryInterface(
    _In_ PDEVICE_OBJECT TargetDev,
    _Out_ PUKE_SPMI_BUS_INTERFACE_V2 OutIf
)
{
    KEVENT event;
    PIRP irp;
    PIO_STACK_LOCATION sp;
    NTSTATUS status;

    if (TargetDev == NULL || OutIf == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(OutIf, sizeof(*OutIf));
    KeInitializeEvent(&event, NotificationEvent, FALSE);

    irp = IoAllocateIrp(TargetDev->StackSize, FALSE);
    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    irp->IoStatus.Information = 0;
    sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = IRP_MJ_PNP;
    sp->MinorFunction = IRP_MN_QUERY_INTERFACE;
    sp->Parameters.QueryInterface.InterfaceType = &GUID_UKE_SPMI_BUS_INTERFACE;
    sp->Parameters.QueryInterface.Size = (USHORT)sizeof(*OutIf);
    sp->Parameters.QueryInterface.Version = (USHORT)UKE_SPMI_BUS_INTERFACE_VERSION_2;
    sp->Parameters.QueryInterface.Interface = &OutIf->InterfaceHeader;
    sp->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    IoSetCompletionRoutine(irp, UkeSpmiQueryIfComplete, &event, TRUE, TRUE, TRUE);
    status = IoCallDriver(TargetDev, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = irp->IoStatus.Status;
    }
    IoFreeIrp(irp);
    return status;
}

static inline NTSTATUS UkeSpmiClientConnect(
    _Out_ PUKE_SPMI_CLIENT_SESSION Session,
    _In_ ULONG MaxWaitMs
)
{
    ULONG waited = 0U;

    if (Session == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(Session, sizeof(*Session));

    for (;;) {
        PZZWSTR symList = NULL;
        NTSTATUS st = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_UKE_SPMI_BUS, NULL, 0U, &symList);
        if (NT_SUCCESS(st) && symList != NULL && symList[0] != L'\0') {
            UNICODE_STRING symName;
            RtlInitUnicodeString(&symName, symList);
            st = IoGetDeviceObjectPointer(
                &symName,
                FILE_READ_DATA | FILE_WRITE_DATA,
                &Session->FileObj,
                &Session->TargetDevObj
            );
            ExFreePool(symList);
            if (NT_SUCCESS(st)) {
                st = UkeSpmiClientQueryInterface(Session->TargetDevObj, &Session->If);
                if (NT_SUCCESS(st) && Session->If.ReadBytes != NULL && Session->If.WriteBytes != NULL) {
                    Session->Connected = TRUE;
                    return STATUS_SUCCESS;
                }
                if (NT_SUCCESS(st) && Session->If.InterfaceHeader.InterfaceDereference != NULL) {
                    Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
                }
                ObDereferenceObject(Session->FileObj);
                RtlZeroMemory(Session, sizeof(*Session));
            }
        } else if (symList != NULL) {
            ExFreePool(symList);
        }

        if (waited >= MaxWaitMs) {
            return STATUS_DEVICE_NOT_READY;
        }
        {
            LARGE_INTEGER delay;
            delay.QuadPart = -50LL * 10000LL; /* 50 ms */
            KeDelayExecutionThread(KernelMode, FALSE, &delay);
            waited += 50U;
        }
    }
}

static inline VOID UkeSpmiClientDisconnect(_Inout_ PUKE_SPMI_CLIENT_SESSION Session)
{
    if (Session == NULL || !Session->Connected) {
        return;
    }
    if (Session->If.InterfaceHeader.InterfaceDereference != NULL) {
        Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
    }
    if (Session->FileObj != NULL) {
        ObDereferenceObject(Session->FileObj);
    }
    RtlZeroMemory(Session, sizeof(*Session));
}

static inline NTSTATUS UkeSpmiClientRead8(
    _In_ const UKE_SPMI_CLIENT_SESSION *Session,
    _In_ UINT8 Sid,
    _In_ UINT8 PeriphId,
    _In_ UINT8 RegOff,
    _Out_ PUINT8 OutVal
)
{
    if (Session == NULL || !Session->Connected || OutVal == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.ReadBytes(Session->If.InterfaceHeader.Context, Sid, PeriphId, RegOff, OutVal, 1U);
}

static inline NTSTATUS UkeSpmiClientWrite8(
    _In_ const UKE_SPMI_CLIENT_SESSION *Session,
    _In_ UINT8 Sid,
    _In_ UINT8 PeriphId,
    _In_ UINT8 RegOff,
    _In_ UINT8 Val
)
{
    if (Session == NULL || !Session->Connected) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.WriteBytes(Session->If.InterfaceHeader.Context, Sid, PeriphId, RegOff, &Val, 1U);
}

static inline NTSTATUS UkeSpmiClientUpdateBits8(
    _In_ const UKE_SPMI_CLIENT_SESSION *Session,
    _In_ UINT8 Sid,
    _In_ UINT8 PeriphId,
    _In_ UINT8 RegOff,
    _In_ UINT8 Mask,
    _In_ UINT8 Val
)
{
    UINT8 cur = 0U;
    NTSTATUS st = UkeSpmiClientRead8(Session, Sid, PeriphId, RegOff, &cur);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    return UkeSpmiClientWrite8(Session, Sid, PeriphId, RegOff, (UINT8)((cur & ~Mask) | (Val & Mask)));
}
