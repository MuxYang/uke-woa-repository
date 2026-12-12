// SPDX-License-Identifier: MIT
#define WIN32_LEAN_AND_MEAN
#pragma warning(push)
#pragma warning(disable: 4201 4324 4100 4152)
#include <windows.h>
#include <winioctl.h>
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <wdf.h>
#include <SensorsCx.h>
#include <SensorsUtils.h>
#pragma warning(pop)

#include <string.h>
#include <stdio.h>
#include "uke_ssc_proto.h"
#include "uke_tftp.h"
#include "uke_fastrpc.h"
#include "uke_sensors_telemetry.h"
#include <uke/adsp_ioctl.h>

#define UKE_SENSOR_COUNT            4U
#define UKE_SENSOR_IDX_ACCEL        0U
#define UKE_SENSOR_IDX_GYRO         1U
#define UKE_SENSOR_IDX_ALS          2U
#define UKE_SENSOR_IDX_REAR_ALS     3U

#define UKE_SSC_LOCAL_QRTR_PORT     0x3100U
#define UKE_TFTP_LOCAL_QRTR_PORT    0x1000U
#define UKE_REG_PARAMS_PATH         L"SYSTEM\\CurrentControlSet\\Services\\uke_sensors\\Parameters"
#define UKE_TFTP_ROOT_DIR_W         L"C:\\Windows\\System32\\drivers\\uke_sensors"
#define UKE_ADSP_FW_FALLBACK_W      L"C:\\Windows\\System32\\drivers\\uke_adsp"

/* Read once in DriverEntry before any device can start. */
static BOOLEAN g_DebugFileLogs;

/* Persistent unique IDs for Xiaomi Pad 7 SSC sensors */
static const GUID g_PuidAccel   = { 0x7a1e2c01, 0x7675, 0x4a01, { 0x91, 0x01, 0x55, 0x4b, 0x45, 0x41, 0x43, 0x43 } };
static const GUID g_PuidGyro    = { 0x7a1e2c02, 0x7675, 0x4a02, { 0x91, 0x02, 0x55, 0x4b, 0x45, 0x47, 0x59, 0x52 } };
static const GUID g_PuidAls     = { 0x7a1e2c03, 0x7675, 0x4a03, { 0x91, 0x03, 0x55, 0x4b, 0x45, 0x41, 0x4c, 0x53 } };
static const GUID g_PuidRearAls = { 0x7a1e2c04, 0x7675, 0x4a04, { 0x91, 0x04, 0x55, 0x4b, 0x45, 0x52, 0x41, 0x4c } };

struct _UKE_DEV_CTX;

typedef struct _UKE_SENSOR_CTX {
    struct _UKE_DEV_CTX *Dev;
    SENSOROBJECT         SensorObj;
    UINT32               Index;
    const GUID          *Type;
    ULONG                MaximumDataBytes;
    const char          *SscDataType;
    BOOLEAN              IsOnChange;
    volatile LONG        Started;
    ULONG                IntervalMs;
    UKE_SSC_SUID         Suid;
    BOOLEAN              SuidFound;
    BOOLEAN              StreamActive;
    ULONG                SampleCount;
    UINT32               SampleValueCount;
    UINT32               SampleStatus;
    char                 SscName[64];
    float                LastVals[3];
    float                Thresholds[3];
} UKE_SENSOR_CTX, *PUKE_SENSOR_CTX;

typedef struct _UKE_SENSOR_DIAG {
    BOOLEAN Present;
    BOOLEAN SuidFound;
    ULONG SampleCount;
    UINT32 SampleValueCount;
    UINT32 SampleStatus;
    UKE_SSC_SUID Suid;
    char SscName[64];
    float LastVals[3];
} UKE_SENSOR_DIAG;

typedef struct _UKE_SENSOR_TELEMETRY {
    BOOLEAN SscFound;
    UINT32 SscNode;
    UINT32 SscPort;
    UINT32 LastError;
    UINT32 FastRpcAttached;
    UINT32 FastRpcSmmuOk;
    UINT32 FastRpcStage;
    UINT32 FastRpcLastErr;
    UINT32 ReqCount;
    UINT32 OpenOkCount;
    UINT32 OpenErrCount;
    UINT32 ReadBytes;
    UINT32 LastMethod;
    UINT32 LastResult;
    UINT32 RrqCount;
    UINT32 WrqCount;
    UINT32 ErrCount;
    UINT32 BytesSent;
    UINT32 BytesRecvd;
    UKE_SENSOR_DIAG Sensors[UKE_SENSOR_COUNT];
} UKE_SENSOR_TELEMETRY;

typedef struct _UKE_DEV_CTX {
    WDFDEVICE        Device;
    CRITICAL_SECTION TelemetryLock;
    UKE_SENSOR_TELEMETRY Telemetry;
    BOOLEAN          TelemetryDirty;
    BOOLEAN          TelemetryUrgent;
    BOOLEAN          TelemetryStopping;
    HANDLE           TelemetryThread;
    HANDLE           TelemetryEvent;
    HANDLE           WorkerThread;
    HANDLE           TftpThread;
    HANDLE           FastRpcThread;
    HANDLE           StopEvent;
    HANDLE           WakeEvent;
    HANDLE           AdspHandle;
    HANDLE           TftpAdspHandle;
    HANDLE           FastRpcAdspHandle;
    BOOLEAN          SscFound;
    UINT32           SscNode;
    UINT32           SscPort;
    UINT16           NextTxn;
    UINT64           SscClientId;
    UINT32           LastError;
    UINT32           FastRpcAttached;
    UINT32           FastRpcSmmuOk;
    UINT32           FastRpcStage;
    UINT32           FastRpcLastErr;
    UKE_TFTP_SERVER  TftpSrv;
    UKE_FRPC_SERVER  FrpcSrv;
    PUKE_SENSOR_CTX  Sensors[UKE_SENSOR_COUNT];
} UKE_DEV_CTX, *PUKE_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_DEV_CTX, UkeGetDevCtx);
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_SENSOR_CTX, UkeGetSensorCtx);

/* =========================================================================
 * Registry Telemetry Helper
 * ========================================================================= */

static VOID WriteDevDiag(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Val)
{
    WDFKEY key = NULL;
    UNICODE_STRING uName;
    if (Device == NULL) {
        return;
    }
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&uName, Name);
        (void)WdfRegistryAssignULong(key, &uName, Val);
        WdfRegistryClose(key);
    }
}

static VOID WriteRegDword(_In_ PCWSTR Name, _In_ DWORD Value)
{
    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, UKE_REG_PARAMS_PATH, 0, NULL,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        (void)RegSetValueExW(hKey, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value));
        RegCloseKey(hKey);
    }
}

static VOID FlushTelemetry(_In_ WDFDEVICE Device, _In_ const UKE_SENSOR_TELEMETRY *Diag)
{
    WriteDevDiag(Device, L"SscServiceFound", Diag->SscFound ? 1U : 0U);
    WriteDevDiag(Device, L"SscNode", Diag->SscNode);
    WriteDevDiag(Device, L"SscPort", Diag->SscPort);
    WriteDevDiag(Device, L"LastError", Diag->LastError);
    WriteRegDword(L"SscServiceFound", Diag->SscFound ? 1U : 0U);
    WriteRegDword(L"SscNode", Diag->SscNode);
    WriteRegDword(L"SscPort", Diag->SscPort);
    WriteRegDword(L"LastError", Diag->LastError);
    WriteRegDword(L"TftpRrqCount", Diag->RrqCount);
    WriteRegDword(L"TftpWrqCount", Diag->WrqCount);
    WriteRegDword(L"TftpErrCount", Diag->ErrCount);
    WriteRegDword(L"TftpBytesSent", Diag->BytesSent);
    WriteRegDword(L"TftpBytesRecvd", Diag->BytesRecvd);
    WriteRegDword(L"FastRpcAttached", Diag->FastRpcAttached);
    WriteRegDword(L"FastRpcSmmuOk", Diag->FastRpcSmmuOk);
    WriteRegDword(L"FastRpcStage", Diag->FastRpcStage);
    WriteRegDword(L"FastRpcLastErr", Diag->FastRpcLastErr);
    WriteRegDword(L"FastRpcReqCount", Diag->ReqCount);
    WriteRegDword(L"FastRpcOpenOkCount", Diag->OpenOkCount);
    WriteRegDword(L"FastRpcOpenErrCount", Diag->OpenErrCount);
    WriteRegDword(L"FastRpcReadBytes", Diag->ReadBytes);
    WriteRegDword(L"FastRpcLastMethod", Diag->LastMethod);
    WriteRegDword(L"FastRpcLastResult", Diag->LastResult);
    if (Diag->Sensors[UKE_SENSOR_IDX_ACCEL].Present) {
        const UKE_SENSOR_DIAG *s = &Diag->Sensors[UKE_SENSOR_IDX_ACCEL];
        WriteDevDiag(Device, L"AccelSuidFound", s->SuidFound ? 1U : 0U);
        WriteDevDiag(Device, L"AccelSamples", s->SampleCount);
        WriteDevDiag(Device, L"LastAccelX_mG", (ULONG)(INT32)(s->LastVals[0] * 1000.0f));
        WriteDevDiag(Device, L"LastAccelY_mG", (ULONG)(INT32)(s->LastVals[1] * 1000.0f));
        WriteDevDiag(Device, L"LastAccelZ_mG", (ULONG)(INT32)(s->LastVals[2] * 1000.0f));
        WriteRegDword(L"AccelSuidFound", s->SuidFound ? 1U : 0U);
        WriteRegDword(L"AccelSamples", s->SampleCount);
        WriteRegDword(L"LastAccelX_mG", (DWORD)(INT32)(s->LastVals[0] * 1000.0f));
        WriteRegDword(L"LastAccelY_mG", (DWORD)(INT32)(s->LastVals[1] * 1000.0f));
        WriteRegDword(L"LastAccelZ_mG", (DWORD)(INT32)(s->LastVals[2] * 1000.0f));
    }
    if (Diag->Sensors[UKE_SENSOR_IDX_GYRO].Present) {
        const UKE_SENSOR_DIAG *s = &Diag->Sensors[UKE_SENSOR_IDX_GYRO];
        WriteDevDiag(Device, L"GyroSuidFound", s->SuidFound ? 1U : 0U);
        WriteDevDiag(Device, L"GyroSamples", s->SampleCount);
        WriteRegDword(L"GyroSuidFound", s->SuidFound ? 1U : 0U);
        WriteRegDword(L"GyroSamples", s->SampleCount);
    }
    if (Diag->Sensors[UKE_SENSOR_IDX_ALS].Present) {
        const UKE_SENSOR_DIAG *s = &Diag->Sensors[UKE_SENSOR_IDX_ALS];
        WriteDevDiag(Device, L"AlsSuidFound", s->SuidFound ? 1U : 0U);
        WriteDevDiag(Device, L"AlsSamples", s->SampleCount);
        WriteDevDiag(Device, L"LastLux_mLux", (ULONG)(INT32)(s->LastVals[0] * 1000.0f));
        WriteRegDword(L"AlsSuidFound", s->SuidFound ? 1U : 0U);
        WriteRegDword(L"AlsSamples", s->SampleCount);
        WriteRegDword(L"LastLux_mLux", (DWORD)(INT32)(s->LastVals[0] * 1000.0f));
    }
    if (Diag->Sensors[UKE_SENSOR_IDX_REAR_ALS].Present) {
        const UKE_SENSOR_DIAG *s = &Diag->Sensors[UKE_SENSOR_IDX_REAR_ALS];
        WriteRegDword(L"RearAlsSuidFound", s->SuidFound ? 1U : 0U);
        WriteRegDword(L"RearAlsSamples", s->SampleCount);
        WriteRegDword(L"LastRearLux_mLux", (DWORD)(INT32)(s->LastVals[0] * 1000.0f));
    }
    {
        HANDLE h;
        (void)CreateDirectoryW(L"C:\\ProgramData\\UKE", NULL);
        (void)CreateDirectoryW(L"C:\\ProgramData\\UKE\\uke_sensors", NULL);
        h = CreateFileW(L"C:\\ProgramData\\UKE\\uke_sensors\\status.txt", GENERIC_WRITE,
                        FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            char buf[768];
            DWORD bw = 0;
            const UKE_SENSOR_DIAG *front = &Diag->Sensors[UKE_SENSOR_IDX_ALS];
            const UKE_SENSOR_DIAG *rear = &Diag->Sensors[UKE_SENSOR_IDX_REAR_ALS];
            int n = _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "Ssc=%u(%u:%u) Err=%u FrpcAtt=%u Smmu=%u Stg=%u FErr=%u Reqs=%u OpenOk=%u OpenErr=%u RdB=%u LastM=%u LastR=%u\r\n"
                "Accel=%u(%u:%.3f,%.3f,%.3f) Gyro=%u(%u) Als=%u(%u:%.1f) RearAls=%u(%u:%.1f)\r\n"
                "Als name=%.63s suid=%016llx:%016llx n=%u status=%u; RearAls name=%.63s suid=%016llx:%016llx n=%u status=%u\r\n",
                Diag->SscFound ? 1U : 0U, Diag->SscNode, Diag->SscPort, Diag->LastError,
                Diag->FastRpcAttached, Diag->FastRpcSmmuOk, Diag->FastRpcStage, Diag->FastRpcLastErr,
                Diag->ReqCount, Diag->OpenOkCount, Diag->OpenErrCount,
                Diag->ReadBytes, Diag->LastMethod, Diag->LastResult,
                Diag->Sensors[0].SuidFound ? 1U : 0U, Diag->Sensors[0].SampleCount,
                Diag->Sensors[0].LastVals[0], Diag->Sensors[0].LastVals[1], Diag->Sensors[0].LastVals[2],
                Diag->Sensors[1].SuidFound ? 1U : 0U, Diag->Sensors[1].SampleCount,
                Diag->Sensors[2].SuidFound ? 1U : 0U, Diag->Sensors[2].SampleCount,
                Diag->Sensors[2].LastVals[0],
                Diag->Sensors[3].SuidFound ? 1U : 0U, Diag->Sensors[3].SampleCount,
                Diag->Sensors[3].LastVals[0],
                front->SscName, front->Suid.High, front->Suid.Low,
                front->SampleValueCount, front->SampleStatus,
                rear->SscName, rear->Suid.High, rear->Suid.Low,
                rear->SampleValueCount, rear->SampleStatus);
            if (n > 0) (void)WriteFile(h, buf, (DWORD)n, &bw, NULL);
            CloseHandle(h);
        }
    }
}

