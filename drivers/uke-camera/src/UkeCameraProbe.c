// SPDX-License-Identifier: MIT
/*
 * UkeCameraProbe.exe - status and live sensor-ID probe for uke_camera.sys (v1, v2 & v3 ABI).
 * Read-only except for the explicit --read-id request.
 *
 * For --front: opens \\.\UkeCameraFront when ACPI\UKEC0002 is enumerated, and seamlessly
 * falls back to \\.\UkeCameraRear via IOCTL_UKE_CAM_READ_FRONT_ID / GET_FRONT_STATUS
 * when only ACPI\UKEC0001 is present in DSDT.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uke_camera_abi.h"

static int DoCaptureRaw(ULONG flags, ULONG settleCnt, ULONG timeoutMs, const char *outPath)
{
    HANDLE h;
    UKE_CAM_CAPTURE_REQ req;
    ULONG expectedFrameBytes = ((flags & UKE_CAM_CAP_FLAG_FRONT) != 0U)
                               ? UKE_CAM_FRONT_FRAME_BYTES : UKE_CAM_MODE2_FRAME_BYTES;
    DWORD bufSize = (DWORD)(sizeof(UKE_CAM_CAPTURE_HDR) + (outPath ? expectedFrameBytes : 0U));
    BYTE *buf;
    DWORD ret = 0;
    BOOL ok;
    const UKE_CAM_CAPTURE_HDR *hdr;

    h = CreateFileW(UKE_CAM_DEVICE_REAR, GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("{\"capture_open\":false,\"err\":%lu}\n", GetLastError());
        return 2;
    }
    buf = (BYTE *)VirtualAlloc(NULL, bufSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) {
        CloseHandle(h);
        printf("{\"capture_alloc\":false}\n");
        return 3;
    }
    ZeroMemory(&req, sizeof(req));
    req.Size      = sizeof(req);
    req.Flags     = flags;
    req.SettleCnt = settleCnt;
    req.TimeoutMs = timeoutMs;

    ok = DeviceIoControl(h, IOCTL_UKE_CAM_CAPTURE_RAW, &req, sizeof(req), buf, bufSize, &ret, NULL);
    if (!ok || ret < sizeof(UKE_CAM_CAPTURE_HDR)) {
        printf("{\"capture_ioctl\":false,\"err\":%lu,\"ret\":%lu}\n", GetLastError(), ret);
        VirtualFree(buf, 0, MEM_RELEASE);
        CloseHandle(h);
        return 4;
    }
    hdr = (const UKE_CAM_CAPTURE_HDR *)buf;
    printf("{\"capture\":true,\"hw_err\":%lu,\"hw_step\":%lu,\"flags\":\"0x%lx\","
           "\"w\":%lu,\"h\":%lu,\"stride\":%lu,\"frame_bytes\":%lu,"
           "\"sens_id\":\"0x%06lx\",\"sid\":\"0x%02lx\",\"regs_written\":%lu,\"stream_on_rb\":\"0x%02lx\","
           "\"csid_ver\":\"0x%08lx\",\"vfe_top_ver\":\"0x%08lx\",\"vfe_bus_ver\":\"0x%08lx\","
           "\"rx_irq\":\"0x%08lx\",\"rdi0_irq\":\"0x%08lx\",\"bufdone_irq\":\"0x%08lx\",\"bus_irq\":\"0x%08lx\","
           "\"total_pkts\":%lu,\"stats_ecc\":%lu,\"crc_err\":%lu,"
           "\"fmt_meas0\":\"0x%08lx\",\"byte_cntr\":%lu,\"wm_addr_stat0\":\"0x%08lx\","
           "\"bus_viol\":\"0x%08lx\",\"bus_ovf\":\"0x%08lx\",\"bus_img_viol\":\"0x%08lx\","
           "\"smmu_slot\":\"0x%lx\",\"smmu_bank\":\"0x%lx\",\"poll_ms\":%lu,"
           "\"non_sentinel\":%lu,\"w0\":\"0x%08lx\",\"w1\":\"0x%08lx\",\"w2\":\"0x%08lx\",\"w3\":\"0x%08lx\","
           "\"s1_clk_mask\":\"0x%lx\",\"unwind_ok\":%lu,"
           "\"qch_st\":\"0x%08lx\",\"camnoc_rt\":\"0x%08lx\",\"camnoc_nrt\":\"0x%08lx\","
           "\"gcc_hf\":\"0x%08lx\",\"gcc_sf\":\"0x%08lx\",\"cesta_nd0\":\"0x%08lx\"}\n",
           hdr->HwError, hdr->LastStep, hdr->FlagsUsed,
           hdr->Width, hdr->Height, hdr->Stride, hdr->FrameBytes,
           hdr->SensId, hdr->SidUsed, hdr->RegsWritten, hdr->StreamOnReadback,
           hdr->CsidHwVer, hdr->VfeTopHwVer, hdr->VfeBusHwVer,
           hdr->RxIrqStat, hdr->Rdi0IrqStat, hdr->BufDoneIrqStat, hdr->BusIrqStat,
           hdr->TotalPkts, hdr->StatsEcc, hdr->TotalCrcErr,
           hdr->FormatMeasure0, hdr->ByteCntrPing, hdr->WmAddrStat0,
           hdr->BusViolation, hdr->BusOverflow, hdr->BusImgSizeViol,
           hdr->SmmuSlot, hdr->SmmuBank, hdr->PollElapsedMs,
           hdr->NonSentinelBytes, hdr->FirstWords[0], hdr->FirstWords[1], hdr->FirstWords[2], hdr->FirstWords[3],
           hdr->Stage1ClkMask, hdr->UnwindOk,
           hdr->QchStatus, hdr->CamnocRtCbcr, hdr->CamnocNrtCbcr,
           hdr->GccHfAxiCbcr, hdr->GccSfAxiCbcr, hdr->CestaNd0Sts);

    int exitCode = (hdr->HwError == 0U && hdr->NonSentinelBytes > 0U) ? 0 : 5;
    fflush(stdout);

    if (outPath && hdr->FrameBytes > 0U && ret >= sizeof(UKE_CAM_CAPTURE_HDR) + hdr->FrameBytes) {
        HANDLE hf = CreateFileA(outPath, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            DWORD bw = 0;
            (void)WriteFile(hf, buf + sizeof(UKE_CAM_CAPTURE_HDR), hdr->FrameBytes, &bw, NULL);
            CloseHandle(hf);
        }
    }
    VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(h);
    return exitCode;
}

static void PrintDevice(const wchar_t *path)
{
    fputs("{\"device\":\"", stdout);
    while (*path) {
        if (*path == L'\\') {
            putchar('\\');
        }
        putchar((int)*path++);
    }
    putchar('"');
}

static int PrintStatus(const wchar_t *path, int isFrontReq, int readId)
{
    HANDLE h;
    UKE_CAM_STATUS st;
    DWORD ret = 0;
    BOOL ok;
    DWORD idError = ERROR_SUCCESS;
    int viaRearFrontIoctl = 0;
    const wchar_t *openedPath = path;
    DWORD ioctlRead   = IOCTL_UKE_CAM_READ_ID;
    DWORD ioctlStatus = IOCTL_UKE_CAM_GET_STATUS;

    h = CreateFileW(path, GENERIC_READ | (readId ? GENERIC_WRITE : 0),
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE && isFrontReq) {
        /* Seamless fallback to \\.\UkeCameraRear Front IOCTLs when ACPI\UKEC0002 is absent */
        HANDLE hRear = CreateFileW(UKE_CAM_DEVICE_REAR,
                                   GENERIC_READ | (readId ? GENERIC_WRITE : 0),
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hRear != INVALID_HANDLE_VALUE) {
            h = hRear;
            openedPath = UKE_CAM_DEVICE_REAR;
            viaRearFrontIoctl = 1;
            ioctlRead   = IOCTL_UKE_CAM_READ_FRONT_ID;
            ioctlStatus = IOCTL_UKE_CAM_GET_FRONT_STATUS;
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        PrintDevice(path);
        printf(",\"open\":false,\"err\":%lu}\n", error);
        return 2;
    }

    if (readId) {
        ok = DeviceIoControl(h, ioctlRead, NULL, 0, NULL, 0, &ret, NULL);
        idError = ok ? ERROR_SUCCESS : GetLastError();
        PrintDevice(openedPath);
        if (viaRearFrontIoctl) {
            printf(",\"front_via_rear\":true");
        }
        printf(",\"read_id_ok\":%s,\"read_id_err\":%lu}\n", ok ? "true" : "false", idError);
    }

    ZeroMemory(&st, sizeof(st));
    ok = DeviceIoControl(h, ioctlStatus, NULL, 0, &st, sizeof(st), &ret, NULL);
    if (!ok ||
        (ret != sizeof(UKE_CAM_STATUS) &&
         ret != sizeof(UKE_CAM_STATUS_V2) &&
         ret != sizeof(UKE_CAM_STATUS_V1)) ||
        st.Size != ret ||
        (st.Version != UKE_CAM_ABI_VERSION &&
         st.Version != UKE_CAM_ABI_VERSION_V2 &&
         st.Version != UKE_CAM_ABI_VERSION_V1)) {
        DWORD error = ok ? ERROR_INVALID_DATA : GetLastError();
        PrintDevice(openedPath);
        printf(",\"status\":false,\"err\":%lu}\n", error);
        CloseHandle(h);
        return 3;
    }

    PrintDevice(openedPath);
    if (viaRearFrontIoctl) {
        printf(",\"front_via_rear\":true");
    }
    printf(",\"abi\":%lu,\"front\":%lu,\"preinit\":%lu,\"self_power_ready\":%lu,"
           "\"cci_version\":\"0x%08lx\",\"cci_ready\":%lu,\"spb_ready\":%lu,"
           "\"attempts\":%lu,\"failures\":%lu,\"last_nt\":\"0x%08lx\","
           "\"last_id\":\"0x%08lx\",\"expected\":\"0x%08lx\","
           "\"id_match\":%lu,\"blocked_power\":%lu",
           st.Version, st.IsFront, st.PlatformPreInit, st.SelfPowerReady,
           st.CciVersion, st.CciReady, st.SpbReady,
           st.IdReadAttempts, st.IdReadFailures, st.LastNtStatus,
           st.LastIdValue, st.IdExpected, st.IdMatch, st.BlockedPower);
    if (st.Version >= UKE_CAM_ABI_VERSION_V2) {
        printf(",\"hw_err\":%lu,\"hw_step\":%lu,\"raw_w0\":\"0x%08lx\","
               "\"sid\":\"0x%02lx\",\"sid_echo\":\"0x%02lx\","
               "\"cci_irq\":\"0x%08lx\",\"read_lvl\":%lu,"
               "\"rail_mask\":\"0x%lx\",\"clk_mask\":\"0x%lx\",\"pin_mask\":\"0x%lx\","
               "\"mmcx_hlvl\":%lu,\"mxc_hlvl\":%lu,\"mmcx_pinned\":%lu,"
               "\"unwind_ok\":%lu,\"rsc_id\":\"0x%08lx\",\"gdsc\":\"0x%08lx\"",
               st.LastHwError, st.LastHwStep, st.RawWord0,
               st.SidUsed, st.SidEcho,
               st.CciIrqStatus, st.CciReadLevel,
               st.RailEnMask, st.ClkEnMask, st.PinMask,
               st.MmCxHlvl, st.MxcHlvl, st.MmCxPinned,
               st.UnwindOk, st.RscId, st.GdscStatus);
    }
    if (st.Version >= UKE_CAM_ABI_VERSION) {
        printf(",\"front_self_power_ready\":%lu,\"front_id4\":\"0x%08lx\","
               "\"geniver\":\"0x%08lx\",\"dma_if\":\"0x%08lx\",\"geni_ios\":\"0x%08lx\","
               "\"geni_mstat\":\"0x%08lx\",\"geni_dstat\":\"0x%08lx\","
               "\"front_stage\":%lu,\"smmu_slot\":\"0x%lx\",\"smmu_bank\":\"0x%lx\","
               "\"smmu_owned\":%lu,\"qup_vote_pre\":\"0x%08lx\",\"qup_vote_post\":\"0x%08lx\"",
               st.FrontSelfPowerReady, st.FrontId4,
               st.GeniFwRev, st.GeniDmaIf, st.GeniIos,
               st.GeniMStat, st.GeniDmaStat,
               st.FrontProbeStage, st.SmmuSlot, st.SmmuBank,
               st.SmmuOwned, st.QupVoteBefore, st.QupVoteAfterUnw);
    }
    puts("}");

    CloseHandle(h);
    return readId && (idError != ERROR_SUCCESS || !st.IdMatch) ? 4 : 0;
}

