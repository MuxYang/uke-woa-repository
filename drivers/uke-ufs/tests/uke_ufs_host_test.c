// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/uke_ufs_hw.h"
#include "../src/uke_ufs_codec.h"
#include "../src/uke_ufs_diag.h"

static unsigned int checks;
#define CHECK(condition) do { assert(condition); ++checks; } while (0)

static void test_runtime_errors(void) {
    const uint32_t fatal[] = {UFS_IS_DFES, UFS_IS_HCFES, UFS_IS_SBFES, UFS_IS_CEFES, UFS_IS_UTPES};
    const uint32_t ue = UFS_IS_UE;
    const uint32_t dp = UFS_HCS_DP;
    const uint32_t err = UFS_UIC_ERR;
    UKE_UFS_UIC_ERRORS uic = {0};
    UKE_UFS_UIC_WINDOW window = {0};
    uint32_t i;

    CHECK(UFS_IE_RUNTIME_MASK == (UFS_IS_UTRCS | ue | UFS_IS_UTPES | UFS_IS_DFES |
                                  UFS_IS_HCFES | UFS_IS_SBFES | UFS_IS_CEFES));
    CHECK(UkeUfsClassifyRuntimeErrors(0u, 0u, &uic, 0u) == UkeUfsNoError);
    CHECK(UkeUfsClassifyRuntimeErrors(UFS_IS_UTRCS, dp, &uic, 0u) == UkeUfsNoError);
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
    CHECK(UkeUfsClassifyRuntimeErrors(ue, 0u, &uic, 1u) == UkeUfsFatal);
    for (i = 0u; i < sizeof(fatal) / sizeof(fatal[0]); ++i) {
        CHECK(UkeUfsClassifyRuntimeErrors(fatal[i], dp, &uic, 0u) == UkeUfsFatal);
        CHECK(UkeUfsClassifyRuntimeErrors(fatal[i] | ue | UFS_IS_UTRCS, dp, &uic, 1u) == UkeUfsFatal);
    }
    uic.Uecpa = err;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
    for (i = 0u; i < 5u; ++i) {
        uic.Uecpa = err | (1u << i);
        CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
        CHECK(UkeUfsClassifyRuntimeErrors(ue, UFS_HCS_UCRDY, &uic, 1u) == UkeUfsFatal);
    }
    uic.Uecpa = err | 3u;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsFatal);
    uic.Uecpa = 3u;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
    uic.Uecpa = err | 1u;
    for (i = 1u; i <= UFS_UIC_STORM_THRESHOLD; ++i) {
        uint32_t count = UkeUfsRecordUicEvent(&window, 1000u + i);
        CHECK(count == i);
        CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, count) ==
              (i < UFS_UIC_STORM_THRESHOLD ? UkeUfsRecoverable : UkeUfsFatal));
    }
    CHECK(UkeUfsRecordUicEvent(&window, 1001u + UFS_UIC_WINDOW_100NS) == 1u);
    CHECK(UkeUfsRecordUicEvent(&window, 1u) == 1u);
    CHECK(UkeUfsRecordUicEvent(&window, UFS_UIC_WINDOW_100NS) == 2u);

    uic.Uecdl = err;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
    uic.Uecdl = err | 0x7FFF0000u;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
    for (i = 0u; i < 16u; ++i) {
        uic.Uecdl = 1u << i;
        CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
        uic.Uecdl |= err;
        CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsFatal);
    }
    uic.Uecdl = 0u;
    uic.Uecn = err;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsFatal);
    uic.Uecn = 1u;
    uic.Uect = err;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsFatal);
    uic.Uect = 1u;
    uic.Uecdme = err;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsFatal);
    CHECK(UkeUfsClassifyRuntimeErrors(UFS_IS_UTMRCS, 0u, &uic, 4u) == UkeUfsNoError);
    uic.Uecdme = 1u;
    CHECK(UkeUfsClassifyRuntimeErrors(ue, dp, &uic, 1u) == UkeUfsRecoverable);
}

static void test_sense_bounds(void) {
    /* Segment and advertised sense lengths are independent big-endian fields.
     * RuL is the DMA response capacity in DWORDs. */
    static const struct {
        uint16_t Words;
        uint16_t Segment;
        uint16_t Sense;
        uint16_t Expected;
    } cases[] = {
        {32u, 20u, 18u, 18u}, {32u, 34u, 32u, 32u}, {32u, 66u, 64u, 64u},
        {32u, 20u, 64u, 18u}, {32u, 66u, 0u, 0u}, {32u, 1u, 64u, 0u},
        {32u, 2u, 64u, 0u}, {32u, 3u, 64u, 1u}, {32u, 0u, 64u, 18u},
        {0u, 66u, 64u, 0u}, {8u, 66u, 64u, 0u}, {9u, 66u, 64u, 2u},
        {16u, 66u, 64u, 30u}, {32u, 96u, 94u, 64u}, {65535u, 65535u, 65535u, 64u}
    };
    UKE_UFS_UCD_SLOT slot = {0};
    UKE_UFSHCI_UTRD utrd = {0};
    UKE_UFS_DECODED_RESULT decoded;
    UKE_UFSHCI_RESPONSE_UPIU* resp = (UKE_UFSHCI_RESPONSE_UPIU*)slot.RespBytes;
    uint8_t* sense = slot.RespBytes + offsetof(UKE_UFSHCI_RESPONSE_UPIU, SenseData);
    uint32_t i;
    CHECK(offsetof(UKE_UFSHCI_RESPONSE_UPIU, SenseData) == 34u);
    CHECK(sizeof(decoded.SenseData) == 64u);
    resp->Hdr.TransType = UFS_UPIU_TX_RESPONSE;
    resp->Hdr.Status = 2u;
    for (i = 0u; i < UFS_MAX_SENSE_BYTES; ++i) {
        sense[i] = (uint8_t)(i + 1u);
    }
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        utrd.RuL = cases[i].Words;
        resp->Hdr.DataSegLenBe = UkeSwap16(cases[i].Segment);
        resp->SenseDataLenBe = UkeSwap16(cases[i].Sense);
        sense[0] = cases[i].Sense == 18u ? 0x70u : 0x72u;
        UkeUfsDecodeResponse(&utrd, &slot, &decoded);
        CHECK(decoded.SenseLength == cases[i].Expected);
        CHECK(memcmp(decoded.SenseData, sense, decoded.SenseLength) == 0);
        if (decoded.SenseLength < UFS_MAX_SENSE_BYTES) {
            CHECK(decoded.SenseData[decoded.SenseLength] == 0u);
        }
    }
    resp->Hdr.EhsLen = 1u;
    UkeUfsDecodeResponse(&utrd, &slot, &decoded);
    CHECK(decoded.SenseLength == 0u);
    utrd.RuL = 3u; /* Only the basic header, no residual count or sense. */
    resp->Hdr.EhsLen = 0u;
    resp->Hdr.Flags = UFS_UPIU_RSP_FLAG_UNDERFLOW;
    resp->ResidualTranCountBe = UkeSwap32(4096u);
    UkeUfsDecodeResponse(&utrd, &slot, &decoded);
    CHECK(decoded.ResidualCount == 0u && decoded.SenseLength == 0u);
}