/* Producers publish only the fields they own. The publisher never holds this
 * lock while doing disk or registry I/O. */
static VOID QueueTelemetryLocked(_Inout_ PUKE_DEV_CTX Dev, _In_ BOOLEAN Urgent)
{
    Dev->TelemetryDirty = TRUE;
    if (Urgent && !Dev->TelemetryUrgent) {
        Dev->TelemetryUrgent = TRUE;
        SetEvent(Dev->TelemetryEvent);
    }
}

static VOID UpdateFastRpcTelemetry(_Inout_ PUKE_DEV_CTX Dev)
{
    UKE_SENSOR_TELEMETRY *diag = &Dev->Telemetry;
    BOOLEAN urgent;

    EnterCriticalSection(&Dev->TelemetryLock);
    urgent = diag->FastRpcAttached != Dev->FastRpcAttached || diag->FastRpcStage != Dev->FastRpcStage ||
             diag->FastRpcLastErr != Dev->FastRpcLastErr || diag->FastRpcSmmuOk != Dev->FastRpcSmmuOk;
    diag->FastRpcAttached = Dev->FastRpcAttached;
    diag->FastRpcSmmuOk = Dev->FastRpcSmmuOk;
    diag->FastRpcStage = Dev->FastRpcStage;
    diag->FastRpcLastErr = Dev->FastRpcLastErr;
    diag->ReqCount = Dev->FrpcSrv.ReqCount;
    diag->OpenOkCount = Dev->FrpcSrv.OpenOkCount;
    diag->OpenErrCount = Dev->FrpcSrv.OpenErrCount;
    diag->ReadBytes = Dev->FrpcSrv.ReadBytes;
    diag->LastMethod = Dev->FrpcSrv.LastMethod;
    diag->LastResult = Dev->FrpcSrv.LastResult;
    QueueTelemetryLocked(Dev, urgent);
    LeaveCriticalSection(&Dev->TelemetryLock);
}

static VOID UpdateTftpTelemetry(_Inout_ PUKE_DEV_CTX Dev)
{
    UKE_SENSOR_TELEMETRY *diag = &Dev->Telemetry;

    EnterCriticalSection(&Dev->TelemetryLock);
    diag->RrqCount = Dev->TftpSrv.RrqCount;
    diag->WrqCount = Dev->TftpSrv.WrqCount;
    diag->ErrCount = Dev->TftpSrv.ErrCount;
    diag->BytesSent = Dev->TftpSrv.BytesSent;
    diag->BytesRecvd = Dev->TftpSrv.BytesRecvd;
    QueueTelemetryLocked(Dev, FALSE);
    LeaveCriticalSection(&Dev->TelemetryLock);
}

static VOID UpdateSscTelemetry(_Inout_ PUKE_DEV_CTX Dev)
{
    UKE_SENSOR_TELEMETRY *diag = &Dev->Telemetry;
    BOOLEAN urgent;
    UINT32 i;

    EnterCriticalSection(&Dev->TelemetryLock);
    urgent = diag->SscFound != Dev->SscFound || diag->SscNode != Dev->SscNode ||
             diag->SscPort != Dev->SscPort || diag->LastError != Dev->LastError;
    diag->SscFound = Dev->SscFound;
    diag->SscNode = Dev->SscNode;
    diag->SscPort = Dev->SscPort;
    diag->LastError = Dev->LastError;
    for (i = 0U; i < UKE_SENSOR_COUNT; ++i) {
        const UKE_SENSOR_CTX *sensor = Dev->Sensors[i];
        UKE_SENSOR_DIAG *sample = &diag->Sensors[i];
        if (sensor != NULL) {
            urgent = urgent || sample->SuidFound != sensor->SuidFound ||
                memcmp(sample->SscName, sensor->SscName, sizeof(sample->SscName)) != 0;
            sample->Present = TRUE;
            sample->SuidFound = sensor->SuidFound;
            sample->Suid = sensor->Suid;
            sample->SampleCount = sensor->SampleCount;
            sample->SampleValueCount = sensor->SampleValueCount;
            sample->SampleStatus = sensor->SampleStatus;
            memcpy(sample->SscName, sensor->SscName, sizeof(sample->SscName));
            memcpy(sample->LastVals, sensor->LastVals, sizeof(sample->LastVals));
        }
    }
    QueueTelemetryLocked(Dev, urgent);
    LeaveCriticalSection(&Dev->TelemetryLock);
}

static DWORD WINAPI TelemetryWorkerThread(_In_ LPVOID Param)
{
    PUKE_DEV_CTX dev = (PUKE_DEV_CTX)Param;
    uint64_t nextCheckMs = 0U;

    for (;;) {
        UKE_SENSOR_TELEMETRY snapshot;
        BOOLEAN stopping, flush = FALSE;
        ULONGLONG now;

        EnterCriticalSection(&dev->TelemetryLock);
        stopping = dev->TelemetryStopping;
        if (UkeSensorTelemetryDue(&nextCheckMs, GetTickCount64(), dev->TelemetryUrgent || stopping)) {
            flush = dev->TelemetryDirty;
            if (flush) {
                snapshot = dev->Telemetry;
            }
            dev->TelemetryDirty = FALSE;
            dev->TelemetryUrgent = FALSE;
        }
        LeaveCriticalSection(&dev->TelemetryLock);
        if (flush) {
            FlushTelemetry(dev->Device, &snapshot);
        }
        if (stopping) {
            return 0;
        }
        now = GetTickCount64();
        (void)WaitForSingleObject(dev->TelemetryEvent, now < nextCheckMs ? (DWORD)(nextCheckMs - now) : 0U);
    }
}

/* =========================================================================
 * PROPVARIANT & Collection List Helpers (Zero external SensorsUtilsV2 dep)
 * ========================================================================= */

static VOID SetPropU32(_Out_ PSENSOR_VALUE_PAIR p, _In_ const PROPERTYKEY *k, _In_ ULONG v)
{
    p->Key = *k;
    PropVariantInit(&p->Value);
    p->Value.vt = VT_UI4;
    p->Value.ulVal = v;
}

static VOID SetPropF32(_Out_ PSENSOR_VALUE_PAIR p, _In_ const PROPERTYKEY *k, _In_ float v)
{
    p->Key = *k;
    PropVariantInit(&p->Value);
    p->Value.vt = VT_R4;
    p->Value.fltVal = v;
}

static VOID SetPropBool(_Out_ PSENSOR_VALUE_PAIR p, _In_ const PROPERTYKEY *k, _In_ BOOLEAN v)
{
    p->Key = *k;
    PropVariantInit(&p->Value);
    p->Value.vt = VT_BOOL;
    p->Value.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
}

static VOID SetPropFileTime(_Out_ PSENSOR_VALUE_PAIR p, _In_ const PROPERTYKEY *k, _In_ FILETIME ft)
{
    p->Key = *k;
    PropVariantInit(&p->Value);
    p->Value.vt = VT_FILETIME;
    p->Value.filetime = ft;
}

static VOID SetPropGuid(_Out_ PSENSOR_VALUE_PAIR p, _In_ const PROPERTYKEY *k, _In_ const GUID *g)
{
    p->Key = *k;
    PropVariantInit(&p->Value);
    p->Value.vt = VT_CLSID;
    p->Value.puuid = (CLSID *)g;
}

static VOID SetPropWstr(_Out_ PSENSOR_VALUE_PAIR p, _In_ const PROPERTYKEY *k, _In_ PCWSTR s)
{
    p->Key = *k;
    PropVariantInit(&p->Value);
    p->Value.vt = VT_LPWSTR;
    p->Value.pwszVal = (LPWSTR)s;
}

/* =========================================================================
 * ADSP QRTR Transport & SSC Service 400 Client Worker
 * ========================================================================= */

