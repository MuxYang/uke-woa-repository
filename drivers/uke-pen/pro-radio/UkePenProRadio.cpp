/* SPDX-License-Identifier: MIT
 *
 * UkePenProRadio.cpp - Resident FE10/FE11/FE12 120 Hz radio init, OEM hardware
 * configuration (5C/5A/5F/63/59/5E/60), BLE battery/capability telemetry, and
 * configurable gesture/button action mapper for Xiaomi Focus Pen Pro (P81c,
 * 0022:5081) and Xiaomi Focus Pen (M80p, 0022:4D80) on Xiaomi Pad 7 (WoA).
 *
 * Shared registry contract (used by optional UI tools or CLI):
 *   HKCU\Software\XiaomiPad7WoA\PenSettings  (read on startup + Local\UkePenSettingsChanged)
 *   HKCU\Software\XiaomiPad7WoA\PenStatus    (live telemetry written for UI/tools)
 *   Local\UkePenFindTrigger              (triggers 60 01 01 / 60 01 00 Find Pen buzz)
 *   Local\UkePenHapticPreview            (triggers 5E 02 preview haptic tick)
 */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../src/uke_pen_abi.h"
#include "uke_pen_radio_proto.h"

#if defined(_MSC_VER) && !defined(UKE_CONSOLE_BUILD)
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#endif

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace winrt::Windows::Devices::Enumeration;
using namespace winrt::Windows::Storage::Streams;

static constexpr winrt::guid kSvcFe10{0x0000FE10, 0xAA6C, 0x462A, {0x96, 0x4A, 0x7F, 0x2E, 0xD5, 0xB3, 0xE5, 0x12}};
static constexpr winrt::guid kChrFe11{0x0000FE11, 0xAA6C, 0x462A, {0x96, 0x4A, 0x7F, 0x2E, 0xD5, 0xB3, 0xE5, 0x12}};
static constexpr winrt::guid kChrFe12{0x0000FE12, 0xAA6C, 0x462A, {0x96, 0x4A, 0x7F, 0x2E, 0xD5, 0xB3, 0xE5, 0x12}};
static constexpr winrt::guid kSvcBattery{0x0000180F, 0x0000, 0x1000, {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB}};
static constexpr winrt::guid kChrBatteryLevel{0x00002A19, 0x0000, 0x1000, {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB}};

static const wchar_t *kRegPenSettings = L"Software\\XiaomiPad7WoA\\PenSettings";
static const wchar_t *kRegPenStatus   = L"Software\\XiaomiPad7WoA\\PenStatus";

enum PenActionId : uint32_t {
    PEN_ACT_NONE        = 0,
    PEN_ACT_UNDO        = 1,  /* Ctrl+Z */
    PEN_ACT_REDO        = 2,  /* Ctrl+Y */
    PEN_ACT_SCREENSHOT  = 3,  /* Win+Shift+S */
    PEN_ACT_ERASER      = 4,  /* E */
    PEN_ACT_BRUSH       = 5,  /* B */
    PEN_ACT_BRUSH_UP    = 6,  /* ] (VK_OEM_6) */
    PEN_ACT_BRUSH_DOWN  = 7,  /* [ (VK_OEM_4) */
    PEN_ACT_PAGE_UP     = 8,  /* PageUp */
    PEN_ACT_PAGE_DOWN   = 9,  /* PageDown */
    PEN_ACT_VOL_UP      = 10, /* VK_VOLUME_UP */
    PEN_ACT_VOL_DOWN    = 11, /* VK_VOLUME_DOWN */
    PEN_ACT_PLAY_PAUSE  = 12, /* VK_MEDIA_PLAY_PAUSE */
    PEN_ACT_ZOOM_IN     = 13, /* Ctrl+= */
    PEN_ACT_ZOOM_OUT    = 14, /* Ctrl+- */
    PEN_ACT_CONTEXT     = 15, /* Shift+F10 */
    PEN_ACT_QUICK_NOTE  = 16, /* Win+Alt+N */
    PEN_ACT_PASSTHROUGH = 17, /* Do not intercept */
};

struct PenSettings {
    uint32_t mappingEnabled    = 1;
    uint32_t squeezeEnable     = 1;
    uint32_t squeezeLevel      = 2; /* 0..4 (OEM 5-level pressure thresholds) */
    uint32_t doubleTapEnable   = 1;
    uint32_t slideEnable       = 1;
    uint32_t hapticLevel       = 3; /* 0..5 (0=off, 1..5 strength) */
    uint32_t writeTexture      = 0; /* 0=off, 1=pencil, 2=eraser, 3=ballpoint, 4=fountain */
    uint32_t writeTextureLevel = 3; /* 1..5 */
    uint32_t doubleTapMode     = UKE_PEN_DOUBLE_TAP_SHORTCUT;
    uint32_t squeezeMode       = UKE_PEN_SQUEEZE_SHORTCUT;
    bool overrideDoubleTapMode = false;
    bool overrideSqueezeMode   = false;
    uint32_t slideMode         = UKE_PEN_SLIDE_RADIAL;
    uint32_t twistMode         = UKE_PEN_TWIST_DEFAULT;
    uint32_t actProSqueeze     = PEN_ACT_UNDO;
    uint32_t actProDoubleTap   = PEN_ACT_ERASER;
    uint32_t actProSlideUp     = PEN_ACT_BRUSH_UP;
    uint32_t actProSlideDown   = PEN_ACT_BRUSH_DOWN;
    uint32_t actM80pFocus      = PEN_ACT_UNDO;
    uint32_t actM80pShot       = PEN_ACT_SCREENSHOT;
    uint32_t actM80pWrite      = PEN_ACT_ERASER;
};

struct PenLiveStatus {
    uint32_t     connected      = 0;
    std::wstring model;
    std::wstring address;
    uint32_t     bleBatteryPct  = 0xFFFFFFFFu;
    uint32_t     capFlags       = 0;
    uint32_t     healthFlags    = 0;
    std::wstring fwVersion;
    uint32_t     configAckMask  = 0;
};

static HANDLE g_logHandle = INVALID_HANDLE_VALUE;
static std::mutex g_logMtx;
static std::atomic<bool> g_running{true};
static std::atomic<bool> g_proConnected{false};
static std::atomic<HWND> g_rawHwnd{nullptr};
static std::atomic<uint32_t> g_actMapEnabled{1};
static std::atomic<uint32_t> g_actProSlots[4] = {
    PEN_ACT_UNDO, PEN_ACT_ERASER, PEN_ACT_BRUSH_UP, PEN_ACT_BRUSH_DOWN
};
static constexpr UINT WM_APP_PEN_GESTURE = WM_APP + 10;
static std::mutex g_fe11Mtx;
static std::mutex g_fe11IoMtx;
static GattCharacteristic g_fe11{nullptr};
static GattCharacteristic g_fe12{nullptr};
static std::atomic<uint64_t> g_lastHapticMs{0};
static std::atomic<uint64_t> g_lastGestureMs{0};

static std::mutex g_cfgMtx;
static PenSettings g_cfg;

static HHOOK g_kbdHook = nullptr;
static bool g_enableLegacyKeyHook = false;
static HPOWERNOTIFY g_dispPowerNotify = nullptr;
static std::atomic<HANDLE> g_hapticPenDev{INVALID_HANDLE_VALUE};

