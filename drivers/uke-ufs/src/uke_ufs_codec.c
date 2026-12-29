// SPDX-License-Identifier: MIT
#include "uke_ufs_codec.h"

static void uke_zero(void* dst, size_t len) {
    uint8_t* p = (uint8_t*)dst;
    size_t i = 0u;
    if ((((uintptr_t)p) & 7u) == 0u) {
        uint64_t* q = (uint64_t*)dst;
        size_t words = len / 8u;
        for (i = 0u; i < words; ++i) {
            q[i] = 0ull;
        }
        i = words * 8u;
    }
    for (; i < len; ++i) {
        p[i] = 0u;
    }
}

static void uke_copy(void* dst, const void* src, size_t len) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    size_t i;
    for (i = 0u; i < len; ++i) {
        d[i] = s[i];
    }
}

void UkeUfsEncodeUtrd(
    UKE_UFSHCI_UTRD* utrd,
    uint64_t ucdPhysAddr,
    uint32_t dataDirection,
    uint16_t respOffsetBytes,
    uint16_t respLenBytes,
    uint16_t prdtOffsetBytes,
    uint16_t prdtEntries
) {
    uke_zero(utrd, sizeof(*utrd));
    utrd->Dw0 = ((UFS_TRD_CMD_TYPE_STORAGE & 0xFu) << 28) |
                ((dataDirection & 0x3u) << 25) |
                (1u << 24); /* Interrupt on completion */
    utrd->Dw2 = UFS_TRD_OCS_INIT;
    utrd->UcdBa = (uint32_t)(ucdPhysAddr & 0xFFFFFF80ull);
    utrd->UcdBaU = (uint32_t)(ucdPhysAddr >> 32);
    utrd->RuO = (uint16_t)(respOffsetBytes / 4u);
    utrd->RuL = (uint16_t)(respLenBytes / 4u);
    utrd->PrdtO = (uint16_t)(prdtOffsetBytes / 4u);
    utrd->PrdtL = prdtEntries;
}

void UkeUfsEncodeNopOut(UKE_UFS_UCD_SLOT* slot, uint8_t taskTag) {
    UKE_UFSHCI_NOP_UPIU* nop;
    uke_zero(slot->ReqBytes, sizeof(slot->ReqBytes));
    uke_zero(slot->RespBytes, sizeof(slot->RespBytes));
    nop = (UKE_UFSHCI_NOP_UPIU*)slot->ReqBytes;
    nop->Hdr.TransType = UFS_UPIU_TX_NOP_OUT;
    nop->Hdr.TaskTag = taskTag;
}

void UkeUfsEncodeQueryFlagIndexed(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t isWrite,
    uint8_t opcode,
    uint8_t idn,
    uint8_t index
) {
    UKE_UFSHCI_QUERY_UPIU* q;
    uke_zero(slot->ReqBytes, sizeof(slot->ReqBytes));
    uke_zero(slot->RespBytes, sizeof(slot->RespBytes));
    q = (UKE_UFSHCI_QUERY_UPIU*)slot->ReqBytes;
    q->Hdr.TransType = UFS_UPIU_TX_QUERY_REQ;
    q->Hdr.TaskTag = taskTag;
    q->Hdr.QueryFuncOrRsvd = isWrite ? UFS_QUERY_FUNC_STD_WRITE : UFS_QUERY_FUNC_STD_READ;
    q->Opcode = opcode;
    q->Idn = idn;
    q->Index = index;
    q->Selector = 0u;
}

void UkeUfsEncodeQueryFlag(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t isWrite,
    uint8_t opcode,
    uint8_t idn
) {
    UkeUfsEncodeQueryFlagIndexed(slot, taskTag, isWrite, opcode, idn, 0u);
}

static uint32_t uke_read_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

int UkeUfsParseWriteBoosterConfig(
    const uint8_t* devDesc,
    uint32_t devDescLen,
    const uint8_t* unitDesc,
    uint32_t unitDescLen,
    uint8_t targetLun,
    uint8_t* outWbType,
    uint8_t* outWbIndex,
    uint32_t* outAllocUnits
) {
    uint32_t extFeat;
    uint8_t wbType;
    uint32_t allocUnits = 0u;
    uint8_t wbIndex = 0u;

    if (outWbType != NULL) {
        *outWbType = 0u;
    }
    if (outWbIndex != NULL) {
        *outWbIndex = 0u;
    }
    if (outAllocUnits != NULL) {
        *outAllocUnits = 0u;
    }
    if (devDesc == NULL || devDescLen < UFS_DEV_DESC_WB_MIN_LEN) {
        return 0;
    }
    extFeat = uke_read_be32(devDesc + UFS_DEV_DESC_EXT_FEAT_OFF);
    if ((extFeat & UFS_DEV_EXT_FEAT_WB_SUP) == 0u) {
        return 0;
    }
    wbType = devDesc[UFS_DEV_DESC_WB_TYPE_OFF];
    if (wbType == UFS_WB_TYPE_SHARED) {
        if (devDescLen < UFS_DEV_DESC_WB_SHARED_MIN_LEN) {
            return 0;
        }
        allocUnits = uke_read_be32(devDesc + UFS_DEV_DESC_WB_SHARED_ALLOC_OFF);
        wbIndex = 0u;
    } else if (wbType == UFS_WB_TYPE_LU_DEDICATED) {
        if (unitDesc == NULL || unitDescLen < UFS_UNIT_DESC_WB_MIN_LEN) {
            return 0;
        }
        allocUnits = uke_read_be32(unitDesc + UFS_UNIT_DESC_WB_ALLOC_OFF);
        wbIndex = targetLun;
    } else {
        return 0;
    }
    if (allocUnits == 0u) {
        return 0;
    }
    if (outWbType != NULL) {
        *outWbType = wbType;
    }
    if (outWbIndex != NULL) {
        *outWbIndex = wbIndex;
    }
    if (outAllocUnits != NULL) {
        *outAllocUnits = allocUnits;
    }
    return 1;
}