static BOOLEAN EnsureAdspOpen(_Inout_ PUKE_DEV_CTX Dev)
{
    if (Dev->AdspHandle != INVALID_HANDLE_VALUE && Dev->AdspHandle != NULL) {
        return TRUE;
    }
    Dev->AdspHandle = CreateFileW(
        UKE_ADSP_USER_PATH_W,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (Dev->AdspHandle == INVALID_HANDLE_VALUE) {
        Dev->LastError = GetLastError();
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN LookupSscService(_Inout_ PUKE_DEV_CTX Dev)
{
    UKE_ADSP_QRTR_LOOKUP_REQ req;
    UKE_ADSP_QRTR_LOOKUP_RSP rsp;
    DWORD br = 0;

    if (!EnsureAdspOpen(Dev)) {
        return FALSE;
    }
    req.Service  = UKE_SSC_QMI_SERVICE_ID;
    req.Instance = 0xFFFFFFFFU;
    RtlZeroMemory(&rsp, sizeof(rsp));
    if (!DeviceIoControl(Dev->AdspHandle, IOCTL_UKE_ADSP_QRTR_LOOKUP,
                         &req, sizeof(req), &rsp, sizeof(rsp), &br, NULL)) {
        Dev->LastError = GetLastError();
        return FALSE;
    }
    if (rsp.Found != 0U) {
        Dev->SscFound = TRUE;
        Dev->SscNode  = rsp.Node;
        Dev->SscPort  = rsp.Port;
        Dev->LastError = 0U;
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN SendSscPbRequest(_Inout_ PUKE_DEV_CTX Dev, _In_ const uint8_t *Pb, _In_ uint32_t PbLen)
{
    UKE_ADSP_QRTR_PACKET_IO io;
    uint32_t qmiLen;
    DWORD br = 0;

    if (!Dev->SscFound || !EnsureAdspOpen(Dev)) {
        return FALSE;
    }
    RtlZeroMemory(&io, sizeof(io));
    io.LocalPort  = UKE_SSC_LOCAL_QRTR_PORT;
    io.RemoteNode = Dev->SscNode;
    io.RemotePort = Dev->SscPort;
    io.TimeoutMs  = 1000U;
    qmiLen = UkeSscWrapQmiReq(++Dev->NextTxn, Pb, PbLen, 1U, io.Data, UKE_ADSP_MAX_IOCTL_PAYLOAD);
    if (qmiLen == 0U) {
        return FALSE;
    }
    io.Length = qmiLen;
    return DeviceIoControl(Dev->AdspHandle, IOCTL_UKE_ADSP_QRTR_SEND,
                           &io, sizeof(io), NULL, 0, &br, NULL) ? TRUE : FALSE;
}

static VOID FillSensorReport(
    _In_ UINT32 Index,
    _Inout_ PSENSOR_COLLECTION_LIST Report,
    _In_ FILETIME Timestamp,
    _In_reads_(3) const float Values[3]
)
{
    SetPropFileTime(&Report->List[0], &PKEY_SensorData_Timestamp, Timestamp);
    if (Index == UKE_SENSOR_IDX_ACCEL) {
        SetPropF32(&Report->List[1], &PKEY_SensorData_AccelerationX_Gs, Values[0]);
        SetPropF32(&Report->List[2], &PKEY_SensorData_AccelerationY_Gs, Values[1]);
        SetPropF32(&Report->List[3], &PKEY_SensorData_AccelerationZ_Gs, Values[2]);
        Report->Count = 4U;
    } else if (Index == UKE_SENSOR_IDX_GYRO) {
        SetPropF32(&Report->List[1], &PKEY_SensorData_AngularVelocityX_DegreesPerSecond, Values[0]);
        SetPropF32(&Report->List[2], &PKEY_SensorData_AngularVelocityY_DegreesPerSecond, Values[1]);
        SetPropF32(&Report->List[3], &PKEY_SensorData_AngularVelocityZ_DegreesPerSecond, Values[2]);
        Report->Count = 4U;
    } else {
        SetPropF32(&Report->List[1], &PKEY_SensorData_LightLevel_Lux, Values[0]);
        Report->Count = 2U;
    }
}

static VOID PushSensorSample(_Inout_ PUKE_SENSOR_CTX s, _In_ const UKE_SSC_SAMPLE *smp)
{
    __declspec(align(8)) BYTE buf[sizeof(SENSOR_COLLECTION_LIST) + 5U * sizeof(SENSOR_VALUE_PAIR)];
    PSENSOR_COLLECTION_LIST list = (PSENSOR_COLLECTION_LIST)buf;
    FILETIME ft;

    if (s->Index == UKE_SENSOR_IDX_ACCEL && smp->Count >= 3U) {
        UkeSscAccelMs2ToGs(smp->Values, s->LastVals);
    } else if (s->Index == UKE_SENSOR_IDX_GYRO && smp->Count >= 3U) {
        UkeSscGyroRadToDeg(smp->Values, s->LastVals);
    } else if ((s->Index == UKE_SENSOR_IDX_ALS || s->Index == UKE_SENSOR_IDX_REAR_ALS) && smp->Count >= 1U) {
        float lux = smp->Values[0];
        if (lux < 0.0f) lux = 0.0f;
        s->LastVals[0] = lux;
    } else {
        return;
    }

    s->SampleCount++;
    s->SampleValueCount = smp->Count;
    s->SampleStatus = smp->Status;
    if (InterlockedCompareExchange(&s->Started, 0, 0) != 0 && s->SensorObj != NULL) {
        GetSystemTimeAsFileTime(&ft);
        SENSOR_COLLECTION_LIST_INIT(list, sizeof(buf));
        FillSensorReport(s->Index, list, ft, s->LastVals);
        SensorsCxSensorDataReady(s->SensorObj, list);
    }
}

static VOID HandleSscIndication(_Inout_ PUKE_DEV_CTX Dev, _In_ const UKE_SSC_QMI_IND *ind)
{
    UKE_SSC_EVENT_LIST el;
    UINT32 i, k;
    BOOLEAN changed = FALSE;

    if (!UkeSscDecodeEvents(ind->PbPayload, ind->PbPayloadLen, &el)) {
        return;
    }

    for (i = 0U; i < el.Count; ++i) {
        const UKE_SSC_EVENT_ITEM *ev = &el.Events[i];
        if (ev->MsgId == UKE_SSC_PB_MSG_SUID_EVT && ev->Payload != NULL) {
            UKE_SSC_SUID_LIST sl;
            if (UkeSscDecodeSuidEvent(ev->Payload, ev->PayloadLen, &sl) && sl.Count > 0U) {
                UKE_SSC_SUID bound[UKE_SENSOR_COUNT];
                UINT32 boundCount = 0U;
                for (k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                    PUKE_SENSOR_CTX s = Dev->Sensors[k];
                    if (s != NULL && s->SuidFound) {
                        bound[boundCount++] = s->Suid;
                    }
                }
                for (k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                    PUKE_SENSOR_CTX s = Dev->Sensors[k];
                    if (s != NULL && !s->SuidFound && strcmp(s->SscDataType, sl.DataType) == 0 &&
                        UkeSscPickUnboundSuid(&sl, bound, boundCount, &s->Suid)) {
                        bound[boundCount++] = s->Suid;
                        s->SuidFound = TRUE;
                        changed = TRUE;
                        if (s->IsOnChange) {
                            UINT8 pb[UKE_SSC_MAX_PB_REQ];
                            UINT32 bytes = UkeSscEncodeAttrReq(s->Suid, pb, sizeof(pb));
                            if (bytes > 0U) {
                                (void)SendSscPbRequest(Dev, pb, bytes);
                            }
                        }
                    }
                }
            }
        } else if (ev->MsgId == UKE_SSC_PB_MSG_ATTR_EVT && ev->Payload != NULL) {
            UKE_SSC_ATTRS attrs;
            if (UkeSscDecodeAttrEvent(ev->Payload, ev->PayloadLen, &attrs) && attrs.Name[0] != '\0') {
                for (k = UKE_SENSOR_IDX_ALS; k < UKE_SENSOR_COUNT; ++k) {
                    PUKE_SENSOR_CTX s = Dev->Sensors[k];
                    if (s != NULL && s->SuidFound && s->Suid.Low == el.Suid.Low && s->Suid.High == el.Suid.High) {
                        memcpy(s->SscName, attrs.Name, sizeof(s->SscName));
                        changed = TRUE;
                    }
                }
            }
        } else if (ev->MsgId == UKE_SSC_PB_MSG_STD_SENSOR_EVT && ev->Payload != NULL) {
            UKE_SSC_SAMPLE smp;
            if (UkeSscDecodeStdSample(ev->Payload, ev->PayloadLen, &smp)) {
                for (k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                    PUKE_SENSOR_CTX s = Dev->Sensors[k];
                    if (s != NULL && s->SuidFound &&
                        s->Suid.Low == el.Suid.Low && s->Suid.High == el.Suid.High) {
                        PushSensorSample(s, &smp);
                        changed = TRUE;
                    }
                }
            }
        }
    }
    if (changed) {
        UpdateSscTelemetry(Dev);
    }
}

/* Enforce the requested poll interval only on failure. A disconnected ADSP
 * can reject RECV immediately; a normal empty receive already waited. */
static BOOL ReceiveQrtr(_In_ HANDLE Adsp, _In_ HANDLE StopEvent,
                        _In_ UKE_ADSP_QRTR_PACKET_IO *Req, _Out_ UKE_ADSP_QRTR_PACKET_IO *Rsp)
{
    DWORD bytes = 0;
    DWORD intervalMs = Req->TimeoutMs;
    ULONGLONG started = GetTickCount64();
    ULONGLONG elapsed;

    if (DeviceIoControl(Adsp, IOCTL_UKE_ADSP_QRTR_RECV, Req, sizeof(*Req), Rsp, sizeof(*Rsp), &bytes, NULL)) {
        return TRUE;
    }
    DWORD error = GetLastError();
    elapsed = GetTickCount64() - started;
    if (intervalMs != INFINITE && elapsed < intervalMs) {
        (void)WaitForSingleObject(StopEvent, intervalMs - (DWORD)elapsed);
    }
    SetLastError(error);
    return FALSE;
}

static BOOL AdspTransportLost(DWORD Error)
{
    return Error == ERROR_DEVICE_NOT_CONNECTED || Error == ERROR_NOT_READY ||
           Error == ERROR_GEN_FAILURE || Error == ERROR_INVALID_HANDLE ||
           Error == ERROR_IO_DEVICE;
}

static DWORD WINAPI SscWorkerThread(_In_ LPVOID Param)
{
    PUKE_DEV_CTX dev = (PUKE_DEV_CTX)Param;
    HANDLE events[] = {dev->StopEvent, dev->WakeEvent};
    ULONGLONG lastLookupTick = 0ULL;
    UKE_ADSP_QRTR_PACKET_IO *rxReq = (UKE_ADSP_QRTR_PACKET_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rxReq));
    UKE_ADSP_QRTR_PACKET_IO *rxRsp = (UKE_ADSP_QRTR_PACKET_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rxRsp));

    if (rxReq == NULL || rxRsp == NULL) {
        if (rxReq != NULL) HeapFree(GetProcessHeap(), 0, rxReq);
        if (rxRsp != NULL) HeapFree(GetProcessHeap(), 0, rxRsp);
        return 1;
    }

    while (WaitForSingleObject(dev->StopEvent, 0) != WAIT_OBJECT_0) {
        BOOLEAN wanted = FALSE;
        for (UINT32 k = 0U; k < UKE_SENSOR_COUNT; ++k) {
            PUKE_SENSOR_CTX sensor = dev->Sensors[k];
            if (sensor != NULL && (sensor->Started || sensor->StreamActive)) {
                wanted = TRUE;
                break;
            }
        }
        if (!wanted) {
            lastLookupTick = 0ULL;
            (void)WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE);
            continue;
        }
        if (!dev->SscFound) {
            BOOLEAN found = LookupSscService(dev);
            UpdateSscTelemetry(dev);
            if (!found) {
                WaitForSingleObject(dev->StopEvent, 1000);
                continue;
            }
        }

        /* Periodically retry SUID lookup for any sensor not yet discovered (e.g. while sns_registry loads via TFTP) */
        {
            ULONGLONG nowTick = GetTickCount64();
            BOOLEAN needLookup = FALSE;
            UINT32 k;
            for (k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                if (dev->Sensors[k] != NULL && dev->Sensors[k]->Started && !dev->Sensors[k]->SuidFound) {
                    needLookup = TRUE;
                    break;
                }
            }
            if (needLookup && (lastLookupTick == 0ULL || (nowTick - lastLookupTick) >= 3000ULL)) {
                uint8_t pb[UKE_SSC_MAX_PB_REQ];
                for (k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                    if (dev->Sensors[k] != NULL && dev->Sensors[k]->Started && !dev->Sensors[k]->SuidFound) {
                        uint32_t pbLen = UkeSscEncodeLookupReq(dev->Sensors[k]->SscDataType, pb, sizeof(pb));
                        if (pbLen > 0U) {
                            (void)SendSscPbRequest(dev, pb, pbLen);
                        }
                    }
                }
                lastLookupTick = nowTick;
            }
        }

        /* Reconcile requested stream start/stop state with ADSP SSC */
        {
            UINT32 k;
            uint8_t pb[UKE_SSC_MAX_PB_REQ];
            for (k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                PUKE_SENSOR_CTX s = dev->Sensors[k];
                BOOLEAN wantRun;
                if (s == NULL || !s->SuidFound) {
                    continue;
                }
                wantRun = (InterlockedCompareExchange(&s->Started, 0, 0) != 0);
                if (wantRun && !s->StreamActive) {
                    uint32_t pbLen;
                    if (s->IsOnChange) {
                        pbLen = UkeSscEncodeOnChangeReq(s->Suid, pb, sizeof(pb));
                    } else {
                        float hz = (s->IntervalMs > 0U) ? (1000.0f / (float)s->IntervalMs) : 25.0f;
                        if (hz < 5.0f) hz = 5.0f;
                        if (hz > 50.0f) hz = 50.0f;
                        pbLen = UkeSscEncodeStreamReq(s->Suid, hz, pb, sizeof(pb));
                    }
                    if (pbLen > 0U && SendSscPbRequest(dev, pb, pbLen)) {
                        s->StreamActive = TRUE;
                    }
                } else if (!wantRun && s->StreamActive) {
                    uint32_t pbLen = UkeSscEncodeDisableReq(s->Suid, pb, sizeof(pb));
                    if (pbLen > 0U) {
                        (void)SendSscPbRequest(dev, pb, pbLen);
                    }
                    s->StreamActive = FALSE;
                }
            }
        }

        /* Poll QRTR RX on local port */
        {
            RtlZeroMemory(rxReq, sizeof(*rxReq));
            rxReq->LocalPort = UKE_SSC_LOCAL_QRTR_PORT;
            rxReq->TimeoutMs = 100U;
            if (ReceiveQrtr(dev->AdspHandle, dev->StopEvent, rxReq, rxRsp)) {
                if (rxRsp->Length < 7U) continue;
                UKE_SSC_QMI_RSP qrsp;
                UKE_SSC_QMI_IND qind;
                if (UkeSscParseQmiRsp(rxRsp->Data, rxRsp->Length, &qrsp)) {
                    if (qrsp.HasClientId) {
                        dev->SscClientId = qrsp.ClientId;
                    }
                } else if (UkeSscParseQmiInd(rxRsp->Data, rxRsp->Length, &qind)) {
                    HandleSscIndication(dev, &qind);
                }
            } else if (AdspTransportLost(GetLastError())) {
                CloseHandle(dev->AdspHandle);
                dev->AdspHandle = INVALID_HANDLE_VALUE;
                dev->SscFound = FALSE;
                dev->SscClientId = 0U;
                for (UINT32 k = 0U; k < UKE_SENSOR_COUNT; ++k) {
                    if (dev->Sensors[k] != NULL) {
                        dev->Sensors[k]->StreamActive = FALSE;
                        dev->Sensors[k]->SuidFound = FALSE;
                    }
                }
                lastLookupTick = 0ULL;
            }
        }
    }

    /* Best-effort SSC disable for any active streams while we exclusively own AdspHandle. */
    if (dev->AdspHandle != INVALID_HANDLE_VALUE && dev->AdspHandle != NULL && dev->SscFound) {
        for (UINT32 k = 0U; k < UKE_SENSOR_COUNT; ++k) {
            PUKE_SENSOR_CTX s = dev->Sensors[k];
            if (s != NULL && s->StreamActive && s->SuidFound) {
                uint8_t pb[64];
                uint32_t pbLen = UkeSscEncodeDisableReq(s->Suid, pb, sizeof(pb));
                if (pbLen > 0U) {
                    (void)SendSscPbRequest(dev, pb, pbLen);
                }
                s->StreamActive = FALSE;
            }
        }
    }

    HeapFree(GetProcessHeap(), 0, rxReq);
    HeapFree(GetProcessHeap(), 0, rxRsp);
    return 0;
}

/* =========================================================================
 * QRTR TFTP Server Thread (Service 4096 / tqftpserv for ADSP sns_registry)
 * ========================================================================= */

static VOID EnsureParentDirsW(_In_ PCWSTR FullPath)
{
    WCHAR tmp[MAX_PATH];
    size_t len = wcslen(FullPath);
    size_t i;
    if (len >= MAX_PATH) {
        return;
    }
    memcpy(tmp, FullPath, (len + 1U) * sizeof(WCHAR));
    for (i = 3U; i < len; ++i) {
        if (tmp[i] == L'\\') {
            tmp[i] = L'\0';
            (void)CreateDirectoryW(tmp, NULL);
            tmp[i] = L'\\';
        }
    }
}

static BOOLEAN AppendRelPathW(_Out_writes_(Cap) WCHAR *Dst, _In_ size_t Cap, _In_ PCWSTR Base, _In_ const char *Rel)
{
    WCHAR raw[MAX_PATH];
    WCHAR canonBase[MAX_PATH];
    WCHAR canonDst[MAX_PATH];
    DWORD baseLen, dstLen;
    size_t pos = 0U;
    size_t blen = wcslen(Base);

    if (Rel == NULL || blen == 0U || blen + 2U >= ARRAYSIZE(raw)) {
        return FALSE;
    }
    if (*Rel != '\0' && !UkeTftpSanitizePath(Rel)) {
        return FALSE;
    }

    memcpy(raw, Base, blen * sizeof(WCHAR));
    pos = blen;
    if (*Rel == '/') {
        Rel++;
    }
    if (*Rel != '\0') {
        if (pos > 0U && raw[pos - 1U] != L'\\') {
            raw[pos++] = L'\\';
        }
        while (*Rel != '\0') {
            if (pos + 2U >= ARRAYSIZE(raw)) {
                return FALSE;
            }
            raw[pos++] = (*Rel == '/') ? L'\\' : (WCHAR)(unsigned char)(*Rel);
            Rel++;
        }
        while (pos > blen && raw[pos - 1U] == L'\\') {
            pos--;
        }
    }
    raw[pos] = L'\0';

    baseLen = GetFullPathNameW(Base, ARRAYSIZE(canonBase), canonBase, NULL);
    dstLen  = GetFullPathNameW(raw, ARRAYSIZE(canonDst), canonDst, NULL);
    if (baseLen == 0U || baseLen >= ARRAYSIZE(canonBase) ||
        dstLen == 0U || dstLen >= ARRAYSIZE(canonDst)) {
        return FALSE;
    }
    while (baseLen > 3U && canonBase[baseLen - 1U] == L'\\') {
        canonBase[--baseLen] = L'\0';
    }
    if (dstLen < baseLen || _wcsnicmp(canonDst, canonBase, baseLen) != 0) {
        return FALSE;
    }
    if (dstLen > baseLen && canonDst[baseLen] != L'\\') {
        return FALSE;
    }
    if ((size_t)dstLen + 1U > Cap) {
        return FALSE;
    }
    memcpy(Dst, canonDst, ((size_t)dstLen + 1U) * sizeof(WCHAR));
    return TRUE;
}

static BOOLEAN ResolveTftpPathW(_In_ const char *ReqPath, _In_ BOOLEAN IsWrite, _Out_writes_(Cap) WCHAR *OutPath, _In_ size_t Cap)
{
    static const char *const roPrefixes[] = {
        "/readonly/vendor/etc/sensors/",
        "/readonly/odm/etc/sensors/",
        "/readonly/etc/sensors/",
        "/vendor/etc/sensors/",
        "/odm/etc/sensors/"
    };
    static const char *const fwPrefixes[] = {
        "/readonly/firmware/image/",
        "/readonly/vendor/firmware_mnt/image/",
        "/readonly/vendor/firmware/",
        "/readonly/firmware/"
    };
    const char *rwPrefix = "/readwrite/";
    const char *roGeneric = "/readonly/";
    size_t i;

    if (IsWrite) {
        const char *rel = ReqPath;
        if (strncmp(ReqPath, rwPrefix, strlen(rwPrefix)) == 0) {
            rel = ReqPath + strlen(rwPrefix);
        } else {
            return FALSE;
        }
        return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readwrite", rel);
    }

    if (strncmp(ReqPath, rwPrefix, strlen(rwPrefix)) == 0) {
        return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readwrite", ReqPath + strlen(rwPrefix));
    }

    for (i = 0U; i < (sizeof(roPrefixes) / sizeof(roPrefixes[0])); ++i) {
        size_t plen = strlen(roPrefixes[i]);
        if (strncmp(ReqPath, roPrefixes[i], plen) == 0) {
            return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly\\etc\\sensors", ReqPath + plen);
        }
    }

    for (i = 0U; i < (sizeof(fwPrefixes) / sizeof(fwPrefixes[0])); ++i) {
        size_t plen = strlen(fwPrefixes[i]);
        if (strncmp(ReqPath, fwPrefixes[i], plen) == 0) {
            if (AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly\\firmware", ReqPath + plen) &&
                GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
                return TRUE;
            }
            return AppendRelPathW(OutPath, Cap, UKE_ADSP_FW_FALLBACK_W, ReqPath + plen);
        }
    }

    if (strncmp(ReqPath, roGeneric, strlen(roGeneric)) == 0) {
        return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly", ReqPath + strlen(roGeneric));
    }
    return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly", ReqPath);
}

static void *TftpOpenRead(void *UserCtx, const char *Path, uint32_t *OutFileSize)
{
    WCHAR winPath[MAX_PATH];
    HANDLE h;
    LARGE_INTEGER sz;
    UNREFERENCED_PARAMETER(UserCtx);

    if (Path == NULL || !UkeTftpSanitizePath(Path) || Path[strlen(Path) - 1U] == '/') {
        return NULL;
    }
    if (!ResolveTftpPathW(Path, FALSE, winPath, MAX_PATH)) {
        return NULL;
    }
    h = CreateFileW(winPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    if (OutFileSize != NULL) {
        sz.QuadPart = 0LL;
        if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 0LL && sz.QuadPart <= 0xFFFFFFFFLL) {
            *OutFileSize = (uint32_t)sz.QuadPart;
        } else {
            *OutFileSize = 0U;
        }
    }
    return (void *)h;
}

static void *TftpOpenWrite(void *UserCtx, const char *Path)
{
    WCHAR winPath[MAX_PATH];
    HANDLE h;
    UNREFERENCED_PARAMETER(UserCtx);

    if (Path == NULL || !UkeTftpSanitizePath(Path) || Path[strlen(Path) - 1U] == '/') {
        return NULL;
    }
    if (!ResolveTftpPathW(Path, TRUE, winPath, MAX_PATH)) {
        return NULL;
    }
    h = CreateFileW(winPath, GENERIC_WRITE, FILE_SHARE_READ,
                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND) {
        EnsureParentDirsW(winPath);
        h = CreateFileW(winPath, GENERIC_WRITE, FILE_SHARE_READ,
                        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    return (h == INVALID_HANDLE_VALUE) ? NULL : (void *)h;
}

static int32_t TftpReadAt(void *UserCtx, void *FileHandle, uint32_t Offset, uint8_t *Buf, uint32_t Len)
{
    LARGE_INTEGER li;
    DWORD br = 0;
    UNREFERENCED_PARAMETER(UserCtx);

    li.QuadPart = (LONGLONG)Offset;
    if (!SetFilePointerEx((HANDLE)FileHandle, li, NULL, FILE_BEGIN)) {
        return -1;
    }
    if (!ReadFile((HANDLE)FileHandle, Buf, Len, &br, NULL)) {
        return -1;
    }
    return (int32_t)br;
}

static int32_t TftpWriteSeq(void *UserCtx, void *FileHandle, const uint8_t *Buf, uint32_t Len)
{
    DWORD bw = 0;
    UNREFERENCED_PARAMETER(UserCtx);

    if (!WriteFile((HANDLE)FileHandle, Buf, Len, &bw, NULL) || bw != Len) {
        return -1;
    }
    return (int32_t)bw;
}

static void TftpCloseFile(void *UserCtx, void *FileHandle)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (FileHandle != NULL) {
        CloseHandle((HANDLE)FileHandle);
    }
}

static int TftpSendPacket(
    void *UserCtx,
    uint32_t LocalPort,
    uint32_t RemoteNode,
    uint32_t RemotePort,
    const uint8_t *Data,
    uint32_t Len
)
{
    PUKE_DEV_CTX dev = (PUKE_DEV_CTX)UserCtx;
    UKE_ADSP_QRTR_PACKET_IO *io;
    DWORD br = 0;
    BOOL ok;

    if (dev->TftpAdspHandle == INVALID_HANDLE_VALUE || dev->TftpAdspHandle == NULL ||
        Len == 0U || Len > UKE_ADSP_MAX_IOCTL_PAYLOAD) {
        return -1;
    }
    io = (UKE_ADSP_QRTR_PACKET_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*io));
    if (io == NULL) {
        return -1;
    }
    io->LocalPort  = LocalPort;
    io->RemoteNode = RemoteNode;
    io->RemotePort = RemotePort;
    io->TimeoutMs  = 1000U;
    io->Length     = Len;
    memcpy(io->Data, Data, Len);
    ok = DeviceIoControl(dev->TftpAdspHandle, IOCTL_UKE_ADSP_QRTR_SEND,
                         io, sizeof(*io), NULL, 0, &br, NULL);
    HeapFree(GetProcessHeap(), 0, io);
    return ok ? 0 : -1;
}

static void TftpLogEvent(void *UserCtx, const char *Tag, const char *Path, uint32_t Code)
{
    HANDLE h;
    char line[384];
    int n;
    DWORD bw = 0;
    UNREFERENCED_PARAMETER(UserCtx);

    (void)CreateDirectoryW(UKE_TFTP_ROOT_DIR_W, NULL);
    h = CreateFileW(UKE_TFTP_ROOT_DIR_W L"\\tftp.log", FILE_APPEND_DATA,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%s %s code=%u\r\n", Tag, Path, Code);
    if (n > 0) {
        (void)WriteFile(h, line, (DWORD)n, &bw, NULL);
    }
    CloseHandle(h);
}

static DWORD WINAPI TftpWorkerThread(_In_ LPVOID Param)
{
    PUKE_DEV_CTX dev = (PUKE_DEV_CTX)Param;
    UKE_TFTP_OPS ops;
    UKE_ADSP_QRTR_PACKET_IO *rxReq = (UKE_ADSP_QRTR_PACKET_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rxReq));
    UKE_ADSP_QRTR_PACKET_IO *rxRsp = (UKE_ADSP_QRTR_PACKET_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rxRsp));
    BOOLEAN announced = FALSE;

    if (rxReq == NULL || rxRsp == NULL) {
        if (rxReq != NULL) HeapFree(GetProcessHeap(), 0, rxReq);
        if (rxRsp != NULL) HeapFree(GetProcessHeap(), 0, rxRsp);
        return 1;
    }

    RtlZeroMemory(&ops, sizeof(ops));
    ops.OpenRead   = TftpOpenRead;
    ops.OpenWrite  = TftpOpenWrite;
    ops.ReadAt     = TftpReadAt;
    ops.WriteSeq   = TftpWriteSeq;
    ops.CloseFile  = TftpCloseFile;
    ops.SendPacket = TftpSendPacket;
    ops.LogEvent   = g_DebugFileLogs ? TftpLogEvent : NULL;
    ops.UserCtx    = dev;
    UkeTftpInit(&dev->TftpSrv, UKE_TFTP_LOCAL_QRTR_PORT, &ops);

    while (WaitForSingleObject(dev->StopEvent, 0) != WAIT_OBJECT_0) {
        if (dev->TftpAdspHandle == INVALID_HANDLE_VALUE || dev->TftpAdspHandle == NULL) {
            dev->TftpAdspHandle = CreateFileW(
                UKE_ADSP_USER_PATH_W, GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL
            );
            if (dev->TftpAdspHandle == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(dev->StopEvent, 500);
                continue;
            }
            announced = FALSE;
        }

        if (!announced) {
            DWORD br = 0;
            if (DeviceIoControl(dev->TftpAdspHandle, IOCTL_UKE_ADSP_QRTR_ANNOUNCE_TFTP,
                                NULL, 0, NULL, 0, &br, NULL)) {
                announced = TRUE;
            }
        }

        {
            RtlZeroMemory(rxReq, sizeof(*rxReq));
            rxReq->LocalPort = UKE_TFTP_LOCAL_QRTR_PORT;
            rxReq->TimeoutMs = announced ? INFINITE : 500U;
            if (ReceiveQrtr(dev->TftpAdspHandle, dev->StopEvent, rxReq, rxRsp)) {
                if (rxRsp->Length >= 2U) {
                    UkeTftpHandlePacket(&dev->TftpSrv, rxRsp->LocalPort, rxRsp->RemoteNode,
                                        rxRsp->RemotePort, rxRsp->Data, rxRsp->Length);
                    UpdateTftpTelemetry(dev);
                }
            } else if (AdspTransportLost(GetLastError())) {
                UkeTftpCleanup(&dev->TftpSrv);
                CloseHandle(dev->TftpAdspHandle);
                dev->TftpAdspHandle = INVALID_HANDLE_VALUE;
                (void)WaitForSingleObject(dev->StopEvent, 500U);
            }
        }
    }

    UkeTftpCleanup(&dev->TftpSrv);
    if (dev->TftpAdspHandle != INVALID_HANDLE_VALUE && dev->TftpAdspHandle != NULL) {
        CloseHandle(dev->TftpAdspHandle);
        dev->TftpAdspHandle = INVALID_HANDLE_VALUE;
    }
    HeapFree(GetProcessHeap(), 0, rxReq);
    HeapFree(GetProcessHeap(), 0, rxRsp);
    return 0;
}

/* =========================================================================
 * FastRPC sensorspd Reverse-RPC Listener Thread (adsp_listener + apps_std)
 * ========================================================================= */

typedef struct _UKE_WIN_DIR_ITER {
    HANDLE           FindHandle;
    WIN32_FIND_DATAW FindData;
    BOOLEAN          HasCurrent;
} UKE_WIN_DIR_ITER;

static BOOLEAN FrpcResolvePathW(
    _In_opt_ const char *EnvName,
    _In_ const char *ReqPath,
    _In_ BOOLEAN IsWrite,
    _Out_writes_(Cap) WCHAR *OutPath,
    _In_ size_t Cap
)
{
    static const char *const sensorPrefixes[] = {
        "/system/vendor/etc/sensors/",
        "/vendor/etc/sensors/",
        "/odm/etc/sensors/",
        "/etc/sensors/",
        "/readonly/vendor/etc/sensors/",
        "/readonly/odm/etc/sensors/",
        "/readonly/etc/sensors/"
    };
    static const char *const rwPrefixes[] = {
        "/mnt/vendor/persist/sensors/",
        "/persist/sensors/",
        "/data/vendor/sensors/",
        "/readwrite/"
    };
    static const char *const dspPrefixes[] = {
        "/vendor/dsp/",
        "/vendor/lib/rfsa/adsp/",
        "/vendor/lib/rfsa/",
        "/usr/lib/qcom/adsp/",
        "/readonly/firmware/image/",
        "/readonly/firmware/"
    };
    size_t i;

    if (ReqPath == NULL || *ReqPath == '\0') {
        return FALSE;
    }
    if (strcmp(ReqPath, "/") == 0) {
        if (wcslen(UKE_TFTP_ROOT_DIR_W) + 1U >= Cap) return FALSE;
        wcscpy_s(OutPath, Cap, UKE_TFTP_ROOT_DIR_W);
        return TRUE;
    }
    if (!UkeTftpSanitizePath(ReqPath)) {
        return FALSE;
    }

    for (i = 0U; i < (sizeof(rwPrefixes) / sizeof(rwPrefixes[0])); ++i) {
        size_t plen = strlen(rwPrefixes[i]);
        if (strncmp(ReqPath, rwPrefixes[i], plen) == 0) {
            return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readwrite", ReqPath + plen);
        }
    }
    if (IsWrite) {
        const char *rel = (*ReqPath == '/') ? (ReqPath + 1U) : ReqPath;
        return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readwrite", rel);
    }

    for (i = 0U; i < (sizeof(sensorPrefixes) / sizeof(sensorPrefixes[0])); ++i) {
        size_t plen = strlen(sensorPrefixes[i]);
        if (strncmp(ReqPath, sensorPrefixes[i], plen) == 0) {
            return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly\\etc\\sensors", ReqPath + plen);
        }
    }

    for (i = 0U; i < (sizeof(dspPrefixes) / sizeof(dspPrefixes[0])); ++i) {
        size_t plen = strlen(dspPrefixes[i]);
        if (strncmp(ReqPath, dspPrefixes[i], plen) == 0) {
            if (AppendRelPathW(OutPath, Cap, UKE_ADSP_FW_FALLBACK_W, ReqPath + plen) &&
                GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
                return TRUE;
            }
            return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly\\etc\\sensors", ReqPath + plen);
        }
    }

    if (EnvName != NULL && strcmp(EnvName, "ADSP_LIBRARY_PATH") == 0) {
        if (AppendRelPathW(OutPath, Cap, UKE_ADSP_FW_FALLBACK_W, ReqPath) &&
            GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
            return TRUE;
        }
    }

    /* Try sensors readonly first (root and config/ for bare json.lst / *.json), then readwrite, then ADSP firmware */
    if (AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly\\etc\\sensors", ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
        return TRUE;
    }
    if (AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly\\etc\\sensors\\config", ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
        return TRUE;
    }
    if (AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readwrite", ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
        return TRUE;
    }
    if (AppendRelPathW(OutPath, Cap, UKE_ADSP_FW_FALLBACK_W, ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
        return TRUE;
    }
    return AppendRelPathW(OutPath, Cap, UKE_TFTP_ROOT_DIR_W L"\\readonly", ReqPath);
}

static void FrpcLogCall(void *UserCtx, const char *Tag, const char *Path, uint32_t Code);

/* Log a resolved Windows path plus a Win32 status into the FastRPC debug log. */
static void FrpcLogWinPath(void *UserCtx, const char *Tag, const WCHAR *WinPath, uint32_t Code)
{
    char ansi[MAX_PATH * 2];
    int n;

    if (!g_DebugFileLogs) {
        return;
    }
    n = WideCharToMultiByte(CP_ACP, 0, WinPath, -1, ansi, (int)sizeof(ansi), NULL, NULL);
    if (n <= 0) {
        ansi[0] = '?';
        ansi[1] = '\0';
    }
    FrpcLogCall(UserCtx, Tag, ansi, Code);
}

static void *FrpcOpenFile(void *UserCtx, const char *Env, const char *Path, const char *Mode)
{
    WCHAR winPath[MAX_PATH];
    char probePath[MAX_PATH];
    const char *resolvePath = Path;
    BOOLEAN isWrite = (Mode != NULL && (Mode[0] == 'w' || Mode[0] == 'a' || strchr(Mode, '+') != NULL)) ? TRUE : FALSE;
    BOOLEAN dirProbe = FALSE;
    size_t pathLen;
    HANDLE h;
    BY_HANDLE_FILE_INFORMATION info;

    if (Path == NULL || !UkeTftpSanitizePath(Path) || Path[strlen(Path) - 1U] == '/') {
        return NULL;
    }

    /*
     * apps_std directory probe: the ADSP opens "<dir>/DIR" to ask whether <dir>
     * exists. Treating it as a regular file makes every probe fail with ENOSUCH,
     * and the ADSP sensor registry then gives up on its persist directory.
     */
    pathLen = strlen(Path);
    if (pathLen >= 4U && _stricmp(Path + pathLen - 4U, "/DIR") == 0) {
        if (pathLen >= sizeof(probePath)) {
            return NULL;
        }
        if (pathLen == 4U) {
            strcpy_s(probePath, sizeof(probePath), "/");
        } else {
            memcpy(probePath, Path, pathLen - 4U);
            probePath[pathLen - 4U] = '\0';
        }
        resolvePath = probePath;
        dirProbe = TRUE;
    }

    /* Resolve the real directory, so candidate selection never depends on a
     * synthetic DIR marker existing under a read-only search root. */
    if (!FrpcResolvePathW(Env, resolvePath, isWrite, winPath, MAX_PATH)) {
        FrpcLogCall(UserCtx, "FOPEN_RESOLVE_FAIL", Path, 0U);
        return NULL;
    }
    FrpcLogWinPath(UserCtx, "FOPEN_PATH", winPath, 0U);

    if (dirProbe) {
        h = CreateFileW(winPath, GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            FrpcLogWinPath(UserCtx, "FOPEN_DIRPROBE_ERR", winPath, (uint32_t)GetLastError());
            return NULL;
        }
        if (!GetFileInformationByHandle(h, &info)) {
            DWORD error = GetLastError();
            FrpcLogWinPath(UserCtx, "FOPEN_DIRPROBE_ERR", winPath, (uint32_t)error);
            CloseHandle(h);
            return NULL;
        }
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
            DWORD error = ERROR_DIRECTORY;
            FrpcLogWinPath(UserCtx, "FOPEN_DIRPROBE_ERR", winPath, (uint32_t)error);
            CloseHandle(h);
            return NULL;
        }
        FrpcLogWinPath(UserCtx, "FOPEN_DIRPROBE_OK", winPath, 0U);
        return (void *)h;
    }

    if (isWrite) {
        DWORD disp = (Mode != NULL && Mode[0] == 'a') ? OPEN_ALWAYS : CREATE_ALWAYS;
        h = CreateFileW(winPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, disp, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND) {
            EnsureParentDirsW(winPath);
            h = CreateFileW(winPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, disp, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        }
        if (h != INVALID_HANDLE_VALUE && Mode != NULL && Mode[0] == 'a') {
            LARGE_INTEGER z = { 0 };
            (void)SetFilePointerEx(h, z, NULL, FILE_END);
        }
    } else {
        h = CreateFileW(winPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) {
        FrpcLogWinPath(UserCtx, "FOPEN_CREATE_ERR", winPath, (uint32_t)GetLastError());
        return NULL;
    }
    return (void *)h;
}

static int32_t FrpcReadFile(void *UserCtx, void *Fh, uint8_t *Buf, uint32_t Len)
{
    DWORD br = 0;
    UNREFERENCED_PARAMETER(UserCtx);
    if (!ReadFile((HANDLE)Fh, Buf, Len, &br, NULL)) return -1;
    return (int32_t)br;
}

static int32_t FrpcWriteFile(void *UserCtx, void *Fh, const uint8_t *Buf, uint32_t Len)
{
    DWORD bw = 0;
    UNREFERENCED_PARAMETER(UserCtx);
    if (!WriteFile((HANDLE)Fh, Buf, Len, &bw, NULL)) return -1;
    return (int32_t)bw;
}

static int64_t FrpcSeekFile(void *UserCtx, void *Fh, int64_t Offset, int Whence)
{
    LARGE_INTEGER li, outPos;
    DWORD method = (Whence == 1) ? FILE_CURRENT : ((Whence == 2) ? FILE_END : FILE_BEGIN);
    UNREFERENCED_PARAMETER(UserCtx);
    li.QuadPart = (LONGLONG)Offset;
    if (!SetFilePointerEx((HANDLE)Fh, li, &outPos, method)) return -1;
    return (int64_t)outPos.QuadPart;
}

static int64_t FrpcTellFile(void *UserCtx, void *Fh)
{
    LARGE_INTEGER z = { 0 }, outPos;
    UNREFERENCED_PARAMETER(UserCtx);
    if (!SetFilePointerEx((HANDLE)Fh, z, &outPos, FILE_CURRENT)) return -1;
    return (int64_t)outPos.QuadPart;
}

static int64_t FrpcFileLen(void *UserCtx, void *Fh)
{
    LARGE_INTEGER sz = { 0 };
    UNREFERENCED_PARAMETER(UserCtx);
    if (!GetFileSizeEx((HANDLE)Fh, &sz)) return -1;
    return (int64_t)sz.QuadPart;
}

static void FrpcCloseFile(void *UserCtx, void *Fh)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Fh != NULL) CloseHandle((HANDLE)Fh);
}

static void *FrpcOpenDir(void *UserCtx, const char *Path)
{
    WCHAR winPath[MAX_PATH];
    WCHAR pattern[MAX_PATH];
    UKE_WIN_DIR_ITER *it;
    UNREFERENCED_PARAMETER(UserCtx);

    if (!FrpcResolvePathW(NULL, Path, FALSE, winPath, MAX_PATH)) {
        return NULL;
    }
    if (_snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%s\\*", winPath) < 0) {
        return NULL;
    }
    it = (UKE_WIN_DIR_ITER *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*it));
    if (it == NULL) return NULL;
    it->FindHandle = FindFirstFileW(pattern, &it->FindData);
    if (it->FindHandle == INVALID_HANDLE_VALUE) {
        HeapFree(GetProcessHeap(), 0, it);
        return NULL;
    }
    it->HasCurrent = TRUE;
    return (void *)it;
}