static void Logf(const char *fmt, ...)
{
    std::lock_guard<std::mutex> lk(g_logMtx);
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char ts[32];
    std::snprintf(ts, sizeof(ts), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    char line[1088];
    int n = std::snprintf(line, sizeof(line), "%s%s\n", ts, buf);
    if (n > 0) {
        DWORD len = (DWORD)std::min<int>(n, (int)sizeof(line) - 1);
        if (g_logHandle != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(g_logHandle, line, len, &written, nullptr);
        }
        std::fwrite(line, 1, len, stdout);
        std::fflush(stdout);
    }
}

static IBuffer MakeBuffer(const std::vector<uint8_t> &bytes)
{
    DataWriter w;
    w.WriteBytes(array_view<const uint8_t>(bytes.data(), bytes.data() + bytes.size()));
    return w.DetachBuffer();
}

static std::vector<uint8_t> ReadBuffer(const IBuffer &buf)
{
    if (!buf || buf.Length() == 0) return {};
    std::vector<uint8_t> out(buf.Length());
    DataReader::FromBuffer(buf).ReadBytes(array_view<uint8_t>(out.data(), out.data() + out.size()));
    return out;
}

static std::wstring FormatMacColon(uint64_t addr)
{
    wchar_t buf[32];
    swprintf_s(buf, L"%02X:%02X:%02X:%02X:%02X:%02X",
               (unsigned)((addr >> 40) & 0xFF), (unsigned)((addr >> 32) & 0xFF),
               (unsigned)((addr >> 24) & 0xFF), (unsigned)((addr >> 16) & 0xFF),
               (unsigned)((addr >> 8) & 0xFF),  (unsigned)(addr & 0xFF));
    return buf;
}

/* ---- Registry Settings & Live Status Publishing ---- */

static PenSettings LoadPenSettings()
{
    PenSettings s;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegPenSettings, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        auto rd = [&](const wchar_t *name, uint32_t def, uint32_t maxV, bool *specified = nullptr) -> uint32_t {
            DWORD val = def, cb = sizeof(val);
            DWORD type = 0;
            if (RegQueryValueExW(hKey, name, nullptr, &type, (LPBYTE)&val, &cb) != ERROR_SUCCESS ||
                type != REG_DWORD || cb != sizeof(val)) {
                return def;
            }
            if (specified) *specified = true;
            return std::min<uint32_t>(val, maxV);
        };
        s.mappingEnabled    = rd(L"MappingEnabled",    1, 1);
        s.squeezeEnable     = rd(L"SqueezeEnable",     1, 1);
        s.squeezeLevel      = rd(L"SqueezeLevel",      2, 4);
        s.doubleTapEnable   = rd(L"DoubleTapEnable",   1, 1);
        s.slideEnable       = rd(L"SlideEnable",       1, 1);
        s.hapticLevel       = rd(L"HapticLevel",       3, 5);
        s.writeTexture      = rd(L"WriteTexture",      0, 4);
        s.writeTextureLevel = std::max<uint32_t>(1, rd(L"WriteTextureLevel", 3, 5));
        s.doubleTapMode     = rd(L"DoubleTapMode", UKE_PEN_DOUBLE_TAP_SHORTCUT,
                                  UKE_PEN_DOUBLE_TAP_SHORTCUT, &s.overrideDoubleTapMode);
        s.squeezeMode       = rd(L"SqueezeMode", UKE_PEN_SQUEEZE_SHORTCUT,
                                  UKE_PEN_SQUEEZE_SHORTCUT, &s.overrideSqueezeMode);
        s.slideMode         = rd(L"SlideMode",         UKE_PEN_SLIDE_RADIAL,      UKE_PEN_SLIDE_DISABLED);
        s.twistMode         = rd(L"TwistMode",         UKE_PEN_TWIST_DEFAULT,     UKE_PEN_TWIST_IMU);
        s.actProSqueeze     = rd(L"ActProSqueeze",     PEN_ACT_UNDO,       PEN_ACT_PASSTHROUGH);
        s.actProDoubleTap   = rd(L"ActProDoubleTap",   PEN_ACT_ERASER,     PEN_ACT_PASSTHROUGH);
        s.actProSlideUp     = rd(L"ActProSlideUp",     PEN_ACT_BRUSH_UP,   PEN_ACT_PASSTHROUGH);
        s.actProSlideDown   = rd(L"ActProSlideDown",   PEN_ACT_BRUSH_DOWN, PEN_ACT_PASSTHROUGH);
        s.actM80pFocus      = rd(L"ActM80pFocus",      PEN_ACT_UNDO,       PEN_ACT_PASSTHROUGH);
        s.actM80pShot       = rd(L"ActM80pShot",       PEN_ACT_SCREENSHOT, PEN_ACT_PASSTHROUGH);
        s.actM80pWrite      = rd(L"ActM80pWrite",      PEN_ACT_ERASER,     PEN_ACT_PASSTHROUGH);
        RegCloseKey(hKey);
    }
    {
        std::lock_guard<std::mutex> lk(g_cfgMtx);
        g_cfg = s;
    }
    g_actMapEnabled.store(s.mappingEnabled);
    g_actProSlots[0].store(s.actProSqueeze);
    g_actProSlots[1].store(s.actProDoubleTap);
    g_actProSlots[2].store(s.actProSlideUp);
    g_actProSlots[3].store(s.actProSlideDown);
    return s;
}

static PenSettings GetPenSettingsSnapshot()
{
    std::lock_guard<std::mutex> lk(g_cfgMtx);
    return g_cfg;
}

