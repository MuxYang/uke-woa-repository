// SPDX-License-Identifier: MIT
/*
 * UkeCameraMfProbe.c - Minimal Windows Media Foundation / FrameServer live verifier
 * for Xiaomi Pad 7 AVStream Dual-Camera driver (uke_camera 2.0.0.1).
 *
 * Enumerates KSCATEGORY_VIDEO_CAMERA devices via MFEnumDeviceSources, opens each
 * camera through IMFSourceReader (Windows FrameServer), captures N live NV12 frames,
 * and reports resolution, actual FPS, and Y/UV pixel statistics (no images saved).
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>

static void PrintHr(const char *step, HRESULT hr)
{
    printf("  [ERR] %s failed: hr=0x%08lX\n", step, (unsigned long)hr);
}

static int TestCameraSource(IMFActivate *act, int idx, int targetFrames)
{
    WCHAR *name = NULL;
    UINT32 nameLen = 0;
    WCHAR *sym = NULL;
    UINT32 symLen = 0;
    IMFMediaSource *source = NULL;
    IMFAttributes *readerAttrs = NULL;
    IMFSourceReader *reader = NULL;
    IMFMediaType *curType = NULL;
    UINT32 width = 0, height = 0;
    GUID subtype = { 0 };
    HRESULT hr;
    int got = 0;
    int attempts = 0;
    ULONGLONG tStart = 0, tFirst = 0, tLast = 0;
    unsigned long long sumY = 0;
    unsigned long minY = 255, maxY = 0;
    unsigned long nonZeroBytes = 0;

    if (SUCCEEDED(IMFActivate_GetAllocatedString(act, &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &nameLen))) {
        printf("\n=== Camera[%d]: %ls ===\n", idx, name);
    } else {
        printf("\n=== Camera[%d]: (unknown) ===\n", idx);
    }
    if (SUCCEEDED(IMFActivate_GetAllocatedString(act, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &sym, &symLen))) {
        printf("  SymLink: %ls\n", sym);
    }

    hr = IMFActivate_ActivateObject(act, &IID_IMFMediaSource, (void **)&source);
    if (FAILED(hr)) {
        PrintHr("ActivateObject(IMFMediaSource)", hr);
        goto done;
    }

    hr = MFCreateAttributes(&readerAttrs, 1);
    if (FAILED(hr)) {
        PrintHr("MFCreateAttributes", hr);
        goto done;
    }

    hr = MFCreateSourceReaderFromMediaSource(source, readerAttrs, &reader);
    if (FAILED(hr)) {
        PrintHr("MFCreateSourceReaderFromMediaSource", hr);
        goto done;
    }

    hr = IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &curType);
    if (SUCCEEDED(hr) && curType != NULL) {
        UINT64 frameSize = 0;
        (void)IMFMediaType_GetGUID(curType, &MF_MT_SUBTYPE, &subtype);
        if (SUCCEEDED(IMFMediaType_GetUINT64(curType, &MF_MT_FRAME_SIZE, &frameSize))) {
            width  = (UINT32)(frameSize >> 32);
            height = (UINT32)(frameSize & 0xFFFFFFFFU);
        }
        printf("  MediaType: %ux%u subtype=0x%08lX (NV12=0x3231564E)\n",
               width, height, (unsigned long)subtype.Data1);
        IMFMediaType_Release(curType);
        curType = NULL;
    }

    tStart = GetTickCount64();
    while (got < targetFrames && attempts < (targetFrames * 4 + 20)) {
        DWORD streamIdx = 0;
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        attempts++;

        hr = IMFSourceReader_ReadSample(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
            &streamIdx, &flags, &ts, &sample);
        if (FAILED(hr)) {
            PrintHr("ReadSample", hr);
            break;
        }
        if (attempts <= 3 || sample == NULL) {
            printf("  [sample#%d] flags=0x%lX ts=%lld hasSample=%d\n",
                   attempts, (unsigned long)flags, (long long)ts, sample != NULL ? 1 : 0);
        }
        if (sample != NULL) {
            IMFMediaBuffer *buf = NULL;
            if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf)) && buf != NULL) {
                BYTE *data = NULL;
                DWORD maxLen = 0, curLen = 0;
                if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &data, &maxLen, &curLen)) && data != NULL && curLen > 0) {
                    DWORD yBytes = (width > 0 && height > 0 && curLen >= width * height) ? (width * height) : curLen;
                    DWORD step = (yBytes > 4096) ? (yBytes / 4096) : 1;
                    DWORD i;
                    if (got == 0) {
                        tFirst = GetTickCount64();
                    }
                    tLast = GetTickCount64();
                    if (got == targetFrames - 1 || got == 0) {
                        unsigned long nz = 0;
                        for (i = 0; i < yBytes; i += step) {
                            unsigned long v = data[i];
                            if (v != 0) nz++;
                            if (got == targetFrames - 1) {
                                sumY += v;
                                if (v < minY) minY = v;
                                if (v > maxY) maxY = v;
                            }
                        }
                        nonZeroBytes = nz;
                    }
                    IMFMediaBuffer_Unlock(buf);
                }
                IMFMediaBuffer_Release(buf);
            }
            IMFSample_Release(sample);
            got++;
        }
    }

    {
        double elapsedSec = (tLast > tFirst) ? ((double)(tLast - tFirst) / 1000.0) : 0.0;
        double fps = (got > 1 && elapsedSec > 0.0) ? ((double)(got - 1) / elapsedSec) : 0.0;
        double meanY = (sumY > 0) ? ((double)sumY / 4096.0) : 0.0;
        printf("  Result: frames=%d/%d startup_ms=%llu stream_fps=%.2f sample_nz=%lu last_Y(min=%lu max=%lu mean=%.1f)\n",
               got, targetFrames,
               (unsigned long long)((tFirst >= tStart) ? (tFirst - tStart) : 0),
               fps, nonZeroBytes, minY, maxY, meanY);
    }

done:
    if (reader != NULL) IMFSourceReader_Release(reader);
    if (readerAttrs != NULL) IMFAttributes_Release(readerAttrs);
    if (source != NULL) {
        (void)IMFMediaSource_Shutdown(source);
        IMFMediaSource_Release(source);
    }
    if (sym != NULL) CoTaskMemFree(sym);
    if (name != NULL) CoTaskMemFree(name);
    return (got >= targetFrames) ? 0 : 1;
}

int main(int argc, char **argv)
{
    int targetFrames = 20;
    int onlyIdx = -1;
    IMFAttributes *enumAttrs = NULL;
    IMFActivate **devices = NULL;
    UINT32 count = 0;
    UINT32 i;
    HRESULT hr;
    int failures = 0;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc >= 2) {
        targetFrames = atoi(argv[1]);
        if (targetFrames <= 0 || targetFrames > 300) targetFrames = 20;
    }
    if (argc >= 3) {
        onlyIdx = atoi(argv[2]);
    }

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        PrintHr("CoInitializeEx", hr);
        return 1;
    }
    hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        PrintHr("MFStartup", hr);
        CoUninitialize();
        return 1;
    }

    hr = MFCreateAttributes(&enumAttrs, 1);
    if (SUCCEEDED(hr)) {
        hr = IMFAttributes_SetGUID(
            enumAttrs,
            &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
            &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    }
    if (SUCCEEDED(hr)) {
        hr = MFEnumDeviceSources(enumAttrs, &devices, &count);
    }
    if (FAILED(hr)) {
        PrintHr("MFEnumDeviceSources", hr);
        failures = 1;
    } else {
        printf("MF_VIDEO_CAPTURE_DEVICES=%u\n", count);
        if (count == 0) {
            failures = 1;
        }
        for (i = 0; i < count; ++i) {
            if (onlyIdx >= 0 && (int)i != onlyIdx) {
                continue;
            }
            if (TestCameraSource(devices[i], (int)i, targetFrames) != 0) {
                failures++;
            }
        }
    }

    if (devices != NULL) {
        for (i = 0; i < count; ++i) {
            if (devices[i] != NULL) IMFActivate_Release(devices[i]);
        }
        CoTaskMemFree(devices);
    }
    if (enumAttrs != NULL) IMFAttributes_Release(enumAttrs);
    MFShutdown();
    CoUninitialize();
    printf("\nMF_PROBE_STATUS=%s (failures=%d)\n", (failures == 0) ? "PASS" : "FAIL", failures);
    return (failures == 0) ? 0 : 1;
}