static int FrpcReadDir(void *UserCtx, void *Dh, char *OutName, uint32_t Cap)
{
    UKE_WIN_DIR_ITER *it = (UKE_WIN_DIR_ITER *)Dh;
    uint32_t i = 0U;
    UNREFERENCED_PARAMETER(UserCtx);

    if (it == NULL || OutName == NULL || Cap < 2U) return -1;
    if (!it->HasCurrent) {
        OutName[0] = '\0';
        return 0;
    }
    while (it->FindData.cFileName[i] != L'\0' && (i + 1U) < Cap) {
        WCHAR ch = it->FindData.cFileName[i];
        OutName[i] = (ch < 128U) ? (char)ch : '_';
        i++;
    }
    OutName[i] = '\0';
    it->HasCurrent = FindNextFileW(it->FindHandle, &it->FindData) ? TRUE : FALSE;
    return 1;
}

static void FrpcCloseDir(void *UserCtx, void *Dh)
{
    UKE_WIN_DIR_ITER *it = (UKE_WIN_DIR_ITER *)Dh;
    UNREFERENCED_PARAMETER(UserCtx);
    if (it != NULL) {
        if (it->FindHandle != INVALID_HANDLE_VALUE && it->FindHandle != NULL) {
            FindClose(it->FindHandle);
        }
        HeapFree(GetProcessHeap(), 0, it);
    }
}