uint32_t UkeUfsEncodeUtriacr(uint32_t count, uint32_t timeout) {
    if (count == 0u || timeout == 0u) {
        return 0u;
    }
    if (count > UFS_UTRIACR_IACTH_MAX) {
        count = UFS_UTRIACR_IACTH_MAX;
    }
    if (timeout > UFS_UTRIACR_IATOVAL_MAX) {
        timeout = UFS_UTRIACR_IATOVAL_MAX;
    }
    return UFS_UTRIACR_IAEN |
           UFS_UTRIACR_IAPWEN |
           (count << UFS_UTRIACR_IACTH_SHIFT) |
           timeout;
}

void UkeUfsEncodeQueryDesc(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t idn,
    uint8_t index,
    uint16_t length
) {
    UKE_UFSHCI_QUERY_UPIU* q;
    uke_zero(slot->ReqBytes, sizeof(slot->ReqBytes));
    uke_zero(slot->RespBytes, sizeof(slot->RespBytes));
    q = (UKE_UFSHCI_QUERY_UPIU*)slot->ReqBytes;
    q->Hdr.TransType = UFS_UPIU_TX_QUERY_REQ;
    q->Hdr.TaskTag = taskTag;
    q->Hdr.QueryFuncOrRsvd = UFS_QUERY_FUNC_STD_READ;
    q->Opcode = UFS_QUERY_OP_READ_DESC;
    q->Idn = idn;
    q->Index = index;
    q->Selector = 0u;
    q->LengthBe = UkeSwap16(length);
}

void UkeUfsEncodeQueryWriteAttr(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t idn,
    uint32_t value
) {
    UKE_UFSHCI_QUERY_UPIU* q;
    uke_zero(slot->ReqBytes, sizeof(slot->ReqBytes));
    uke_zero(slot->RespBytes, sizeof(slot->RespBytes));
    q = (UKE_UFSHCI_QUERY_UPIU*)slot->ReqBytes;
    q->Hdr.TransType = UFS_UPIU_TX_QUERY_REQ;
    q->Hdr.TaskTag = taskTag;
    q->Hdr.QueryFuncOrRsvd = UFS_QUERY_FUNC_STD_WRITE;
    q->Opcode = UFS_QUERY_OP_WRITE_ATTR;
    q->Idn = idn;
    q->Index = 0u;
    q->Selector = 0u;
    q->ValueBe = UkeSwap32(value);
}

uint64_t UkeUfsParseUnitLogicalBlockCount(const uint8_t* unitDesc, uint32_t unitDescLen) {
    uint64_t val = 0ull;
    uint32_t i;
    /* JEDEC JESD220 Unit Descriptor: qLogicalBlockCount is big-endian 8B at offset 0x0B..0x12. */
    if (unitDesc == NULL || unitDescLen < 0x13u) {
        return 0ull;
    }
    for (i = 0u; i < 8u; ++i) {
        val = (val << 8) | (uint64_t)unitDesc[0x0Bu + i];
    }
    return val;
}

int UkeUfsIsGptMetadataRangeAllowed(
    uint8_t lun,
    uint64_t startLba,
    uint32_t blockCount,
    uint64_t lunTotalBlocks
) {
    uint64_t endExclusive;
    if (lun != 0u && lun != 1u && lun != 2u && lun != 4u) {
        return 0;
    }
    if (blockCount == 0u || blockCount > 4u) {
        return 0;
    }
    if (lunTotalBlocks < 32ull || startLba > lunTotalBlocks || (uint64_t)blockCount > (lunTotalBlocks - startLba)) {
        return 0;
    }
    if (startLba > 0xFFFFFFFFull) {
        return 0;
    }
    endExclusive = startLba + (uint64_t)blockCount;
    /* Primary GPT metadata ONLY: LBAs 1..5 (never MBR LBA 0, never partition payload LBAs >= 6). */
    if (startLba >= 1ull && endExclusive <= 6ull) {
        return 1;
    }
    /* Backup GPT metadata ONLY: last 16 LBAs of the LUN. */
    if (startLba >= (lunTotalBlocks - 16ull) && endExclusive <= lunTotalBlocks) {
        return 1;
    }
    return 0;
}

int UkeUfsRpmbIsReadOnlyFrame(const uint8_t* frame512) {
    uint16_t msgType;
    if (frame512 == NULL) {
        return 0;
    }
    msgType = (uint16_t)(((uint16_t)frame512[510] << 8) | (uint16_t)frame512[511]);
    return (msgType == 0x0002u || msgType == 0x0004u || msgType == 0x0005u) ? 1 : 0;
}

