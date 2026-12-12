// SPDX-License-Identifier: MIT
#pragma once

/*
 * Tier 3 Kernel-Mode Client Helper for uke-soc-arb.sys (PASSIVE_LEVEL attach/detach).
 * Discovers GUID_DEVINTERFACE_UKE_SOC_ARB, queries GUID_UKE_SOC_ARB_INTERFACE via
 * IRP_MN_QUERY_INTERFACE, and registers a client handle.
 *
 * Strictly enforces Single Active Owner: if uke-soc-arb.sys is absent, returns
 * STATUS_DEVICE_NOT_READY (callers MUST NOT fall back to unsynchronized legacy MMIO).
 */

#include <ntddk.h>
#include "../include/uke/soc_arb_if.h"

static const GUID UKE_KM_DEVINTERFACE_SOC_ARB_GUID = {
    0x554B4501U, 0x534FU, 0x4341U, { 0x52U, 0x42U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U }
};

static const GUID UKE_KM_SOC_ARB_IF_GUID = {
    0x554B4501U, 0x534FU, 0x4341U, { 0x52U, 0x42U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x10U }
};

typedef struct _UKE_ARB_CLIENT_SESSION {
    PFILE_OBJECT          FileObj;
    PDEVICE_OBJECT        TargetDevObj;
    UKE_SOC_ARB_INTERFACE If;
    UKE_ARB_CLIENT_HANDLE ClientHandle;
    BOOLEAN               Connected;
} UKE_ARB_CLIENT_SESSION, *PUKE_ARB_CLIENT_SESSION;