static int FrpcMkDir(void *UserCtx, const char *Path)
{
    WCHAR winPath[MAX_PATH];
    UNREFERENCED_PARAMETER(UserCtx);
    if (!FrpcResolvePathW(NULL, Path, TRUE, winPath, MAX_PATH)) return -1;
    if (CreateDirectoryW(winPath, NULL)) {
        return 0;
    }
    DWORD error = GetLastError();
    if (error == ERROR_PATH_NOT_FOUND) {
        EnsureParentDirsW(winPath);
        if (CreateDirectoryW(winPath, NULL)) {
            return 0;
        }
        error = GetLastError();
    }
    return error == ERROR_ALREADY_EXISTS ? 0 : -1;
}

static int FrpcStatPath(void *UserCtx, const char *Path, UKE_FRPC_STAT *OutStat)
{
    WCHAR winPath[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fad;
    UNREFERENCED_PARAMETER(UserCtx);

    if (OutStat == NULL || !FrpcResolvePathW(NULL, Path, FALSE, winPath, MAX_PATH)) {
        return -1;
    }
    if (!GetFileAttributesExW(winPath, GetFileExInfoStandard, &fad)) {
        return -1;
    }
    RtlZeroMemory(OutStat, sizeof(*OutStat));
    OutStat->IsDir = ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) ? 1U : 0U;
    OutStat->Mode  = OutStat->IsDir ? 0040755U : 0100644U;
    OutStat->Size  = ((uint64_t)fad.nFileSizeHigh << 32U) | (uint64_t)fad.nFileSizeLow;
    {
        uint64_t ft100ns = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32U) |
                           (uint64_t)fad.ftLastWriteTime.dwLowDateTime;
        const uint64_t epochDiffSec = 11644473600ULL;
        uint64_t sec = ft100ns / 10000000ULL;
        OutStat->MtimeSec = (sec > epochDiffSec) ? (int64_t)(sec - epochDiffSec) : 1700000000LL;
    }
    return 0;
}