void UkeUfsRpmbBuildSecOutCdb(uint8_t cdb12[12], uint32_t xferBytes) {
    uke_zero(cdb12, 12u);
    cdb12[0] = 0xB5u; /* SECURITY PROTOCOL OUT */
    cdb12[1] = 0xECu; /* JEDEC UFS Security Protocol */
    cdb12[2] = 0x00u;
    cdb12[3] = 0x01u; /* RPMB Security Protocol Specific = 0x0001 */
    cdb12[6] = (uint8_t)((xferBytes >> 24) & 0xFFu);
    cdb12[7] = (uint8_t)((xferBytes >> 16) & 0xFFu);
    cdb12[8] = (uint8_t)((xferBytes >> 8) & 0xFFu);
    cdb12[9] = (uint8_t)(xferBytes & 0xFFu);
}

void UkeUfsRpmbBuildSecInCdb(uint8_t cdb12[12], uint32_t xferBytes) {
    uke_zero(cdb12, 12u);
    cdb12[0] = 0xA2u; /* SECURITY PROTOCOL IN */
    cdb12[1] = 0xECu; /* JEDEC UFS Security Protocol */
    cdb12[2] = 0x00u;
    cdb12[3] = 0x01u; /* RPMB Security Protocol Specific = 0x0001 */
    cdb12[6] = (uint8_t)((xferBytes >> 24) & 0xFFu);
    cdb12[7] = (uint8_t)((xferBytes >> 16) & 0xFFu);
    cdb12[8] = (uint8_t)((xferBytes >> 8) & 0xFFu);
    cdb12[9] = (uint8_t)(xferBytes & 0xFFu);
}

uint32_t UkeUfsRpmbCalcNumSectors(uint8_t specVerHi, const uint8_t* unitDesc, uint32_t unitDescLen) {
    if (unitDesc == NULL) {
        return 0u;
    }
    /* UFS 3.0+ RPMB Unit Descriptor byte 0x13 = bRPMBRegion0Size in 128 KiB units (256 * 512B sectors). */
    if (specVerHi > 2u && unitDescLen > 0x13u && unitDesc[0x13] != 0u) {
        return ((uint32_t)unitDesc[0x13]) << 8u;
    }
    if (unitDescLen >= 0x13u) {
        uint32_t lo32 = ((uint32_t)unitDesc[0x0F] << 24) |
                        ((uint32_t)unitDesc[0x10] << 16) |
                        ((uint32_t)unitDesc[0x11] << 8)  |
                        (uint32_t)unitDesc[0x12];
        return lo32 >> 1u;
    }
    return 0u;
}

void UkeUfsEncodeCommand(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t lun,
    uint32_t dataDirection,
    uint32_t dataTransferLength,
    const uint8_t* cdb,
    uint8_t cdbLength
) {
    UKE_UFSHCI_COMMAND_UPIU* cmd;
    uint8_t copyLen;
    /* Only zero the 32B Command UPIU and 64B Response UPIU prefix to avoid
     * wasting 160B of uncached DMA-coherent writes on every 4K I/O. */
    uke_zero(slot->ReqBytes, sizeof(UKE_UFSHCI_COMMAND_UPIU));
    uke_zero(slot->RespBytes, 64u);
    cmd = (UKE_UFSHCI_COMMAND_UPIU*)slot->ReqBytes;
    cmd->Hdr.TransType = UFS_UPIU_TX_COMMAND;
    if (dataDirection == UFS_TRD_DD_READ) {
        cmd->Hdr.Flags = UFS_UPIU_CMD_FLAG_READ;
    } else if (dataDirection == UFS_TRD_DD_WRITE) {
        cmd->Hdr.Flags = UFS_UPIU_CMD_FLAG_WRITE;
    }
    cmd->Hdr.Lun = lun;
    cmd->Hdr.TaskTag = taskTag;
    cmd->Hdr.CmdSetAndIid = 0x00u; /* SCSI command set */
    cmd->ExpDataTranLenBe = UkeSwap32(dataTransferLength);
    copyLen = (cdbLength > 16u) ? 16u : cdbLength;
    if (cdb != NULL && copyLen > 0u) {
        uke_copy(cmd->Cdb, cdb, copyLen);
    }
}

void UkeUfsEncodeTmRequest(
    UKE_UFSHCI_UTMRD* utmrd,
    uint8_t taskTag,
    uint8_t lun,
    uint8_t tmFunc,
    uint8_t targetTaskTag
) {
    uint32_t p1Be;
    uint32_t p2Be;
    uke_zero(utmrd, sizeof(*utmrd));
    utmrd->Dw0 = (1u << 24); /* Interrupt on completion */
    utmrd->Dw2 = UFS_TRD_OCS_INIT;
    utmrd->TmReq[0] = UFS_UPIU_TX_TASK_REQ;
    utmrd->TmReq[2] = lun;
    utmrd->TmReq[3] = taskTag;
    utmrd->TmReq[5] = tmFunc;
    p1Be = UkeSwap32((uint32_t)lun);
    p2Be = UkeSwap32((uint32_t)targetTaskTag);
    uke_copy(utmrd->TmReq + 12u, &p1Be, 4u);
    uke_copy(utmrd->TmReq + 16u, &p2Be, 4u);
}