static void PublishPenStatus(const PenLiveStatus &st)
{
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegPenStatus, 0, nullptr, 0, KEY_WRITE,
                        nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return;
    }
    auto wrD = [&](const wchar_t *name, DWORD v) {
        RegSetValueExW(hKey, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    };
    auto wrS = [&](const wchar_t *name, const std::wstring &v) {
        RegSetValueExW(hKey, name, 0, REG_SZ, (const BYTE *)v.c_str(),
                       (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    };
    wrD(L"Connected",     st.connected);
    wrS(L"Model",         st.model);
    wrS(L"Address",       st.address);
    wrD(L"BleBatteryPct", st.bleBatteryPct);
    wrD(L"CapFlags",      st.capFlags);
    wrD(L"HealthFlags",   st.healthFlags);
    wrS(L"FwVersion",     st.fwVersion);
    wrD(L"ConfigAckMask", st.configAckMask);
    RegCloseKey(hKey);
}

static void PublishLastGesture(const std::wstring &desc)
{
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegPenStatus, 0, nullptr, 0, KEY_WRITE,
                        nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return;
    }
    RegSetValueExW(hKey, L"LastGesture", 0, REG_SZ, (const BYTE *)desc.c_str(),
                   (DWORD)((desc.size() + 1) * sizeof(wchar_t)));
    DWORD tick = (DWORD)(GetTickCount64() & 0xFFFFFFFFu);
    RegSetValueExW(hKey, L"LastGestureTick", 0, REG_DWORD, (const BYTE *)&tick, sizeof(tick));
    RegCloseKey(hKey);
}

/* ---- Haptic & Windows Action Injection ---- */

static uint8_t HapticLevelToStrength(uint32_t level)
{
    static const uint8_t kMap[6] = {0, 50, 90, 128, 190, 255};
    return kMap[std::min<uint32_t>(level, 5)];
}

enum class HapticDelivery { RateLimited, DoubleTap, Preview };

static void SendHapticTick(uint8_t hapticType, const char *reason,
                            HapticDelivery delivery = HapticDelivery::RateLimited)
{
    PenSettings s = GetPenSettingsSnapshot();
    uint8_t strength = HapticLevelToStrength(s.hapticLevel);
    if (strength == 0) {
        if (delivery != HapticDelivery::Preview) return;
        strength = 128;
    }

    uint64_t now = GetTickCount64();
    uint64_t prev = g_lastHapticMs.load();
    if (delivery == HapticDelivery::RateLimited && (now - prev < 140ULL)) return;
    g_lastHapticMs.store(now);

    GattCharacteristic ch{nullptr};
    {
        std::lock_guard<std::mutex> lk(g_fe11Mtx);
        ch = g_fe11;
    }
    if (!ch) return;
    try {
        /* OEM FE11 instant haptic tick: 5E 02 <type:1=sqzDn,2=sqzUp,3=dblTap,4=slide> <strength:0..255> */
        std::vector<uint8_t> tick = {0x5E, 0x02, hapticType, strength};
        std::lock_guard<std::mutex> ioLk(g_fe11IoMtx);
        auto status = ch.WriteValueAsync(MakeBuffer(tick), GattWriteOption::WriteWithoutResponse).get();
        Logf("fe11_haptic_tick reason=%s type=%u strength=%u status=%d",
             reason, hapticType, strength, (int)status);
    } catch (...) {}
}

static bool SendFe11RawNoAck(const std::vector<uint8_t> &pkt, const char *tag)
{
    GattCharacteristic ch{nullptr};
    {
        std::lock_guard<std::mutex> lk(g_fe11Mtx);
        ch = g_fe11;
    }
    if (!ch) return false;
    try {
        std::lock_guard<std::mutex> ioLk(g_fe11IoMtx);
        auto wr = ch.WriteValueAsync(MakeBuffer(pkt), GattWriteOption::WriteWithoutResponse).get();
        Logf("fe11_tx tag=%s op=0x%02X status=%d", tag, pkt.empty() ? 0 : pkt[0], (int)wr);
        return wr == GattCommunicationStatus::Success;
    } catch (...) {
        return false;
    }
}

static bool SendPenKernelIoctl(DWORD code, const void *inBuf, DWORD inSize)
{
    HANDLE h = CreateFileW(UKE_PEN_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(h, code, const_cast<void *>(inBuf), inSize,
                              nullptr, 0, &bytes, nullptr);
    CloseHandle(h);
    return ok != FALSE;
}

static void SyncConfigToKernel(const PenSettings &s)
{
    UKE_PEN_CONFIG_INFO cfg{};
    cfg.Size = (ULONG)sizeof(cfg);
    cfg.Version = UKE_PEN_ABI_VERSION;
    cfg.DoubleTapMode = (UCHAR)s.doubleTapMode;
    cfg.SlideMode = (UCHAR)s.slideMode;
    cfg.HapticsEnabled = (s.hapticLevel > 0U) ? 1U : 0U;
    cfg.TwistMode = (UCHAR)s.twistMode;
    if (!s.overrideDoubleTapMode) cfg.ConfigFlags |= UKE_PEN_CONFIG_KEEP_DOUBLE_TAP;
    if (s.overrideSqueezeMode) cfg.ConfigFlags |= UKE_PEN_CONFIG_SET_SQUEEZE_MODE;
    cfg.SqueezeMode = (UCHAR)s.squeezeMode;
    (void)SendPenKernelIoctl(IOCTL_UKE_PEN_SET_CONFIG, &cfg, (DWORD)sizeof(cfg));
}

static void SendKeyChord(const std::vector<WORD> &vks)
{
    std::vector<INPUT> in;
    in.reserve(vks.size() * 2);
    for (WORD vk : vks) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = vk;
        in.push_back(i);
    }
    for (auto it = vks.rbegin(); it != vks.rend(); ++it) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = *it;
        i.ki.dwFlags = KEYEVENTF_KEYUP;
        in.push_back(i);
    }
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

static const wchar_t *ActionDisplayName(uint32_t act)
{
    switch (act) {
    case PEN_ACT_NONE:        return L"无操作";
    case PEN_ACT_UNDO:        return L"撤销 (Ctrl+Z)";
    case PEN_ACT_REDO:        return L"重做 (Ctrl+Y)";
    case PEN_ACT_SCREENSHOT:  return L"区域截屏";
    case PEN_ACT_ERASER:      return L"切换橡皮擦 (E)";
    case PEN_ACT_BRUSH:       return L"切换画笔 (B)";
    case PEN_ACT_BRUSH_UP:    return L"笔刷放大 (])";
    case PEN_ACT_BRUSH_DOWN:  return L"笔刷缩小 ([)";
    case PEN_ACT_PAGE_UP:     return L"上一页";
    case PEN_ACT_PAGE_DOWN:   return L"下一页";
    case PEN_ACT_VOL_UP:      return L"音量增大";
    case PEN_ACT_VOL_DOWN:    return L"音量减小";
    case PEN_ACT_PLAY_PAUSE:  return L"播放/暂停";
    case PEN_ACT_ZOOM_IN:     return L"放大视图";
    case PEN_ACT_ZOOM_OUT:    return L"缩小视图";
    case PEN_ACT_CONTEXT:     return L"右键菜单";
    case PEN_ACT_QUICK_NOTE:  return L"快速笔记";
    case PEN_ACT_PASSTHROUGH: return L"原键值透传";
    default:                  return L"无操作";
    }
}

static void ExecutePenAction(uint32_t act, const wchar_t *gestureLabel)
{
    if (act == PEN_ACT_NONE || act == PEN_ACT_PASSTHROUGH) return;
    switch (act) {
    case PEN_ACT_UNDO:       SendKeyChord({VK_CONTROL, 'Z'}); break;
    case PEN_ACT_REDO:       SendKeyChord({VK_CONTROL, 'Y'}); break;
    case PEN_ACT_SCREENSHOT: SendKeyChord({VK_LWIN, VK_LSHIFT, 'S'}); break;
    case PEN_ACT_ERASER:     SendKeyChord({'E'}); break;
    case PEN_ACT_BRUSH:      SendKeyChord({'B'}); break;
    case PEN_ACT_BRUSH_UP:   SendKeyChord({VK_OEM_6}); break;
    case PEN_ACT_BRUSH_DOWN: SendKeyChord({VK_OEM_4}); break;
    case PEN_ACT_PAGE_UP:    SendKeyChord({VK_PRIOR}); break;
    case PEN_ACT_PAGE_DOWN:  SendKeyChord({VK_NEXT}); break;
    case PEN_ACT_VOL_UP:     SendKeyChord({VK_VOLUME_UP}); break;
    case PEN_ACT_VOL_DOWN:   SendKeyChord({VK_VOLUME_DOWN}); break;
    case PEN_ACT_PLAY_PAUSE: SendKeyChord({VK_MEDIA_PLAY_PAUSE}); break;
    case PEN_ACT_ZOOM_IN:    SendKeyChord({VK_CONTROL, VK_OEM_PLUS}); break;
    case PEN_ACT_ZOOM_OUT:   SendKeyChord({VK_CONTROL, VK_OEM_MINUS}); break;
    case PEN_ACT_CONTEXT:    SendKeyChord({VK_SHIFT, VK_F10}); break;
    case PEN_ACT_QUICK_NOTE: SendKeyChord({VK_LWIN, VK_LMENU, 'N'}); break;
    default: break;
    }
    std::wstring msg = std::wstring(gestureLabel) + L" → " + ActionDisplayName(act);
    PublishLastGesture(msg);
}

/* ---- Pen Gesture Interception (WH_KEYBOARD_LL for P81c-disjoint keys + Raw Input for M80p) ----
 * P81c Report 2 keycodes (BLE.md):
 *   Squeeze    : HID 0x6E -> VK_F19 (not present on Pogo keyboard)
 *   Double-Tap : HID 0x58 -> VK_RETURN + LLKHF_EXTENDED (Numpad Enter; Pogo has no numpad)
 *   Slide Up   : HID 0x61 -> VK_NUMPAD9 or non-extended VK_PRIOR (Pogo PgUp is extended)
 *   Slide Down : HID 0x5B -> VK_NUMPAD3 or non-extended VK_NEXT  (Pogo PgDn is extended)
 */
/* Lock-free, zero-I/O low-level keyboard hook: NEVER touches mutexes, WinRT,
 * registry, or disk inside WH_KEYBOARD_LL so Windows Raw Input Thread never stalls. */
static LRESULT CALLBACK PenKeyboardHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && g_proConnected.load()) {
        const KBDLLHOOKSTRUCT *kb = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lParam);
        if ((kb->flags & LLKHF_INJECTED) == 0) {
            const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            const bool isUp   = (wParam == WM_KEYUP   || wParam == WM_SYSKEYUP);
            const bool isExt  = (kb->flags & LLKHF_EXTENDED) != 0;

            int gestureKind = 0; /* 1=squeeze, 2=dbltap, 3=slideUp, 4=slideDown */
            if (kb->vkCode == VK_F19) {
                gestureKind = 1;
            } else if (kb->vkCode == VK_RETURN && isExt) {
                gestureKind = 2;
            } else if (kb->vkCode == VK_NUMPAD9 || (kb->vkCode == VK_PRIOR && !isExt)) {
                gestureKind = 3;
            } else if (kb->vkCode == VK_NUMPAD3 || (kb->vkCode == VK_NEXT && !isExt)) {
                gestureKind = 4;
            }

            if (gestureKind != 0 && (isDown || isUp)) {
                const uint32_t mapEn = g_actMapEnabled.load();
                const uint32_t act   = g_actProSlots[gestureKind - 1].load();
                if (isDown) {
                    const uint64_t now = GetTickCount64();
                    if (now - g_lastGestureMs.exchange(now) >= 80ULL) {
                        HWND target = g_rawHwnd.load();
                        if (target != nullptr) {
                            PostMessageW(target, WM_APP_PEN_GESTURE, (WPARAM)gestureKind, (LPARAM)act);
                        }
                    }
                }
                if (mapEn != 0 && act != PEN_ACT_PASSTHROUGH) {
                    return 1; /* Swallow raw key so Numpad Enter / KP9 / KP3 do not leak */
                }
            }
        }
    }
    return CallNextHookEx(g_kbdHook, nCode, wParam, lParam);
}