static int FrpcRenamePath(void *UserCtx, const char *OldPath, const char *NewPath)
{
    WCHAR oldWin[MAX_PATH];
    WCHAR newWin[MAX_PATH];
    UNREFERENCED_PARAMETER(UserCtx);

    if (!FrpcResolvePathW(NULL, OldPath, TRUE, oldWin, MAX_PATH) ||
        !FrpcResolvePathW(NULL, NewPath, TRUE, newWin, MAX_PATH)) {
        return -1;
    }
    if (MoveFileExW(oldWin, newWin, MOVEFILE_REPLACE_EXISTING)) {
        return 0;
    }
    if (GetLastError() == ERROR_PATH_NOT_FOUND) {
        EnsureParentDirsW(newWin);
        if (MoveFileExW(oldWin, newWin, MOVEFILE_REPLACE_EXISTING)) {
            return 0;
        }
    }
    return -1;
}

static int FrpcRemovePath(void *UserCtx, const char *Path)
{
    WCHAR winPath[MAX_PATH];
    UNREFERENCED_PARAMETER(UserCtx);

    if (!FrpcResolvePathW(NULL, Path, TRUE, winPath, MAX_PATH)) {
        return -1;
    }
    if (DeleteFileW(winPath) || RemoveDirectoryW(winPath)) {
        return 0;
    }
    return -1;
}

static void FrpcLogCall(void *UserCtx, const char *Tag, const char *Path, uint32_t Code)
{
    HANDLE h;
    char line[384];
    int n;
    DWORD bw = 0;
    UNREFERENCED_PARAMETER(UserCtx);

    (void)CreateDirectoryW(L"C:\\ProgramData\\UKE", NULL);
    (void)CreateDirectoryW(L"C:\\ProgramData\\UKE\\uke_sensors", NULL);
    h = CreateFileW(L"C:\\ProgramData\\UKE\\uke_sensors\\fastrpc.log", FILE_APPEND_DATA,
                    FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%s %s code=%u\r\n", Tag, Path, Code);
    if (n > 0) {
        (void)WriteFile(h, line, (DWORD)n, &bw, NULL);
    }
    CloseHandle(h);
}

static BOOLEAN FrpcInvokeIoctl(
    _In_ HANDLE AdspHandle,
    _Inout_ UKE_ADSP_FASTRPC_INVOKE_IO *Io
)
{
    DWORD br = 0;
    return DeviceIoControl(AdspHandle, IOCTL_UKE_ADSP_FASTRPC_INVOKE,
                           Io, sizeof(*Io), Io, sizeof(*Io), &br, NULL) ? TRUE : FALSE;
}

static DWORD WINAPI FastRpcWorkerThread(_In_ LPVOID Param)
{
    PUKE_DEV_CTX dev = (PUKE_DEV_CTX)Param;
    UKE_FRPC_FS_OPS fsOps;
    UKE_ADSP_FASTRPC_INVOKE_IO *io = (UKE_ADSP_FASTRPC_INVOKE_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*io));
    uint8_t *outWire = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, UKE_FRPC_MAX_WIRE_OUT);
    uint8_t *inWire  = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096U);
    UINT32 clientId = 1U;
    UINT32 rctx = 0U;
    UINT32 result = 0xFFFFFFFFU;
    UINT32 outWireLen = 0U;

    if (io == NULL || outWire == NULL || inWire == NULL) {
        if (io != NULL) HeapFree(GetProcessHeap(), 0, io);
        if (outWire != NULL) HeapFree(GetProcessHeap(), 0, outWire);
        if (inWire != NULL) HeapFree(GetProcessHeap(), 0, inWire);
        return 1;
    }

    RtlZeroMemory(&fsOps, sizeof(fsOps));
    fsOps.UserCtx   = dev;
    fsOps.OpenFile  = FrpcOpenFile;
    fsOps.ReadFile  = FrpcReadFile;
    fsOps.WriteFile = FrpcWriteFile;
    fsOps.SeekFile  = FrpcSeekFile;
    fsOps.TellFile  = FrpcTellFile;
    fsOps.FileLen   = FrpcFileLen;
    fsOps.CloseFile = FrpcCloseFile;
    fsOps.OpenDir   = FrpcOpenDir;
    fsOps.ReadDir   = FrpcReadDir;
    fsOps.CloseDir  = FrpcCloseDir;
    fsOps.MkDir      = FrpcMkDir;
    fsOps.StatPath   = FrpcStatPath;
    fsOps.RenamePath = FrpcRenamePath;
    fsOps.RemovePath = FrpcRemovePath;
    fsOps.LogCall    = g_DebugFileLogs ? FrpcLogCall : NULL;
    UkeFrpcServerInit(&dev->FrpcSrv, &fsOps);

    while (WaitForSingleObject(dev->StopEvent, 0) != WAIT_OBJECT_0) {
        if (dev->FastRpcAdspHandle == INVALID_HANDLE_VALUE || dev->FastRpcAdspHandle == NULL) {
            dev->FastRpcAdspHandle = CreateFileW(
                UKE_ADSP_USER_PATH_W, GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL
            );
            if (dev->FastRpcAdspHandle == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(dev->StopEvent, 1000);
                continue;
            }
        }

        if (dev->FastRpcAttached == 0U) {
            UKE_ADSP_FASTRPC_ATTACH_REQ areq;
            UKE_ADSP_FASTRPC_ATTACH_RSP arsp;
            DWORD br = 0;
            UINT32 defHdl = 0U;

            areq.PdType    = UKE_FASTRPC_PD_SENSORS;
            areq.TimeoutMs = 5000U;
            RtlZeroMemory(&arsp, sizeof(arsp));
            dev->FastRpcStage = 1U;
            UpdateFastRpcTelemetry(dev);
            if (!DeviceIoControl(dev->FastRpcAdspHandle, IOCTL_UKE_ADSP_FASTRPC_ATTACH,
                                 &areq, sizeof(areq), &arsp, sizeof(arsp), &br, NULL) ||
                arsp.DspRetval != 0) {
                dev->FastRpcSmmuOk  = arsp.SmmuOk;
                dev->FastRpcLastErr = (arsp.DspRetval != 0) ? (UINT32)arsp.DspRetval : GetLastError();
                UpdateFastRpcTelemetry(dev);
                WaitForSingleObject(dev->StopEvent, 1500);
                continue;
            }
            clientId = arsp.ClientId ? arsp.ClientId : 1U;
            dev->FastRpcSmmuOk = arsp.SmmuOk;
            dev->FastRpcStage  = 2U;
            dev->FastRpcLastErr = 0U;
            UpdateFastRpcTelemetry(dev);

            /* 1. remotectl_open("adsp_default_listener") */
            {
                static const char kDefList[] = "adsp_default_listener";
                UINT32 nameLen = (UINT32)sizeof(kDefList);
                RtlZeroMemory(io, sizeof(*io));
                io->ClientId  = clientId;
                io->PdType    = UKE_FASTRPC_PD_SENSORS;
                io->Handle    = UKE_FRPC_HANDLE_REMOTECTL;
                io->Sc        = UKE_FASTRPC_SCALARS(0U, 2U, 2U);
                io->TimeoutMs = 5000U;
                io->BufOff[0] = 0U;   io->BufLen[0] = 8U;
                io->BufOff[1] = 16U;  io->BufLen[1] = nameLen;
                io->BufOff[2] = 64U;  io->BufLen[2] = 8U;
                io->BufOff[3] = 80U;  io->BufLen[3] = 256U;
                memcpy(io->Data + 0U, &nameLen, 4U);
                { UINT32 ec = 256U; memcpy(io->Data + 4U, &ec, 4U); }
                memcpy(io->Data + 16U, kDefList, nameLen);
                if (!FrpcInvokeIoctl(dev->FastRpcAdspHandle, io) || io->DspRetval != 0) {
                    dev->FastRpcLastErr = (io->DspRetval != 0) ? (UINT32)io->DspRetval : GetLastError();
                    UpdateFastRpcTelemetry(dev);
                    WaitForSingleObject(dev->StopEvent, 1500);
                    continue;
                }
                memcpy(&defHdl, io->Data + 64U, 4U);
            }

            /* 2. adsp_default_listener_register(defHdl) */
            dev->FastRpcStage = 3U;
            dev->FastRpcLastErr = 0U;
            UpdateFastRpcTelemetry(dev);
            RtlZeroMemory(io, sizeof(*io));
            io->ClientId  = clientId;
            io->PdType    = UKE_FASTRPC_PD_SENSORS;
            io->Handle    = defHdl;
            io->Sc        = UKE_FASTRPC_SCALARS(0U, 0U, 0U);
            io->TimeoutMs = 5000U;
            if (!FrpcInvokeIoctl(dev->FastRpcAdspHandle, io) || io->DspRetval != 0) {
                dev->FastRpcLastErr = (io->DspRetval != 0) ? (UINT32)io->DspRetval : GetLastError();
                UpdateFastRpcTelemetry(dev);
                WaitForSingleObject(dev->StopEvent, 1500);
                continue;
            }

            /* 3. remotectl_close(defHdl) */
            RtlZeroMemory(io, sizeof(*io));
            io->ClientId  = clientId;
            io->PdType    = UKE_FASTRPC_PD_SENSORS;
            io->Handle    = UKE_FRPC_HANDLE_REMOTECTL;
            io->Sc        = UKE_FASTRPC_SCALARS(1U, 1U, 2U);
            io->TimeoutMs = 5000U;
            io->BufOff[0] = 0U;   io->BufLen[0] = 8U;
            io->BufOff[1] = 16U;  io->BufLen[1] = 4U;
            io->BufOff[2] = 32U;  io->BufLen[2] = 256U;
            memcpy(io->Data + 0U, &defHdl, 4U);
            { UINT32 ec = 256U; memcpy(io->Data + 4U, &ec, 4U); }
            (void)FrpcInvokeIoctl(dev->FastRpcAdspHandle, io);

            /* 4. adsp_listener_init2() */
            dev->FastRpcStage = 4U;
            UpdateFastRpcTelemetry(dev);
            RtlZeroMemory(io, sizeof(*io));
            io->ClientId  = clientId;
            io->PdType    = UKE_FASTRPC_PD_SENSORS;
            io->Handle    = UKE_FRPC_HANDLE_LISTENER;
            io->Sc        = UKE_FASTRPC_SCALARS(3U, 0U, 0U);
            io->TimeoutMs = 5000U;
            if (!FrpcInvokeIoctl(dev->FastRpcAdspHandle, io) || io->DspRetval != 0) {
                dev->FastRpcLastErr = (io->DspRetval != 0) ? (UINT32)io->DspRetval : GetLastError();
                UpdateFastRpcTelemetry(dev);
                WaitForSingleObject(dev->StopEvent, 1500);
                continue;
            }

            dev->FastRpcAttached = 1U;
            dev->FastRpcStage    = 5U;
            dev->FastRpcLastErr  = 0U;
            rctx = 0U;
            result = 0xFFFFFFFFU;
            outWireLen = 0U;
            UpdateFastRpcTelemetry(dev);
        }

        /* 5. adsp_listener_next2() reverse-RPC event loop */
        {
            UINT32 nextRctx = 0U, nextHdl = 0U, nextSc = 0U, nextInLen = 0U;
            UINT32 inCap = 4096U;

            RtlZeroMemory(io, sizeof(*io));
            io->ClientId  = clientId;
            io->PdType    = UKE_FASTRPC_PD_SENSORS;
            io->Handle    = UKE_FRPC_HANDLE_LISTENER;
            io->Sc        = UKE_FASTRPC_SCALARS(4U, 2U, 2U);
            io->TimeoutMs = 0xFFFFFFFFU; /* wait until DSP sends reverse-RPC or stop/cancel */

            /* inbuf[0] = { rctx, result, outWireLen, inCap } (16 B) */
            io->BufOff[0] = 0U;   io->BufLen[0] = 16U;
            memcpy(io->Data + 0U,  &rctx,       4U);
            memcpy(io->Data + 4U,  &result,     4U);
            memcpy(io->Data + 8U,  &outWireLen, 4U);
            memcpy(io->Data + 12U, &inCap,      4U);

            /* inbuf[1] = ret_outbufs (outWireLen B) */
            io->BufOff[1] = 32U;  io->BufLen[1] = outWireLen;
            if (outWireLen > 0U && outWireLen <= UKE_FRPC_MAX_WIRE_OUT) {
                memcpy(io->Data + 32U, outWire, outWireLen);
            }

            /* outbuf[0] = { nextRctx, nextHdl, nextSc, nextInLen } (16 B) */
            io->BufOff[2] = 11520U; io->BufLen[2] = 16U;
            /* outbuf[1] = inbufs wire blob (4096 B) */
            io->BufOff[3] = 11552U; io->BufLen[3] = inCap;

            if (!FrpcInvokeIoctl(dev->FastRpcAdspHandle, io) || io->DspRetval != 0) {
                DWORD lastError = io->DspRetval != 0 ? ERROR_SUCCESS : GetLastError();
                dev->FastRpcLastErr = io->DspRetval != 0 ? (UINT32)io->DspRetval : lastError;
                if (AdspTransportLost(lastError)) {
                    CloseHandle(dev->FastRpcAdspHandle);
                    dev->FastRpcAdspHandle = INVALID_HANDLE_VALUE;
                    dev->FastRpcAttached = 0U;
                    dev->FastRpcSmmuOk = 0U;
                    rctx = 0U;
                    result = 0;
                    outWireLen = 0U;
                }
                UpdateFastRpcTelemetry(dev);
                if (WaitForSingleObject(dev->StopEvent, 500) == WAIT_OBJECT_0) {
                    break;
                }
                continue;
            }

            memcpy(&nextRctx,  io->Data + 11520U + 0U,  4U);
            memcpy(&nextHdl,   io->Data + 11520U + 4U,  4U);
            memcpy(&nextSc,    io->Data + 11520U + 8U,  4U);
            memcpy(&nextInLen, io->Data + 11520U + 12U, 4U);
            if (nextInLen > inCap) {
                nextInLen = inCap;
            }
            if (nextInLen > 0U) {
                memcpy(inWire, io->Data + 11552U, nextInLen);
            }

            outWireLen = 0U;
            result = UkeFrpcHandleReverseCall(&dev->FrpcSrv, nextHdl, nextSc,
                                              inWire, nextInLen,
                                              outWire, UKE_FRPC_MAX_WIRE_OUT, &outWireLen);
            rctx = nextRctx;
            dev->FastRpcLastErr = 0U;
            UpdateFastRpcTelemetry(dev);
        }
    }

    UkeFrpcServerCleanup(&dev->FrpcSrv);
    if (dev->FastRpcAdspHandle != INVALID_HANDLE_VALUE && dev->FastRpcAdspHandle != NULL) {
        CloseHandle(dev->FastRpcAdspHandle);
        dev->FastRpcAdspHandle = INVALID_HANDLE_VALUE;
    }
    HeapFree(GetProcessHeap(), 0, inWire);
    HeapFree(GetProcessHeap(), 0, outWire);
    HeapFree(GetProcessHeap(), 0, io);
    return 0;
}

