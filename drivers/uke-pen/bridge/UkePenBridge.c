/* SPDX-License-Identifier: MIT */
/*
 * UkePenBridge.exe - user-mode pen bridge for Xiaomi Pad 7 (uke).
 *
 * Reads:
 *   - the uke touch HID collection (VID 0603 / PID 6532, Digitizer 0x0D/0x04)
 *   - the Xiaomi Focus Pen vendor collection (VID 0022 / PID 4D80,
 *     usage page 0x07 / usage 0x57, report id 5, 14-byte pressure frame)
 *   - the Focus Pen Pro collections (VID 0022 / PID 5081), report id 5 and,
 *     when present, report id 6 (20-byte motion frame)
 * and submits fused samples to \\.\UkePen (uke_pen.sys).
 *
 * Windows opens the pen's mouse (report 1) and keyboard (report 2) top-level
 * collections exclusively, so only the vendor collection is opened here.
 * Reports are dispatched by their id and exact body length.
 *
 * Modes:
 *   --list                 enumerate HID top-level collections and exit
 *   --selftest             query driver status and exit
 *   --inject-demo          synthetic stroke through the driver (probe only)
 *   --dump <seconds>       log raw touch and BLE HID reports, no injection
 *   --run [seconds]        bridge touch + BLE into the driver (default)
 *
 * Raw HID reports only.  No screen capture, image, or text content is read.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbt.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <cfgmgr32.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uke_pen_abi.h"
#include "uke_bridge_core.h"

#define UKE_TOUCH_REPORT_ID_INPUT 0x01U
#define UKE_TOUCH_MAX_CONTACTS 10U

#define MAX_READERS 8
#define MAX_CANDIDATES 256
#define READER_RESCAN_MS UKE_BRIDGE_RESCAN_IDLE_MS

typedef struct {
    USHORT vid;
    USHORT pid;
    USAGE page;
    USAGE usage;
    USHORT inputLen;
} CANDIDATE_KEY;

typedef struct {
    HANDLE h;
    HANDLE ev;
    OVERLAPPED ov;
    BYTE buf[256];
    USHORT vid;
    USHORT pid;
    USHORT inputLen;
    USAGE page;
    USAGE usage;
    READER_KIND kind;
    ULONG reports;
    ULONG errors;
    ULONG lastLogMs;
    BOOL readOutstanding;
    BOOL retiring;
    WCHAR path[MAX_PATH];
} READER;

static FILE *g_log;
static CRITICAL_SECTION g_logLock;
static LARGE_INTEGER g_qpcFreq;
static HANDLE g_drv = INVALID_HANDLE_VALUE;
static volatile LONG g_run = 1;
static volatile LONG g_powerSuspend = 0;
static volatile LONG g_powerResume = 0;
static HANDLE g_stopEvent;
static HANDLE g_instanceMutex;
static WCHAR g_mutexName[128] = UKE_BRIDGE_DEFAULT_MUTEX_NAME;
static UKE_BRIDGE_LINK_TRACKER g_linkTracker;
static ULONG64 g_bleCount[7];
static WCHAR g_pressureAncestor[40];
static WCHAR g_activePenAncestor[40];
static BOOL g_pressureOnly;
static unsigned short g_pressurePid = UKE_PEN_PID_FOCUS;
static BOOL g_bleOnly = FALSE;
static ULONG64 g_bleLastMs[7];
static ULONG64 g_touchCount;
static ULONG g_lastTouchX;
static ULONG g_lastTouchY;

/* Device-change notification.  WM_DEVICECHANGE sets g_devEvent and the run
 * loop re-enumerates immediately instead of waiting for the 2 s poll. */
static HANDLE g_devEvent;
static HWND g_devWnd;
static HDEVNOTIFY g_devNotify;

/* Candidate tuples already written to the JSON log.  Re-scans every 2 s
 * would otherwise repeat the same lines for the whole session. */
static CANDIDATE_KEY g_loggedKeys[MAX_CANDIDATES];
static int g_loggedKeyCount;
static DWORD g_lastDriverOpenErr = ERROR_SUCCESS;
static BOOL g_driverOpenErrLogged = FALSE;
static ULONGLONG g_loggedProbeErrKeys[MAX_CANDIDATES];
static int g_loggedProbeErrCount;

static ULONG64 Now100ns(void)
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    if (g_qpcFreq.QuadPart == 0) {
        return 0;
    }
    return (ULONG64)((c.QuadPart * 10000000ULL) / (ULONG64)g_qpcFreq.QuadPart);
}

static void LogLine(const char *text)
{
    if (g_log == NULL) {
        return;
    }
    EnterCriticalSection(&g_logLock);
    fprintf(g_log, "%s\n", text);
    fflush(g_log);
    LeaveCriticalSection(&g_logLock);
}

static void HexEncode(const BYTE *data, DWORD len, char *out, size_t outSize)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;
    if (outSize == 0) {
        return;
    }
    for (i = 0; i < len && (i * 2 + 2) < outSize; ++i) {
        out[i * 2] = hex[(data[i] >> 4) & 0x0F];
        out[i * 2 + 1] = hex[data[i] & 0x0F];
    }
    out[i * 2] = 0;
}

static void CloseDriver(void);