int main(int argc, char **argv)
{
    int readId = 0;
    int rear = 0;
    int front = 0;
    int capture = 0;
    ULONG capFlags = UKE_CAM_CAP_FLAG_COLORBAR;
    ULONG settleCnt = 0U;
    ULONG timeoutMs = 500U;
    const char *outPath = NULL;
    int rc = 0;
    int i;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--read-id") == 0) {
            readId = 1;
        } else if (strcmp(argv[i], "--rear") == 0) {
            rear = 1;
        } else if (strcmp(argv[i], "--front") == 0) {
            front = 1;
        } else if (strcmp(argv[i], "--capture") == 0) {
            capture = 1;
        } else if (strcmp(argv[i], "--colorbar") == 0) {
            capFlags |= UKE_CAM_CAP_FLAG_COLORBAR;
        } else if (strcmp(argv[i], "--real") == 0) {
            capFlags &= ~UKE_CAM_CAP_FLAG_COLORBAR;
        } else if (strcmp(argv[i], "--frame-based") == 0) {
            capFlags |= UKE_CAM_CAP_FLAG_FRAME_BASED;
        } else if (strcmp(argv[i], "--settle") == 0 && i + 1 < argc) {
            settleCnt = (ULONG)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeoutMs = (ULONG)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            outPath = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("usage: UkeCameraProbe [--rear] [--front] [--read-id] [--capture [--colorbar|--real] [--frame-based] [--settle N] [--out path.raw]]\n");
            return 0;
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 1;
        }
    }
    if (capture) {
        if (front) {
            capFlags |= UKE_CAM_CAP_FLAG_FRONT;
        }
        return DoCaptureRaw(capFlags, settleCnt, timeoutMs, outPath);
    }
    if (!rear && !front) {
        rear = 1;
        front = 1;
    }
    if (rear) {
        int r = PrintStatus(UKE_CAM_DEVICE_REAR, 0, readId);
        if (r != 0) {
            rc = r;
        }
    }
    if (front) {
        int r = PrintStatus(UKE_CAM_DEVICE_FRONT, 1, readId);
        if (r != 0) {
            rc = r;
        }
    }
    return rc;
}