void UkeUfsDecodeTmResponse(
    const UKE_UFSHCI_UTMRD* utmrd,
    uint8_t* outOcs,
    uint8_t* outSvcResp
) {
    uint8_t ocs = (uint8_t)(utmrd->Dw2 & 0xFFu);
    uint8_t svc = 0xFFu;
    if ((utmrd->TmResp[0] & 0x3Fu) == UFS_UPIU_TX_TASK_RESP && utmrd->TmResp[6] == 0u) {
        /* JESD223 Table 10.22: Output Parameter 1 (bytes 12..15, big-endian) low byte = TM Service Response */
        svc = utmrd->TmResp[15];
    }
    if (outOcs != NULL) {
        *outOcs = ocs;
    }
    if (outSvcResp != NULL) {
        *outSvcResp = svc;
    }
}

uint16_t UkeUfsAppendPrdtSegment(
    UKE_UFSHCI_PRDT_ENTRY* prdt,
    uint16_t maxEntries,
    uint16_t currentCount,
    uint64_t physAddr,
    uint32_t length
) {
    uint16_t count = currentCount;
    uint64_t addr = physAddr;
    uint32_t rem = length;
    if (!UkeUfsDmaRangeValid(addr, rem, UFS_CAP_64AS)) {
        return 0u; /* UFSHCI PRDT Base Address must be DWORD-aligned */
    }
    while (rem > 0u) {
        uint32_t seg = (rem > UFS_MAX_PRDT_SEG_BYTES) ? UFS_MAX_PRDT_SEG_BYTES : rem;
        if (count >= maxEntries) {
            return 0u;
        }
        /* UFSHCI DbCount bits[1:0] are 11b (4-byte granularity - 1). */
        prdt[count].DbAddr = (uint32_t)(addr & 0xFFFFFFFCull);
        prdt[count].DbAddrU = (uint32_t)(addr >> 32);
        prdt[count].Reserved = 0u;
        prdt[count].DbCount = seg - 1u;
        ++count;
        addr += seg;
        rem -= seg;
    }
    return count;
}

uint16_t UkeUfsEncodePrdtFromFragments(
    UKE_UFSHCI_PRDT_ENTRY* prdt,
    uint16_t maxEntries,
    const UKE_UFS_SG_FRAGMENT* fragments,
    uint32_t fragmentCount,
    uint32_t* outTotalBytes
) {
    uint16_t count = 0u;
    uint32_t total = 0u;
    uint32_t i;

    for (i = 0u; i < fragmentCount; ++i) {
        uint16_t nextCount = UkeUfsAppendPrdtSegment(
            prdt, maxEntries, count, fragments[i].PhysAddr, fragments[i].Length
        );
        if (nextCount == 0u || fragments[i].Length > UINT32_MAX - total) {
            return 0u;
        }
        count = nextCount;
        total += fragments[i].Length;
    }

    if (outTotalBytes != NULL) {
        *outTotalBytes = total;
    }
    return count;
}

static char uke_tolower_ascii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static int uke_match_token_prefix(const char* p, const char* token) {
    size_t i = 0u;
    while (token[i] != '\0') {
        if (p[i] == '\0' || uke_tolower_ascii(p[i]) != token[i]) {
            return 0;
        }
        ++i;
    }
    return 1;
}

static int uke_is_delim(char c) {
    return (c == '\0' || c == ' ' || c == '\t' || c == ';' || c == ',' || c == '\r' || c == '\n');
}

int UkeUfsCopyDumpConfig(const UKE_UFS_DUMP_PRIVATE_DATA* data, UKE_UFS_CONFIG* config) {
    if (data == NULL || data->Magic != UKE_UFS_DUMP_DATA_MAGIC ||
        data->Version != UKE_UFS_DUMP_DATA_VERSION || data->Size != sizeof(*data)) {
        return 0;
    }
    *config = data->Config;
    return 1;
}

uint8_t UkeUfsParseDumpArgumentString(const char* argString) {
    const char* p = argString;
    if (p == NULL) {
        return 0u;
    }
    while (*p != '\0') {
        while (*p != '\0' && uke_is_delim(*p)) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        if (uke_match_token_prefix(p, "dump=") && p[5] >= '1' && p[5] <= '4' && uke_is_delim(p[6])) {
            return (uint8_t)(p[5] - '0');
        }
        if (uke_match_token_prefix(p, "hiber=1") && uke_is_delim(p[7])) {
            return 2u;
        }
        if (uke_match_token_prefix(p, "markdump=1") && uke_is_delim(p[10])) {
            return 3u;
        }
        if (uke_match_token_prefix(p, "resume=1") && uke_is_delim(p[8])) {
            return 4u;
        }
        while (*p != '\0' && !uke_is_delim(*p)) {
            ++p;
        }
    }
    return 0u;
}

uint32_t UkeUfsRecordUicEvent(UKE_UFS_UIC_WINDOW* window, uint64_t now) {
    /* Unsigned subtraction also expires the window on a backwards clock step. */
    if (window->Count == 0u || now - window->Start >= UFS_UIC_WINDOW_100NS) {
        window->Start = now;
        window->Count = 0u;
    }
    return ++window->Count;
}