static BOOL SubmitSample(const UKE_PEN_SUBMIT *sample)
{
    DWORD ret = 0;
    if (g_drv == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    if (!DeviceIoControl(g_drv, IOCTL_UKE_PEN_SUBMIT,
                         (LPVOID)sample, sizeof(*sample),
                         NULL, 0, &ret, NULL)) {
        DWORD err = GetLastError();
        if (UkeBridgeIsDriverFatalError(err)) {
            char line[160];
            sprintf_s(line, sizeof(line),
                      "{\"type\":\"driver_lost\",\"err\":%lu}",
                      (unsigned long)err);
            LogLine(line);
            g_linkTracker.driverLosses++;
            CloseDriver();
        }
        return FALSE;
    }
    return TRUE;
}

static BOOL SubmitPanel(ULONG x, ULONG y, UCHAR tip, UCHAR hover)
{
    UKE_PEN_SUBMIT s;
    ZeroMemory(&s, sizeof(s));
    s.Size = sizeof(s);
    s.Version = UKE_PEN_ABI_VERSION;
    s.Kind = UKE_PEN_SUBMIT_PANEL;
    s.X = x;
    s.Y = y;
    s.Tip = tip;
    s.Hover = hover;
    return SubmitSample(&s);
}

static BOOL SubmitBle(ULONG reportId, const BYTE *body, ULONG bodyLen)
{
    UKE_PEN_SUBMIT s;
    if (bodyLen > sizeof(s.BleBody)) {
        return FALSE;
    }
    ZeroMemory(&s, sizeof(s));
    s.Size = sizeof(s);
    s.Version = UKE_PEN_ABI_VERSION;
    s.Kind = UKE_PEN_SUBMIT_BLE;
    s.BleReportId = reportId;
    s.BleBodyLen = bodyLen;
    memcpy(s.BleBody, body, bodyLen);
    return SubmitSample(&s);
}

static BOOL SubmitDisconnect(void)
{
    UKE_PEN_SUBMIT s;
    ZeroMemory(&s, sizeof(s));
    s.Size = sizeof(s);
    s.Version = UKE_PEN_ABI_VERSION;
    s.Kind = UKE_PEN_SUBMIT_DISCONNECT;
    return SubmitSample(&s);
}

static BOOL SubmitConnected(UCHAR connected, UCHAR penModel)
{
    UKE_PEN_SUBMIT s;
    ZeroMemory(&s, sizeof(s));
    s.Size = sizeof(s);
    s.Version = UKE_PEN_ABI_VERSION;
    s.Kind = UKE_PEN_SUBMIT_CONNECTED;
    s.BleConnected = connected;
    s.Reserved = penModel;
    return SubmitSample(&s);
}

static BOOL OpenDriver(void)
{
    g_drv = CreateFileW(UKE_PEN_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                        0, NULL);
    if (g_drv == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (!g_driverOpenErrLogged || err != g_lastDriverOpenErr) {
            char line[160];
            sprintf_s(line, sizeof(line),
                      "{\"type\":\"driver_open_failed\",\"err\":%lu}",
                      (unsigned long)err);
            LogLine(line);
            g_lastDriverOpenErr = err;
            g_driverOpenErrLogged = TRUE;
        }
        g_linkTracker.driverOpen = FALSE;
        g_linkTracker.linkUp = FALSE;
        return FALSE;
    }
    g_driverOpenErrLogged = FALSE;
    g_lastDriverOpenErr = ERROR_SUCCESS;
    g_linkTracker.driverOpen = TRUE;
    g_linkTracker.linkUp = FALSE;
    g_linkTracker.lastModel = UKE_PEN_MODEL_DEFAULT;
    return TRUE;
}

static void CloseDriver(void)
{
    if (g_drv != INVALID_HANDLE_VALUE) {
        CloseHandle(g_drv);
        g_drv = INVALID_HANDLE_VALUE;
    }
    g_linkTracker.driverOpen = FALSE;
    g_linkTracker.linkUp = FALSE;
    g_linkTracker.lastModel = UKE_PEN_MODEL_DEFAULT;
}

static BOOL PrintStatus(void)
{
    UKE_PEN_STATUS st;
    DWORD ret = 0;
    ZeroMemory(&st, sizeof(st));
    if (g_drv == INVALID_HANDLE_VALUE) {
        printf("driver not open\n");
        return FALSE;
    }
    if (!DeviceIoControl(g_drv, IOCTL_UKE_PEN_GET_STATUS, NULL, 0,
                         &st, sizeof(st), &ret, NULL)) {
        printf("GET_STATUS failed err=%lu\n", (unsigned long)GetLastError());
        return FALSE;
    }
    if (ret < FIELD_OFFSET(UKE_PEN_STATUS, TimerTicks) + sizeof(st.TimerTicks)) {
        printf("GET_STATUS truncated bytes=%lu\n", (unsigned long)ret);
        return FALSE;
    }
    printf("UKE PEN status: emitted=%llu dropped=%llu panel=%llu ble=%llu "
           "ble_replay=%llu ble_len=%llu disconnects=%llu timeouts=%llu "
           "pressure_raw=%u submits=%lu rejected=%lu timer_ticks=%lu last_status=0x%08lX\n",
           (unsigned long long)st.State.ReportsEmitted,
           (unsigned long long)st.State.ReportsDropped,
           (unsigned long long)st.State.PanelSamples,
           (unsigned long long)st.State.BleSamples,
           (unsigned long long)st.State.BleRejectedReplay,
           (unsigned long long)st.State.BleRejectedLength,
           (unsigned long long)st.State.BleDisconnects,
           (unsigned long long)st.State.PanelTimeouts,
           (unsigned)st.State.BleLastRaw,
           (unsigned long)st.SubmitCount,
           (unsigned long)st.RejectedCount,
           (unsigned long)st.TimerTicks,
           (unsigned long)st.LastNtStatus);
    return TRUE;
}

/* Probe attributes and caps on a zero-access handle.  A zero-access open is
 * permitted even when Windows owns the collection exclusively, so the bridge
 * can classify every HID candidate without disturbing the inbox mouse and
 * keyboard drivers. */
static BOOL ProbeCaps(READER *r, const WCHAR *path, DWORD *probeErr)
{
    HANDLE h;
    HIDD_ATTRIBUTES attrs;
    PHIDP_PREPARSED_DATA prep = NULL;
    HIDP_CAPS caps;
    NTSTATUS nt;

    ZeroMemory(r, sizeof(*r));
    r->h = INVALID_HANDLE_VALUE;
    wcscpy_s(r->path, MAX_PATH, path);
    *probeErr = ERROR_SUCCESS;

    h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        /* Some stacks refuse even a zero-access open; a read-only open still
         * lets --list show the collection instead of losing it entirely. */
        DWORD zeroErr = GetLastError();
        h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            *probeErr = zeroErr;
            return FALSE;
        }
    }

    ZeroMemory(&attrs, sizeof(attrs));
    attrs.Size = sizeof(attrs);
    if (!HidD_GetAttributes(h, &attrs)) {
        *probeErr = GetLastError();
        CloseHandle(h);
        return FALSE;
    }
    r->vid = attrs.VendorID;
    r->pid = attrs.ProductID;

    ZeroMemory(&caps, sizeof(caps));
    if (HidD_GetPreparsedData(h, &prep)) {
        nt = HidP_GetCaps(prep, &caps);
        HidD_FreePreparsedData(prep);
        if (nt == HIDP_STATUS_SUCCESS) {
            r->page = caps.UsagePage;
            r->usage = caps.Usage;
            r->inputLen = caps.InputReportByteLength;
        }
    }
    CloseHandle(h);
    r->kind = UkeBridgeClassifyHid(r->vid, r->pid, r->page, r->usage, r->inputLen);
    return TRUE;
}

/* Open a reader for real I/O using the caps already probed into r.  Mouse and
 * keyboard collections reach this point only in --list mode, where the
 * resulting error (5 or 32) is reported but no handle is kept. */
static BOOL OpenReaderHandle(READER *r, DWORD *openErr)
{
    *openErr = ERROR_SUCCESS;
    r->ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (r->ev == NULL) {
        *openErr = GetLastError();
        return FALSE;
    }
    r->h = CreateFileW(r->path, GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED, NULL);
    if (r->h == INVALID_HANDLE_VALUE) {
        r->h = CreateFileW(r->path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, NULL);
        if (r->h == INVALID_HANDLE_VALUE) {
            *openErr = GetLastError();
            CloseHandle(r->ev);
            r->ev = NULL;
            return FALSE;
        }
    }
    (void)HidD_SetNumInputBuffers(r->h, 64);
    return TRUE;
}