/* =========================================================================
 * SensorsCx 1.1 Callbacks
 * ========================================================================= */

static NTSTATUS EvtSensorStart(_In_ SENSOROBJECT Sensor)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    InterlockedExchange(&s->Started, 1);
    if (s->Dev->WakeEvent != NULL) {
        SetEvent(s->Dev->WakeEvent);
    }
    SensorsCxStateChange(Sensor, SensorState_Active);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSensorStop(_In_ SENSOROBJECT Sensor)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    InterlockedExchange(&s->Started, 0);
    if (s->Dev->WakeEvent != NULL) {
        SetEvent(s->Dev->WakeEvent);
    }
    SensorsCxStateChange(Sensor, SensorState_Idle);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSensorGetSupportedDataFields(
    _In_ SENSOROBJECT Sensor,
    _Inout_opt_ PSENSOR_PROPERTY_LIST pDataFields,
    _Out_ PULONG pSize
)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    ULONG count = (s->Index == UKE_SENSOR_IDX_ALS || s->Index == UKE_SENSOR_IDX_REAR_ALS) ? 2U : 4U;
    ULONG needed = SENSOR_PROPERTY_LIST_SIZE(count);

    *pSize = needed;
    if (pDataFields == NULL) {
        return STATUS_SUCCESS;
    }
    if (pDataFields->AllocatedSizeInBytes < needed) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    SENSOR_PROPERTY_LIST_INIT(pDataFields, pDataFields->AllocatedSizeInBytes);
    pDataFields->List[0] = PKEY_SensorData_Timestamp;
    if (s->Index == UKE_SENSOR_IDX_ACCEL) {
        pDataFields->List[1] = PKEY_SensorData_AccelerationX_Gs;
        pDataFields->List[2] = PKEY_SensorData_AccelerationY_Gs;
        pDataFields->List[3] = PKEY_SensorData_AccelerationZ_Gs;
    } else if (s->Index == UKE_SENSOR_IDX_GYRO) {
        pDataFields->List[1] = PKEY_SensorData_AngularVelocityX_DegreesPerSecond;
        pDataFields->List[2] = PKEY_SensorData_AngularVelocityY_DegreesPerSecond;
        pDataFields->List[3] = PKEY_SensorData_AngularVelocityZ_DegreesPerSecond;
    } else {
        pDataFields->List[1] = PKEY_SensorData_LightLevel_Lux;
    }
    pDataFields->Count = count;
    return STATUS_SUCCESS;
}

static NTSTATUS ReturnSensorCollection(
    _In_ PSENSOR_COLLECTION_LIST Source,
    _Inout_opt_ PSENSOR_COLLECTION_LIST Output,
    _Out_ PULONG Size
)
{
    *Size = CollectionsListGetMarshalledSize(Source);
    if (Output == NULL) {
        return STATUS_SUCCESS;
    }
    if (Output->AllocatedSizeInBytes < *Size) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return CollectionsListCopyAndMarshall(Output, Source);
}

static NTSTATUS EvtSensorGetProperties(
    _In_ SENSOROBJECT Sensor,
    _Inout_opt_ PSENSOR_COLLECTION_LIST pProperties,
    _Out_ PULONG pSize
)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    __declspec(align(8)) BYTE buf[sizeof(SENSOR_COLLECTION_LIST) + 5U * sizeof(SENSOR_VALUE_PAIR)];
    PSENSOR_COLLECTION_LIST props = (PSENSOR_COLLECTION_LIST)buf;

    SENSOR_COLLECTION_LIST_INIT(props, sizeof(buf));
    SetPropU32(&props->List[0], &PKEY_Sensor_State,
               (InterlockedCompareExchange(&s->Started, 0, 0) != 0) ? SensorState_Active : SensorState_Idle);
    SetPropU32(&props->List[1], &PKEY_Sensor_MinimumDataInterval_Ms, 20U);
    SetPropF32(&props->List[2], &PKEY_Sensor_Power_Milliwatts, 1.0f);
    SetPropBool(&props->List[3], &PKEY_Sensor_WakeCapable, FALSE);
    SetPropGuid(&props->List[4], &PKEY_Sensor_Type, s->Type);
    SetPropU32(&props->List[5], &PKEY_Sensor_MaximumDataFieldSize_Bytes, s->MaximumDataBytes);
    props->Count = 6U;
    return ReturnSensorCollection(props, pProperties, pSize);
}

static NTSTATUS EvtSensorGetDataFieldProperties(
    _In_ SENSOROBJECT Sensor,
    _In_ const PROPERTYKEY *pDataField,
    _Inout_opt_ PSENSOR_COLLECTION_LIST pProperties,
    _Out_ PULONG pSize
)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    __declspec(align(8)) BYTE buf[sizeof(SENSOR_COLLECTION_LIST) + 2U * sizeof(SENSOR_VALUE_PAIR)];
    PSENSOR_COLLECTION_LIST props = (PSENSOR_COLLECTION_LIST)buf;
    float rMin = -16.0f, rMax = 16.0f, res = 0.001f;
    UNREFERENCED_PARAMETER(pDataField);

    if (s->Index == UKE_SENSOR_IDX_GYRO) {
        rMin = -2000.0f; rMax = 2000.0f; res = 0.01f;
    } else if (s->Index == UKE_SENSOR_IDX_ALS || s->Index == UKE_SENSOR_IDX_REAR_ALS) {
        rMin = 0.0f; rMax = 65535.0f; res = 1.0f;
    }

    SENSOR_COLLECTION_LIST_INIT(props, sizeof(buf));
    SetPropF32(&props->List[0], &PKEY_SensorDataField_Resolution, res);
    SetPropF32(&props->List[1], &PKEY_SensorDataField_RangeMinimum, rMin);
    SetPropF32(&props->List[2], &PKEY_SensorDataField_RangeMaximum, rMax);
    props->Count = 3U;
    return ReturnSensorCollection(props, pProperties, pSize);
}