static int IdentifyPenRawDevice(HANDLE hDevice)
{
    if (!hDevice) return 0;
    UINT len = 0;
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, nullptr, &len) != 0 || len == 0) return 0;
    std::wstring name(len, L'\0');
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, name.data(), &len) == (UINT)-1) return 0;
    for (auto &wc : name) wc = (wchar_t)std::towlower(wc);
    if (name.find(L"vid&010022_pid&5081") != std::wstring::npos ||
        name.find(L"vid_0022&pid_5081") != std::wstring::npos) {
        return 2; /* Focus Pen Pro P81c */
    }
    if (name.find(L"vid&010022_pid&4d80") != std::wstring::npos ||
        name.find(L"vid_0022&pid_4d80") != std::wstring::npos) {
        return 1; /* Focus Pen M80p */
    }
    return 0;
}

static constexpr GUID kGuidConsoleDisplayState{
    0x6FE69556u, 0x704Au, 0x47A0u, {0x8Fu, 0x24u, 0xC2u, 0x8Du, 0x93u, 0x6Fu, 0xDAu, 0x47u}
};

static LRESULT CALLBACK RawInputWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_POWERBROADCAST && wp == PBT_POWERSETTINGCHANGE && lp != 0) {
        const auto *ps = reinterpret_cast<const POWERBROADCAST_SETTING *>(lp);
        if (std::memcmp(&ps->PowerSetting, &kGuidConsoleDisplayState, sizeof(GUID)) == 0 &&
            ps->DataLength >= sizeof(DWORD)) {
            DWORD state = 0;
            std::memcpy(&state, ps->Data, sizeof(state));
            std::vector<uint8_t> cmd61 = {0x61, 0x01, (uint8_t)(state ? 1 : 0)};
            SendFe11RawNoAck(cmd61, "display_state");
        }
        return TRUE;
    }
    if (msg == WM_APP_PEN_GESTURE) {
        const int gestureKind = (int)wp;
        const uint32_t act = (uint32_t)lp;
        uint8_t hapType = 3;
        const char *reason = "gesture";
        const wchar_t *label = L"手势";
        if (gestureKind == 1)      { hapType = 1; reason = "squeeze";    label = L"轻捏"; }
        else if (gestureKind == 2) { hapType = 3; reason = "double_tap"; label = L"双击"; }
        else if (gestureKind == 3) { hapType = 4; reason = "slide_up";   label = L"上滑"; }
        else if (gestureKind == 4) { hapType = 4; reason = "slide_down"; label = L"下滑"; }
        Logf("pro_gesture kind=%d act=%u", gestureKind, act);
        SendHapticTick(hapType, reason);
        if (g_actMapEnabled.load() != 0 && act != PEN_ACT_PASSTHROUGH) {
            ExecutePenAction(act, label);
        }
        return 0;
    }
    if (msg == WM_INPUT) {
        UINT sz = 0;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, nullptr, &sz, sizeof(RAWINPUTHEADER)) == 0 &&
            sz > 0 && sz <= 256) {
            uint8_t buf[256];
            if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) == sz) {
                auto *ri = reinterpret_cast<RAWINPUT *>(buf);
                if (ri->header.dwType == RIM_TYPEKEYBOARD) {
                    int penKind = IdentifyPenRawDevice(ri->header.hDevice);
                    const RAWKEYBOARD &kb = ri->data.keyboard;
                    const bool isDown = (kb.Flags & RI_KEY_BREAK) == 0;
                    if (penKind == 1 && isDown) {
                        /* Focus Pen M80p (0022:4D80): 0x6E Focus, 0x4B Screenshot/PgUp, 0x4E Write/PgDn */
                        PenSettings s = GetPenSettingsSnapshot();
                        if (s.mappingEnabled) {
                            if (kb.VKey == VK_F19) {
                                ExecutePenAction(s.actM80pFocus, L"焦点键");
                            } else if (kb.VKey == VK_PRIOR) {
                                ExecutePenAction(s.actM80pShot, L"截屏键");
                            } else if (kb.VKey == VK_NEXT) {
                                ExecutePenAction(s.actM80pWrite, L"书写键");
                            }
                        }
                        Logf("m80p_key vkey=0x%02X make=0x%02X flags=0x%02X", kb.VKey, kb.MakeCode, kb.Flags);
                    } else if (penKind == 2 && isDown) {
                        Logf("p81c_raw vkey=0x%02X make=0x%02X flags=0x%02X", kb.VKey, kb.MakeCode, kb.Flags);
                    }
                }
            }
        }
        return 0;
    }
    if (msg == WM_CLOSE || msg == WM_ENDSESSION) {
        g_running.store(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void InputThreadFunc()
{
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = RawInputWndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"UkePenProRadioRawInput";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"UkePenProRadio", 0,
                                0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    if (!hwnd) {
        Logf("raw_input_window_failed err=%lu", (unsigned long)GetLastError());
        return;
    }
    g_rawHwnd.store(hwnd);

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x06;
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = hwnd;
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
        Logf("raw_input_register_failed err=%lu", (unsigned long)GetLastError());
    }

    g_dispPowerNotify = RegisterPowerSettingNotification(
        hwnd, &kGuidConsoleDisplayState, DEVICE_NOTIFY_WINDOW_HANDLE);

    if (g_enableLegacyKeyHook) {
        g_kbdHook = SetWindowsHookExW(WH_KEYBOARD_LL, PenKeyboardHookProc, inst, 0);
    }
    Logf("input_mapper_ready legacy_hook=%d disp_notify=%d",
         g_kbdHook ? 1 : 0, g_dispPowerNotify ? 1 : 0);

    MSG msg;
    while (g_running.load()) {
        DWORD wr = MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
        if (wr == WAIT_OBJECT_0) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    if (g_dispPowerNotify) { UnregisterPowerSettingNotification(g_dispPowerNotify); g_dispPowerNotify = nullptr; }
                    if (g_kbdHook) { UnhookWindowsHookEx(g_kbdHook); g_kbdHook = nullptr; }
                    DestroyWindow(hwnd);
                    return;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
    if (g_dispPowerNotify) { UnregisterPowerSettingNotification(g_dispPowerNotify); g_dispPowerNotify = nullptr; }
    if (g_kbdHook) { UnhookWindowsHookEx(g_kbdHook); g_kbdHook = nullptr; }
    DestroyWindow(hwnd);
}

/* ---- FE11/FE12 Protocol Helpers ---- */

struct RadioStep {
    uint8_t opcode;
    uint8_t replyLen;
};

static const RadioStep kRadioSteps[] = {
    {0x61, 0}, {0x52, 1}, {0x00, 1}, {0x01, 2}, {0x02, 2}, {0x03, 3},
    {0x04, 1}, {0x30, 0}, {0x31, 0}, {0x32, 0},
    {0x04, 1}, {0x30, 0}, {0x31, 0}, {0x32, 0},
    {0x33, 0}, {0x51, 0},
};

static std::vector<uint8_t> BuildRadioPacket(size_t step, const uint8_t slots[2],
                                             const uint8_t hostAddr[6], uint32_t unixSec)
{
    const uint8_t op = kRadioSteps[step].opcode;
    const unsigned cycle = (step >= 10) ? 1U : 0U;
    const uint8_t slot = slots[cycle];
    std::vector<uint8_t> out(32, 0);
    out[0] = op;
    out[1] = 0;
    switch (op) {
    case 0x61:
    case 0x51:
        out[1] = 1;
        out[2] = 1;
        break;
    case 0x30: {
        static const uint8_t timing[] = {0xA0, 0x1E, 0x3E, 0x17, 0x1A, 0x04, 0x1A};
        static const uint8_t intervals[] = {
            0x00, 0x00, 0x0D, 0x68, 0x00, 0x00, 0x05, 0x28, 0x00, 0x00, 0x0D, 0x68, 0xF4, 0x01
        };
        out[1] = 30;
        std::memcpy(out.data() + 2, hostAddr, 6);
        out[8] = 3;
        out[9] = slot;
        std::memcpy(out.data() + 10, timing, sizeof(timing));
        out[17] = cycle ? 1 : 3;
        std::memcpy(out.data() + 18, intervals, sizeof(intervals));
        break;
    }
    case 0x31: {
        static const uint8_t freq[] = {0x03, 0x9B, 0x6F, 0xEF, 0x43, 0x28, 0x00};
        out[1] = 8;
        out[2] = slot;
        std::memcpy(out.data() + 3, freq, sizeof(freq));
        break;
    }
    case 0x32:
        out[1] = 3;
        out[2] = slot;
        out[3] = 0x28;
        out[4] = 0x00;
        break;
    case 0x33:
        out[1] = 4;
        out[2] = (uint8_t)((unixSec >> 24) & 0xFF);
        out[3] = (uint8_t)((unixSec >> 16) & 0xFF);
        out[4] = (uint8_t)((unixSec >> 8) & 0xFF);
        out[5] = (uint8_t)(unixSec & 0xFF);
        break;
    }
    out.resize((size_t)out[1] + 2);
    return out;
}

enum class Fe11Result { WriteFailed, NoReply, Matched };

struct Fe12Exchange {
    std::mutex lock;
    std::condition_variable ready;
    bool pending = false;
    uint8_t opcode = 0;
    size_t minimumPayload = 0;
    std::vector<uint8_t> notified;
    std::array<std::vector<uint8_t>, 128> lastAccepted;
};

static Fe11Result SendFe11CmdWaitReply(
    GattCharacteristic &fe11,
    GattCharacteristic &fe12,
    Fe12Exchange &exchange,
    const std::vector<uint8_t> &pkt,
    std::vector<uint8_t> &outReply,
    int timeoutMs,
    size_t minimumPayload = 0,
    bool readFallback = true
)
{
    std::lock_guard<std::mutex> ioLk(g_fe11IoMtx);
    const uint8_t opcode = pkt[0];
    outReply.clear();
    {
        std::lock_guard<std::mutex> lk(exchange.lock);
        exchange.notified.clear();
        exchange.opcode = opcode;
        exchange.minimumPayload = minimumPayload;
        exchange.pending = true;
    }
    auto wres = fe11.WriteValueAsync(MakeBuffer(pkt), GattWriteOption::WriteWithoutResponse).get();
    if (wres != GattCommunicationStatus::Success) {
        std::lock_guard<std::mutex> lk(exchange.lock);
        exchange.pending = false;
        return Fe11Result::WriteFailed;
    }
    {
        std::unique_lock<std::mutex> lk(exchange.lock);
        exchange.ready.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                                [&] { return !exchange.notified.empty(); });
    }

    std::vector<uint8_t> readback;
    if (readFallback) {
        bool gotNotify;
        {
            std::lock_guard<std::mutex> lk(exchange.lock);
            gotNotify = !exchange.notified.empty();
        }
        if (!gotNotify) {
            try {
                auto rd = fe12.ReadValueAsync(BluetoothCacheMode::Uncached).get();
                if (rd.Status() == GattCommunicationStatus::Success) {
                    readback = ReadBuffer(rd.Value());
                }
            } catch (...) {}
        }
    }

    std::lock_guard<std::mutex> lk(exchange.lock);
    exchange.pending = false;
    auto &last = exchange.lastAccepted[opcode & 0x7Fu];
    if (!exchange.notified.empty()) {
        outReply = std::move(exchange.notified);
    } else if (UkePenFe12Matches(opcode, readback.data(), readback.size(), minimumPayload) &&
               readback != last) {
        // A characteristic can retain the previous ACK for the same opcode.
        outReply = std::move(readback);
    } else {
        return Fe11Result::NoReply;
    }
    last = outReply;
    return Fe11Result::Matched;
}

/* Applies user's OEM FE11 settings (5C squeeze threshold, 5A haptic level,
 * 5F double-tap, 63 slide, 59 writing texture) and returns ACK bitmask. */
static uint32_t ApplyOemPenConfig(
    GattCharacteristic &fe11,
    GattCharacteristic &fe12,
    Fe12Exchange &exchange,
    const PenSettings &s
)
{
    uint32_t ackMask = 0;
    std::vector<uint8_t> rsp;

    /* 1. 5C 04 down_BE16 up_BE16 (OEM 5-level squeeze thresholds from ANDROID.md / BLE.md) */
    static const uint16_t kDownThr[5] = {300, 450, 600, 750, 900};
    uint16_t dn = s.squeezeEnable ? kDownThr[std::min<uint32_t>(s.squeezeLevel, 4)] : 0;
    uint16_t up = s.squeezeEnable ? 300 : 0;
    std::vector<uint8_t> cmd5C = {
        0x5C, 0x04,
        (uint8_t)((dn >> 8) & 0xFF), (uint8_t)(dn & 0xFF),
        (uint8_t)((up >> 8) & 0xFF), (uint8_t)(up & 0xFF)
    };
    if (SendFe11CmdWaitReply(fe11, fe12, exchange, cmd5C, rsp, 1000) == Fe11Result::Matched) {
        ackMask |= (1u << 0);
        Logf("fe11_cfg_5C down=%u up=%u rsp0=0x%02X len=%zu", dn, up, rsp.empty() ? 0 : rsp[0], rsp.size());
    } else {
        Logf("fe11_cfg_5C timeout");
    }

    /* 2. 5A 01 level (squeeze haptic strength 0..5) */
    std::vector<uint8_t> cmd5A = {0x5A, 0x01, (uint8_t)std::min<uint32_t>(s.hapticLevel, 5)};
    if (SendFe11CmdWaitReply(fe11, fe12, exchange, cmd5A, rsp, 1000) == Fe11Result::Matched) {
        ackMask |= (1u << 1);
        Logf("fe11_cfg_5A level=%u rsp0=0x%02X", s.hapticLevel, rsp.empty() ? 0 : rsp[0]);
    } else {
        Logf("fe11_cfg_5A timeout");
    }

    /* 3. 5F 01 enabled (double-tap enable) */
    std::vector<uint8_t> cmd5F = {0x5F, 0x01, (uint8_t)(s.doubleTapEnable ? 1 : 0)};
    if (SendFe11CmdWaitReply(fe11, fe12, exchange, cmd5F, rsp, 1000) == Fe11Result::Matched) {
        ackMask |= (1u << 2);
        Logf("fe11_cfg_5F en=%u rsp0=0x%02X", s.doubleTapEnable, rsp.empty() ? 0 : rsp[0]);
    } else {
        Logf("fe11_cfg_5F timeout");
    }

    /* 4. 63 01 enabled (slide up/down gesture enable; FW 1.1.0 may not send FE12 reply) */
    std::vector<uint8_t> cmd63 = {0x63, 0x01, (uint8_t)(s.slideEnable ? 1 : 0)};
    if (SendFe11CmdWaitReply(fe11, fe12, exchange, cmd63, rsp, 250) == Fe11Result::Matched) {
        ackMask |= (1u << 3);
        Logf("fe11_cfg_63 en=%u rsp0=0x%02X", s.slideEnable, rsp.empty() ? 0 : rsp[0]);
    } else {
        Logf("fe11_cfg_63 sent_no_ack");
    }

    /* 5. 59 02 tool level (writing haptic texture: 0=off, 1=pencil, 2=eraser, 3=ballpoint, 4=fountain) */
    std::vector<uint8_t> cmd59 = {
        0x59, 0x02,
        (uint8_t)std::min<uint32_t>(s.writeTexture, 4),
        (uint8_t)std::clamp<uint32_t>(s.writeTextureLevel, 1, 5)
    };
    if (SendFe11CmdWaitReply(fe11, fe12, exchange, cmd59, rsp, 1000) == Fe11Result::Matched) {
        ackMask |= (1u << 4);
        Logf("fe11_cfg_59 tool=%u level=%u rsp0=0x%02X", s.writeTexture, s.writeTextureLevel, rsp.empty() ? 0 : rsp[0]);
    } else {
        Logf("fe11_cfg_59 timeout");
    }

    /* 6. 5B 01 motion_stream (enable/disable IMU Report 6 stream when TwistMode == IMU). */
    std::vector<uint8_t> cmd5B = {0x5B, 0x01, (uint8_t)(s.twistMode == UKE_PEN_TWIST_IMU ? 1 : 0)};
    if (SendFe11CmdWaitReply(fe11, fe12, exchange, cmd5B, rsp, 250) == Fe11Result::Matched) {
        ackMask |= (1u << 5);
        Logf("fe11_cfg_5B twist=%u rsp0=0x%02X", s.twistMode, rsp.empty() ? 0 : rsp[0]);
    } else {
        Logf("fe11_cfg_5B sent_no_ack");
    }

    SyncConfigToKernel(s);
    return ackMask;
}

static bool RunFe10Init(
    GattCharacteristic &fe11,
    GattCharacteristic &fe12,
    Fe12Exchange &exchange,
    const uint8_t hostAddr[6],
    PenLiveStatus &st
)
{
    uint8_t slots[2] = {0, 1};
    uint32_t unixSec = (uint32_t)std::time(nullptr);
    bool allOk = true;
    std::vector<uint8_t> rsp;

    for (size_t step = 0; step < sizeof(kRadioSteps) / sizeof(kRadioSteps[0]); ++step) {
        const auto &command = kRadioSteps[step];
        auto pkt = BuildRadioPacket(step, slots, hostAddr, unixSec);
        const bool requiresReply = command.replyLen != 0;
        auto result = SendFe11CmdWaitReply(fe11, fe12, exchange, pkt, rsp,
                                          requiresReply ? 1500 : 250,
                                          command.replyLen, requiresReply);
        if (result == Fe11Result::WriteFailed ||
            (requiresReply && result != Fe11Result::Matched)) {
            Logf("fe12_fail step=%zu op=0x%02X result=%d", step, command.opcode, (int)result);
            allOk = false;
            break;
        }
        if (command.opcode == 0x04 && rsp.size() >= 3) {
            if (rsp[2] == 0xFF) {
                Logf("fe12_slot_exhausted step=%zu", step);
                allOk = false;
                break;
            }
            slots[(step >= 10) ? 1 : 0] = rsp[2];
        } else if (kRadioSteps[step].opcode == 0x01 && rsp.size() >= 4) {
            st.capFlags = (uint32_t)rsp[2] | ((uint32_t)rsp[3] << 8);
            Logf("fe12_caps=0x%04X (raw %02X %02X %02X %02X)", st.capFlags, rsp[0], rsp[1], rsp[2], rsp[3]);
        } else if (kRadioSteps[step].opcode == 0x02 && rsp.size() >= 4) {
            st.healthFlags = (uint32_t)rsp[2] | ((uint32_t)rsp[3] << 8);
            Logf("fe12_health=0x%04X", st.healthFlags);
        } else if (kRadioSteps[step].opcode == 0x03 && rsp.size() >= 5) {
            wchar_t fw[32];
            swprintf_s(fw, L"%u.%u.%u", rsp[2], rsp[3], rsp[4]);
            st.fwVersion = fw;
            Logf("fe12_fw=%u.%u.%u", rsp[2], rsp[3], rsp[4]);
        }
    }

    Logf("fe10_radio_init_done ok=%d slots=%u/%u", allOk ? 1 : 0, slots[0], slots[1]);
    return allOk;
}

static uint32_t ReadBleBatteryPercent(BluetoothLEDevice &dev)
{
    try {
        auto svcRes = dev.GetGattServicesForUuidAsync(kSvcBattery, BluetoothCacheMode::Uncached).get();
        if (svcRes.Status() == GattCommunicationStatus::Success && svcRes.Services().Size() > 0) {
            auto svc = svcRes.Services().GetAt(0);
            auto chRes = svc.GetCharacteristicsForUuidAsync(kChrBatteryLevel, BluetoothCacheMode::Uncached).get();
            uint32_t pct = 0xFFFFFFFFu;
            if (chRes.Status() == GattCommunicationStatus::Success && chRes.Characteristics().Size() > 0) {
                auto rd = chRes.Characteristics().GetAt(0).ReadValueAsync(BluetoothCacheMode::Uncached).get();
                if (rd.Status() == GattCommunicationStatus::Success) {
                    auto b = ReadBuffer(rd.Value());
                    if (!b.empty() && b[0] <= 100) pct = b[0];
                }
            }
            svc.Close();
            return pct;
        }
    } catch (...) {}
    return 0xFFFFFFFFu;
}

static void TriggerFindPenBuzz(GattCharacteristic &fe11)
{
    try {
        std::vector<uint8_t> onCmd  = {0x60, 0x01, 0x01};
        std::vector<uint8_t> offCmd = {0x60, 0x01, 0x00};
        {
            std::lock_guard<std::mutex> ioLk(g_fe11IoMtx);
            fe11.WriteValueAsync(MakeBuffer(onCmd), GattWriteOption::WriteWithoutResponse).get();
        }
        Logf("fe11_find_pen_on");
        Sleep(1200);
        {
            std::lock_guard<std::mutex> ioLk(g_fe11IoMtx);
            fe11.WriteValueAsync(MakeBuffer(offCmd), GattWriteOption::WriteWithoutResponse).get();
        }
        Logf("fe11_find_pen_off");
    } catch (...) {}
}

struct ProDockLive {
    uint64_t mac = 0;
    bool docked = false;
    bool charging = false;
    uint32_t soc = 0xFFFFFFFFu;
};

static bool ReadDockLiveSnapshot(ProDockLive &out)
{
    out = ProDockLive{};
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\uke_battery\\Parameters\\PenDockLive",
                      0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }

    struct RawDockSnapshot {
        uint32_t version, size, valid, macLow, macHigh, soc, hall3, hall4;
        uint64_t sequence, interruptTime;
    } snap{};
    DWORD bytes = sizeof(snap);
    bool ok = false;
    if (RegQueryValueExW(key, L"PenDockSnapshot", nullptr, nullptr,
                         reinterpret_cast<LPBYTE>(&snap), &bytes) == ERROR_SUCCESS &&
        bytes == sizeof(snap) && snap.version == 1 && snap.size == sizeof(snap) &&
        snap.sequence != 0 && snap.interruptTime != 0) {
        ULONGLONG now = 0;
        QueryInterruptTime(&now);
        if (snap.interruptTime <= now && (now - snap.interruptTime) <= 100000000ULL) {
            ok = true;
            if ((snap.valid & 3u) == 3u && snap.macHigh <= 0xFFFFu) {
                uint64_t m = ((uint64_t)snap.macHigh << 32) | snap.macLow;
                if (m != 0 && (m >> 24) != 0xFFFFFFu) {
                    out.mac = m;
                }
            }
            if ((snap.valid & 4u) != 0u && snap.soc <= 100u) {
                out.soc = snap.soc;
            }
            if ((snap.valid & 24u) == 24u) {
                out.docked = (snap.hall3 == 0 && snap.hall4 == 1);
            }
        }
    }

    DWORD chg = 0, cbChg = sizeof(chg);
    if (RegQueryValueExW(key, L"PenCharging", nullptr, nullptr,
                         reinterpret_cast<LPBYTE>(&chg), &cbChg) == ERROR_SUCCESS &&
        cbChg == sizeof(chg)) {
        out.charging = (chg != 0);
    }
    RegCloseKey(key);
    return ok;
}