static BOOL IssueRead(READER *r, DWORD *outErr)
{
    DWORD got = 0;
    DWORD err;
    if (outErr != NULL) {
        *outErr = ERROR_SUCCESS;
    }
    if (r == NULL || r->h == INVALID_HANDLE_VALUE) {
        if (outErr != NULL) {
            *outErr = ERROR_INVALID_HANDLE;
        }
        return FALSE;
    }
    ZeroMemory(&r->ov, sizeof(r->ov));
    ResetEvent(r->ev);
    r->ov.hEvent = r->ev;
    if (ReadFile(r->h, r->buf, sizeof(r->buf), &got, &r->ov)) {
        /* Completed synchronously: process on the next loop by forcing event. */
        r->readOutstanding = TRUE;
        SetEvent(r->ev);
        return TRUE;
    }
    err = GetLastError();
    if (err == ERROR_IO_PENDING) {
        r->readOutstanding = TRUE;
        return TRUE;
    }
    if (outErr != NULL) {
        *outErr = err;
    }
    r->errors++;
    return FALSE;
}

static void LogReport(READER *r, const BYTE *data, DWORD len)
{
    char line[512];
    char hex[256];
    DWORD copy = (len > 64U) ? 64U : len;
    ULONG now = GetTickCount();

    HexEncode(data, copy, hex, sizeof(hex));
    sprintf_s(line, sizeof(line),
              "{\"type\":\"hid\",\"kind\":%d,\"usage_page\":%u,\"usage\":%u,"
              "\"len\":%lu,\"data\":\"%s\"}",
              (int)r->kind, (unsigned)r->page, (unsigned)r->usage,
              (unsigned long)len, hex);
    if (r->reports < 8U || (now - r->lastLogMs) >= 1000U) {
        LogLine(line);
        r->lastLogMs = now;
    }
    r->reports++;
}

static void ProcessTouch(READER *r, const BYTE *data, DWORD len)
{
    DWORD count;
    DWORD i;

    UNREFERENCED_PARAMETER(r);
    if (len < 104U || data == NULL || data[0] != UKE_TOUCH_REPORT_ID_INPUT) {
        return;
    }
    /* data includes the report id: 10-byte contacts start at data[1], count at data[101]. */
    count = data[101];
    if (count > UKE_TOUCH_MAX_CONTACTS) {
        count = UKE_TOUCH_MAX_CONTACTS;
    }
    for (i = 0; i < count; ++i) {
        DWORD off = 1U + i * 10U;
        UCHAR flags = data[off];
        USHORT x = (USHORT)(data[off + 2] | ((USHORT)data[off + 3] << 8));
        USHORT y = (USHORT)(data[off + 4] | ((USHORT)data[off + 5] << 8));
        if ((flags & 0x01U) != 0U) {
            g_lastTouchX = x;
            g_lastTouchY = y;
            (void)SubmitPanel(x, y, 1, 0);
            g_touchCount++;
            return;
        }
    }
    (void)SubmitPanel(g_lastTouchX, g_lastTouchY, 0, 0);
}

static void ProcessBle(READER *r, const BYTE *data, DWORD len)
{
    BYTE id;
    const BYTE *body;
    DWORD bodyLen;
    ULONG now;

    if (len == 0U || !UkeBridgeMatchesBleReport(r->kind, data[0], len)) {
        return;
    }

    id = data[0];
    body = data + 1;
    bodyLen = len - 1U;

    if (g_pressureOnly && id == UKE_PEN_BLE_ID_PRESSURE) {
        FILETIME stamp;
        ULARGE_INTEGER utc;
        char line[192], hex[64];
        GetSystemTimePreciseAsFileTime(&stamp);
        HexEncode(data, len, hex, sizeof(hex));
        utc.LowPart = stamp.dwLowDateTime;
        utc.HighPart = stamp.dwHighDateTime;
        sprintf_s(line, sizeof(line),
                  "{\"type\":\"pressure_input\",\"filetime\":%llu,\"pid\":%u,\"raw_u16\":%u,\"report_hex\":\"%s\"}",
                  (unsigned long long)utc.QuadPart, (unsigned)r->pid,
                  (unsigned)(body[0] | (body[1] << 8)), hex);
        LogLine(line);
    }
    now = GetTickCount();
    g_bleCount[id]++;
    g_bleLastMs[id] = now;
    if (g_linkTracker.linkUp) {
        (void)SubmitBle((ULONG)id, body, bodyLen);
    }
}

static void ProcessReader(READER *r, DWORD bytes)
{
    if (bytes == 0) {
        return;
    }
    if (r->kind == KIND_TOUCH) {
        ProcessTouch(r, r->buf, bytes);
        LogReport(r, r->buf, bytes);
    } else if (r->kind == KIND_BLE_PRESSURE || r->kind == KIND_BLE_MOTION) {
        ProcessBle(r, r->buf, bytes);
        LogReport(r, r->buf, bytes);
    } else {
        LogReport(r, r->buf, bytes);
    }
}

static BOOL SameCandidateKey(const CANDIDATE_KEY *a, const CANDIDATE_KEY *b)
{
    return a->vid == b->vid && a->pid == b->pid &&
           a->page == b->page && a->usage == b->usage &&
           a->inputLen == b->inputLen;
}

static BOOL ReaderMatchesKey(const READER *r, const CANDIDATE_KEY *key)
{
    return r->vid == key->vid && r->pid == key->pid &&
           r->page == key->page && r->usage == key->usage &&
           r->inputLen == key->inputLen;
}

static BOOL CandidateKeyWasLogged(const CANDIDATE_KEY *key)
{
    int i;
    for (i = 0; i < g_loggedKeyCount; ++i) {
        if (SameCandidateKey(&g_loggedKeys[i], key)) {
            return TRUE;
        }
    }
    if (g_loggedKeyCount < MAX_CANDIDATES) {
        g_loggedKeys[g_loggedKeyCount++] = *key;
    }
    return FALSE;
}

static BOOL IsReaderKindOpenable(READER_KIND kind)
{
    return kind == KIND_TOUCH || kind == KIND_BLE_PRESSURE || kind == KIND_BLE_MOTION;
}

static void LogCandidate(const READER *r, BOOL openTried, DWORD openErr)
{
    char line[768];

    if (openTried && openErr != ERROR_SUCCESS) {
        sprintf_s(line, sizeof(line),
                  "{\"type\":\"hid_candidate\",\"vid\":\"%04x\",\"pid\":\"%04x\","
                  "\"usage_page\":%u,\"usage\":%u,\"input_len\":%u,\"kind\":%d,"
                  "\"open_err\":%lu,\"windows_owned\":%s}",
                  (unsigned)r->vid, (unsigned)r->pid,
                  (unsigned)r->page, (unsigned)r->usage,
                  (unsigned)r->inputLen, (int)r->kind,
                  (unsigned long)openErr,
                  (openErr == ERROR_ACCESS_DENIED ||
                   openErr == ERROR_SHARING_VIOLATION) ? "true" : "false");
    } else if (openTried) {
        sprintf_s(line, sizeof(line),
                  "{\"type\":\"hid_candidate\",\"vid\":\"%04x\",\"pid\":\"%04x\","
                  "\"usage_page\":%u,\"usage\":%u,\"input_len\":%u,\"kind\":%d,"
                  "\"open_ok\":true}",
                  (unsigned)r->vid, (unsigned)r->pid,
                  (unsigned)r->page, (unsigned)r->usage,
                  (unsigned)r->inputLen, (int)r->kind);
    } else {
        sprintf_s(line, sizeof(line),
                  "{\"type\":\"hid_candidate\",\"vid\":\"%04x\",\"pid\":\"%04x\","
                  "\"usage_page\":%u,\"usage\":%u,\"input_len\":%u,\"kind\":%d}",
                  (unsigned)r->vid, (unsigned)r->pid,
                  (unsigned)r->page, (unsigned)r->usage,
                  (unsigned)r->inputLen, (int)r->kind);
    }
    LogLine(line);
}