UKE_UFS_ERROR_CLASS UkeUfsClassifyRuntimeErrors(uint32_t status, uint32_t hcs,
                                              const UKE_UFS_UIC_ERRORS* uic, uint32_t eventCount) {
    uint32_t lanes;
    if ((status & (UFS_IS_FATAL_ERRORS | UFS_IS_UTPES)) != 0u) {
        return UkeUfsFatal;
    }
    if ((status & UFS_IS_UE) == 0u) {
        return UkeUfsNoError;
    }
    /* Every defined DL code (including PA_INIT) and any upper layer ERR
     * warrant recovery. Ignore stale codes without the layer's ERR bit. */
    if ((hcs & UFS_HCS_DP) == 0u ||
        ((uic->Uecdl & UFS_UIC_ERR) != 0u && (uic->Uecdl & UFS_UECDL_CODE_MASK) != 0u) ||
        ((uic->Uecn | uic->Uect | uic->Uecdme) & UFS_UIC_ERR) != 0u) {
        return UkeUfsFatal;
    }
    /* Local policy: simultaneous lane failures are severe. Tolerate isolated
     * single-lane, generic PA and empty UE reports on a live link. Bound even
     * empty reports so a continuously asserted UE cannot livelock the ISR. */
    lanes = uic->Uecpa & UFS_UECPA_LANES;
    if (((uic->Uecpa & UFS_UIC_ERR) != 0u && (lanes & (lanes - 1u)) != 0u) ||
        eventCount >= UFS_UIC_STORM_THRESHOLD) {
        return UkeUfsFatal;
    }
    return UkeUfsRecoverable;
}

UKE_UFS_RECOVERY_STEP UkeUfsRecoveryStep(uint32_t attempt, uint32_t configuredSkipHs, uint8_t fallbackDisabled) {
    UKE_UFS_RECOVERY_STEP step;
    step.DisableAhit = fallbackDisabled || attempt >= 2u;
    step.SkipHsInit = configuredSkipHs != 0u || attempt == UFS_RECOVERY_ATTEMPTS;
    return step;
}

uint32_t UkeUfsRuntimeAhit(uint32_t cap, uint32_t idleMs, uint8_t dumpMode, uint8_t fallbackDisabled) {
    return dumpMode || fallbackDisabled ? 0u : UkeUfsEncodeAhit(cap, idleMs);
}

void UkeUfsLatchAhitFallback(uint8_t armed, uint8_t* fallbackDisabled, uint64_t* errorCount) {
    /* A timeout, a pending ISR fault and a failed TM can describe the same event. */
    if (armed && !*fallbackDisabled) {
        *fallbackDisabled = 1u;
        ++*errorCount;
    }
}

int UkeUfsTransferListHealthy(uint32_t hcs, uint32_t isVal, uint32_t ieVal, uint32_t utrlrsr) {
    const uint32_t ready = UFS_HCS_DP | UFS_HCS_UTRLRDY;
    return (utrlrsr & 1u) != 0u && (hcs & ready) == ready &&
           ieVal == UFS_IE_RUNTIME_MASK &&
           (isVal & (UFS_IS_FATAL_ERRORS | UFS_IS_UTPES | UFS_IS_UE)) == 0u;
}

int UkeUfsShouldEscalateReset(
    uint32_t hcs,
    uint32_t isVal,
    uint32_t ieVal,
    uint32_t utrlrsr,
    uint32_t activeMask,
    uint32_t dbrBeforeClear,
    uint32_t consecutiveTimeouts
) {
    /* Only the untouched pre-TM sample can establish a missed completion. */
    return !UkeUfsTransferListHealthy(hcs, isVal, ieVal, utrlrsr) ||
           (isVal & UFS_IS_UTRCS) != 0u || (activeMask & ~dbrBeforeClear) != 0u ||
           consecutiveTimeouts >= 1u;
}

void UkeUfsCaptureResetSlots(void* slots[UFS_MAX_TRD_SLOTS], volatile uint32_t* activeMask,
                             volatile uint8_t* internalBusy, UKE_UFS_CAPTURED_SRBS* captured) {
    uint32_t i;
    /* Ownership is the pointer, independent of the doorbell, mask or HCE. */
    captured->Count = 0u;
    for (i = 0u; i < UFS_MAX_TRD_SLOTS; ++i) {
        if (slots[i] != NULL) {
            captured->Srbs[captured->Count++] = slots[i];
            slots[i] = NULL;
        }
    }
    *activeMask = 0u;
    *internalBusy = 0u;
}