static void PushBatteryToKernel(uint64_t addr, uint32_t pct, bool charging, bool docked)
{
    UKE_PEN_BATTERY_INFO bi{};
    bi.Size = (ULONG)sizeof(bi);
    bi.Version = UKE_PEN_ABI_VERSION;
    bi.BatteryPct = (UCHAR)(pct <= 100u ? pct : 100u);
    bi.Charging = charging ? 1u : 0u;
    bi.Docked = docked ? 1u : 0u;
    bi.Model = UKE_PEN_MODEL_P81C;
    bi.VendorId = UKE_PEN_VENDOR_ID_XIAOMI;
    bi.Serial = (ULONG)(addr & 0x7FFFFFFFULL);
    (void)SendPenKernelIoctl(IOCTL_UKE_PEN_SET_BATTERY, &bi, (DWORD)sizeof(bi));
}

static void HapticBridgeThreadFunc()
{
    while (g_running.load()) {
        HANDLE h = CreateFileW(UKE_PEN_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            Sleep(500);
            continue;
        }
        g_hapticPenDev.store(h);
        while (g_running.load()) {
            UKE_PEN_HAPTIC_EVENT ev{};
            DWORD bytesRet = 0;
            BOOL ok = DeviceIoControl(h, IOCTL_UKE_PEN_WAIT_HAPTIC,
                                      nullptr, 0, &ev, (DWORD)sizeof(ev),
                                      &bytesRet, nullptr);
            if (!ok) {
                break;
            }
            if (bytesRet >= sizeof(UKE_PEN_HAPTIC_EVENT) && g_proConnected.load()) {
                const uint8_t tickType = UkePenFe11HapticType(ev.Waveform, ev.Fe11Texture);
                const bool doubleTap = ev.Fe11Texture == UKE_PEN_HAPTIC_DOUBLE_TAP;
                SendHapticTick(tickType, doubleTap ? "double_tap" : "win11_haptic",
                               doubleTap ? HapticDelivery::DoubleTap : HapticDelivery::RateLimited);
            }
        }
        g_hapticPenDev.store(INVALID_HANDLE_VALUE);
        CloseHandle(h);
        if (g_running.load()) Sleep(250);
    }
}