static void PrintCandidate(const READER *r, BOOL openTried, DWORD openErr)
{
    if (openTried && openErr != ERROR_SUCCESS) {
        printf("%04x:%04x page=0x%02x usage=0x%02x input=%u kind=%d "
               "open_err=%lu%s\n",
               (unsigned)r->vid, (unsigned)r->pid,
               (unsigned)r->page, (unsigned)r->usage,
               (unsigned)r->inputLen, (int)r->kind, (unsigned long)openErr,
               (openErr == ERROR_ACCESS_DENIED ||
                openErr == ERROR_SHARING_VIOLATION) ? " (windows-owned)" : "");
    } else if (openTried) {
        printf("%04x:%04x page=0x%02x usage=0x%02x input=%u kind=%d open=ok\n",
               (unsigned)r->vid, (unsigned)r->pid,
               (unsigned)r->page, (unsigned)r->usage,
               (unsigned)r->inputLen, (int)r->kind);
    } else {
        printf("%04x:%04x page=0x%02x usage=0x%02x input=%u kind=%d\n",
               (unsigned)r->vid, (unsigned)r->pid,
               (unsigned)r->page, (unsigned)r->usage,
               (unsigned)r->inputLen, (int)r->kind);
    }
}

static BOOL ReaderActive(const READER *r)
{
    return r->h != INVALID_HANDLE_VALUE && !r->retiring;
}

static void CloseReader(READER *r)
{
    DWORD bytes;

    if (r->readOutstanding) {
        if (!r->retiring) {
            r->retiring = TRUE;
            (void)CancelIoEx(r->h, &r->ov);
        }
        if (!GetOverlappedResult(r->h, &r->ov, &bytes, FALSE) &&
            GetLastError() == ERROR_IO_INCOMPLETE) {
            return;
        }
    }
    if (r->h != INVALID_HANDLE_VALUE && r->h != NULL) {
        CloseHandle(r->h);
    }
    if (r->ev != NULL) {
        CloseHandle(r->ev);
    }
    ZeroMemory(r, sizeof(*r));
    r->h = INVALID_HANDLE_VALUE;
}

static const READER *FindPressureReader(const READER *readers, int count)
{
    for (int i = 0; i < count; ++i) {
        if (ReaderActive(&readers[i]) && readers[i].kind == KIND_BLE_PRESSURE) {
            return &readers[i];
        }
    }
    return NULL;
}

static void CloseUnanchoredMotion(READER *readers, int count)
{
    if (FindPressureReader(readers, count) != NULL) return;
    g_activePenAncestor[0] = L'\0';
    for (int i = 0; i < count; ++i) {
        if (ReaderActive(&readers[i]) && readers[i].kind == KIND_BLE_MOTION) {
            CloseReader(&readers[i]);
        }
    }
}

static READER *AcquireReaderSlot(READER *readers, int *readerCount)
{
    int i;
    for (i = 0; i < *readerCount; ++i) {
        if (readers[i].h == INVALID_HANDLE_VALUE) {
            return &readers[i];
        }
    }
    if (*readerCount < MAX_READERS) {
        return &readers[(*readerCount)++];
    }
    return NULL;
}

static int ValidReaderCount(const READER *readers, int count)
{
    int i;
    int valid = 0;
    for (i = 0; i < count; ++i) {
        if (ReaderActive(&readers[i])) {
            valid++;
        }
    }
    return valid;
}

/* A supervised pressure-only run accepts one measured 48-bit PMIC address. */
static BOOL SetPressureAddress(const char *text)
{
    char digits[13] = {0};
    unsigned n = 0;
    size_t length = strlen(text);
    if (length != 12 && length != 17) return FALSE;
    for (size_t i = 0; i < length; ++i) {
        if (length == 17 && i % 3 == 2) {
            if (text[i] != ':') return FALSE;
            continue;
        }
        if (!isxdigit((unsigned char)text[i]) || n >= 12) return FALSE;
        digits[n++] = (char)toupper((unsigned char)text[i]);
    }
    if (!n || strcmp(digits, "000000000000") == 0) return FALSE;
    swprintf_s(g_pressureAncestor, _countof(g_pressureAncestor), L"BTHLE\\DEV_%hs\\", digits);
    return TRUE;
}

static BOOL GetBlePenAncestor(DEVINST node, WCHAR *out, size_t capacity)
{
    static const WCHAR prefix[] = L"BTHLE\\DEV_";
    const size_t prefixLength = _countof(prefix) - 1U;
    const size_t ancestorLength = prefixLength + 13U;
    WCHAR id[MAX_DEVICE_ID_LEN];
    if (capacity <= ancestorLength) return FALSE;
    for (unsigned depth = 0; depth < 32; ++depth) {
        DEVINST parent = 0;
        if (CM_Get_Device_IDW(node, id, _countof(id), 0) != CR_SUCCESS) return FALSE;
        if (_wcsnicmp(id, prefix, prefixLength) == 0 &&
            wcslen(id) >= ancestorLength && id[ancestorLength - 1U] == L'\\') {
            for (size_t i = prefixLength; i < ancestorLength - 1U; ++i) {
                if (!iswxdigit(id[i])) return FALSE;
            }
            CopyMemory(out, id, ancestorLength * sizeof(*out));
            out[ancestorLength] = L'\0';
            return TRUE;
        }
        if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS) return FALSE;
        node = parent;
    }
    return FALSE;
}