void UkeUfsDecodeResponse(
    const UKE_UFSHCI_UTRD* utrd,
    const UKE_UFS_UCD_SLOT* slot,
    UKE_UFS_DECODED_RESULT* outResult
) {
    const UKE_UFSHCI_RESPONSE_UPIU* resp = (const UKE_UFSHCI_RESPONSE_UPIU*)slot->RespBytes;
    const uint32_t senseOffset = (uint32_t)offsetof(UKE_UFSHCI_RESPONSE_UPIU, SenseData);
    uint32_t responseBytes = (uint32_t)utrd->RuL * 4u;
    uint32_t available;
    uint16_t segmentLen;
    uint16_t senseLen;
    uke_zero(outResult, sizeof(*outResult));
    outResult->Ocs = (uint8_t)(utrd->Dw2 & 0xFFu);
    if (responseBytes < sizeof(UKE_UFSHCI_UPIU_HEADER)) {
        return;
    }
    outResult->UpiuTransType = (uint8_t)(resp->Hdr.TransType & 0x3Fu);
    outResult->UpiuFlags = resp->Hdr.Flags;
    outResult->UpiuResponse = resp->Hdr.Response;
    outResult->ScsiStatus = resp->Hdr.Status;
    if (responseBytes >= 16u &&
        (resp->Hdr.Flags & (UFS_UPIU_RSP_FLAG_OVERFLOW | UFS_UPIU_RSP_FLAG_UNDERFLOW)) != 0u) {
        outResult->ResidualCount = UkeSwap32(resp->ResidualTranCountBe);
    }
    if (responseBytes <= senseOffset || resp->Hdr.EhsLen != 0u) {
        return;
    }
    if (responseBytes > UFS_UCD_RESP_MAX_BYTES) {
        responseBytes = UFS_UCD_RESP_MAX_BYTES;
    }
    available = responseBytes - senseOffset;
    segmentLen = UkeSwap16(resp->Hdr.DataSegLenBe);
    /* A nonzero data segment includes the two-byte sense length. Preserve
     * legacy fixed-format sense when the device omits the segment length. */
    if (segmentLen == 0u) {
        segmentLen = (uint16_t)(sizeof(resp->SenseData) + 2u);
    }
    if (segmentLen <= 2u) {
        return;
    }
    if (available > segmentLen - 2u) {
        available = segmentLen - 2u;
    }
    senseLen = UkeSwap16(resp->SenseDataLenBe);
    if (senseLen > available) {
        senseLen = (uint16_t)available;
    }
    if (senseLen > sizeof(outResult->SenseData)) {
        senseLen = (uint16_t)sizeof(outResult->SenseData);
    }
    outResult->SenseLength = senseLen;
    if (senseLen > 0u) {
        uke_copy(outResult->SenseData, slot->RespBytes + senseOffset, senseLen);
    }
}

uint32_t UkeUfsEncodeAhit(uint32_t cap, uint32_t idleMs) {
    uint32_t timer;
    uint32_t scale = 0u;
    if ((cap & UFS_CAP_AH8) == 0u || idleMs == 0u || idleMs > UFS_AHIT_MAX_MS) {
        return 0u;
    }
    timer = idleMs * 1000u;
    while (timer > UFS_AHIT_TIMER_MAX) {
        timer = (timer + 9u) / 10u;
        ++scale;
    }
    return timer | (scale << UFS_AHIT_SCALE_SHIFT);
}

int UkeUfsDmaRangeValid(uint64_t address, uint32_t length, uint32_t cap) {
    uint64_t maxAddress = (cap & UFS_CAP_64AS) != 0u ? UINT64_MAX : UINT32_MAX;
    return length != 0u && (length & 3u) == 0u && (address & 3u) == 0u &&
           address <= maxAddress && (uint64_t)(length - 1u) <= maxAddress - address;
}

int UkeUfsUnitHasWriteGeometry(const uint8_t* desc, uint32_t length, uint64_t endLba) {
    /* Unit Descriptor bLogicalBlockSize is the base-two exponent at 0x0A. */
    return desc != NULL && length >= 0x13u && desc[0x0Au] == 12u &&
           UkeUfsParseUnitLogicalBlockCount(desc, length) > endLba;
}

int UkeUfsWriteWindowValid(uint32_t readOnlyMode, uint32_t lun, uint64_t start, uint64_t end) {
    return readOnlyMode == 0u && lun == UFS_UKE_WINDOWS_LUN &&
           start >= UFS_UKE_WINDOWS_FIRST && end <= UFS_UKE_WINDOWS_LAST && start < end;
}

int UkeUfsIsSafeNonWriteCommand(uint8_t opcode) {
    switch (opcode) {
    case 0x00u: /* TEST UNIT READY */
    case 0x03u: /* REQUEST SENSE */
    case 0x08u: /* READ(6) */
    case 0x12u: /* INQUIRY */
    case 0x1Au: /* MODE SENSE(6) */
    case 0x1Bu: /* START STOP UNIT */
    case 0x1Eu: /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x25u: /* READ CAPACITY(10) */
    case 0x28u: /* READ(10) */
    case 0x2Fu: /* VERIFY(10), no compare data */
    case 0x3Cu: /* READ BUFFER */
    case 0x4Du: /* LOG SENSE */
    case 0x5Au: /* MODE SENSE(10) */
    case 0x88u: /* READ(16) */
    case 0x8Fu: /* VERIFY(16), no compare data */
    case 0x9Eu: /* SERVICE ACTION IN(16), e.g. READ CAPACITY(16) */
    case 0xA0u: /* REPORT LUNS */
    case 0xA2u: /* SECURITY PROTOCOL IN */
    case 0xA3u: /* MAINTENANCE IN */
    case 0xA8u: /* READ(12) */
    case 0xAFu: /* VERIFY(12), no compare data */
        return 1;
    default:
        return 0;
    }
}