static uint64_t ParseMac(const char *s)
{
    uint64_t v = 0;
    for (; *s; ++s) {
        if (*s == ':' || *s == '-') continue;
        uint64_t d = 0;
        if (*s >= '0' && *s <= '9') d = (uint64_t)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') d = (uint64_t)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F') d = (uint64_t)(*s - 'A' + 10);
        else return 0;
        v = (v << 4) | d;
    }
    return v;
}

static uint64_t FindPairedFocusPenPro()
{
    auto sel = BluetoothLEDevice::GetDeviceSelectorFromPairingState(true);
    auto infos = DeviceInformation::FindAllAsync(sel).get();
    uint64_t fallbackFe10Addr = 0;
    for (auto const &di : infos) {
        auto name = to_string(di.Name());
        auto dev = BluetoothLEDevice::FromIdAsync(di.Id()).get();
        if (!dev) continue;
        uint64_t addr = dev.BluetoothAddress();
        if (name.find("Focus Pen Pro") != std::string::npos ||
            name.find("P81") != std::string::npos) {
            dev.Close();
            return addr;
        }
        if (fallbackFe10Addr == 0) {
            try {
                auto svcRes = dev.GetGattServicesForUuidAsync(
                    kSvcFe10, BluetoothCacheMode::Cached).get();
                if (svcRes.Status() == GattCommunicationStatus::Success &&
                    svcRes.Services().Size() > 0) {
                    fallbackFe10Addr = addr;
                }
            } catch (...) {}
        }
        dev.Close();
    }
    if (fallbackFe10Addr != 0) {
        return fallbackFe10Addr;
    }
    ProDockLive dock{};
    if (ReadDockLiveSnapshot(dock) && dock.mac != 0) {
        return dock.mac;
    }
    return 0;
}