static NTSTATUS UkeArbQueryIfComplete(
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

static inline NTSTATUS UkeArbClientQueryInterface(
    _In_ PDEVICE_OBJECT TargetDev,
    _Out_ PUKE_SOC_ARB_INTERFACE OutIf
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
    sp->Parameters.QueryInterface.InterfaceType = &UKE_KM_SOC_ARB_IF_GUID;
    sp->Parameters.QueryInterface.Size = (USHORT)sizeof(*OutIf);
    sp->Parameters.QueryInterface.Version = (USHORT)UKE_SOC_ARB_INTERFACE_VERSION;
    sp->Parameters.QueryInterface.Interface = &OutIf->InterfaceHeader;
    sp->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    IoSetCompletionRoutine(irp, UkeArbQueryIfComplete, &event, TRUE, TRUE, TRUE);
    status = IoCallDriver(TargetDev, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = irp->IoStatus.Status;
    }
    IoFreeIrp(irp);
    return status;
}

static inline NTSTATUS UkeArbClientConnectEx(
    _Out_ PUKE_ARB_CLIENT_SESSION Session,
    _In_ const GUID *ClientGuid,
    _In_z_ const char *ClientName,
    _Out_opt_ PULONG FailStep,
    _Out_opt_ PNTSTATUS RawStatus
)
{
    PZZWSTR symList = NULL;
    UNICODE_STRING symName;
    NTSTATUS status;

    if (FailStep != NULL) *FailStep = 0U;
    if (RawStatus != NULL) *RawStatus = STATUS_SUCCESS;
    if (Session == NULL || ClientGuid == NULL || ClientName == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlZeroMemory(Session, sizeof(*Session));

    status = IoGetDeviceInterfaces(&UKE_KM_DEVINTERFACE_SOC_ARB_GUID, NULL, 0U, &symList);
    if (!NT_SUCCESS(status) || symList == NULL || symList[0] == L'\0') {
        if (symList != NULL) {
            ExFreePool(symList);
        }
        if (FailStep != NULL) *FailStep = 1U;
        if (RawStatus != NULL) *RawStatus = status;
        return STATUS_DEVICE_NOT_READY;
    }

    RtlInitUnicodeString(&symName, symList);
    status = IoGetDeviceObjectPointer(
        &symName,
        FILE_READ_DATA | FILE_WRITE_DATA,
        &Session->FileObj,
        &Session->TargetDevObj
    );
    ExFreePool(symList);
    if (!NT_SUCCESS(status)) {
        RtlZeroMemory(Session, sizeof(*Session));
        if (FailStep != NULL) *FailStep = 2U;
        if (RawStatus != NULL) *RawStatus = status;
        return STATUS_DEVICE_NOT_READY;
    }

    status = UkeArbClientQueryInterface(Session->TargetDevObj, &Session->If);
    if (!NT_SUCCESS(status) || Session->If.RegisterClient == NULL) {
        if (NT_SUCCESS(status) && Session->If.InterfaceHeader.InterfaceDereference != NULL) {
            Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
        }
        ObDereferenceObject(Session->FileObj);
        RtlZeroMemory(Session, sizeof(*Session));
        if (FailStep != NULL) *FailStep = 3U;
        if (RawStatus != NULL) *RawStatus = status;
        return STATUS_DEVICE_NOT_READY;
    }

    status = Session->If.RegisterClient(
        Session->If.InterfaceHeader.Context,
        ClientGuid,
        ClientName,
        UKE_SOC_ARB_INTERFACE_VERSION,
        &Session->ClientHandle
    );
    if (!NT_SUCCESS(status)) {
        if (Session->If.InterfaceHeader.InterfaceDereference != NULL) {
            Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
        }
        ObDereferenceObject(Session->FileObj);
        RtlZeroMemory(Session, sizeof(*Session));
        if (FailStep != NULL) *FailStep = 4U;
        if (RawStatus != NULL) *RawStatus = status;
        return status;
    }

    Session->Connected = TRUE;
    return STATUS_SUCCESS;
}

static inline NTSTATUS UkeArbClientConnect(
    _Out_ PUKE_ARB_CLIENT_SESSION Session,
    _In_ const GUID *ClientGuid,
    _In_z_ const char *ClientName
)
{
    return UkeArbClientConnectEx(Session, ClientGuid, ClientName, NULL, NULL);
}

static inline NTSTATUS UkeArbClientConnectWithRetry(
    _Out_ PUKE_ARB_CLIENT_SESSION Session,
    _In_ const GUID *ClientGuid,
    _In_z_ const char *ClientName,
    _In_ ULONG MaxWaitMs
)
{
    ULONG waited = 0U;

    if (Session == NULL || ClientGuid == NULL || ClientName == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    for (;;) {
        NTSTATUS st = UkeArbClientConnect(Session, ClientGuid, ClientName);
        if (NT_SUCCESS(st)) {
            return STATUS_SUCCESS;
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

static inline VOID UkeArbClientDisconnect(
    _Inout_ PUKE_ARB_CLIENT_SESSION Session,
    _In_ BOOLEAN DmaConfirmedStopped
)
{
    if (Session == NULL || !Session->Connected) {
        return;
    }
    if (Session->If.UnregisterClient != NULL && Session->ClientHandle != UKE_ARB_INVALID_CLIENT) {
        (VOID)Session->If.UnregisterClient(
            Session->If.InterfaceHeader.Context,
            Session->ClientHandle,
            DmaConfirmedStopped
        );
    }
    if (Session->If.InterfaceHeader.InterfaceDereference != NULL) {
        Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
    }
    if (Session->FileObj != NULL) {
        ObDereferenceObject(Session->FileObj);
    }
    RtlZeroMemory(Session, sizeof(*Session));
}

/* ==================== Typed Domain Wrappers ==================== */

static inline NTSTATUS UkeArbClkVote(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UKE_GCC_VOTE_REG RegDomain,
    _In_ UINT32 BitMask,
    _In_ BOOLEAN Enable
)
{
    if (Session == NULL || !Session->Connected || Session->If.ClkVote == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.ClkVote(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        RegDomain,
        BitMask,
        Enable
    );
}

static inline NTSTATUS UkeArbClkVoteByGccOffset(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UINT32 GccRegOffset,
    _In_ UINT32 BitMask,
    _In_ BOOLEAN Enable
)
{
    UKE_GCC_VOTE_REG dom;
    switch (GccRegOffset) {
    case 0x00052008U:
    case 0x00152008U: dom = UKE_GCC_VOTE_REG_BRANCH_1; break;
    case 0x00052010U:
    case 0x00152010U: dom = UKE_GCC_VOTE_REG_BRANCH_2; break;
    case 0x00052020U:
    case 0x00152020U: dom = UKE_GCC_VOTE_REG_PLL;      break;
    default:          return STATUS_INVALID_PARAMETER;
    }
    return UkeArbClkVote(Session, dom, BitMask, Enable);
}

static inline NTSTATUS UkeArbVoteVrm(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ const UKE_ARB_VRM_VOTE *Vote
)
{
    if (Session == NULL || !Session->Connected || Session->If.VoteVrm == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.VoteVrm(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        Vote
    );
}

static inline NTSTATUS UkeArbVoteVrmByAddr(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UINT32 CmdDbAddr,
    _In_ UINT32 VoltageMv,
    _In_ UINT8 HasMode,
    _In_ UINT8 Mode,
    _In_ UINT8 Enable
)
{
    if (Session == NULL || !Session->Connected || Session->If.VoteVrmByAddr == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.VoteVrmByAddr(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        CmdDbAddr,
        VoltageMv,
        HasMode,
        Mode,
        Enable
    );
}

static inline NTSTATUS UkeArbVoteArcHlvlByAddr(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UINT32 CmdDbAddr,
    _In_ UINT32 MinHlvl
)
{
    if (Session == NULL || !Session->Connected || Session->If.VoteArcHlvlByAddr == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.VoteArcHlvlByAddr(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        CmdDbAddr,
        MinHlvl
    );
}

static inline NTSTATUS UkeArbVoteBcmByAddr(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UINT32 CmdDbAddr,
    _In_ UINT32 VoteX,
    _In_ UINT32 VoteY
)
{
    if (Session == NULL || !Session->Connected || Session->If.VoteBcmByAddr == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.VoteBcmByAddr(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        CmdDbAddr,
        VoteX,
        VoteY
    );
}

static inline NTSTATUS UkeArbSmmuAcquire(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ const UKE_ARB_SMMU_REQ *Req,
    _Out_ UKE_ARB_SMMU_GRANT *OutGrant
)
{
    if (Session == NULL || !Session->Connected || Session->If.SmmuAcquire == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.SmmuAcquire(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        Req,
        OutGrant
    );
}

static inline NTSTATUS UkeArbSmmuBindExtraSid(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UKE_ARB_SMMU_HANDLE PrimaryHandle,
    _In_ UINT16 ExtraSid,
    _In_ UINT16 ExtraSidMask,
    _Out_ PUINT32 OutExtraSmrIdx
)
{
    if (Session == NULL || !Session->Connected || Session->If.SmmuBindExtraSid == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.SmmuBindExtraSid(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        PrimaryHandle,
        ExtraSid,
        ExtraSidMask,
        OutExtraSmrIdx
    );
}

static inline NTSTATUS UkeArbSmmuRelease(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UKE_ARB_SMMU_HANDLE SmmuHandle,
    _In_ BOOLEAN DmaConfirmedStopped,
    _In_ UINT64 QuarantinedBytesIfUnstopped
)
{
    if (Session == NULL || !Session->Connected || Session->If.SmmuRelease == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.SmmuRelease(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        SmmuHandle,
        DmaConfirmedStopped,
        QuarantinedBytesIfUnstopped
    );
}

static inline NTSTATUS UkeArbQmpSend(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_reads_bytes_(JsonLen) const char *JsonMsg,
    _In_ UINT32 JsonLen,
    _In_ UINT32 TimeoutMs
)
{
    if (Session == NULL || !Session->Connected || Session->If.QmpSend == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.QmpSend(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        JsonMsg,
        JsonLen,
        TimeoutMs
    );
}

static inline NTSTATUS UkeArbTcsr3Lock(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UINT32 TimeoutUs,
    _Out_ PUINT8 OutSavedIrql
)
{
    if (Session == NULL || !Session->Connected || Session->If.Tcsr3Lock == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Session->If.Tcsr3Lock(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        TimeoutUs,
        OutSavedIrql
    );
}

static inline VOID UkeArbTcsr3Unlock(
    _In_ const UKE_ARB_CLIENT_SESSION *Session,
    _In_ UINT8 SavedIrql
)
{
    if (Session == NULL || !Session->Connected || Session->If.Tcsr3Unlock == NULL) {
        return;
    }
    Session->If.Tcsr3Unlock(
        Session->If.InterfaceHeader.Context,
        Session->ClientHandle,
        SavedIrql
    );
}