int UkeUfsIsWriteCommand(uint8_t cdbOpcode) {
    switch (cdbOpcode) {
    case 0x04u: /* FORMAT UNIT */
    case 0x0Au: /* WRITE(6) */
    case 0x15u: /* MODE SELECT(6) */
    case 0x2Au: /* WRITE(10) */
    case 0x2Eu: /* WRITE AND VERIFY(10) */
    case 0x35u: /* SYNCHRONIZE CACHE(10) */
    case 0x3Bu: /* WRITE BUFFER */
    case 0x3Fu: /* WRITE LONG(10) */
    case 0x41u: /* WRITE SAME(10) */
    case 0x42u: /* UNMAP */
    case 0x48u: /* SANITIZE */
    case 0x55u: /* MODE SELECT(10) */
    case 0x83u: /* EXTENDED COPY */
    case 0x89u: /* COMPARE AND WRITE */
    case 0x8Au: /* WRITE(16) */
    case 0x8Bu: /* ORWRITE(16) */
    case 0x8Eu: /* WRITE AND VERIFY(16) */
    case 0x91u: /* SYNCHRONIZE CACHE(16) */
    case 0x93u: /* WRITE SAME(16) */
    case 0x9Au: /* WRITE STREAM(16) */
    case 0x9Fu: /* WRITE LONG(16) */
    case 0xAAu: /* WRITE(12) */
    case 0xB5u: /* SECURITY PROTOCOL OUT */
        return 1;
    default:
        return 0;
    }
}

static int uke_parse_rw_range(
    const uint8_t* cdb,
    uint8_t cdbLen,
    uint64_t* outLba,
    uint64_t* outBlocks
) {
    uint8_t op = cdb[0];
    if (op == 0x0Au) {
        uint32_t lba21;
        uint32_t blk8;
        if (cdbLen < 6u) {
            return 0;
        }
        lba21 = ((uint32_t)(cdb[1] & 0x1Fu) << 16) |
                ((uint32_t)cdb[2] << 8) |
                (uint32_t)cdb[3];
        blk8 = (cdb[4] == 0u) ? 256u : (uint32_t)cdb[4];
        *outLba = lba21;
        *outBlocks = blk8;
        return 1;
    }
    if (op == 0x28u || op == 0x2Au || op == 0x2Eu) {
        uint32_t lba32;
        uint32_t blk16;
        if (cdbLen < 10u) {
            return 0;
        }
        lba32 = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
                ((uint32_t)cdb[4] << 8) | (uint32_t)cdb[5];
        blk16 = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
        *outLba = lba32;
        *outBlocks = blk16;
        return 1;
    }
    if (op == 0xAAu) {
        uint32_t lba32;
        uint32_t blk32;
        if (cdbLen < 12u) {
            return 0;
        }
        lba32 = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
                ((uint32_t)cdb[4] << 8) | (uint32_t)cdb[5];
        blk32 = ((uint32_t)cdb[6] << 24) | ((uint32_t)cdb[7] << 16) |
                ((uint32_t)cdb[8] << 8) | (uint32_t)cdb[9];
        *outLba = lba32;
        *outBlocks = blk32;
        return 1;
    }
    if (op == 0x88u || op == 0x8Au || op == 0x8Eu) {
        uint64_t lba64;
        uint32_t blk32;
        if (cdbLen < 16u) {
            return 0;
        }
        lba64 = ((uint64_t)cdb[2] << 56) | ((uint64_t)cdb[3] << 48) |
                ((uint64_t)cdb[4] << 40) | ((uint64_t)cdb[5] << 32) |
                ((uint64_t)cdb[6] << 24) | ((uint64_t)cdb[7] << 16) |
                ((uint64_t)cdb[8] << 8)  | (uint64_t)cdb[9];
        blk32 = ((uint32_t)cdb[10] << 24) | ((uint32_t)cdb[11] << 16) |
                ((uint32_t)cdb[12] << 8) | (uint32_t)cdb[13];
        *outLba = lba64;
        *outBlocks = blk32;
        return 1;
    }
    return 0;
}

int UkeUfsValidateWriteTransfer(const uint8_t* cdb, uint8_t length, uint32_t bytes, uint32_t direction) {
    uint64_t lba;
    uint64_t blocks;
    if (cdb == NULL || length == 0u || !UkeUfsIsWriteCommand(cdb[0]) ||
        !uke_parse_rw_range(cdb, length, &lba, &blocks)) {
        return 0;
    }
    return blocks * UFS_UKE_BLOCK_BYTES == bytes &&
           direction == (bytes == 0u ? UFS_TRD_DD_NONE : UFS_TRD_DD_WRITE);
}