static void test_recovery_policy(void) {
    UKE_UFS_RECOVERY_STEP step;
    uint32_t i;
    CHECK(UFS_RECOVERY_ATTEMPTS == 3u);
    for (i = 1u; i <= UFS_RECOVERY_ATTEMPTS; ++i) {
        step = UkeUfsRecoveryStep(i, 0u, 0u);
        CHECK(step.DisableAhit == (i >= 2u));
        CHECK(step.SkipHsInit == (i == 3u));
        step = UkeUfsRecoveryStep(i, 0u, 1u);
        CHECK(step.DisableAhit && step.SkipHsInit == (i == 3u));
        step = UkeUfsRecoveryStep(i, 1u, 1u);
        CHECK(step.DisableAhit && step.SkipHsInit);
    }
    step = UkeUfsRecoveryStep(1u, 0u, step.DisableAhit);
    CHECK(step.DisableAhit && !step.SkipHsInit);
    CHECK(UkeUfsRuntimeAhit(UFS_CAP_AH8, 150u, 0u, 0u) == UkeUfsEncodeAhit(UFS_CAP_AH8, 150u));
    CHECK(!UkeUfsRuntimeAhit(UFS_CAP_AH8, 150u, 0u, step.DisableAhit));
    CHECK(!UkeUfsRuntimeAhit(UFS_CAP_AH8, 0u, 0u, 0u));
    CHECK(!UkeUfsRuntimeAhit(0u, 150u, 0u, 0u));
    for (i = 1u; i <= 4u; ++i) {
        CHECK(!UkeUfsRuntimeAhit(UFS_CAP_AH8, 150u, (uint8_t)i, 0u));
    }
}

static void test_timeout_escalation(void) {
    const uint32_t ready = UFS_HCS_DP | UFS_HCS_UTRLRDY;
    const uint32_t ie = UFS_IE_RUNTIME_MASK;
    const uint32_t active = (1u << 30) | 1u;
    uint32_t bit;

    CHECK(!UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, active, active, 0u));
    CHECK(!UkeUfsShouldEscalateReset(ready | UFS_HCS_UTMRLRDY | UFS_HCS_UCRDY,
                                     UFS_IS_UTMRCS | UFS_IS_UCCS, ie, 3u, 0u, 0u, 0u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 0u, active, active, 0u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 2u, active, active, 0u));
    CHECK(UkeUfsShouldEscalateReset(UFS_HCS_DP, 0u, ie, 1u, active, active, 0u));
    CHECK(UkeUfsShouldEscalateReset(UFS_HCS_UTRLRDY, 0u, ie, 1u, active, active, 0u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, 0u, 1u, active, active, 0u));
    for (bit = 1u; bit != 0u; bit <<= 1u) {
        CHECK(UkeUfsShouldEscalateReset(ready, bit, ie, 1u, active, active, 0u) == ((ie & bit) != 0u));
        CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie ^ bit, 1u, active, active, 0u));
        CHECK(UkeUfsTransferListHealthy(ready, bit, ie, 1u) ==
              ((bit & (UFS_IS_FATAL_ERRORS | UFS_IS_UTPES | UFS_IS_UE)) == 0u));
    }
    CHECK(!UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, active, active | (1u << 31), 0u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, active, 1u, 0u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, active, 0u, 0u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, active, active, 1u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, 0u, 0u, 1u));
    CHECK(UkeUfsShouldEscalateReset(ready, 0u, ie, 1u, 0u, 0u, UINT32_MAX));
}

static void test_timeout_ahit_fallback(void) {
    uint8_t disabled = 0u;
    uint64_t errors = 0u;
    uint32_t attempt;

    CHECK(UFS_AHIT_DEFAULT_MS == 150u);
    UkeUfsLatchAhitFallback(0u, &disabled, &errors);
    CHECK(!disabled && errors == 0u);
    CHECK(UkeUfsRuntimeAhit(UFS_CAP_AH8, UFS_AHIT_DEFAULT_MS, 0u, disabled) == ((3u << 10) | 150u));

    UkeUfsLatchAhitFallback(1u, &disabled, &errors);
    CHECK(disabled && errors == 1u);
    UkeUfsLatchAhitFallback(0u, &disabled, &errors);
    UkeUfsLatchAhitFallback(1u, &disabled, &errors);
    CHECK(disabled && errors == 1u);
    for (attempt = 1u; attempt <= UFS_RECOVERY_ATTEMPTS; ++attempt) {
        UKE_UFS_RECOVERY_STEP step = UkeUfsRecoveryStep(attempt, 0u, disabled);
        CHECK(step.DisableAhit && step.SkipHsInit == (attempt == UFS_RECOVERY_ATTEMPTS));
        CHECK(UkeUfsRuntimeAhit(UFS_CAP_AH8, UFS_AHIT_DEFAULT_MS, 0u, step.DisableAhit) == 0u);
    }
}

static void test_runtime_diag_v2_layout(void) {
    CHECK(UKE_UFS_DIAG_MAGIC == 0x30474455u && UKE_UFS_DIAG_VERSION == 2u);
    CHECK(sizeof(UKE_UFS_RUNTIME_DIAG) == 256u);
    CHECK(_Alignof(UKE_UFS_RUNTIME_DIAG) == 8u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, Magic) == 0u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, ActiveSlotMask) == 36u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, CurrentUtrldbr) == 56u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, SubmitCount) == 64u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, AhitErrorCount) == 176u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastFatalIs) == 184u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastFatalDbr) == 212u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, TimeoutEscalationCount) == 216u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, MissedIrqCount) == 224u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastTimeoutHcs) == 232u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastTimeoutIs) == 236u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastTimeoutIe) == 240u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastTimeoutUtrlrsr) == 244u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastTimeoutDbr) == 248u);
    CHECK(offsetof(UKE_UFS_RUNTIME_DIAG, LastTimeoutActiveMask) == 252u);
}

static void test_reset_capture(void) {
    uint32_t tokens[UFS_MAX_TRD_SLOTS];
    void* slots[UFS_MAX_TRD_SLOTS] = {0};
    UKE_UFS_CAPTURED_SRBS captured;
    uint32_t active = 1u << 5;
    uint8_t busy = 1u;
    uint32_t i;
    /* Even a stale mask and a failed controller stop cannot hide a pointer. */
    slots[0] = &tokens[0];
    slots[30] = &tokens[30];
    UkeUfsCaptureResetSlots(slots, &active, &busy, &captured);
    CHECK(captured.Count == 2u && captured.Srbs[0] == &tokens[0] && captured.Srbs[1] == &tokens[30]);
    CHECK(!active && !busy && slots[0] == NULL && slots[30] == NULL);
    UkeUfsCaptureResetSlots(slots, &active, &busy, &captured);
    CHECK(captured.Count == 0u);
    for (i = 0u; i < UFS_MAX_TRD_SLOTS; ++i) {
        slots[i] = &tokens[i];
    }
    active = UINT32_MAX;
    busy = 1u;
    UkeUfsCaptureResetSlots(slots, &active, &busy, &captured);
    CHECK(captured.Count == UFS_MAX_TRD_SLOTS && !active && !busy);
    for (i = 0u; i < UFS_MAX_TRD_SLOTS; ++i) {
        CHECK(slots[i] == NULL && captured.Srbs[i] == &tokens[i]);
    }
    UkeUfsCaptureResetSlots(slots, &active, &busy, &captured);
    CHECK(captured.Count == 0u);
}