static int EnumerateReaders(READER *readers, int *readerCount,
                            BOOL openReaders, BOOL probeOpenErrors,
                            BOOL verbose, int *outPruned)
{
    HDEVINFO devs;
    GUID hidGuid;
    DWORD index = 0;
    SP_DEVICE_INTERFACE_DATA ifData;
    DWORD candidates = 0;
    CANDIDATE_KEY seen[MAX_CANDIDATES];
    BOOL openSeen[MAX_READERS];
    BOOL truncated = FALSE;
    int seenCount = 0;
    int opened = 0;
    int pruned = 0;
    int i;

    if (outPruned != NULL) {
        *outPruned = 0;
    }
    ZeroMemory(openSeen, sizeof(openSeen));
    if (openReaders) {
        CloseUnanchoredMotion(readers, *readerCount);
    }

    HidD_GetHidGuid(&hidGuid);
    devs = SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) {
        return 0;
    }
    ZeroMemory(&ifData, sizeof(ifData));
    ifData.cbSize = sizeof(ifData);

    while (SetupDiEnumDeviceInterfaces(devs, NULL, &hidGuid, index, &ifData)) {
        DWORD needed = 0;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail;
        SP_DEVINFO_DATA node = {sizeof(SP_DEVINFO_DATA)};
        READER probe;
        CANDIDATE_KEY key;
        DWORD probeErr = ERROR_SUCCESS;
        DWORD openErr = ERROR_SUCCESS;
        BOOL attempted = FALSE;
        BOOL duplicate = FALSE;
        BOOL alreadyOpen = FALSE;
        WCHAR penAncestor[_countof(g_activePenAncestor)] = {0};

        index++;
        if (candidates++ >= MAX_CANDIDATES) {
            truncated = TRUE;
            break;
        }
        (void)SetupDiGetDeviceInterfaceDetailW(devs, &ifData, NULL, 0, &needed, NULL);
        if (needed == 0) {
            continue;
        }
        detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)HeapAlloc(GetProcessHeap(),
                                                              HEAP_ZERO_MEMORY, needed);
        if (detail == NULL) {
            continue;
        }
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(devs, &ifData, detail, needed, &needed, &node)) {
            HeapFree(GetProcessHeap(), 0, detail);
            continue;
        }
        /* Fast-path: mark already-open readers as still present in PnP without
         * opening a redundant probe handle. */
        if (openReaders) {
            for (i = 0; i < *readerCount && i < MAX_READERS; ++i) {
                if (readers[i].h != INVALID_HANDLE_VALUE &&
                    _wcsicmp(readers[i].path, detail->DevicePath) == 0) {
                    openSeen[i] = ReaderActive(&readers[i]);
                    alreadyOpen = TRUE;
                    break;
                }
            }
            if (alreadyOpen) {
                HeapFree(GetProcessHeap(), 0, detail);
                continue;
            }
        }
        if (g_pressureAncestor[0] &&
            (!GetBlePenAncestor(node.DevInst, penAncestor, _countof(penAncestor)) ||
             _wcsicmp(penAncestor, g_pressureAncestor) != 0)) {
            HeapFree(GetProcessHeap(), 0, detail);
            continue;
        }
        if (!ProbeCaps(&probe, detail->DevicePath, &probeErr)) {
            ULONGLONG errKey = (((ULONGLONG)(index - 1U)) << 32) | (ULONGLONG)probeErr;
            BOOL errLogged = FALSE;
            for (i = 0; i < g_loggedProbeErrCount; ++i) {
                if (g_loggedProbeErrKeys[i] == errKey) {
                    errLogged = TRUE;
                    break;
                }
            }
            if (!errLogged) {
                char line[192];
                if (g_loggedProbeErrCount < MAX_CANDIDATES) {
                    g_loggedProbeErrKeys[g_loggedProbeErrCount++] = errKey;
                }
                sprintf_s(line, sizeof(line),
                          "{\"type\":\"hid_probe_error\",\"index\":%lu,\"err\":%lu}",
                          (unsigned long)(index - 1U), (unsigned long)probeErr);
                LogLine(line);
            }
            if (verbose) {
                printf("hid_probe_error index=%lu err=%lu%s\n",
                       (unsigned long)(index - 1U), (unsigned long)probeErr,
                       (probeErr == ERROR_ACCESS_DENIED ||
                        probeErr == ERROR_SHARING_VIOLATION) ?
                           " (windows-owned)" : "");
            }
            HeapFree(GetProcessHeap(), 0, detail);
            continue;
        }
        HeapFree(GetProcessHeap(), 0, detail);

        if (g_pressureOnly &&
            (probe.pid != g_pressurePid || probe.kind != KIND_BLE_PRESSURE)) continue;
        if (g_bleOnly && probe.kind == KIND_TOUCH) continue;
        if (openReaders && IsReaderKindOpenable(probe.kind) && probe.kind != KIND_TOUCH) {
            if (probe.kind == KIND_BLE_PRESSURE && g_activePenAncestor[0]) continue;
            if (probe.kind == KIND_BLE_MOTION && !g_activePenAncestor[0]) continue;
            if (!penAncestor[0] &&
                !GetBlePenAncestor(node.DevInst, penAncestor, _countof(penAncestor))) continue;
            if (g_activePenAncestor[0] && _wcsicmp(penAncestor, g_activePenAncestor) != 0) continue;
        }

        key.vid = probe.vid;
        key.pid = probe.pid;
        key.page = probe.page;
        key.usage = probe.usage;
        key.inputLen = probe.inputLen;
        for (i = 0; i < seenCount; ++i) {
            if (SameCandidateKey(&seen[i], &key)) {
                duplicate = TRUE;
                break;
            }
        }
        if (!duplicate) {
            for (i = 0; i < *readerCount; ++i) {
                if (ReaderActive(&readers[i]) && ReaderMatchesKey(&readers[i], &key)) {
                    duplicate = TRUE;
                    break;
                }
            }
        }
        if (duplicate) {
            continue;
        }
        if (seenCount < MAX_CANDIDATES) {
            seen[seenCount++] = key;
        }

        if (openReaders && IsReaderKindOpenable(probe.kind)) {
            /* Never move a READER once its read is pending: the kernel keeps
             * the OVERLAPPED address, so a reader lives in one fixed slot
             * until it is closed. */
            READER *slot = AcquireReaderSlot(readers, readerCount);
            if (slot != NULL) {
                int slotIdx = (int)(slot - readers);
                *slot = probe;
                attempted = TRUE;
                if (OpenReaderHandle(slot, &openErr)) {
                    DWORD readErr = ERROR_SUCCESS;
                    if (IssueRead(slot, &readErr)) {
                        if (slot->kind == KIND_BLE_PRESSURE) {
                            wcscpy_s(g_activePenAncestor, _countof(g_activePenAncestor), penAncestor);
                        }
                        opened++;
                        if (slotIdx >= 0 && slotIdx < MAX_READERS) {
                            openSeen[slotIdx] = TRUE;
                        }
                    } else {
                        openErr = readErr;
                        CloseReader(slot);
                    }
                } else {
                    CloseReader(slot);
                }
            }
        } else if (probeOpenErrors) {
            READER tmp = probe;
            attempted = TRUE;
            if (OpenReaderHandle(&tmp, &openErr)) {
                CloseReader(&tmp);
            }
        }

        if (!CandidateKeyWasLogged(&key)) {
            LogCandidate(&probe, attempted, openErr);
        }
        if (verbose) {
            PrintCandidate(&probe, attempted, openErr);
        }
    }
    SetupDiDestroyDeviceInfoList(devs);

    /* Prune any open reader whose PnP HID interface vanished while idle (e.g.,
     * BLE sleep/removal where ReadFile did not immediately fail). */
    if (openReaders && !truncated) {
        for (i = 0; i < *readerCount && i < MAX_READERS; ++i) {
            if (ReaderActive(&readers[i]) && !openSeen[i]) {
                char line[192];
                sprintf_s(line, sizeof(line),
                          "{\"type\":\"reader_vanished\",\"kind\":%d,\"vid\":\"%04x\",\"pid\":\"%04x\"}",
                          (int)readers[i].kind, (unsigned)readers[i].vid, (unsigned)readers[i].pid);
                LogLine(line);
                CloseReader(&readers[i]);
                pruned++;
            }
        }
        CloseUnanchoredMotion(readers, *readerCount);
    }
    if (outPruned != NULL) {
        *outPruned = pruned;
    }
    return opened;
}