uint32_t UkeUfsBuildDumpRwChunk(const uint8_t* cdb, uint8_t length, uint32_t totalBytes,
                                uint32_t offset, uint32_t direction, uint8_t* chunkCdb) {
    uint64_t lba;
    uint64_t blocks;
    uint32_t chunkBytes;
    uint32_t chunkBlocks;
    uint32_t lbaBytes;
    uint32_t countBytes;
    uint32_t countEnd;
    int write;

    if (length != 10u && length != 16u) {
        return 0u;
    }
    write = cdb[0] == (length == 10u ? 0x2Au : 0x8Au);
    if (write ? direction != UFS_TRD_DD_WRITE :
                (direction != UFS_TRD_DD_READ || cdb[0] != (length == 10u ? 0x28u : 0x88u))) {
        return 0u;
    }
    /* Only ordinary READ/WRITE CDBs with optional DPO/FUA, group number and no linked control. */
    if ((cdb[1] & ~0x18u) != 0u || cdb[length - 1u] != 0u ||
        totalBytes > UFS_DUMP_MAX_XFER_BYTES || offset >= totalBytes ||
        offset % UFS_UKE_BLOCK_BYTES != 0u ||
        !uke_parse_rw_range(cdb, length, &lba, &blocks) ||
        blocks * UFS_UKE_BLOCK_BYTES != totalBytes ||
        blocks - 1u > (length == 10u ? UINT32_MAX : UINT64_MAX) - lba) {
        return 0u;
    }

    chunkBytes = totalBytes - offset;
    if (chunkBytes > UFS_DUMP_BOUNCE_BYTES) {
        chunkBytes = UFS_DUMP_BOUNCE_BYTES;
    }
    chunkBlocks = chunkBytes / UFS_UKE_BLOCK_BYTES;
    lba += offset / UFS_UKE_BLOCK_BYTES;
    lbaBytes = length == 10u ? 4u : 8u;
    countBytes = length == 10u ? 2u : 4u;
    countEnd = length == 10u ? 8u : 13u;
    uke_copy(chunkCdb, cdb, length);
    for (uint32_t i = 0u; i < lbaBytes; ++i) {
        chunkCdb[1u + lbaBytes - i] = (uint8_t)(lba >> (8u * i));
    }
    for (uint32_t i = 0u; i < countBytes; ++i) {
        chunkCdb[countEnd - i] = (uint8_t)(chunkBlocks >> (8u * i));
    }
    return chunkBytes;
}

int UkeUfsIsWriteAllowed(
    uint8_t readOnlyMode,
    uint8_t lun,
    const uint8_t* cdb,
    uint8_t cdbLength,
    uint8_t allowLun,
    uint64_t allowStartLba,
    uint64_t allowEndLba
) {
    uint64_t lba = 0u;
    uint64_t blocks = 0u;

    if (cdb == NULL || cdbLength == 0u) {
        return 0;
    }
    if (!UkeUfsIsWriteCommand(cdb[0])) {
        return UkeUfsIsSafeNonWriteCommand(cdb[0]);
    }
    if (!UkeUfsWriteWindowValid(readOnlyMode, allowLun, allowStartLba, allowEndLba) || lun != allowLun) {
        return 0;
    }
    if (!uke_parse_rw_range(cdb, cdbLength, &lba, &blocks)) {
        return 0; /* Reject UNMAP / FORMAT UNIT / WRITE SAME / WRITE BUFFER inside window mode */
    }
    if (lba < allowStartLba || lba > allowEndLba) {
        return 0;
    }
    if (blocks == 0u) {
        return 1;
    }
    if ((blocks - 1u) > (allowEndLba - lba)) {
        return 0;
    }
    return 1;
}

int UkeUfsIsUnmapPayloadAllowed(
    uint8_t readOnlyMode,
    uint8_t lun,
    const uint8_t* cdb,
    uint8_t cdbLength,
    const uint8_t* payload,
    uint32_t payloadLen,
    uint8_t allowLun,
    uint64_t allowStartLba,
    uint64_t allowEndLba
) {
    uint32_t dataLen;
    uint32_t blkDescLen;
    uint32_t descCount;
    uint32_t i;

    if (cdb == NULL || cdbLength < 10u || cdb[0] != 0x42u) {
        return 0;
    }
    if (!UkeUfsWriteWindowValid(readOnlyMode, allowLun, allowStartLba, allowEndLba) || lun != allowLun) {
        return 0;
    }
    if (payload == NULL || payloadLen < 8u) {
        return 0;
    }
    dataLen = ((uint32_t)payload[0] << 8) | (uint32_t)payload[1];
    blkDescLen = ((uint32_t)payload[2] << 8) | (uint32_t)payload[3];
    if ((((uint32_t)cdb[7] << 8) | cdb[8]) != payloadLen ||
        2u + dataLen != payloadLen || (blkDescLen & 0xFu) != 0u ||
        8u + blkDescLen != payloadLen) {
        return 0;
    }
    descCount = blkDescLen / 16u;
    for (i = 0u; i < descCount; ++i) {
        const uint8_t* d = payload + 8u + (i * 16u);
        uint64_t lba = ((uint64_t)d[0] << 56) | ((uint64_t)d[1] << 48) |
                       ((uint64_t)d[2] << 40) | ((uint64_t)d[3] << 32) |
                       ((uint64_t)d[4] << 24) | ((uint64_t)d[5] << 16) |
                       ((uint64_t)d[6] << 8)  | (uint64_t)d[7];
        uint32_t blocks = ((uint32_t)d[8] << 24) | ((uint32_t)d[9] << 16) |
                          ((uint32_t)d[10] << 8) | (uint32_t)d[11];
        if (blocks == 0u) {
            continue;
        }
        if (lba < allowStartLba || lba > allowEndLba || ((uint64_t)(blocks - 1u) > (allowEndLba - lba))) {
            return 0;
        }
    }
    return 1;
}