int main(void) {
    UKE_UFS_UCD_SLOT slot;
    UKE_UFSHCI_UTRD utrd;
    UKE_UFS_DECODED_RESULT decoded;

    /* 1. Verify JESD223 structure sizes and slot geometry */
    CHECK(sizeof(UKE_UFSHCI_UTRD) == 32u);
    CHECK(sizeof(UKE_UFSHCI_PRDT_ENTRY) == 16u);
    CHECK(sizeof(UKE_UFSHCI_UTMRD) == 80u);
    CHECK(sizeof(UKE_UFSHCI_COMMAND_UPIU) == 32u);
    CHECK(sizeof(UKE_UFSHCI_RESPONSE_UPIU) == 52u);
    CHECK(sizeof(UKE_UFSHCI_QUERY_UPIU) == 32u);
    CHECK(sizeof(UKE_UFSHCI_NOP_UPIU) == 32u);
    CHECK(sizeof(UKE_UFS_UCD_SLOT) == 4096u);
    CHECK(sizeof(slot.TailPad) == 1152u);
    CHECK(sizeof(slot.TailPad) >= 1032u); /* 8 B header + 64 * 16 B UNMAP descriptors */
    CHECK(offsetof(UKE_UFS_UCD_SLOT, RespBytes) == 0x80u);
    CHECK(offsetof(UKE_UFS_UCD_SLOT, Prdt) == 0x100u);

    /* 2. NOP OUT encoding */
    UkeUfsEncodeNopOut(&slot, 0x17u);
    CHECK(slot.ReqBytes[0] == UFS_UPIU_TX_NOP_OUT);
    CHECK(slot.ReqBytes[3] == 0x17u);

    /* 3. Query Write Flag (fDeviceInit = 0x01) */
    UkeUfsEncodeQueryFlag(&slot, 0x05u, 1u, UFS_QUERY_OP_SET_FLAG, UFS_QUERY_FLAG_DEVICE_INIT);
    CHECK(slot.ReqBytes[0] == UFS_UPIU_TX_QUERY_REQ);
    CHECK(slot.ReqBytes[3] == 0x05u);
    CHECK(slot.ReqBytes[5] == UFS_QUERY_FUNC_STD_WRITE);
    CHECK(slot.ReqBytes[12] == UFS_QUERY_OP_SET_FLAG);
    CHECK(slot.ReqBytes[13] == UFS_QUERY_FLAG_DEVICE_INIT);

    /* 4. SCSI READ(10) 256 KiB command + multi-fragment PRDT + UTRD encoding */
    {
        uint8_t cdb[10] = { 0x28u, 0x00u, 0x00u, 0x01u, 0x02u, 0x03u, 0x00u, 0x00u, 0x40u, 0x00u };
        UKE_UFS_SG_FRAGMENT frags[2] = {
            { 0x0000000180001000ull, 0x40000u },
            { 0x0000000280005000ull, 0x40000u }
        };
        uint32_t totalBytes = 0u;
        uint16_t prdtN;
        const UKE_UFSHCI_COMMAND_UPIU* cmd = (const UKE_UFSHCI_COMMAND_UPIU*)slot.ReqBytes;

        UkeUfsEncodeCommand(&slot, 0x03u, 0x00u, UFS_TRD_DD_READ, 0x80000u, cdb, sizeof(cdb));
        CHECK(cmd->Hdr.TransType == UFS_UPIU_TX_COMMAND);
        CHECK(cmd->Hdr.Flags == UFS_UPIU_CMD_FLAG_READ);
        CHECK(cmd->Hdr.Lun == 0x00u);
        CHECK(cmd->Hdr.TaskTag == 0x03u);
        CHECK(cmd->ExpDataTranLenBe == UkeSwap32(0x80000u));
        CHECK(memcmp(cmd->Cdb, cdb, 10u) == 0);
        CHECK(cmd->Cdb[10] == 0u);

        prdtN = UkeUfsEncodePrdtFromFragments(slot.Prdt, UFS_MAX_PRDT_ENTRIES, frags, 2u, &totalBytes);
        CHECK(prdtN == 2u);
        CHECK(totalBytes == 0x80000u);
        CHECK(slot.Prdt[0].DbAddr == 0x80001000u);
        CHECK(slot.Prdt[0].DbAddrU == 0x00000001u);
        CHECK(slot.Prdt[0].DbCount == 0x3FFFFu);
        CHECK(slot.Prdt[1].DbAddr == 0x80005000u);
        CHECK(slot.Prdt[1].DbAddrU == 0x00000002u);

        /* Splitting >256 KiB single fragment automatically across multiple PRDTs (1 MiB -> 4 entries) */
        {
            UKE_UFS_SG_FRAGMENT bigFrag = { 0x0000000090000000ull, 0x100000u };
            uint32_t splitTotal = 0u;
            uint16_t splitN = UkeUfsEncodePrdtFromFragments(slot.Prdt, UFS_MAX_PRDT_ENTRIES, &bigFrag, 1u, &splitTotal);
            CHECK(splitN == 4u);
            CHECK(splitTotal == 0x100000u);
            CHECK(slot.Prdt[0].DbAddr == 0x90000000u && slot.Prdt[0].DbCount == 0x3FFFFu);
            CHECK(slot.Prdt[3].DbAddr == 0x900C0000u && slot.Prdt[3].DbCount == 0x3FFFFu);
        }

        /* PRDT capacity boundary (168 entries fit in 4096-byte UCD slot with 1152 B TailPad; 169 rejected) */
        {
            UKE_UFS_SG_FRAGMENT manyFrags[UFS_MAX_PRDT_ENTRIES + 1u];
            uint32_t i;
            uint32_t capTotal = 0u;
            for (i = 0u; i < UFS_MAX_PRDT_ENTRIES + 1u; ++i) {
                manyFrags[i].PhysAddr = 0x10000000ull + ((uint64_t)i * 4096ull);
                manyFrags[i].Length = 4096u;
            }
            CHECK(UkeUfsEncodePrdtFromFragments(slot.Prdt, UFS_MAX_PRDT_ENTRIES, manyFrags, UFS_MAX_PRDT_ENTRIES, &capTotal) == UFS_MAX_PRDT_ENTRIES);
            CHECK(capTotal == UFS_MAX_PRDT_ENTRIES * 4096u);
            CHECK(UkeUfsEncodePrdtFromFragments(slot.Prdt, UFS_MAX_PRDT_ENTRIES, manyFrags, UFS_MAX_PRDT_ENTRIES + 1u, NULL) == 0u);
        }

        /* Unaligned fragment rejection */
        {
            UKE_UFS_SG_FRAGMENT badFrag = { 0x90000002ull, 64u };
            CHECK(UkeUfsEncodePrdtFromFragments(slot.Prdt, UFS_MAX_PRDT_ENTRIES, &badFrag, 1u, NULL) == 0u);
        }

        UkeUfsEncodeUtrd(&utrd, 0x00000001A0002000ull, UFS_TRD_DD_READ,
                         UFS_UCD_RESP_OFFSET_BYTES, UFS_UCD_RESP_MAX_BYTES,
                         UFS_UCD_PRDT_OFFSET_BYTES, prdtN);
        CHECK(utrd.Dw0 == ((1u << 28) | (2u << 25) | (1u << 24)));
        CHECK((utrd.Dw2 & 0xFFu) == UFS_TRD_OCS_INIT);
        CHECK(utrd.UcdBa == 0xA0002000u);
        CHECK(utrd.UcdBaU == 0x00000001u);
        CHECK(utrd.RuO == 32u);
        CHECK(utrd.RuL == 32u);
        CHECK(utrd.PrdtO == 64u);
        CHECK(utrd.PrdtL == 2u);
    }

    /* 5. Response UPIU + Sense decoding + Write-Protect guard */
    {
        UKE_UFSHCI_RESPONSE_UPIU* resp = (UKE_UFSHCI_RESPONSE_UPIU*)slot.RespBytes;
        memset(resp, 0, sizeof(*resp));
        utrd.Dw2 = UFS_TRD_OCS_SUCCESS;
        resp->Hdr.TransType = UFS_UPIU_TX_RESPONSE;
        resp->Hdr.Response = 0x01u; /* TARGET FAILURE */
        resp->Hdr.Status = 0x02u;   /* CHECK CONDITION */
        resp->ResidualTranCountBe = UkeSwap32(512u);
        resp->SenseDataLenBe = UkeSwap16(18u);
        resp->SenseData[0] = 0x70u;
        resp->SenseData[2] = 0x05u; /* ILLEGAL REQUEST */
        resp->SenseData[12] = 0x20u;

        UkeUfsDecodeResponse(&utrd, &slot, &decoded);
        CHECK(decoded.Ocs == 0u);
        CHECK(decoded.UpiuTransType == UFS_UPIU_TX_RESPONSE);
        CHECK(decoded.UpiuFlags == 0u);
        CHECK(decoded.UpiuResponse == 0x01u);
        CHECK(decoded.ScsiStatus == 0x02u);
        CHECK(decoded.ResidualCount == 0u); /* Ignored unless UNDERFLOW/OVERFLOW flag set */
        CHECK(decoded.SenseLength == 18u);
        CHECK(decoded.SenseData[0] == 0x70u && decoded.SenseData[2] == 0x05u && decoded.SenseData[12] == 0x20u);

        resp->Hdr.Flags = UFS_UPIU_RSP_FLAG_UNDERFLOW;
        UkeUfsDecodeResponse(&utrd, &slot, &decoded);
        CHECK(decoded.UpiuFlags == UFS_UPIU_RSP_FLAG_UNDERFLOW);
        CHECK(decoded.ResidualCount == 512u);

        resp->Hdr.Flags = UFS_UPIU_RSP_FLAG_OVERFLOW;
        UkeUfsDecodeResponse(&utrd, &slot, &decoded);
        CHECK(decoded.UpiuFlags == UFS_UPIU_RSP_FLAG_OVERFLOW);
        CHECK(decoded.ResidualCount == 512u);

        CHECK(UkeUfsIsWriteCommand(0x2Au) == 1);
        CHECK(UkeUfsIsWriteCommand(0x8Au) == 1);
        CHECK(UkeUfsIsWriteCommand(0x35u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x41u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x93u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x15u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x3Fu) == 1);
        CHECK(UkeUfsIsWriteCommand(0x48u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x55u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x83u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x89u) == 1);
        CHECK(UkeUfsIsWriteCommand(0x8Bu) == 1);
        CHECK(UkeUfsIsWriteCommand(0x9Au) == 1);
        CHECK(UkeUfsIsWriteCommand(0x9Fu) == 1);
        CHECK(UkeUfsIsWriteCommand(0x28u) == 0);
        CHECK(UkeUfsIsWriteCommand(0x12u) == 0);
        CHECK(UkeUfsIsWriteCommand(0xA0u) == 0);

        /* 6. Pad 7's verified 4 KiB LUN 0 write window. */
        {
            const uint64_t s = UFS_UKE_WINDOWS_FIRST;
            const uint64_t e = UFS_UKE_WINDOWS_LAST;
            uint8_t w10_ok[10] = { 0x2Au, 0u, 0x02u, 0x14u, 0x77u, 0x00u, 0u, 0u, 1u, 0u };
            uint8_t w10_end[10] = { 0x2Au, 0u, 0x03u, 0xB1u, 0x47u, 0xFBu, 0u, 0u, 1u, 0u };
            uint8_t w10_edge[10] = { 0x2Au, 0u, 0x03u, 0xB1u, 0x47u, 0xFAu, 0u, 0u, 1u, 0u };
            uint8_t w10_cross[10] = { 0x2Au, 0u, 0x03u, 0xB1u, 0x47u, 0xFAu, 0u, 0u, 2u, 0u };
            uint8_t w10_pre[10] = { 0x2Au, 0u, 0x01u, 0xEFu, 0x3Au, 0xFFu, 0u, 0u, 2u, 0u };
            uint8_t w10_android[10] = {0x2Au, 0u, 0u, 0u, 0x10u, 0x03u, 0u, 0u, 1u, 0u};
            uint8_t w10_gpt[10]   = { 0x2Au, 0, 0x00u, 0x00u, 0x00u, 0x01u, 0, 0x00u, 0x01u, 0 }; /* GPT LBA 1 */
            uint8_t w16_ovf[16]   = { 0x8Au, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 2, 0, 0 };
            uint8_t unmap6[6]     = { 0x42u, 0, 0, 0, 0, 0 };
            uint8_t r10_gpt[10]   = { 0x28u, 0, 0, 0, 0, 1, 0, 0, 1, 0 };

            CHECK(UkeUfsIsWriteAllowed(1u, 0u, w10_ok, sizeof(w10_ok), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_ok, sizeof(w10_ok), 0u, s, e) == 1);
            CHECK(UkeUfsIsWriteAllowed(0u, 1u, w10_ok, sizeof(w10_ok), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_edge, sizeof(w10_edge), 0u, s, e) == 1);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_end, sizeof(w10_end), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_cross, sizeof(w10_cross), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_pre, sizeof(w10_pre), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_gpt, sizeof(w10_gpt), 0u, s, e) == 0);
            CHECK(!UkeUfsIsWriteAllowed(0u, 0u, w10_android, sizeof(w10_android), 0u, s, e));
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w16_ovf, sizeof(w16_ovf), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, unmap6, sizeof(unmap6), 0u, s, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, r10_gpt, sizeof(r10_gpt), 0u, s, e) == 1);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_gpt, sizeof(w10_gpt), 0u, 0u, 0u) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_ok, sizeof(w10_ok), 0u, e, s) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_ok, sizeof(w10_ok), 0u, s, s) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_ok, sizeof(w10_ok), 0u, s - 1u, e) == 0);
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10_ok, sizeof(w10_ok), 0u, s, e + 1u) == 0);
            CHECK(UkeUfsValidateWriteTransfer(w10_ok, sizeof(w10_ok), 4096u, UFS_TRD_DD_WRITE));
            CHECK(!UkeUfsValidateWriteTransfer(w10_ok, sizeof(w10_ok), 512u, UFS_TRD_DD_WRITE));
            CHECK(!UkeUfsValidateWriteTransfer(w10_ok, sizeof(w10_ok), 4096u, UFS_TRD_DD_READ));
            {
                uint8_t w16[16] = {0x8Au, 0u, 0u, 0u, 0u, 0u, w10_ok[2], w10_ok[3],
                                   w10_ok[4], w10_ok[5], 0u, 0u, 0u, 16u, 0u, 0u};
                const UKE_UFSHCI_COMMAND_UPIU* cmd = (const UKE_UFSHCI_COMMAND_UPIU*)slot.ReqBytes;
                CHECK(UkeUfsIsWriteAllowed(0u, 0u, w16, sizeof(w16), 0u, s, e));
                CHECK(UkeUfsValidateWriteTransfer(w16, sizeof(w16), UFS_DUMP_MAX_XFER_BYTES, UFS_TRD_DD_WRITE));
                UkeUfsEncodeCommand(&slot, 0u, 0u, UFS_TRD_DD_WRITE, UFS_DUMP_MAX_XFER_BYTES, w16, sizeof(w16));
                CHECK(cmd->Hdr.Flags == UFS_UPIU_CMD_FLAG_WRITE);
                CHECK(UkeSwap32(cmd->ExpDataTranLenBe) == UFS_DUMP_MAX_XFER_BYTES);
                CHECK(memcmp(cmd->Cdb, w16, sizeof(w16)) == 0);
            }
        }
    }

    /* 7. Microsoft boot-drive / dump-mode compliance checks */
    {
        CHECK(UFS_DUMP_UNCACHED_POOL_BYTES <= 32768u);
        CHECK(UFS_DUMP_UNCACHED_POOL_BYTES == 28672u);
        CHECK(UFS_DUMP_MAX_SCSI_SLOTS == 1u);
        CHECK(UFS_DUMP_INTERNAL_SLOT == 0u);
        CHECK(UFS_DUMP_MAX_XFER_BYTES == 65536u);
        CHECK(UFS_DUMP_BOUNCE_BYTES == 16384u);
        CHECK(UFS_DUMP_MAX_PRDT_BREAKS == 16u);
        CHECK(UFS_DUMP_MAX_PRDT_ENTRIES == 17u);

        CHECK(UkeUfsParseDumpArgumentString(NULL) == 0u);
        CHECK(UkeUfsParseDumpArgumentString("") == 0u);
        CHECK(UkeUfsParseDumpArgumentString("dump=0") == 0u);
        CHECK(UkeUfsParseDumpArgumentString("foo=bar;baz=1") == 0u);
        CHECK(UkeUfsParseDumpArgumentString("dump=1") == 1u);
        CHECK(UkeUfsParseDumpArgumentString("DUMP=1") == 1u);
        CHECK(UkeUfsParseDumpArgumentString("foo=0; dump=1; bar=2") == 1u);
        CHECK(UkeUfsParseDumpArgumentString("dump=2") == 2u);
        CHECK(UkeUfsParseDumpArgumentString("hiber=1") == 2u);
        CHECK(UkeUfsParseDumpArgumentString("HIBER=1") == 2u);
        CHECK(UkeUfsParseDumpArgumentString("markdump=1") == 3u);
        CHECK(UkeUfsParseDumpArgumentString("dump=3") == 3u);
        CHECK(UkeUfsParseDumpArgumentString("dump=4") == 4u);
        CHECK(UkeUfsParseDumpArgumentString("notdump=1") == 0u);

        {
            UKE_UFS_DUMP_PRIVATE_DATA published = {0};
            UKE_UFS_CONFIG config = {0};
            config.ReadOnlyMode = 1u;
            published.Magic = UKE_UFS_DUMP_DATA_MAGIC;
            published.Size = sizeof(published);
            published.Version = UKE_UFS_DUMP_DATA_VERSION;
            published.Config.WriteAllowStartLba = (uint32_t)UFS_UKE_WINDOWS_FIRST;
            published.Config.WriteAllowEndLba = (uint32_t)UFS_UKE_WINDOWS_LAST;

            CHECK(!UkeUfsCopyDumpConfig(NULL, &config));
            CHECK(config.ReadOnlyMode == 1u);
            --published.Size;
            CHECK(!UkeUfsCopyDumpConfig(&published, &config));
            ++published.Size;
            --published.Version;
            CHECK(!UkeUfsCopyDumpConfig(&published, &config));
            ++published.Version;
            published.Magic = 0u;
            CHECK(!UkeUfsCopyDumpConfig(&published, &config));
            published.Magic = UKE_UFS_DUMP_DATA_MAGIC;
            CHECK(UkeUfsCopyDumpConfig(&published, &config));
            CHECK(UkeUfsWriteWindowValid(config.ReadOnlyMode, config.WriteAllowLun,
                                         config.WriteAllowStartLba, config.WriteAllowEndLba));
            published.Config.WriteAllowEndLba = 0u;
            CHECK(config.WriteAllowEndLba == UFS_UKE_WINDOWS_LAST);
        }

        /* DiskDump submits one 64 KiB MDL, potentially spanning 17 DMA ranges. */
        {
            UKE_UFS_SG_FRAGMENT frags[UFS_DUMP_MAX_PRDT_ENTRIES];
            uint32_t totalBytes = 0u;
            for (uint32_t i = 0u; i < UFS_DUMP_MAX_PRDT_ENTRIES; ++i) {
                frags[i].PhysAddr = 0x180000000ull + i * 8192u;
                frags[i].Length = 4096u;
            }
            frags[0].PhysAddr += 16u;
            frags[0].Length -= 16u;
            frags[UFS_DUMP_MAX_PRDT_ENTRIES - 1u].Length = 16u;
            CHECK(UkeUfsEncodePrdtFromFragments(slot.Prdt, UFS_DUMP_MAX_PRDT_ENTRIES, frags,
                                               UFS_DUMP_MAX_PRDT_ENTRIES, &totalBytes) == 17u);
            CHECK(totalBytes == UFS_DUMP_MAX_XFER_BYTES);
            CHECK(slot.Prdt[0].DbAddrU == 1u && slot.Prdt[16].DbCount == 15u);
            CHECK(UkeUfsEncodePrdtFromFragments(slot.Prdt, 16u, frags, 17u, NULL) == 0u);
            frags[0].PhysAddr += 2u;
            CHECK(UkeUfsEncodePrdtFromFragments(slot.Prdt, 17u, frags, 17u, NULL) == 0u);
        }

        /* Missing or unusable SG can use four 16 KiB commands on verified 4 KiB LUN 0. */
        {
            uint8_t w10[] = {0x2Au, 0x18u, 0x01u, 0xEFu, 0x3Bu, 0x00u, 3u, 0u, 16u, 0u};
            uint8_t rw16[] = {0x88u, 0x08u, 0u, 0u, 0u, 0u, 1u, 0xEFu, 0x3Bu, 0xFCu, 0u, 0u, 0u, 5u, 0u, 0u};
            uint8_t chunk[16];
            CHECK(UkeUfsIsWriteAllowed(0u, 0u, w10, sizeof(w10), 0u,
                                       UFS_UKE_WINDOWS_FIRST, UFS_UKE_WINDOWS_LAST));
            for (uint32_t i = 0u; i < 4u; ++i) {
                CHECK(UkeUfsBuildDumpRwChunk(w10, sizeof(w10), 65536u, i * 16384u,
                                             UFS_TRD_DD_WRITE, chunk) == 16384u);
                CHECK(chunk[5] == i * 4u && chunk[8] == 4u && chunk[1] == 0x18u && chunk[6] == 3u);
                CHECK(UkeUfsIsWriteAllowed(0u, 0u, chunk, sizeof(w10), 0u,
                                           UFS_UKE_WINDOWS_FIRST, UFS_UKE_WINDOWS_LAST));
                CHECK(UkeUfsValidateWriteTransfer(chunk, sizeof(w10), 16384u, UFS_TRD_DD_WRITE));
            }
            CHECK(UkeUfsBuildDumpRwChunk(rw16, sizeof(rw16), 20480u, 16384u,
                                         UFS_TRD_DD_READ, chunk) == 4096u);
            CHECK(chunk[8] == 0x3Cu && chunk[9] == 0u && chunk[13] == 1u && chunk[1] == 0x08u);
            CHECK(UkeUfsBuildDumpRwChunk(w10, sizeof(w10), 65536u, 2u, UFS_TRD_DD_WRITE, chunk) == 0u);
            CHECK(UkeUfsBuildDumpRwChunk(w10, sizeof(w10), 65532u, 0u, UFS_TRD_DD_WRITE, chunk) == 0u);
            CHECK(UkeUfsBuildDumpRwChunk(w10, sizeof(w10), 65536u, 0u, UFS_TRD_DD_READ, chunk) == 0u);
            w10[2] = (uint8_t)(((UFS_UKE_WINDOWS_FIRST - 1ull) >> 24) & 0xFFu);
            w10[3] = (uint8_t)(((UFS_UKE_WINDOWS_FIRST - 1ull) >> 16) & 0xFFu);
            w10[4] = (uint8_t)(((UFS_UKE_WINDOWS_FIRST - 1ull) >> 8) & 0xFFu);
            w10[5] = (uint8_t)((UFS_UKE_WINDOWS_FIRST - 1ull) & 0xFFu);
            CHECK(!UkeUfsIsWriteAllowed(0u, 0u, w10, sizeof(w10), 0u,
                                        UFS_UKE_WINDOWS_FIRST, UFS_UKE_WINDOWS_LAST));
            memset(w10 + 2, 0xFF, 4u);
            CHECK(UkeUfsBuildDumpRwChunk(w10, sizeof(w10), 65536u, 0u, UFS_TRD_DD_WRITE, chunk) == 0u);
        }

        /* Direct streaming PRDT append without stack fragment array */
        {
            uint16_t cnt = 0u;
            cnt = UkeUfsAppendPrdtSegment(slot.Prdt, UFS_DUMP_MAX_PRDT_ENTRIES, cnt, 0x0000000180000000ull, 0x1000u);
            CHECK(cnt == 1u);
            cnt = UkeUfsAppendPrdtSegment(slot.Prdt, UFS_DUMP_MAX_PRDT_ENTRIES, cnt, 0x0000000180004000ull, 0x2000u);
            CHECK(cnt == 2u);
            CHECK(slot.Prdt[0].DbAddr == 0x80000000u && slot.Prdt[0].DbCount == 0x0FFFu);
            CHECK(slot.Prdt[1].DbAddr == 0x80004000u && slot.Prdt[1].DbCount == 0x1FFFu);
            CHECK(UkeUfsAppendPrdtSegment(slot.Prdt, 2u, cnt, 0x80008000ull, 0x1000u) == 0u);
        }
    }

    /* 8. UNMAP descriptor range validation & UTMRL Task Management UPIU codec (P1-W3) */
    {
        const uint64_t winStart = UFS_UKE_WINDOWS_FIRST;
        const uint64_t winEnd = UFS_UKE_WINDOWS_LAST;
        uint8_t unmapCdb[10] = { 0x42u, 0, 0, 0, 0, 0, 0, 0, 24u, 0 };
        uint8_t unmapOk[24] = {
            0x00u, 22u, 0x00u, 16u, 0, 0, 0, 0,
            0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0xEFu, 0x3Bu, 0x00u,
            0, 0, 0, 16u,                            /* 16 blocks */
            0, 0, 0, 0
        };
        uint8_t unmapGpt[24] = {
            0x00u, 22u, 0x00u, 16u, 0, 0, 0, 0,
            0, 0, 0, 0, 0x00u, 0x00u, 0x00u, 0x01u, /* Primary GPT LBA 1 */
            0, 0, 0, 1u,
            0, 0, 0, 0
        };
        uint8_t unmapBackupGpt[24] = {
            0x00u, 22u, 0x00u, 16u, 0, 0, 0, 0,
            0x00u, 0x00u, 0x00u, 0x00u, 0x03u, 0xB1u, 0x47u, 0xFAu,
            0, 0, 0, 2u,                             /* crosses past winEnd */
            0, 0, 0, 0
        };
        UKE_UFSHCI_UTMRD tm;
        uint8_t ocs = 0xFFu, svc = 0xFFu;

        CHECK(UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapOk, sizeof(unmapOk), 0u, winStart, winEnd) == 1);
        CHECK(UkeUfsIsUnmapPayloadAllowed(1u, 0u, unmapCdb, sizeof(unmapCdb), unmapOk, sizeof(unmapOk), 0u, winStart, winEnd) == 0);
        CHECK(UkeUfsIsUnmapPayloadAllowed(0u, 1u, unmapCdb, sizeof(unmapCdb), unmapOk, sizeof(unmapOk), 0u, winStart, winEnd) == 0);
        CHECK(UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapGpt, sizeof(unmapGpt), 0u, winStart, winEnd) == 0);
        CHECK(UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapBackupGpt, sizeof(unmapBackupGpt), 0u, winStart, winEnd) == 0);
        CHECK(UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapOk, 12u, 0u, winStart, winEnd) == 0);
        CHECK(UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), NULL, 24u, 0u, winStart, winEnd) == 0);

        CHECK(!UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapOk, sizeof(unmapOk), 0u, 0u, 0u));
        CHECK(!UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapOk, sizeof(unmapOk), 0u, winEnd, winStart));
        unmapCdb[8] = 8u;
        CHECK(!UkeUfsIsUnmapPayloadAllowed(0u, 0u, unmapCdb, sizeof(unmapCdb), unmapOk, sizeof(unmapOk), 0u, winStart, winEnd));

        UkeUfsEncodeTmRequest(&tm, 0xC3u, 0x02u, UFS_TM_FUNC_ABORT_TASK, 0x07u);
        CHECK(tm.Dw0 == (1u << 24));
        CHECK((tm.Dw2 & 0xFFu) == UFS_TRD_OCS_INIT);
        CHECK(tm.TmReq[0] == UFS_UPIU_TX_TASK_REQ);
        CHECK(tm.TmReq[2] == 0x02u && tm.TmReq[3] == 0xC3u && tm.TmReq[5] == UFS_TM_FUNC_ABORT_TASK);
        CHECK(tm.TmReq[15] == 0x02u && tm.TmReq[19] == 0x07u);

        tm.Dw2 = UFS_TRD_OCS_SUCCESS;
        tm.TmResp[0] = UFS_UPIU_TX_TASK_RESP;
        tm.TmResp[6] = 0x00u;
        tm.TmResp[15] = UFS_TM_RESP_COMPLETE;
        UkeUfsDecodeTmResponse(&tm, &ocs, &svc);
        CHECK(ocs == UFS_TRD_OCS_SUCCESS && svc == UFS_TM_RESP_COMPLETE);
    }

    /* 7. Read-only RPMB WLUN 0xC4 helpers & strict write-blocking safety gate */
    {
        uint8_t frame[512];
        uint8_t cdb[12];
        uint8_t unitDesc[0x23];
        const UKE_UFSHCI_QUERY_UPIU* q = (const UKE_UFSHCI_QUERY_UPIU*)slot.ReqBytes;

        UkeUfsEncodeQueryDesc(&slot, 0xB1u, 0x02u, 0xC4u, 0x23u);
        CHECK(q->Hdr.TransType == UFS_UPIU_TX_QUERY_REQ);
        CHECK(q->Hdr.QueryFuncOrRsvd == UFS_QUERY_FUNC_STD_READ);
        CHECK(q->Opcode == UFS_QUERY_OP_READ_DESC);
        CHECK(q->Idn == 0x02u && q->Index == 0xC4u);
        CHECK(q->LengthBe == UkeSwap16(0x23u));

        memset(frame, 0, sizeof(frame));
        /* Blocked opcodes: 0x0000, 0x0001 (Write Key), 0x0003 (Auth Write), 0xFFFF */
        CHECK(UkeUfsRpmbIsReadOnlyFrame(NULL) == 0);
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 0);
        frame[510] = 0x00u; frame[511] = 0x01u;
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 0);
        frame[510] = 0x00u; frame[511] = 0x03u;
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 0);
        frame[510] = 0xFFu; frame[511] = 0xFFu;
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 0);
        /* Allowed read-only opcodes: 0x0002 (Get Counter), 0x0004 (Auth Read), 0x0005 (Read Result) */
        frame[510] = 0x00u; frame[511] = 0x02u;
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 1);
        frame[510] = 0x00u; frame[511] = 0x04u;
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 1);
        frame[510] = 0x00u; frame[511] = 0x05u;
        CHECK(UkeUfsRpmbIsReadOnlyFrame(frame) == 1);

        UkeUfsRpmbBuildSecOutCdb(cdb, 512u);
        CHECK(cdb[0] == 0xB5u && cdb[1] == 0xECu && cdb[2] == 0x00u && cdb[3] == 0x01u);
        CHECK(cdb[6] == 0x00u && cdb[7] == 0x00u && cdb[8] == 0x02u && cdb[9] == 0x00u);

        UkeUfsRpmbBuildSecInCdb(cdb, 4096u);
        CHECK(cdb[0] == 0xA2u && cdb[1] == 0xECu && cdb[2] == 0x00u && cdb[3] == 0x01u);
        CHECK(cdb[6] == 0x00u && cdb[7] == 0x00u && cdb[8] == 0x10u && cdb[9] == 0x00u);

        memset(unitDesc, 0, sizeof(unitDesc));
        unitDesc[0x13] = 0x80u; /* 128 * 128 KiB = 16 MiB = 32768 512B sectors */
        CHECK(UkeUfsRpmbCalcNumSectors(0x03u, unitDesc, sizeof(unitDesc)) == 32768u);
        unitDesc[0x13] = 0x00u;
        unitDesc[0x10] = 0x01u; /* qLogicalBlockCount lo32 = 0x00010000 (256B units) -> 32768 512B sectors */
        CHECK(UkeUfsRpmbCalcNumSectors(0x02u, unitDesc, sizeof(unitDesc)) == 32768u);
    }

    /* 8. Surgical GPT-metadata-only A/B slot switch guards & WRITE_ATTR query encoder */
    {
        uint8_t unitDesc[0x24];
        const UKE_UFSHCI_QUERY_UPIU* q = (const UKE_UFSHCI_QUERY_UPIU*)slot.ReqBytes;

        UkeUfsEncodeQueryWriteAttr(&slot, 0xB2u, UFS_QUERY_ATTR_BOOT_LUN_EN, 2u);
        CHECK(q->Hdr.TransType == UFS_UPIU_TX_QUERY_REQ);
        CHECK(q->Hdr.QueryFuncOrRsvd == UFS_QUERY_FUNC_STD_WRITE);
        CHECK(q->Opcode == UFS_QUERY_OP_WRITE_ATTR);
        CHECK(q->Idn == UFS_QUERY_ATTR_BOOT_LUN_EN);
        CHECK(q->ValueBe == UkeSwap32(2u));

        memset(unitDesc, 0, sizeof(unitDesc));
        /* qLogicalBlockCount = 499712 (0x0007A000) for Pad 7 LUN4 */
        unitDesc[0x10] = 0x07u; unitDesc[0x11] = 0xA0u; unitDesc[0x12] = 0x00u;
        CHECK(UkeUfsParseUnitLogicalBlockCount(unitDesc, sizeof(unitDesc)) == 499712ull);
        CHECK(UkeUfsParseUnitLogicalBlockCount(unitDesc, 0x10u) == 0ull);

        /* Allowed: Primary GPT (LBA 1..5) and Backup GPT (last 16 LBAs) on LUN 0,1,2,4 */
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 1ull, 1u, 499712ull) == 1);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 2ull, 3u, 499712ull) == 1);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(0u, 2ull, 4u, 30709760ull) == 1);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 499705ull, 3u, 499712ull) == 1);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 499711ull, 1u, 499712ull) == 1);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(1u, 1ull, 1u, 3072ull) == 1);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(2u, 3067ull, 1u, 3072ull) == 1);

        /* Denied: MBR LBA 0, any payload LBA >= 6, >4 blocks, forbidden LUNs (3, 5, 0xC4) */
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 0ull, 1u, 499712ull) == 0);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 6ull, 1u, 499712ull) == 0);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 75910ull, 1u, 499712ull) == 0); /* boot_a */
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 499695ull, 1u, 499712ull) == 0); /* just before backup window */
        CHECK(UkeUfsIsGptMetadataRangeAllowed(4u, 2ull, 5u, 499712ull) == 0);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(3u, 1ull, 1u, 2048ull) == 0);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(5u, 1ull, 1u, 16384ull) == 0);
        CHECK(UkeUfsIsGptMetadataRangeAllowed(0xC4u, 1ull, 1u, 32768ull) == 0);
    }

    {
        uint8_t unit[0x13] = {0};
        uint64_t blocks = UFS_UKE_WINDOWS_LAST + 1u;
        for (unsigned int i = 0u; i < 8u; ++i) {
            unit[0x12u - i] = (uint8_t)(blocks >> (i * 8u));
        }
        unit[0x0A] = 12u;
        CHECK(UkeUfsUnitHasWriteGeometry(unit, sizeof(unit), UFS_UKE_WINDOWS_LAST));
        CHECK(!UkeUfsUnitHasWriteGeometry(unit, sizeof(unit), UFS_UKE_WINDOWS_LAST + 1u));
        CHECK(!UkeUfsUnitHasWriteGeometry(unit, sizeof(unit) - 1u, UFS_UKE_WINDOWS_LAST));
        unit[0x0A] = 9u;
        CHECK(!UkeUfsUnitHasWriteGeometry(unit, sizeof(unit), UFS_UKE_WINDOWS_LAST));
        CHECK(UkeUfsParseDumpArgumentString("resume=1") == 4u);
        CHECK(UkeUfsParseDumpArgumentString("hiber=10") == 0u);
        CHECK(UkeUfsParseDumpArgumentString("dump=20") == 0u);
    }
    CHECK(UkeUfsEncodeAhit(0u, 150u) == 0u);
    CHECK(UkeUfsEncodeAhit(UFS_CAP_AH8, 0u) == 0u);
    CHECK(UkeUfsEncodeAhit(UFS_CAP_AH8, 1u) == 1000u);
    CHECK(UkeUfsEncodeAhit(UFS_CAP_AH8, 150u) == ((3u << 10) | 150u));
    CHECK(UkeUfsEncodeAhit(UFS_CAP_AH8, 1024u) == ((4u << 10) | 103u));
    CHECK(UkeUfsEncodeAhit(UFS_CAP_AH8, UFS_AHIT_MAX_MS + 1u) == 0u);
    CHECK(!UkeUfsDmaRangeValid(0x180000000ull, 4096u, 0u));
    CHECK(UkeUfsDmaRangeValid(0x180000000ull, 4096u, UFS_CAP_64AS));
    CHECK(!UkeUfsDmaRangeValid(0xFFFFFFFCull, 8u, 0u));
    CHECK(!UkeUfsDmaRangeValid(UINT64_MAX - 3u, 8u, UFS_CAP_64AS));
    CHECK(!UkeUfsAppendPrdtSegment(slot.Prdt, UFS_DUMP_MAX_PRDT_ENTRIES, 0u, 0x1000u, 4095u));
    CHECK(!UkeUfsIsWriteAllowed(0u, 0u, (const uint8_t[]){0x7Fu}, 1u, 0u,
                                UFS_UKE_WINDOWS_FIRST, UFS_UKE_WINDOWS_LAST));
    test_runtime_errors();
    test_sense_bounds();
    test_recovery_policy();
    test_timeout_escalation();
    test_timeout_ahit_fallback();
    test_runtime_diag_v2_layout();
    test_reset_capture();
    CHECK((UFS_IS_DUMP_MASK & UFS_IS_UE) == 0u);

    /* 9. WriteBooster descriptor parser (UFS 4.0 shared, UFS 3.1 LU-dedicated, fallback) & UTRIACR */
    {
        uint8_t devDesc[UFS_DEV_DESC_WB_SHARED_MIN_LEN];
        uint8_t unitDesc[UFS_UNIT_DESC_WB_MIN_LEN];
        uint8_t wbType = 0xFFu;
        uint8_t wbIdx = 0xFFu;
        uint32_t allocUnits = 0xFFFFFFFFu;
        const UKE_UFSHCI_QUERY_UPIU* q = (const UKE_UFSHCI_QUERY_UPIU*)slot.ReqBytes;

        /* Indexed flag encoding for LU-dedicated WB */
        UkeUfsEncodeQueryFlagIndexed(&slot, 0xB4u, 1u, UFS_QUERY_OP_SET_FLAG, UFS_QUERY_FLAG_WB_EN, 2u);
        CHECK(q->Opcode == UFS_QUERY_OP_SET_FLAG && q->Idn == UFS_QUERY_FLAG_WB_EN &&
              q->Index == 2u && q->Selector == 0u);

        /* Unsupported device (bit 8 clear) */
        memset(devDesc, 0, sizeof(devDesc));
        memset(unitDesc, 0, sizeof(unitDesc));
        CHECK(!UkeUfsParseWriteBoosterConfig(devDesc, sizeof(devDesc), unitDesc, sizeof(unitDesc),
                                             0u, &wbType, &wbIdx, &allocUnits));

        /* UFS 4.0 shared WB buffer */
        devDesc[UFS_DEV_DESC_EXT_FEAT_OFF + 2u] = 0x01u; /* bit 8 */
        devDesc[UFS_DEV_DESC_WB_TYPE_OFF] = UFS_WB_TYPE_SHARED;
        devDesc[UFS_DEV_DESC_WB_SHARED_ALLOC_OFF + 3u] = 0x40u;
        CHECK(UkeUfsParseWriteBoosterConfig(devDesc, sizeof(devDesc), NULL, 0u,
                                            0u, &wbType, &wbIdx, &allocUnits) == 1);
        CHECK(wbType == UFS_WB_TYPE_SHARED && wbIdx == 0u && allocUnits == 0x40u);

        /* Shared WB with truncated descriptor or zero alloc units -> safe fallback */
        CHECK(!UkeUfsParseWriteBoosterConfig(devDesc, UFS_DEV_DESC_WB_SHARED_MIN_LEN - 1u, NULL, 0u,
                                             0u, &wbType, &wbIdx, &allocUnits));
        devDesc[UFS_DEV_DESC_WB_SHARED_ALLOC_OFF + 3u] = 0x00u;
        CHECK(!UkeUfsParseWriteBoosterConfig(devDesc, sizeof(devDesc), NULL, 0u,
                                             0u, &wbType, &wbIdx, &allocUnits));

        /* UFS 3.1 LU-dedicated WB buffer */
        devDesc[UFS_DEV_DESC_WB_TYPE_OFF] = UFS_WB_TYPE_LU_DEDICATED;
        unitDesc[UFS_UNIT_DESC_WB_ALLOC_OFF + 3u] = 0x10u;
        CHECK(UkeUfsParseWriteBoosterConfig(devDesc, sizeof(devDesc), unitDesc, sizeof(unitDesc),
                                            0u, &wbType, &wbIdx, &allocUnits) == 1);
        CHECK(wbType == UFS_WB_TYPE_LU_DEDICATED && wbIdx == 0u && allocUnits == 0x10u);
        CHECK(!UkeUfsParseWriteBoosterConfig(devDesc, sizeof(devDesc), NULL, 0u,
                                             0u, &wbType, &wbIdx, &allocUnits));
        CHECK(!UkeUfsParseWriteBoosterConfig(devDesc, sizeof(devDesc), unitDesc, UFS_UNIT_DESC_WB_MIN_LEN - 1u,
                                             0u, &wbType, &wbIdx, &allocUnits));

        /* UTRIACR encoding and safe opt-in defaults */
        CHECK(UFS_UTRIACR_DEFAULT_COUNT == 0u);
        CHECK(UFS_UPMS_RESET_TIMEOUT_MS * 3u < 250u);
        CHECK(UFS_MIB_MPHY_RX_ADAPT_CAP == 0x009Fu);
        CHECK(UFS_MAX_PRDT_ENTRIES == 168u);
        CHECK(UkeUfsEncodeUtriacr(UFS_UTRIACR_DEFAULT_COUNT, UFS_UTRIACR_DEFAULT_TIMEOUT) == 0u);
        CHECK(UkeUfsEncodeUtriacr(0u, 1u) == 0u);
        CHECK(UkeUfsEncodeUtriacr(8u, 0u) == 0u);
        CHECK(UkeUfsEncodeUtriacr(8u, 1u) ==
              (UFS_UTRIACR_IAEN | UFS_UTRIACR_IAPWEN | (8u << 8) | 1u));
        CHECK(UkeUfsEncodeUtriacr(99u, 999u) ==
              (UFS_UTRIACR_IAEN | UFS_UTRIACR_IAPWEN | (31u << 8) | 255u));
    }
    printf("UKE_UFS_HOST_TEST=PASS (%u assertions passed)\n", checks);
    return 0;
}
