# SPDX-License-Identifier: MIT
"""Build, test, verify, and package uke_wpss.sys for ARM64 WinPE/WoA."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parent
OUT = ROOT / "out"
OUT_X64 = OUT / "x64"
OUT_ARM64 = OUT / "arm64"
OUT_PKG = OUT / "pkg"

VC = Path(os.environ.get("UKE_MSVC_DIR", ""))
if not VC.is_dir():
    raise SystemExit("UKE_MSVC_DIR must point to the MSVC toolset directory")
SDK = Path(os.environ.get("UKE_SDK_DIR", r"C:\Program Files (x86)\Windows Kits\10"))
WDK_ROOT = Path(os.environ.get("UKE_WDK_ROOT", ""))
WDK_ARM64 = WDK_ROOT / "microsoft.windows.wdk.arm64/c"
WDK_X64 = WDK_ROOT / "microsoft.windows.wdk.x64/c"
if not WDK_ROOT.is_dir():
    raise SystemExit("UKE_WDK_ROOT must point to the extracted WDK toolchain root")
VERSION = "10.0.26100.0"
KMDF_VER = "1.33"
NETCX_VER = "2.5"
WIFICX_VER = "1.2"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def run_step(cmd: list[str], cwd: Path, env: dict[str, str], log_path: Path | None = None) -> str:
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True)
    combined = (res.stdout or "") + (res.stderr or "")
    if log_path is not None:
        log_path.write_text(combined, encoding="utf-8")
    if res.returncode != 0:
        print(f"COMMAND FAILED ({res.returncode}): {' '.join(cmd)}")
        if combined.strip():
            print(combined)
        raise SystemExit(res.returncode)
    return combined


def make_x64_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PATH"] = str(VC / "bin/Hostx64/x64") + os.pathsep + env.get("PATH", "")
    env["INCLUDE"] = os.pathsep.join([
        str(ROOT / "src"),
        str(VC / "include"),
        str(SDK / f"Include/{VERSION}/ucrt"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/um"),
    ])
    env["LIB"] = os.pathsep.join([
        str(VC / "lib/x64"),
        str(SDK / f"Lib/{VERSION}/ucrt/x64"),
        str(SDK / f"Lib/{VERSION}/um/x64"),
    ])
    return env


def make_arm64_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PATH"] = os.pathsep.join([
        str(VC / "bin/Hostx64/arm64"),
        str(VC / "bin/Hostx64/x64"),
        env.get("PATH", ""),
    ])
    env["INCLUDE"] = os.pathsep.join([
        str(ROOT / "src"),
        str(WDK_ARM64 / f"Include/{VERSION}/km"),
        str(WDK_ARM64 / f"Include/{VERSION}/km/crt"),
        str(WDK_ARM64 / f"Include/{VERSION}/km/netcx/kmdf/adapter/{NETCX_VER}"),
        str(WDK_ARM64 / f"Include/{VERSION}/km/wificx/{WIFICX_VER}"),
        str(WDK_ARM64 / f"Include/{VERSION}/km/wlan/2.0"),
        str(WDK_ARM64 / f"Include/{VERSION}/shared"),
        str(WDK_ARM64 / f"Include/wdf/kmdf/{KMDF_VER}"),
        str(SDK / f"Include/{VERSION}/shared"),
        str(SDK / f"Include/{VERSION}/shared/netcx/shared/1.0"),
    ])
    env["LIB"] = os.pathsep.join([
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64"),
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64/netcx/kmdf/adapter/{NETCX_VER}"),
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64/wificx/{WIFICX_VER}"),
        str(WDK_ARM64 / f"Lib/{VERSION}/km/ARM64/wlan/2.0"),
        str(WDK_ARM64 / f"Lib/wdf/kmdf/ARM64/{KMDF_VER}"),
    ])
    return env


def parse_pe_headers(pe_bytes: bytes) -> tuple[int, int, list[tuple[int, int, int, int, str, int]]]:
    e_lfanew = struct.unpack_from("<I", pe_bytes, 0x3C)[0]
    if pe_bytes[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        raise ValueError("Invalid PE header")
    coff_off = e_lfanew + 4
    machine, num_sections, _, _, _, opt_hdr_size, _ = struct.unpack_from("<HHIIIHH", pe_bytes, coff_off)
    opt_off = coff_off + 20
    opt_magic = struct.unpack_from("<H", pe_bytes, opt_off)[0]
    image_base = struct.unpack_from("<Q", pe_bytes, opt_off + 24)[0]
    sec_off = opt_off + opt_hdr_size
    sections = []
    for idx in range(num_sections):
        off = sec_off + idx * 40
        raw_name = pe_bytes[off:off + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        vsize, va, raw_size, raw_ptr = struct.unpack_from("<IIII", pe_bytes, off + 8)
        sections.append((va, max(vsize, raw_size), raw_ptr, raw_size, raw_name, image_base))
    return machine, opt_magic, sections


def va_to_file_offset(sections: list[tuple[int, int, int, int, str, int]], abs_va: int) -> int:
    for sec_va, sec_span, raw_ptr, raw_size, _, image_base in sections:
        rva = abs_va - image_base
        if sec_va <= rva < sec_va + min(sec_span, raw_size):
            return raw_ptr + (rva - sec_va)
    raise ValueError(f"VA 0x{abs_va:X} not backed by PE raw data")


def verify_pe_and_wdf_bind(sys_path: Path, map_path: Path) -> dict:
    pe_bytes = sys_path.read_bytes()
    machine, opt_magic, sections = parse_pe_headers(pe_bytes)
    if machine != 0xAA64:
        raise RuntimeError(f"Unexpected PE Machine 0x{machine:04X}, expected 0xAA64")
    if opt_magic != 0x020B:
        raise RuntimeError(f"Unexpected PE Optional Magic 0x{opt_magic:04X}, expected 0x020B (PE32+)")

    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    sym_addrs: dict[str, int] = {}
    sym_re = re.compile(r"^\s*[0-9a-fA-F]+:[0-9a-fA-F]+\s+(\S+)\s+([0-9a-fA-F]{16})\s+")
    for line in map_text.splitlines():
        m = sym_re.match(line)
        if m:
            sym_addrs[m.group(1)] = int(m.group(2), 16)

    if "UkeArmSmcccSmc" not in sym_addrs:
        raise RuntimeError("Symbol UkeArmSmcccSmc missing from uke_wpss.map")
    if "UkeArmDcCivacRange" not in sym_addrs:
        raise RuntimeError("Symbol UkeArmDcCivacRange missing from uke_wpss.map")

    bind_off = va_to_file_offset(sections, sym_addrs["WdfBindInfo"])
    size, _pad, _comp, major, minor, build, func_count = struct.unpack_from("<IIQIIII", pe_bytes, bind_off)
    if (major, minor) != (1, 33):
        raise RuntimeError(f"Unexpected KMDF bind version {major}.{minor}, expected 1.33")

    min_ver = struct.unpack_from("<I", pe_bytes, va_to_file_offset(sections, sym_addrs["WdfMinimumVersionRequired"]))[0]
    if min_ver != 0x21:
        raise RuntimeError(f"Unexpected WdfMinimumVersionRequired=0x{min_ver:X}, expected 0x21")

    # Verify NetAdapterCx 2.5 and WifiCx 1.2 class extension bindings inside .kmdfclassbind$b
    cb_start_sym = "?__KMDF_CLASS_BIND_START@@3U_MARKER_TYPE@@A"
    cb_end_sym = "?__KMDF_CLASS_BIND_END@@3PEAXEA"
    if cb_start_sym not in sym_addrs or cb_end_sym not in sym_addrs:
        raise RuntimeError("Missing KMDF class bind section markers in uke_wpss.map")

    def read_wstr(va: int) -> str:
        off = va_to_file_offset(sections, va)
        chars = []
        while True:
            ch = struct.unpack_from("<H", pe_bytes, off)[0]
            if ch == 0:
                break
            chars.append(chr(ch))
            off += 2
        return "".join(chars)

    class_binds = {}
    cur_va = sym_addrs[cb_start_sym] + 0x10
    end_va = sym_addrs[cb_end_sym]
    while cur_va < end_va:
        off = va_to_file_offset(sections, cur_va)
        csize = struct.unpack_from("<I", pe_bytes, off)[0]
        if csize == 0:
            cur_va += 8
            continue
        cname_va, cmaj, cmin, cbld, _pad2, _ftab, cfcnt = struct.unpack_from("<QIIIIQI", pe_bytes, off + 8)
        cname = read_wstr(cname_va) if cname_va else ""
        class_binds[cname] = {"major": cmaj, "minor": cmin, "build": cbld, "func_count": cfcnt}
        cur_va += (csize + 7) & ~7

    if "NetAdapterCx" not in class_binds or (class_binds["NetAdapterCx"]["major"], class_binds["NetAdapterCx"]["minor"]) != (2, 5):
        raise RuntimeError(f"Missing or unexpected NetAdapterCx class bind: {class_binds}")
    if "WifiCx" not in class_binds or (class_binds["WifiCx"]["major"], class_binds["WifiCx"]["minor"]) != (1, 2):
        raise RuntimeError(f"Missing or unexpected WifiCx class bind: {class_binds}")

    return {
        "pe_machine": f"0x{machine:04X}",
        "pe_opt_magic": f"0x{opt_magic:04X}",
        "kmdf": {"size": size, "major": major, "minor": minor, "build": build, "func_count": func_count},
        "class_extensions": class_binds,
        "min_ver_0x21_present": True,
        "min_ver_value": min_ver,
        "smc_symbol_va": f"0x{sym_addrs['UkeArmSmcccSmc']:X}",
        "dc_civac_symbol_va": f"0x{sym_addrs['UkeArmDcCivacRange']:X}",
    }


def check_no_readme() -> None:
    readmes = [p for p in ROOT.rglob("*") if p.is_file() and p.name.lower().startswith("readme") and p.name != "README.md"]
    if readmes:
        raise RuntimeError(f"Forbidden README file(s) found: {readmes}")


def check_ro_boundaries() -> None:
    # 1. uke_wpss_hw.c must remain 100% read-only
    hw_text = (ROOT / "src/uke_wpss_hw.c").read_text(encoding="utf-8", errors="replace")
    if "WRITE_REGISTER_" in hw_text:
        raise RuntimeError("Forbidden hardware register write macro found in uke_wpss_hw.c")

    # 2. UkeWpssEvtPrepareHardware source body must contain ZERO hardware writes / SMC / active F2b calls
    drv_text = (ROOT / "src/uke_wpss.c").read_text(encoding="utf-8", errors="replace")
    m = re.search(r"static\s+NTSTATUS\s+UkeWpssEvtPrepareHardware\s*\(", drv_text)
    if not m:
        raise RuntimeError("Could not locate UkeWpssEvtPrepareHardware in uke_wpss.c")
    brace_start = drv_text.find("{", m.end())
    if brace_start < 0:
        raise RuntimeError("Could not locate body of UkeWpssEvtPrepareHardware")
    depth = 0
    pos = brace_start
    while pos < len(drv_text):
        ch = drv_text[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                break
        pos += 1
    prep_body = drv_text[brace_start:pos + 1]
    forbidden_src_tokens = (
        "WRITE_REGISTER_",
        "UkeArmSmcccSmc",
        "UkeArmDcCivacRange",
        "UkePower",
        "UkePil",
        "UkeSmemAlloc",
        "UkeSmp2p",
        "UkeGlink",
        "UkeQrtr",
        "UkeQmi",
        "UkeSmmuDiscover",
        "UkeSmmuProgram",
        "UkeSmmuTeardown",
        "UkeCeInit",
        "UkeCeTeardown",
        "UkeDp",
        "UkeWmi",
        "UkeWpssConfigureIpccF2bLocked",
        "ZwCreateFile",
        "ZwFlushKey",
    )
    for tok in forbidden_src_tokens:
        if tok in prep_body:
            raise RuntimeError(f"Forbidden token '{tok}' found inside UkeWpssEvtPrepareHardware source!")


def verify_prepare_hardware_no_smc(dumpbin: str, obj_path: Path, env: dict[str, str], log_path: Path) -> None:
    disasm = run_step([dumpbin, "/disasm", str(obj_path)], cwd=obj_path.parent, env=env, log_path=log_path)
    lines = disasm.splitlines()
    in_fn = False
    fn_lines: list[str] = []
    for line in lines:
        stripped = line.strip()
        if stripped == "UkeWpssEvtPrepareHardware:":
            in_fn = True
            fn_lines.append(line)
            continue
        if in_fn:
            # Next top-level function symbol starts at col 0, ends with ':', and is not a local $LN label
            if line and not line[0].isspace() and stripped.endswith(":") and not stripped.startswith("$"):
                break
            if stripped.startswith("Summary"):
                break
            fn_lines.append(line)

    if len(fn_lines) < 50:
        raise RuntimeError(f"UkeWpssEvtPrepareHardware disassembly unexpectedly short ({len(fn_lines)} lines)!")

    fn_text = "\n".join(fn_lines)
    fn_lower = fn_text.lower()
    if re.search(r"\bsmc\b", fn_lower):
        raise RuntimeError("Forbidden 'smc' instruction found inside UkeWpssEvtPrepareHardware!")
    if re.search(r"\bdsb\s+(?:st|ishst|oshst|nshst)\b", fn_lower):
        raise RuntimeError("Forbidden store-barrier 'dsb *st' found inside UkeWpssEvtPrepareHardware!")
    # READ_REGISTER_ULONG(IpccVa + 0x00) emits exactly 1 'dsb sy' followed by 'ldr'; reject any extra MMIO barrier
    dsb_indices = [idx for idx, l in enumerate(fn_lines) if re.search(r"\bdsb\b", l.lower())]
    if len(dsb_indices) > 1:
        raise RuntimeError(f"Unexpected DSB barrier count ({len(dsb_indices)}) inside UkeWpssEvtPrepareHardware (expected <= 1 for RO IPCC_REG_VERSION read)!")
    if len(dsb_indices) == 1:
        window = "\n".join(fn_lines[dsb_indices[0]:dsb_indices[0] + 6]).lower()
        if "ldr" not in window:
            raise RuntimeError("Single DSB inside UkeWpssEvtPrepareHardware is not a READ_REGISTER_ULONG load!")
    forbidden_calls = (
        "ukearmsmcccs",
        "ukearmdccivac",
        "ukesmc",
        "ukepower",
        "ukepil",
        "ukesmemalloc",
        "ukesmp2p",
        "ukeglink",
        "ukeqrtr",
        "ukeqmi",
        "ukesmmudiscover",
        "ukesmmuprogram",
        "ukesmmuteardown",
        "ukeceinit",
        "ukeceteardown",
        "ukedp",
        "ukewmi",
        "ukewpssconfigureipcc",
        "ukewpssexecutef2aprobe",
        "ukewpssexecutesmmuroprobe",
        "ukewpssexecutef2b",
        "ukecmddb",
        "ukerscreadro",
        "ukeqmpreadro",
        "ukesmmureadro",
        "mmgetphysicalmemoryranges",
        "mmallocatecontiguousmemory",
        "zwcreatefile",
    )
    for sym in forbidden_calls:
        if sym in fn_lower:
            raise RuntimeError(f"Forbidden reference '{sym}' found inside UkeWpssEvtPrepareHardware!")
    # Verify MmMapIoSpace appears ONLY twice inside EvtPrepareHardware (Res[0] IPCC & Res[1] SMEM)
    map_refs = fn_lower.count("__imp_mmmapiospace")
    # Each call loads adrp + ldr = 2 occurrences per callsite -> expect 4 (2 callsites)
    if map_refs != 4:
        raise RuntimeError(f"Unexpected __imp_MmMapIoSpace reference count in EvtPrepareHardware: {map_refs} (expected 4 for 2 callsites)")


def check_lock_status_semantics() -> None:
    """
    STATUS_TIMEOUT (0x102) is a success-severity NTSTATUS, so NT_SUCCESS() is
    TRUE for it. A timed WdfWaitLockAcquire/KeWaitForSingleObject that timed out
    must therefore be compared against STATUS_SUCCESS exactly, otherwise the
    caller proceeds without the lock / without the object being signaled.
    Guard both driver translation units against a regression.
    """
    drv = (ROOT / "src/uke_wpss.c").read_text(encoding="utf-8", errors="replace")
    cx = (ROOT / "src/uke_wpss_wificx.cpp").read_text(encoding="utf-8", errors="replace")

    if re.search(r"NT_SUCCESS\s*\(\s*lockStatus\s*\)", drv):
        raise RuntimeError("NT_SUCCESS(lockStatus) found: STATUS_TIMEOUT would pass as success")
    if re.search(r"NT_SUCCESS\s*\(\s*UkeWpssWifiLock\s*\(", cx):
        raise RuntimeError("NT_SUCCESS(UkeWpssWifiLock(...)) found: STATUS_TIMEOUT would pass as success")

    for m in re.finditer(r"lockStatus\s*=\s*WdfWaitLockAcquire\s*\(", drv):
        tail = drv[m.end():m.end() + 600]
        if not re.search(r"lockStatus\s*(?:!=|==)\s*STATUS_SUCCESS", tail):
            raise RuntimeError("WdfWaitLockAcquire result is not compared exactly to STATUS_SUCCESS")
    for m in re.finditer(r"(?:waitStatus|status)\s*=\s*KeWaitForSingleObject\s*\(", cx):
        tail = cx[m.end():m.end() + 400]
        if not re.search(r"(?:waitStatus|status)\s*!=\s*STATUS_SUCCESS", tail):
            raise RuntimeError("KeWaitForSingleObject result is not compared exactly to STATUS_SUCCESS")

    for m in re.finditer(r"UkeWpssWifiLock\s*\(", cx):
        tail = cx[m.end():m.end() + 120]
        if not re.search(r"(?:==|!=)\s*STATUS_SUCCESS", tail):
            raise RuntimeError("UkeWpssWifiLock result is not compared exactly to STATUS_SUCCESS")


def extract_c_function(text: str, decl_regex: str) -> str:
    m = re.search(decl_regex, text)
    if not m:
        raise RuntimeError(f"Could not locate function matching /{decl_regex}/")
    brace_start = text.find("{", m.end())
    if brace_start < 0:
        raise RuntimeError(f"Could not locate body of /{decl_regex}/")
    depth = 0
    pos = brace_start
    while pos < len(text):
        ch = text[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[brace_start:pos + 1]
        pos += 1
    raise RuntimeError(f"Unbalanced braces in /{decl_regex}/")


def check_release_failsafe_semantics() -> None:
    """
    The poll-thread stop is a handshake that cannot be host-tested (WiFiCx is
    ARM64-only). Guard the source ordering/visibility contract instead:
      1. ReleaseHardware quiesces the command work item, THEN stops the poll
         thread, THEN shuts the stack down (bounded, no unbounded WdfWorkItemFlush);
      2. the stop wait is 25 s and only STATUS_SUCCESS proves the thread exited;
      3. a failed stop makes ReleaseHardware fail without touching the stack;
      4. StartPollThread / EnsureStackBooted refuse to start polling once
         Removing/ShutdownInProgress is set;
      5. UkePilBoot issues no PAS_SHUTDOWN on auth/reset failure;
      6. UkePilStop requires a visible 0x269 pre-sample.
    """
    cx = (ROOT / "src/uke_wpss_wificx.cpp").read_text(encoding="utf-8", errors="replace")
    drv = (ROOT / "src/uke_wpss.c").read_text(encoding="utf-8", errors="replace")
    pil = (ROOT / "src/uke_wpss_pil.c").read_text(encoding="utf-8", errors="replace")

    release = extract_c_function(cx, r'extern\s+"C"\s+NTSTATUS\s+UkeWifiOnReleaseHardware\s*\(')
    i_quiesce = release.find("UkeWifiQuiesceCmdWorkItem")
    i_stop = release.find("UkeWifiStopPollThread")
    i_shutdown = release.find("UkeWpssWifiShutdownStack")
    if not (0 <= i_quiesce < i_stop < i_shutdown):
        raise RuntimeError("UkeWifiOnReleaseHardware must order quiesce -> stop poll -> shutdown")
    if "WdfWorkItemFlush" in release:
        raise RuntimeError("Unbounded WdfWorkItemFlush reintroduced in UkeWifiOnReleaseHardware")
    if re.search(r"if\s*\(\s*status\s*!=\s*STATUS_SUCCESS\s*\)\s*\{[^}]*return\s+STATUS_DEVICE_BUSY",
                 release, re.S) is None:
        raise RuntimeError("UkeWifiOnReleaseHardware does not fail on a non-success poll stop")
    if "ReleaseFailed" not in release:
        raise RuntimeError("UkeWifiOnReleaseHardware does not latch ReleaseFailed for cleanup")
    if "UkeWifiResumeCmdWorkItem" in release:
        raise RuntimeError("UkeWifiOnReleaseHardware must not resume the boot gate")

    stop = extract_c_function(cx, r"static\s+NTSTATUS\s+UkeWifiStopPollThread\s*\(")
    if "UKE_WPSS_POLL_STOP_TIMEOUT_MS" not in stop:
        raise RuntimeError("UkeWifiStopPollThread does not use the 25 s bound")
    if "waitStatus != STATUS_SUCCESS" not in stop:
        raise RuntimeError("UkeWifiStopPollThread does not compare the wait to STATUS_SUCCESS exactly")
    if "PollLeaked" not in stop or "return STATUS_DEVICE_BUSY" not in stop:
        raise RuntimeError("UkeWifiStopPollThread does not latch PollLeaked and fail on timeout")
    if "PollStopCompleted" not in stop or "PollEverStarted" not in stop:
        raise RuntimeError("UkeWifiStopPollThread can report success while another stop is in progress")

    start = extract_c_function(cx, r"static\s+VOID\s+UkeWifiStartPollThread\s*\(")
    if "Removing" not in start or "UkeWpssWifiIsShutdownInProgress" not in start:
        raise RuntimeError("UkeWifiStartPollThread must refuse when Removing/ShutdownInProgress is set")
    if start.find("UkeWpssWifiIsShutdownInProgress") > start.find("PsCreateSystemThread"):
        raise RuntimeError("UkeWifiStartPollThread checks shutdown only after creating the thread")

    ensure = extract_c_function(cx, r"static\s+BOOLEAN\s+UkeWifiEnsurePollThread\s*\(")
    if not (0 <= ensure.find("KeWaitForSingleObject(&DevCtx->PollLifecycleLock")
            < ensure.find("UkeWifiStartPollThread(")
            < ensure.find("KeReleaseMutex(&DevCtx->PollLifecycleLock")):
        raise RuntimeError("poll thread publication must be serialized with stop")
    if not (0 <= start.find("PsCreateSystemThread(")
            < start.find("DevCtx->PollThreadHandle = threadHandle")
            < start.find("InterlockedExchange(&DevCtx->PollStopCompleted, 0L)")):
        raise RuntimeError("poll start must publish the kernel handle before reporting a live worker")
    if not (0 <= stop.find("KeWaitForSingleObject(&DevCtx->PollLifecycleLock")
            < stop.find("DevCtx->PollThreadHandle = NULL")
            < stop.rfind("KeReleaseMutex(&DevCtx->PollLifecycleLock")
            < stop.find("ZwWaitForSingleObject(threadHandle")
            < stop.find("ZwClose(threadHandle)")
            < stop.find("InterlockedExchange(&DevCtx->PollStopCompleted, 1L)")):
        raise RuntimeError("poll stop must atomically claim the handle and join outside the mutex")

    boot = extract_c_function(cx, r"static\s+BOOLEAN\s+UkeWifiEnsureStackBooted\s*\(")
    i_boot_call = boot.find("UkeWpssWifiBootStack")
    i_recheck = boot.find("UkeWpssWifiIsShutdownInProgress")
    i_opened = boot.find("StackOpened = TRUE", i_recheck) if i_recheck >= 0 else -1
    i_mac = boot.find("UkeWpssWifiGetPermanentMac")
    if not (0 <= i_boot_call < i_recheck < i_opened and i_recheck < i_mac):
        raise RuntimeError("UkeWifiEnsureStackBooted must re-check shutdown/Removing after BootStack "
                           "and before StackOpened/GetPermanentMac/StartPollThread")
    if "Removing" not in boot[i_boot_call:i_recheck]:
        raise RuntimeError("UkeWifiEnsureStackBooted post-boot re-check does not include Removing")

    release_hw = extract_c_function(drv, r"static\s+NTSTATUS\s+UkeWpssEvtReleaseHardware\s*\(")
    i_wdi = release_hw.find("UkeWifiOnReleaseHardware")
    i_fail = release_hw.find("return STATUS_DEVICE_BUSY")
    i_unmap = release_hw.find("UkeWpssUnmapCoreResources")
    i_f2b = release_hw.find("UkeWpssExecuteF2bShutdown")
    if not (0 <= i_wdi < i_fail < i_unmap and i_fail < i_f2b):
        raise RuntimeError("UkeWpssEvtReleaseHardware must fail before ShutdownStack/unmap when the "
                           "poll thread could not be stopped")

    pil_boot = extract_c_function(pil, r"UINT32\s+UkePilBoot\s*\(")
    if "UKE_SCM_PIL_PAS_SHUTDOWN" in pil_boot:
        raise RuntimeError("UkePilBoot must not issue PAS_SHUTDOWN on the auth/reset failure path")

    pil_stop = extract_c_function(pil, r"UINT32\s+UkePilStop\s*\(")
    if "UKE_PIL_ERR_STOP_ACK_UNKNOWN" not in pil_stop:
        raise RuntimeError("UkePilStop does not fail distinctly on an invisible 0x269 pre-sample")
    if "UkeSmp2pInStateVisible" not in pil_stop:
        raise RuntimeError("UkePilStop does not require a visible pre-sample before accepting an edge")


def check_baseline_bss_semantics() -> None:
    cx = (ROOT / "src/uke_wpss_wificx.cpp").read_text(encoding="utf-8")
    if "UKE_WIFI_INTERNAL_BSS_INDICATE" in cx or "BssIndicateQueued" in cx:
        raise RuntimeError("The .24 lifecycle candidate must retain inline BSS reporting")
    prop = extract_c_function(cx, r"static\s+VOID\s+UkeWifiHandlePropertySync\s*\(")
    branch = prop.split("case WDI_GET_BSS_ENTRY_LIST:", 1)[1].split("break;", 1)[0]
    if "UkeWifiIndicateBssCache(DevCtx, Node->Header.PortId)" not in branch:
        raise RuntimeError("The .24 GET handler must indicate its cache before completion")
    print("BASELINE_2_0_24_BSS_ORDER=PASS")


def main() -> None:
    check_no_readme()
    check_ro_boundaries()
    check_lock_status_semantics()
    print("LOCK_STATUS_SEMANTICS_CHECK=PASS")
    check_release_failsafe_semantics()
    print("RELEASE_FAILSAFE_CHECK=PASS")
    check_baseline_bss_semantics()
    for d in (OUT, OUT_X64, OUT_ARM64, OUT_PKG):
        d.mkdir(parents=True, exist_ok=True)

    portable_sources = [
        "uke_wpss_hw.c",
        "uke_wpss_power.c",
        "uke_wpss_pil.c",
        "uke_wpss_glink.c",
        "uke_wpss_qrtr.c",
        "uke_wpss_qmi.c",
        "uke_wpss_smmu.c",
        "uke_wpss_ce.c",
        "uke_wpss_dp.c",
        "uke_wpss_wmi.c",
        "uke_wpss_wifi_util.c",
    ]

    # 1. Build & run x64 host unit tests across all pure-C modules
    x64_env = make_x64_env()
    host_exe = OUT_X64 / "uke_wpss_host_test.exe"
    run_step(
        [
            str(VC / "bin/Hostx64/x64/cl.exe"),
            "/nologo", "/std:c11", "/O2", "/W4", "/WX",
            *[str(ROOT / "src" / s) for s in portable_sources],
            str(ROOT / "src/uke_wpss_host_test.c"),
            f"/Fo:{OUT_X64}/",
            f"/Fe:{host_exe}",
        ],
        cwd=OUT_X64,
        env=x64_env,
        log_path=OUT_X64 / "build.log",
    )
    test_out = run_step([str(host_exe)], cwd=OUT_X64, env=x64_env, log_path=OUT_X64 / "host_test.log")
    print(test_out.strip())
    if "UKE_WPSS_HOST_TEST=PASS" not in test_out:
        raise RuntimeError("Host test did not report UKE_WPSS_HOST_TEST=PASS")

    # 2. Assemble ARM64 SMC/cache helper + compile KMDF 1.33 driver + link uke_wpss.sys
    arm_env = make_arm64_env()
    armasm64 = str(VC / "bin/Hostx64/arm64/armasm64.exe")
    cl_arm64 = str(VC / "bin/Hostx64/arm64/cl.exe")
    link_arm64 = str(VC / "bin/Hostx64/arm64/link.exe")
    dumpbin = str(VC / "bin/Hostx64/arm64/dumpbin.exe")

    smc_obj = OUT_ARM64 / "uke_wpss_smc.obj"
    sys_path = OUT_ARM64 / "uke_wpss.sys"
    map_path = OUT_ARM64 / "uke_wpss.map"

    run_step(
        [
            armasm64,
            "-nologo",
            "-o", str(smc_obj),
            str(ROOT / "src/uke_wpss_smc.asm"),
        ],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "asm.log",
    )

    arm64_c_sources = [*portable_sources, "uke_wpss.c"]
    run_step(
        [
            cl_arm64,
            "/nologo", "/c", "/kernel", "/GS", "/Zl", "/O2", "/W4", "/WX",
            "/DUKE_KERNEL_BUILD=1", "/D_ARM64_=1", "/DUNICODE", "/D_UNICODE",
            "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33", "/DKMDF_MINIMUM_VERSION_REQUIRED=33",
            f"/Fo:{OUT_ARM64}/",
            *[str(ROOT / "src" / s) for s in arm64_c_sources],
        ],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "compile.log",
    )

    arm64_cpp_sources = ["uke_wpss_wificx.cpp"]
    run_step(
        [
            cl_arm64,
            "/nologo", "/c", "/kernel", "/GS", "/Zl", "/EHs-c-", "/GR-", "/Zc:sizedDealloc-", "/O2", "/W4", "/WX",
            "/DUKE_KERNEL_BUILD=1", "/D_ARM64_=1", "/DUNICODE", "/D_UNICODE",
            "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33", "/DKMDF_MINIMUM_VERSION_REQUIRED=33",
            "/DNET_VERSION_MAJOR=2", "/DNET_VERSION_MINOR=5",
            "/DWIFI_VERSION_MAJOR=1", "/DWIFI_VERSION_MINOR=2",
            "/DNDIS_WDM=1", "/DNDIS_SUPPORT_NDIS685=1", "/DNDIS685=1",
            f"/Fo:{OUT_ARM64}/",
            *[str(ROOT / "src" / s) for s in arm64_cpp_sources],
        ],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "compile_wificx.log",
    )

    arm64_objs = (
        [str(smc_obj)]
        + [str(OUT_ARM64 / (Path(s).stem + ".obj")) for s in arm64_c_sources]
        + [str(OUT_ARM64 / (Path(s).stem + ".obj")) for s in arm64_cpp_sources]
    )
    run_step(
        [
            link_arm64,
            "/nologo", "/DRIVER", "/SUBSYSTEM:NATIVE,10.00", "/MACHINE:ARM64",
            "/ENTRY:FxDriverEntry", "/NODEFAULTLIB", "/INTEGRITYCHECK", "/OPT:REF", "/OPT:ICF",
            f"/MAP:{map_path}", f"/OUT:{sys_path}",
            *arm64_objs,
            "wdfdriverentry.lib", "wdfldr.lib",
            "netadaptercxstub.lib", "wificxstub.lib", "WificxTLVGenParse.lib", "ndis.lib",
            "libcntpr.lib", "bufferoverflowfastfailk.lib", "ntoskrnl.lib", "hal.lib", "wdmsec.lib",
        ],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "link.log",
    )

    imports_out = run_step(
        [dumpbin, "/imports", str(sys_path)],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "imports.log",
    )
    imports_lower = imports_out.lower()
    if "wdfldr.sys" not in imports_lower:
        raise RuntimeError("Expected import WDFLDR.SYS missing in uke_wpss.sys!")
    if "zwflushkey" in imports_lower:
        raise RuntimeError("Forbidden import ZwFlushKey found in uke_wpss.sys!")
    for req_imp in (
        "mmgetphysicalmemoryranges",
        "exfreepool",
        "mmallocatecontiguousmemoryspecifycache",
        "zwcreatefile",
        "zwreadfile",
    ):
        if req_imp not in imports_lower:
            raise RuntimeError(f"Expected import {req_imp} missing in uke_wpss.sys!")

    disasm_out = run_step(
        [dumpbin, "/disasm", str(smc_obj)],
        cwd=OUT_ARM64,
        env=arm_env,
        log_path=OUT_ARM64 / "smc_disasm.log",
    )
    for req_insn in ("dsb", "isb", "smc", "civac"):
        if req_insn not in disasm_out.lower():
            raise RuntimeError(f"Expected instruction '{req_insn}' missing in uke_wpss_smc.obj!")

    verify_prepare_hardware_no_smc(
        dumpbin,
        OUT_ARM64 / "uke_wpss.obj",
        arm_env,
        OUT_ARM64 / "uke_wpss_disasm.log",
    )
    print("PREPARE_HARDWARE_NO_SMC_CHECK=PASS")

    bind_info = verify_pe_and_wdf_bind(sys_path, map_path)
    print(f"Bind verification: {bind_info}")

    # 3. Package and verify INF + CAT
    pkg_sys = OUT_PKG / "uke_wpss.sys"
    pkg_inf = OUT_PKG / "uke_wpss.inf"
    shutil.copy2(sys_path, pkg_sys)
    shutil.copy2(ROOT / "inf/uke_wpss.inf", pkg_inf)

    infverif_exe = str(WDK_X64 / f"tools/{VERSION}/x64/infverif.exe")
    inf2cat_exe = str(WDK_X64 / f"bin/{VERSION}/x86/Inf2Cat.exe")
    infverif_out = run_step([infverif_exe, "/v", "/w", str(pkg_inf)], cwd=OUT_PKG, env=os.environ.copy(), log_path=OUT_PKG / "infverif.log")
    if "valid" not in infverif_out.lower():
        raise RuntimeError(f"infverif did not report VALID:\n{infverif_out}")
    inf2cat_out = run_step([inf2cat_exe, f"/driver:{OUT_PKG}", "/os:10_VB_ARM64"], cwd=OUT_PKG, env=os.environ.copy(), log_path=OUT_PKG / "inf2cat.log")
    if "signability test complete" not in inf2cat_out.lower() or "errors:\nnone" not in inf2cat_out.lower().replace("\r\n", "\n"):
        raise RuntimeError(f"Inf2Cat reported errors:\n{inf2cat_out}")
    if "warnings:\nnone" not in inf2cat_out.lower().replace("\r\n", "\n"):
        raise RuntimeError(f"Inf2Cat reported warnings:\n{inf2cat_out}")

    pkg_cat = OUT_PKG / "uke_wpss.cat"
    if not pkg_cat.exists():
        raise RuntimeError("uke_wpss.cat was not generated")

    manifest = {
        "driver": "uke_wpss",
        "hardware_id": "ACPI\\UKEW6750",
        "kmdf_version": KMDF_VER,
        "prepare_hardware_no_smc_check": "PASS",
        "bind_verification": bind_info,
        "host_test": test_out.strip(),
        "imports_preview": [
            line.strip()
            for line in imports_out.splitlines()
            if not line.strip().startswith("Dump of file")
            and line.strip().lower().endswith((".sys", ".exe", ".dll"))
        ],
        "artifacts": {
            ext: {
                "path": str(OUT_PKG / f"uke_wpss.{ext}"),
                "size": (OUT_PKG / f"uke_wpss.{ext}").stat().st_size,
                "sha256": sha256_file(OUT_PKG / f"uke_wpss.{ext}"),
            }
            for ext in ("sys", "inf", "cat")
        },
    }
    (OUT / "build-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    for ext in ("sys", "inf", "cat"):
        a = manifest["artifacts"][ext]
        print(f"uke_wpss.{ext}: {a['size']} B, sha256={a['sha256']}")
    check_no_readme()


if __name__ == "__main__":
    main()