static NTSTATUS EvtSensorGetDataInterval(_In_ SENSOROBJECT Sensor, _Out_ PULONG pDataRateMs)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    *pDataRateMs = s->IntervalMs;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSensorSetDataInterval(_In_ SENSOROBJECT Sensor, _In_ ULONG DataRateMs)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    ULONG clamped = (DataRateMs < 20U) ? 20U : DataRateMs;
    if (s->IntervalMs != clamped) {
        s->IntervalMs = clamped;
        if (s->StreamActive && s->Dev != NULL && s->Dev->WakeEvent != NULL) {
            /* Force SSC worker to re-send stream request at the new interval. */
            s->StreamActive = FALSE;
            SetEvent(s->Dev->WakeEvent);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSensorGetDataThresholds(
    _In_ SENSOROBJECT Sensor,
    _Inout_opt_ PSENSOR_COLLECTION_LIST pThresholds,
    _Out_ PULONG pSize
)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    ULONG count = (s->Index == UKE_SENSOR_IDX_ALS || s->Index == UKE_SENSOR_IDX_REAR_ALS) ? 1U : 3U;
    __declspec(align(8)) BYTE buf[sizeof(SENSOR_COLLECTION_LIST) + 2U * sizeof(SENSOR_VALUE_PAIR)];
    PSENSOR_COLLECTION_LIST thresholds = (PSENSOR_COLLECTION_LIST)buf;

    SENSOR_COLLECTION_LIST_INIT(thresholds, SENSOR_COLLECTION_LIST_SIZE(count));
    if (s->Index == UKE_SENSOR_IDX_ACCEL) {
        SetPropF32(&thresholds->List[0], &PKEY_SensorData_AccelerationX_Gs, s->Thresholds[0]);
        SetPropF32(&thresholds->List[1], &PKEY_SensorData_AccelerationY_Gs, s->Thresholds[1]);
        SetPropF32(&thresholds->List[2], &PKEY_SensorData_AccelerationZ_Gs, s->Thresholds[2]);
    } else if (s->Index == UKE_SENSOR_IDX_GYRO) {
        SetPropF32(&thresholds->List[0], &PKEY_SensorData_AngularVelocityX_DegreesPerSecond, s->Thresholds[0]);
        SetPropF32(&thresholds->List[1], &PKEY_SensorData_AngularVelocityY_DegreesPerSecond, s->Thresholds[1]);
        SetPropF32(&thresholds->List[2], &PKEY_SensorData_AngularVelocityZ_DegreesPerSecond, s->Thresholds[2]);
    } else {
        SetPropF32(&thresholds->List[0], &PKEY_SensorData_LightLevel_Lux, s->Thresholds[0]);
    }
    thresholds->Count = count;
    return ReturnSensorCollection(thresholds, pThresholds, pSize);
}

static NTSTATUS EvtSensorSetDataThresholds(_In_ SENSOROBJECT Sensor, _In_ PSENSOR_COLLECTION_LIST pThresholds)
{
    PUKE_SENSOR_CTX s = UkeGetSensorCtx(Sensor);
    ULONG i;
    for (i = 0U; i < pThresholds->Count && i < 3U; ++i) {
        if (pThresholds->List[i].Value.vt == VT_R4) {
            s->Thresholds[i] = pThresholds->List[i].Value.fltVal;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSensorDeviceIoControl(
    _In_ SENSOROBJECT Sensor,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    UNREFERENCED_PARAMETER(Sensor);
    UNREFERENCED_PARAMETER(Request);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(IoControlCode);
    return STATUS_NOT_SUPPORTED;
}

/* =========================================================================
 * UMDF 2.33 Device Lifecycle (DriverEntry / DeviceAdd / PrepareHardware)
 * ========================================================================= */

static NTSTATUS CreateOneSensor(
    _In_ PUKE_DEV_CTX Dev,
    _In_ UINT32 Index,
    _In_ const char *SscType,
    _In_ BOOLEAN IsOnChange,
    _In_ const GUID *TypeGuid,
    _In_ const GUID *CatGuid,
    _In_ const GUID *Puid,
    _In_ PCWSTR FriendlyName,
    _In_ PCWSTR ModelName
)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    SENSOROBJECT sensorObj = NULL;
    SENSOR_CONFIG cfg;
    __declspec(align(8)) BYTE enumBuf[sizeof(SENSOR_COLLECTION_LIST) + 10U * sizeof(SENSOR_VALUE_PAIR)];
    __declspec(align(8)) BYTE sampleBuf[sizeof(SENSOR_COLLECTION_LIST) + 3U * sizeof(SENSOR_VALUE_PAIR)];
    PSENSOR_COLLECTION_LIST enumList = (PSENSOR_COLLECTION_LIST)enumBuf;
    PSENSOR_COLLECTION_LIST sampleList = (PSENSOR_COLLECTION_LIST)sampleBuf;
    const FILETIME timestamp = { 0 };
    PUKE_SENSOR_CTX s;
    NTSTATUS st;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_SENSOR_CTX);
    st = SensorsCxSensorCreate(Dev->Device, &attrs, &sensorObj);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    s = UkeGetSensorCtx(sensorObj);
    RtlZeroMemory(s, sizeof(*s));
    s->Dev         = Dev;
    s->SensorObj   = sensorObj;
    s->Index       = Index;
    s->Type        = TypeGuid;
    s->SscDataType = SscType;
    s->IsOnChange  = IsOnChange;
    s->IntervalMs  = 40U; /* 25 Hz default */
    SENSOR_COLLECTION_LIST_INIT(sampleList, sizeof(sampleBuf));
    FillSensorReport(Index, sampleList, timestamp, s->LastVals);
    s->MaximumDataBytes = CollectionsListGetMarshalledSize(sampleList);
    Dev->Sensors[Index] = s;

    SENSOR_COLLECTION_LIST_INIT(enumList, sizeof(enumBuf));
    SetPropGuid(&enumList->List[0], &DEVPKEY_Sensor_Type, TypeGuid);
    SetPropGuid(&enumList->List[1], &DEVPKEY_Sensor_Category, CatGuid);
    SetPropU32(&enumList->List[2], &DEVPKEY_Sensor_ConnectionType, SensorConnectionType_Integrated);
    SetPropBool(&enumList->List[3], &DEVPKEY_Sensor_IsPrimary, (Index != UKE_SENSOR_IDX_REAR_ALS) ? TRUE : FALSE);
    SetPropWstr(&enumList->List[4], &DEVPKEY_Sensor_Name, FriendlyName);
    SetPropWstr(&enumList->List[5], &DEVPKEY_Sensor_Manufacturer, L"Xiaomi Pad 7 WoA");
    SetPropWstr(&enumList->List[6], &DEVPKEY_Sensor_Model, ModelName);
    SetPropGuid(&enumList->List[7], &DEVPKEY_Sensor_PersistentUniqueId, Puid);
    enumList->Count = 8U;
    if (Index == UKE_SENSOR_IDX_ALS) {
        SetPropBool(&enumList->List[8], &DEVPKEY_LightSensor_AutoBrightnessPreferred, TRUE);
        enumList->Count = 9U;
    }

    SENSOR_CONFIG_INIT(&cfg);
    cfg.pEnumerationList = enumList;
    st = SensorsCxSensorInitialize(sensorObj, &cfg);
    return st;
}

static VOID JoinWorker(_Inout_ HANDLE *Thread)
{
    if (*Thread == NULL) return;
    /* The worker may be between testing StopEvent and issuing synchronous I/O.
     * Retry cancellation until it really exits before closing its shared handles. */
    do {
        (void)CancelSynchronousIo(*Thread);
    } while (WaitForSingleObject(*Thread, 100U) == WAIT_TIMEOUT);
    CloseHandle(*Thread);
    *Thread = NULL;
}

static VOID StopWorkerThreads(_In_ PUKE_DEV_CTX dev)
{
    if (dev->StopEvent != NULL) {
        SetEvent(dev->StopEvent);
    }
    if (dev->WakeEvent != NULL) {
        SetEvent(dev->WakeEvent);
    }
    JoinWorker(&dev->FastRpcThread);
    JoinWorker(&dev->TftpThread);
    JoinWorker(&dev->WorkerThread);
    if (dev->TelemetryThread != NULL) {
        EnterCriticalSection(&dev->TelemetryLock);
        dev->TelemetryStopping = TRUE;
        LeaveCriticalSection(&dev->TelemetryLock);
        SetEvent(dev->TelemetryEvent);
        /* Allow the final snapshot to finish normally, then cancel slow I/O. */
        (void)WaitForSingleObject(dev->TelemetryThread, 100U);
        JoinWorker(&dev->TelemetryThread);
    }
    if (dev->TelemetryEvent != NULL) {
        CloseHandle(dev->TelemetryEvent);
        dev->TelemetryEvent = NULL;
    }
    if (dev->AdspHandle != INVALID_HANDLE_VALUE && dev->AdspHandle != NULL) {
        CloseHandle(dev->AdspHandle);
        dev->AdspHandle = INVALID_HANDLE_VALUE;
    }
    if (dev->WakeEvent != NULL) { CloseHandle(dev->WakeEvent); dev->WakeEvent = NULL; }
    if (dev->StopEvent != NULL) { CloseHandle(dev->StopEvent); dev->StopEvent = NULL; }
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_DEV_CTX dev = UkeGetDevCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    dev->AdspHandle = INVALID_HANDLE_VALUE;
    dev->TftpAdspHandle = INVALID_HANDLE_VALUE;
    dev->FastRpcAdspHandle = INVALID_HANDLE_VALUE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
)
{
    PUKE_DEV_CTX dev = UkeGetDevCtx(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    if (dev->WorkerThread != NULL) {
        return STATUS_SUCCESS;
    }
    dev->StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    dev->WakeEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    dev->TelemetryEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (dev->StopEvent == NULL || dev->WakeEvent == NULL || dev->TelemetryEvent == NULL) {
        StopWorkerThreads(dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    dev->AdspHandle = INVALID_HANDLE_VALUE;
    dev->TftpAdspHandle = INVALID_HANDLE_VALUE;
    dev->FastRpcAdspHandle = INVALID_HANDLE_VALUE;
    dev->SscFound = FALSE;
    dev->SscClientId = 0U;
    for (UINT32 k = 0U; k < UKE_SENSOR_COUNT; ++k) {
        if (dev->Sensors[k] != NULL) {
            dev->Sensors[k]->SuidFound = FALSE;
            dev->Sensors[k]->StreamActive = FALSE;
        }
    }
    dev->FastRpcAttached = 0U;
    dev->FastRpcSmmuOk = 0U;
    dev->FastRpcStage = 0U;
    dev->FastRpcLastErr = 0U;
    RtlZeroMemory(&dev->Telemetry, sizeof(dev->Telemetry));
    dev->TelemetryDirty = FALSE;
    dev->TelemetryUrgent = FALSE;
    dev->TelemetryStopping = FALSE;
    UpdateSscTelemetry(dev);
    dev->TelemetryThread = CreateThread(NULL, 0, TelemetryWorkerThread, dev, 0, NULL);
    if (dev->TelemetryThread == NULL) {
        StopWorkerThreads(dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    dev->TftpThread    = CreateThread(NULL, 0, TftpWorkerThread, dev, 0, NULL);
    dev->FastRpcThread = CreateThread(NULL, 0, FastRpcWorkerThread, dev, 0, NULL);
    dev->WorkerThread  = CreateThread(NULL, 0, SscWorkerThread, dev, 0, NULL);
    if (dev->TftpThread == NULL || dev->FastRpcThread == NULL || dev->WorkerThread == NULL) {
        StopWorkerThreads(dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
)
{
    PUKE_DEV_CTX dev = UkeGetDevCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    /* Never issue synchronous IOCTLs on dev->AdspHandle here while SscWorkerThread
     * is blocked in ReceiveQrtr on the same synchronous handle (FileObject->Lock deadlock).
     * SscWorkerThread sends best-effort SSC disable requests as it exits. */
    StopWorkerThreads(dev);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_DEV_CTX dev = UkeGetDevCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    StopWorkerThreads(dev);
    return STATUS_SUCCESS;
}

static VOID EvtDeviceCleanup(_In_ WDFOBJECT Obj)
{
    PUKE_DEV_CTX dev = UkeGetDevCtx((WDFDEVICE)Obj);
    DeleteCriticalSection(&dev->TelemetryLock);
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    SENSOR_CONTROLLER_CONFIG scCfg;
    WDFDEVICE device = NULL;
    PUKE_DEV_CTX dev;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnp.EvtDeviceD0Entry         = EvtDeviceD0Entry;
    pnp.EvtDeviceD0Exit          = EvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_DEV_CTX);
    attrs.EvtCleanupCallback = EvtDeviceCleanup;
    st = SensorsCxDeviceInitConfig(DeviceInit, &attrs, 0);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    WriteDevDiag(device, L"InitStep", 1U);

    dev = UkeGetDevCtx(device);
    RtlZeroMemory(dev, sizeof(*dev));
    dev->Device = device;
    InitializeCriticalSection(&dev->TelemetryLock);

    SENSOR_CONTROLLER_CONFIG_INIT(&scCfg);
    scCfg.DriverIsPowerPolicyOwner          = WdfTrue;
    scCfg.EvtSensorStart                    = EvtSensorStart;
    scCfg.EvtSensorStop                     = EvtSensorStop;
    scCfg.EvtSensorGetSupportedDataFields   = EvtSensorGetSupportedDataFields;
    scCfg.EvtSensorGetProperties            = EvtSensorGetProperties;
    scCfg.EvtSensorGetDataFieldProperties   = EvtSensorGetDataFieldProperties;
    scCfg.EvtSensorGetDataInterval          = EvtSensorGetDataInterval;
    scCfg.EvtSensorSetDataInterval          = EvtSensorSetDataInterval;
    scCfg.EvtSensorGetDataThresholds        = EvtSensorGetDataThresholds;
    scCfg.EvtSensorSetDataThresholds        = EvtSensorSetDataThresholds;
    scCfg.EvtSensorDeviceIoControl          = EvtSensorDeviceIoControl;

    st = SensorsCxDeviceInitialize(device, &scCfg);
    WriteDevDiag(device, L"InitStep", 2U);
    WriteDevDiag(device, L"InitStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = CreateOneSensor(dev, UKE_SENSOR_IDX_ACCEL, "accel", FALSE,
                         &GUID_SensorType_Accelerometer3D, &GUID_SensorCategory_Motion,
                         &g_PuidAccel, L"Xiaomi Pad 7 Accelerometer", L"SM7675 SSC Accel");
    WriteDevDiag(device, L"InitStep", 3U);
    WriteDevDiag(device, L"InitStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = CreateOneSensor(dev, UKE_SENSOR_IDX_GYRO, "gyro", FALSE,
                         &GUID_SensorType_Gyrometer3D, &GUID_SensorCategory_Motion,
                         &g_PuidGyro, L"Xiaomi Pad 7 Gyroscope", L"SM7675 SSC Gyro");
    WriteDevDiag(device, L"InitStep", 4U);
    WriteDevDiag(device, L"InitStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = CreateOneSensor(dev, UKE_SENSOR_IDX_ALS, "ambient_light", TRUE,
                         &GUID_SensorType_AmbientLight, &GUID_SensorCategory_Light,
                         &g_PuidAls, L"Xiaomi Pad 7 Ambient Light Sensor", L"STK3BCx SSC ALS");
    WriteDevDiag(device, L"InitStep", 5U);
    WriteDevDiag(device, L"InitStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = CreateOneSensor(dev, UKE_SENSOR_IDX_REAR_ALS, "ambient_light_back", TRUE,
                         &GUID_SensorType_AmbientLight, &GUID_SensorCategory_Light,
                         &g_PuidRearAls, L"Xiaomi Pad 7 Rear Ambient Light Sensor", L"SIP1328 SSC Rear ALS");
    WriteDevDiag(device, L"InitStep", 6U);
    WriteDevDiag(device, L"InitStatus", (ULONG)st);
    return st;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    DWORD debugFileLogs = 0U;
    DWORD bytes = sizeof(debugFileLogs);

    g_DebugFileLogs = RegGetValueW(HKEY_LOCAL_MACHINE, UKE_REG_PARAMS_PATH, L"DebugFileLogs",
                                  RRF_RT_REG_DWORD, NULL, &debugFileLogs, &bytes) == ERROR_SUCCESS &&
                      debugFileLogs == 1U;
    WriteRegDword(L"DriverEntryHit", 1U);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