static void CloseReaders(READER *readers, int count)
{
    int i;
    for (i = 0; i < count; ++i) {
        CloseReader(&readers[i]);
    }
}

static void RequestStop(void)
{
    InterlockedExchange(&g_run, 0);
    if (g_stopEvent != NULL) {
        (void)SetEvent(g_stopEvent);
    }
}

static BOOL WINAPI CtrlHandler(DWORD type)
{
    UNREFERENCED_PARAMETER(type);
    RequestStop();
    return TRUE;
}

static int InjectDemo(void)
{
    int i;
    char line[256];
    if (!OpenDriver()) {
        return 3;
    }
    (void)SubmitConnected(1, UKE_PEN_MODEL_M80P);
    for (i = 0; i < 160; ++i) {
        ULONG x = (ULONG)(800 + i * 9);
        ULONG y = (ULONG)(700 + (i % 40) * 9);
        BYTE pressure[14];
        USHORT raw = (USHORT)(0x0100 + i * 0x0030);
        if (raw > 0x3F00U) {
            raw = 0x3F00U;
        }
        ZeroMemory(pressure, sizeof(pressure));
        pressure[0] = (BYTE)(raw & 0xFFU);
        pressure[1] = (BYTE)(raw >> 8);
        (void)SubmitPanel(x, y, 1, 0);
        (void)SubmitBle(5U, pressure, sizeof(pressure));
        Sleep(8);
        if ((i % 20) == 0) {
            sprintf_s(line, sizeof(line),
                      "{\"type\":\"inject\",\"i\":%d,\"x\":%lu,\"y\":%lu,\"pressure\":%u}",
                      i, (unsigned long)x, (unsigned long)y, (unsigned)raw);
            LogLine(line);
        }
    }
    (void)SubmitPanel(800, 700, 0, 0);
    (void)SubmitBle(5U, (const BYTE *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 14U);
    Sleep(100);
    PrintStatus();
    CloseDriver();
    return 0;
}

static LRESULT CALLBACK DeviceNotifyWndProc(HWND hwnd, UINT msg,
                                            WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_DEVICECHANGE) {
        if (g_devEvent != NULL) {
            (void)SetEvent(g_devEvent);
        }
        return TRUE;
    }
    if (msg == WM_POWERBROADCAST) {
        if (wParam == PBT_APMSUSPEND) {
            InterlockedExchange(&g_powerSuspend, 1);
            if (g_devEvent != NULL) {
                (void)SetEvent(g_devEvent);
            }
            return TRUE;
        }
        if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
            InterlockedExchange(&g_powerResume, 1);
            if (g_devEvent != NULL) {
                (void)SetEvent(g_devEvent);
            }
            return TRUE;
        }
    }
    if (msg == WM_ENDSESSION || msg == WM_CLOSE) {
        RequestStop();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* Windows sends WM_DEVICECHANGE to a registered window; the message pump in
 * the run loop turns it into g_devEvent, which forces an immediate re-scan.
 * The 2 s poll remains as a fallback when registration is unavailable. */
static BOOL SetupDeviceNotify(void)
{
    WNDCLASSW wc;
    DEV_BROADCAST_DEVICEINTERFACE_W filter;
    GUID hidGuid;
    HINSTANCE inst = (HINSTANCE)GetModuleHandleW(NULL);

    g_devEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_devEvent == NULL) {
        return FALSE;
    }
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = DeviceNotifyWndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"UkePenBridgeDeviceNotify";
    if (RegisterClassW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        CloseHandle(g_devEvent);
        g_devEvent = NULL;
        return FALSE;
    }
    g_devWnd = CreateWindowExW(0, wc.lpszClassName, L"UkePenBridge", 0,
                               0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (g_devWnd == NULL) {
        CloseHandle(g_devEvent);
        g_devEvent = NULL;
        return FALSE;
    }
    HidD_GetHidGuid(&hidGuid);
    ZeroMemory(&filter, sizeof(filter));
    filter.dbcc_size = (DWORD)sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = hidGuid;
    g_devNotify = RegisterDeviceNotificationW(g_devWnd, &filter,
                                              DEVICE_NOTIFY_WINDOW_HANDLE);
    return g_devNotify != NULL;
}

static void CleanupDeviceNotify(void)
{
    if (g_devNotify != NULL) {
        (void)UnregisterDeviceNotification(g_devNotify);
        g_devNotify = NULL;
    }
    if (g_devWnd != NULL) {
        DestroyWindow(g_devWnd);
        g_devWnd = NULL;
    }
    if (g_devEvent != NULL) {
        CloseHandle(g_devEvent);
        g_devEvent = NULL;
    }
}

static void PumpMessages(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static BOOL BridgeSubmitConnectedAdapter(void *ctx, UCHAR connected, UCHAR penModel)
{
    UNREFERENCED_PARAMETER(ctx);
    return SubmitConnected(connected, penModel);
}

static BOOL BridgeSubmitDisconnectAdapter(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    return SubmitDisconnect();
}

static void SyncLinkState(BOOL dumpOnly, const READER *readers, int count)
{
    const READER *pressure;
    BOOL changed = FALSE;
    UCHAR model;
    char line[160];

    if (dumpOnly) {
        return;
    }
    /* Report 5 establishes the pen link and identifies the selected model. */
    pressure = FindPressureReader(readers, count);
    model = UKE_PEN_MODEL_DEFAULT;
    if (pressure != NULL) {
        model = pressure->pid == UKE_PEN_PID_FOCUS_PRO ? UKE_PEN_MODEL_P81C : UKE_PEN_MODEL_M80P;
    }
    g_linkTracker.driverOpen = (g_drv != INVALID_HANDLE_VALUE);
    (void)UkeBridgeSyncLink(&g_linkTracker, pressure != NULL, model,
                            BridgeSubmitConnectedAdapter,
                            BridgeSubmitDisconnectAdapter,
                            NULL, &changed);
    if (changed) {
        sprintf_s(line, sizeof(line),
                  "{\"type\":\"ble_link\",\"connected\":%s,\"model\":%u,\"readers\":%d}",
                  g_linkTracker.linkUp ? "true" : "false",
                  (unsigned)g_linkTracker.lastModel,
                  ValidReaderCount(readers, count));
        LogLine(line);
    }
}

static int RunBridge(int seconds, BOOL dumpOnly)
{
    /* An HID stack may complete cancellation during process exit. Keep its
     * OVERLAPPED, event and buffer alive until then. */
    static READER readers[MAX_READERS];
    UKE_BRIDGE_BACKOFF backoff;
    int count = 0;
    int opened;
    int pruned = 0;
    int valid;
    ULONGLONG end;
    ULONGLONG now;
    BOOL devEventPending = TRUE;
    BOOL waitingLogged = FALSE;
    BOOL suspended = FALSE;
    int i;
    int rc = 0;

    if (!dumpOnly) {
        DWORD mutexErr = ERROR_SUCCESS;
        UKE_BRIDGE_INSTANCE_STATUS instStatus =
            UkeBridgeAcquireSingleInstance(g_mutexName, &g_instanceMutex, &mutexErr);
        if (instStatus == UKE_BRIDGE_INSTANCE_ALREADY_RUNNING) {
            char line[256];
            sprintf_s(line, sizeof(line),
                      "{\"type\":\"already_running\",\"mutex\":\"%ls\",\"err\":%lu}",
                      g_mutexName, (unsigned long)mutexErr);
            LogLine(line);
            printf("UkePenBridge already running (mutex %ls); exiting cleanly\n", g_mutexName);
            return 0;
        }
        if (instStatus == UKE_BRIDGE_INSTANCE_ERROR) {
            char line[256];
            sprintf_s(line, sizeof(line),
                      "{\"type\":\"mutex_error\",\"mutex\":\"%ls\",\"err\":%lu}",
                      g_mutexName, (unsigned long)mutexErr);
            LogLine(line);
            printf("warning: CreateMutex failed err=%lu; continuing\n", (unsigned long)mutexErr);
        }
    }

    ZeroMemory(readers, sizeof(readers));
    ZeroMemory(&g_linkTracker, sizeof(g_linkTracker));
    for (i = 0; i < MAX_READERS; ++i) {
        readers[i].h = INVALID_HANDLE_VALUE;
    }

    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (InterlockedCompareExchange(&g_run, 1, 1) == 0 && g_stopEvent != NULL) {
        (void)SetEvent(g_stopEvent);
    }

    if (!dumpOnly && !OpenDriver()) {
        printf("warning: \\\\.\\UkePen not available; will retry on each scan\n");
    }
    if (!SetupDeviceNotify()) {
        LogLine("{\"type\":\"device_notify_unavailable\"}");
    }

    now = GetTickCount64();
    end = (seconds > 0) ? (now + (ULONGLONG)seconds * 1000ULL) : 0ULL;
    UkeBridgeBackoffInit(&backoff, now);

    while (InterlockedCompareExchange(&g_run, 1, 1) != 0) {
        HANDLE waitHandles[MAX_READERS + 2];
        DWORD waitCount = 0;
        DWORD waitMs;
        DWORD waitResult;
        int idx;
        BOOL hadReaderFailure = FALSE;

        PumpMessages();
        if (g_devEvent != NULL &&
            WaitForSingleObject(g_devEvent, 0) == WAIT_OBJECT_0) {
            ResetEvent(g_devEvent);
            devEventPending = TRUE;
        }

        if (InterlockedExchange(&g_powerSuspend, 0) != 0) {
            LogLine("{\"type\":\"power_suspend\"}");
            suspended = TRUE;
            for (i = 0; i < count; ++i) {
                if (ReaderActive(&readers[i]) && readers[i].kind == KIND_BLE_PRESSURE) {
                    CloseReader(&readers[i]);
                }
            }
            CloseUnanchoredMotion(readers, count);
            SyncLinkState(dumpOnly, readers, count);
        }
        if (InterlockedExchange(&g_powerResume, 0) != 0) {
            LogLine("{\"type\":\"power_resume\"}");
            suspended = FALSE;
            devEventPending = TRUE;
        }

        now = GetTickCount64();
        if (end != 0 && now >= end) {
            break;
        }
        if (!suspended && UkeBridgeBackoffCanScan(&backoff, now, devEventPending)) {
            if (!dumpOnly && g_drv == INVALID_HANDLE_VALUE && OpenDriver()) {
                g_linkTracker.driverReopens++;
                LogLine("{\"type\":\"driver_open_retry\",\"ok\":1}");
                printf("UkePen driver opened on rescan\n");
            }
            pruned = 0;
            opened = EnumerateReaders(readers, &count, TRUE, FALSE, FALSE, &pruned);
            valid = ValidReaderCount(readers, count);
            if (pruned > 0) {
                UkeBridgeBackoffOnFailure(&backoff, GetTickCount64());
                waitingLogged = FALSE;
            }
            if (opened > 0) {
                char line[160];
                sprintf_s(line, sizeof(line),
                          "{\"type\":\"reader_scan\",\"opened\":%d,\"readers\":%d}",
                          opened, valid);
                LogLine(line);
                printf("opened %d HID reader(s), %d total\n", opened, valid);
                waitingLogged = FALSE;
            } else if (valid == 0 && !waitingLogged) {
                LogLine("{\"type\":\"reader_scan\",\"readers\":0,\"waiting\":true}");
                printf("no HID readers yet; waiting for a device "
                       "(re-scan every 2 s)\n");
                waitingLogged = TRUE;
            }
            SyncLinkState(dumpOnly, readers, count);
            devEventPending = FALSE;
            UkeBridgeBackoffScheduleNextPoll(&backoff, GetTickCount64());
        }

        now = GetTickCount64();
        if (end != 0 && now >= end) {
            break;
        }

        if (g_stopEvent != NULL) {
            waitHandles[waitCount++] = g_stopEvent;
        }
        if (g_devEvent != NULL) {
            waitHandles[waitCount++] = g_devEvent;
        }
        for (i = 0; i < count; ++i) {
            if (readers[i].h != INVALID_HANDLE_VALUE && readers[i].ev != NULL) {
                waitHandles[waitCount++] = readers[i].ev;
            }
        }

        waitMs = UkeBridgeComputeWaitMs(suspended ? NULL : &backoff, now, end,
                                        ValidReaderCount(readers, count) > 0,
                                        devEventPending);
        waitResult = MsgWaitForMultipleObjects(waitCount, waitHandles, FALSE,
                                               waitMs, QS_ALLINPUT);
        if (waitResult == WAIT_FAILED) {
            char line[160];
            sprintf_s(line, sizeof(line),
                      "{\"type\":\"wait_failed\",\"err\":%lu}",
                      (unsigned long)GetLastError());
            LogLine(line);
            Sleep(waitMs);
            continue;
        }
        if (waitResult == WAIT_TIMEOUT ||
            waitResult == WAIT_OBJECT_0 + waitCount) {
            continue;
        }
        if (InterlockedCompareExchange(&g_run, 1, 1) == 0) {
            break;
        }

        for (idx = 0; idx < count; ++idx) {
            READER *r = &readers[idx];
            DWORD bytes = 0;

            if (r->h == INVALID_HANDLE_VALUE || r->ev == NULL) {
                continue;
            }
            if (WaitForSingleObject(r->ev, 0) != WAIT_OBJECT_0) {
                continue;
            }
            if (r->retiring) {
                CloseReader(r);
                continue;
            }
            if (GetOverlappedResult(r->h, &r->ov, &bytes, FALSE)) {
                r->readOutstanding = FALSE;
                if (bytes == 0) {
                    char line[192];
                    sprintf_s(line, sizeof(line),
                              "{\"type\":\"reader_eof\",\"kind\":%d,\"vid\":\"%04x\",\"pid\":\"%04x\"}",
                              (int)r->kind, (unsigned)r->vid, (unsigned)r->pid);
                    LogLine(line);
                    CloseReader(r);
                    hadReaderFailure = TRUE;
                    continue;
                }
                if (r->kind != KIND_BLE_MOTION || FindPressureReader(readers, count) != NULL) {
                    ProcessReader(r, bytes);
                }
                UkeBridgeBackoffReset(&backoff);
                {
                    DWORD readErr = ERROR_SUCCESS;
                    if (!IssueRead(r, &readErr)) {
                        char line[192];
                        sprintf_s(line, sizeof(line),
                                  "{\"type\":\"reader_error\",\"kind\":%d,\"vid\":\"%04x\",\"pid\":\"%04x\",\"err\":%lu}",
                                  (int)r->kind, (unsigned)r->vid, (unsigned)r->pid,
                                  (unsigned long)readErr);
                        LogLine(line);
                        CloseReader(r);
                        hadReaderFailure = TRUE;
                    }
                }
            } else {
                DWORD err = GetLastError();
                UKE_BRIDGE_READ_ACTION action = UkeBridgeClassifyReadError(err);
                if (action == UKE_BRIDGE_READ_PENDING) {
                    continue;
                }
                r->readOutstanding = FALSE;
                {
                    char line[224];
                    sprintf_s(line, sizeof(line),
                              "{\"type\":\"reader_overlapped_error\",\"kind\":%d,\"vid\":\"%04x\",\"pid\":\"%04x\",\"err\":%lu}",
                              (int)r->kind, (unsigned)r->vid, (unsigned)r->pid,
                              (unsigned long)err);
                    LogLine(line);
                }
                CloseReader(r);
                hadReaderFailure = TRUE;
            }
        }
        if (hadReaderFailure) {
            UkeBridgeBackoffOnFailure(&backoff, GetTickCount64());
            waitingLogged = FALSE;
        }
        CloseUnanchoredMotion(readers, count);
        SyncLinkState(dumpOnly, readers, count);
    }

    if (!dumpOnly) {
        if (g_linkTracker.linkUp || g_linkTracker.disconnectPending) {
            (void)SubmitDisconnect();
            g_linkTracker.linkUp = FALSE;
        }
        PrintStatus();
    }
    CloseReaders(readers, count);
    CleanupDeviceNotify();
    if (g_stopEvent != NULL) {
        CloseHandle(g_stopEvent);
        g_stopEvent = NULL;
    }
    CloseDriver();
    UkeBridgeReleaseSingleInstance(&g_instanceMutex);
    return rc;
}

int main(int argc, char **argv)
{
    int i;
    int rc = 0;
    int seconds = 0;
    BOOL dumpOnly = FALSE;
    BOOL doList = FALSE;
    BOOL doSelfTest = FALSE;
    BOOL doInject = FALSE;
    char logPath[MAX_PATH];

    QueryPerformanceFrequency(&g_qpcFreq);
    InitializeCriticalSection(&g_logLock);
    SetConsoleCtrlHandler(CtrlHandler, TRUE);

    sprintf_s(logPath, sizeof(logPath), "uke_pen_bridge_%lu.jsonl",
              (unsigned long)GetCurrentProcessId());
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--pressure-only") == 0 || strcmp(argv[i], "--pressure-pro") == 0) {
            char *end = NULL;
            long value;
            g_pressurePid = (strcmp(argv[i], "--pressure-pro") == 0)
                ? UKE_PEN_PID_FOCUS_PRO : UKE_PEN_PID_FOCUS;
            g_pressureOnly = TRUE;
            if (i + 2 >= argc) return 2;
            ++i;
            if (!SetPressureAddress(argv[i])) return 2;
            value = strtol(argv[++i], &end, 10);
            if (!end || *end || value < 0 || value > 3600) return 2;
            g_bleOnly = TRUE;
            seconds = (int)value;
        } else if (strcmp(argv[i], "--ble-only") == 0) {
            g_bleOnly = TRUE;
        } else if (strcmp(argv[i], "--mac") == 0) {
            if (i + 1 >= argc) return 2;
            ++i;
            if (!SetPressureAddress(argv[i])) return 2;
        } else if (strcmp(argv[i], "--duration") == 0) {
            char *end = NULL;
            long value;
            if (i + 1 >= argc) return 2;
            value = strtol(argv[++i], &end, 10);
            if (!end || *end || value < 0 || value > 86400) return 2;
            seconds = (int)value;
        } else if (strcmp(argv[i], "--list") == 0) {
            doList = TRUE;
        } else if (strcmp(argv[i], "--selftest") == 0) {
            doSelfTest = TRUE;
        } else if (strcmp(argv[i], "--inject-demo") == 0) {
            doInject = TRUE;
        } else if (strcmp(argv[i], "--dump") == 0) {
            dumpOnly = TRUE;
            if (i + 1 < argc) {
                seconds = atoi(argv[++i]);
            }
        } else if (strcmp(argv[i], "--run") == 0) {
            if (i + 1 < argc) {
                seconds = atoi(argv[++i]);
            }
        } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            strcpy_s(logPath, sizeof(logPath), argv[++i]);
        } else if (strcmp(argv[i], "--no-log") == 0) {
            logPath[0] = '\0';
        } else if (strcmp(argv[i], "--mutex") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (m[0] == '\0' || strlen(m) >= _countof(g_mutexName)) return 2;
            swprintf_s(g_mutexName, _countof(g_mutexName), L"%hs", m);
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: UkePenBridge [--list] [--selftest] [--inject-demo] "
                   "[--dump sec] [--run sec] [--ble-only] [--mac addr] [--duration sec] "
                   "[--pressure-only measured_mac sec | --pressure-pro measured_mac sec] "
                   "[--log path] [--no-log] [--mutex name]\n");
            DeleteCriticalSection(&g_logLock);
            return 0;
        }
    }

    if (logPath[0] != '\0') {
        if (fopen_s(&g_log, logPath, "a") != 0) {
            g_log = NULL;
            printf("warning: cannot open log %s\n", logPath);
        }
    }

    if (doList) {
        READER readers[MAX_READERS];
        int count = 0;
        ZeroMemory(readers, sizeof(readers));
        for (i = 0; i < MAX_READERS; ++i) {
            readers[i].h = INVALID_HANDLE_VALUE;
        }
        EnumerateReaders(readers, &count, FALSE, TRUE, TRUE, NULL);
        CloseReaders(readers, count);
        rc = 0;
    } else if (doSelfTest) {
        if (!OpenDriver()) {
            rc = 3;
        } else {
            rc = PrintStatus() ? 0 : 4;
            CloseDriver();
        }
    } else if (doInject) {
        rc = InjectDemo();
    } else {
        rc = RunBridge(seconds, dumpOnly);
    }

    if (g_log != NULL) {
        fclose(g_log);
    }
    DeleteCriticalSection(&g_logLock);
    return rc;
}