static BOOL WINAPI CtrlHandler(DWORD)
{
    g_running.store(false);
    HANDLE h = g_hapticPenDev.load();
    if (h != INVALID_HANDLE_VALUE) {
        CancelIoEx(h, nullptr);
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN &&
        AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
    }

    uint64_t targetAddr = 0;
    bool runOnce = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--address") == 0 && i + 1 < argc) {
            targetAddr = ParseMac(argv[++i]);
        } else if (std::strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            g_logHandle = CreateFileA(argv[++i], FILE_APPEND_DATA, FILE_SHARE_READ,
                                      nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        } else if (std::strcmp(argv[i], "--once") == 0) {
            runOnce = true;
        } else if (std::strcmp(argv[i], "--legacy-keyhook") == 0) {
            g_enableLegacyKeyHook = true;
        }
    }

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\UkePenProRadio");
    if (hMutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        return 0;
    }

    HANDLE hEvtSettings = CreateEventW(nullptr, FALSE, FALSE, L"Local\\UkePenSettingsChanged");
    HANDLE hEvtFind     = CreateEventW(nullptr, FALSE, FALSE, L"Local\\UkePenFindTrigger");
    HANDLE hEvtPreview  = CreateEventW(nullptr, FALSE, FALSE, L"Local\\UkePenHapticPreview");

    SetConsoleCtrlHandler(CtrlHandler, TRUE);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    LoadPenSettings();

    uint8_t hostAddr[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x00};
    try {
        auto adapter = BluetoothAdapter::GetDefaultAsync().get();
        if (adapter) {
            uint64_t ha = adapter.BluetoothAddress();
            for (int i = 0; i < 6; ++i) hostAddr[i] = (uint8_t)((ha >> (i * 8)) & 0xFF);
            if ((hostAddr[0] & 3) != 2) {
                hostAddr[0] = (uint8_t)((hostAddr[0] & 0xFC) | 0x02);
            }
            Logf("host_bt_addr=%012llX fe10_bytes=%02X:%02X:%02X:%02X:%02X:%02X",
                 (unsigned long long)ha,
                 hostAddr[0], hostAddr[1], hostAddr[2], hostAddr[3], hostAddr[4], hostAddr[5]);
        }
    } catch (...) {}

    std::thread inputThread;
    std::thread hapticThread;
    if (!runOnce) {
        inputThread = std::thread(InputThreadFunc);
        hapticThread = std::thread(HapticBridgeThreadFunc);
    }

    while (g_running.load()) {
        uint64_t addr = targetAddr ? targetAddr : FindPairedFocusPenPro();
        if (addr == 0) {
            PenLiveStatus off;
            PublishPenStatus(off);
            if (runOnce) break;
            Sleep(3000);
            continue;
        }

        try {
            auto dev = BluetoothLEDevice::FromBluetoothAddressAsync(addr).get();
            if (!dev) {
                if (runOnce) break;
                Sleep(3000);
                continue;
            }

            struct Connection {
                std::atomic<bool> seenConnected{false};
                std::atomic<bool> disconnected{false};
            };
            const auto connection = std::make_shared<Connection>();
            connection->seenConnected.store(dev.ConnectionStatus() == BluetoothConnectionStatus::Connected);
            auto connTok = dev.ConnectionStatusChanged(winrt::auto_revoke,
                [connection](BluetoothLEDevice const &d, winrt::Windows::Foundation::IInspectable const &) {
                    const auto status = d.ConnectionStatus();
                    Logf("ble_conn_status=%d", (int)status);
                    if (status == BluetoothConnectionStatus::Connected) {
                        connection->seenConnected.store(true);
                    } else if (connection->seenConnected.load()) {
                        connection->disconnected.store(true);
                    }
                });

            auto svcRes = dev.GetGattServicesForUuidAsync(kSvcFe10, BluetoothCacheMode::Uncached).get();
            if (svcRes.Status() == GattCommunicationStatus::Success && svcRes.Services().Size() > 0) {
                auto svc = svcRes.Services().GetAt(0);
                auto c11 = svc.GetCharacteristicsForUuidAsync(kChrFe11, BluetoothCacheMode::Uncached).get();
                auto c12 = svc.GetCharacteristicsForUuidAsync(kChrFe12, BluetoothCacheMode::Uncached).get();
                if (c11.Status() == GattCommunicationStatus::Success && c11.Characteristics().Size() > 0 &&
                    c12.Status() == GattCommunicationStatus::Success && c12.Characteristics().Size() > 0) {
                    auto fe11 = c11.Characteristics().GetAt(0);
                    auto fe12 = c12.Characteristics().GetAt(0);
                    {
                        std::lock_guard<std::mutex> lk(g_fe11Mtx);
                        g_fe11 = fe11;
                        g_fe12 = fe12;
                    }

                    PenLiveStatus live;
                    live.connected = 1;
                    live.model = L"Xiaomi Focus Pen Pro (P81c)";
                    live.address = FormatMacColon(addr);

                    PenSettings curCfg = LoadPenSettings();
                    const auto exchange = std::make_shared<Fe12Exchange>();
                    auto notifications = fe12.ValueChanged(winrt::auto_revoke,
                        [exchange](GattCharacteristic const &, GattValueChangedEventArgs const &args) {
                            auto bytes = ReadBuffer(args.CharacteristicValue());
                            std::lock_guard<std::mutex> lk(exchange->lock);
                            if (exchange->pending && exchange->notified.empty() &&
                                UkePenFe12Matches(exchange->opcode, bytes.data(), bytes.size(),
                                                 exchange->minimumPayload)) {
                                exchange->notified = std::move(bytes);
                                exchange->ready.notify_one();
                            }
                        });
                    auto cccd = fe12.WriteClientCharacteristicConfigurationDescriptorAsync(
                        GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
                    if (cccd != GattCommunicationStatus::Success) {
                        Logf("fe12_cccd_fail status=%d", (int)cccd);
                    }
                    // GATT discovery may itself trigger Connected. This scope
                    // owns one initialization; a disconnect ends the scope.
                    connection->seenConnected.store(true);
                    RunFe10Init(fe11, fe12, *exchange, hostAddr, live);
                    live.configAckMask = ApplyOemPenConfig(fe11, fe12, *exchange, curCfg);
                    live.bleBatteryPct = ReadBleBatteryPercent(dev);
                    ProDockLive dockNow{};
                    (void)ReadDockLiveSnapshot(dockNow);
                    uint32_t initPct = (live.bleBatteryPct != 0xFFFFFFFFu)
                        ? live.bleBatteryPct
                        : (dockNow.soc != 0xFFFFFFFFu ? dockNow.soc : 100u);
                    PushBatteryToKernel(addr, initPct, dockNow.charging, dockNow.docked);
                    bool prevDocked = dockNow.docked;
                    bool prevCharging = dockNow.charging;
                    uint32_t prevPushedPct = initPct;
                    if (prevDocked) {
                        SendFe11RawNoAck({0x51, 0x01, 0x01}, "dock_init");
                    }
                    g_proConnected.store(true);
                    PublishPenStatus(live);
                    Logf("pen_ready batt=%u docked=%d chg=%d caps=0x%04X ack=0x%02X",
                         initPct, prevDocked ? 1 : 0, prevCharging ? 1 : 0,
                         live.capFlags, live.configAckMask);

                    if (!runOnce) {
                        HANDLE waits[3] = {hEvtSettings, hEvtFind, hEvtPreview};
                        uint64_t lastBattPoll = GetTickCount64();
                        uint64_t lastDockPoll = GetTickCount64();
                        while (g_running.load() && !connection->disconnected.load()) {
                            DWORD wr = WaitForMultipleObjects(3, waits, FALSE, 500);
                            if (wr == WAIT_OBJECT_0) {
                                curCfg = LoadPenSettings();
                                live.configAckMask = ApplyOemPenConfig(fe11, fe12, *exchange, curCfg);
                                PublishPenStatus(live);
                                Logf("settings_reloaded ack=0x%02X sqz=%u/%u hap=%u dbl=%u sld=%u tex=%u/%u",
                                     live.configAckMask, curCfg.squeezeEnable, curCfg.squeezeLevel,
                                     curCfg.hapticLevel, curCfg.doubleTapEnable, curCfg.slideEnable,
                                     curCfg.writeTexture, curCfg.writeTextureLevel);
                            } else if (wr == WAIT_OBJECT_0 + 1) {
                                TriggerFindPenBuzz(fe11);
                            } else if (wr == WAIT_OBJECT_0 + 2) {
                                LoadPenSettings();
                                SendHapticTick(3, "preview", HapticDelivery::Preview);
                            }

                            uint64_t now = GetTickCount64();
                            if (now - lastBattPoll >= 15000ULL) {
                                lastBattPoll = now;
                                uint32_t bp = ReadBleBatteryPercent(dev);
                                if (bp != 0xFFFFFFFFu && bp != live.bleBatteryPct) {
                                    live.bleBatteryPct = bp;
                                    PublishPenStatus(live);
                                }
                            }
                            if (now - lastDockPoll >= 1000ULL) {
                                lastDockPoll = now;
                                ProDockLive d{};
                                (void)ReadDockLiveSnapshot(d);
                                uint32_t effPct = (live.bleBatteryPct != 0xFFFFFFFFu)
                                    ? live.bleBatteryPct
                                    : (d.soc != 0xFFFFFFFFu ? d.soc : prevPushedPct);
                                bool dockChanged = (d.docked != prevDocked);
                                if (dockChanged) {
                                    prevDocked = d.docked;
                                    SendFe11RawNoAck({0x51, 0x01, (uint8_t)(prevDocked ? 1 : 0)},
                                                     "dock_change");
                                }
                                if (d.charging != prevCharging ||
                                    effPct != prevPushedPct ||
                                    dockChanged) {
                                    prevCharging = d.charging;
                                    prevPushedPct = effPct;
                                    PushBatteryToKernel(addr, effPct, d.charging, prevDocked);
                                }
                            }
                        }
                    }

                    g_proConnected.store(false);
                    {
                        std::lock_guard<std::mutex> lk(g_fe11Mtx);
                        g_fe11 = nullptr;
                        g_fe12 = nullptr;
                    }
                    live.connected = 0;
                    PublishPenStatus(live);
                }
                svc.Close();
            }

            connTok.revoke();
            dev.Close();
        } catch (winrt::hresult_error const &e) {
            g_proConnected.store(false);
            Logf("exception hr=0x%08X msg=%s", (unsigned)e.code(), to_string(e.message()).c_str());
        } catch (...) {
            g_proConnected.store(false);
            Logf("exception unknown");
        }

        if (runOnce) break;
        Sleep(2000);
    }

    HANDLE hPen = g_hapticPenDev.load();
    if (hPen != INVALID_HANDLE_VALUE) {
        CancelIoEx(hPen, nullptr);
    }
    if (hapticThread.joinable()) {
        hapticThread.join();
    }
    if (inputThread.joinable()) {
        inputThread.join();
    }
    if (hEvtSettings) CloseHandle(hEvtSettings);
    if (hEvtFind) CloseHandle(hEvtFind);
    if (hEvtPreview) CloseHandle(hEvtPreview);
    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    if (g_logHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
    }
    return 0;
}
