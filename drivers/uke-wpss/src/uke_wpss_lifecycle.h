/* SPDX-License-Identifier: MIT */
#pragma once

/* The adapter lock serializes this slot with publication/replacement of
 * the STA adapter. A second exit can precede the first successful boot. */
typedef struct {
    unsigned char Connected;
    unsigned short PortId;
    unsigned char Bssid[6];
} UKE_WIFI_LOST_LINK;

typedef struct {
    UKE_WIFI_LOST_LINK Link;
    unsigned int Generation;
} UKE_WIFI_PENDING_LOSS;

static inline void UkeWifiForgetLoss(UKE_WIFI_PENDING_LOSS *slot)
{
    const UKE_WIFI_PENDING_LOSS empty = {{0, 0, {0}}, 0};
    *slot = empty;
}

static inline void UkeWifiSaveLoss(UKE_WIFI_PENDING_LOSS *slot,
    unsigned int generation, const UKE_WIFI_LOST_LINK *lost)
{
    if (lost->Connected || generation != slot->Generation) {
        slot->Link = *lost;
        slot->Generation = generation;
    }
}

static inline int UkeWifiTakeLoss(UKE_WIFI_PENDING_LOSS *slot,
    unsigned int generation, UKE_WIFI_LOST_LINK *lost)
{
    int valid = slot->Generation == generation && slot->Link.Connected;
    if (valid) {
        *lost = slot->Link;
    }
    UkeWifiForgetLoss(slot);
    return valid;
}

/* Caller serializes transitions. A failed start consumes its ticket until
 * a new D0 or explicit open after a completed close. */
typedef enum {
    UkeWifiOff, UkeWifiStarting, UkeWifiOnline, UkeWifiQuiescing,
    UkeWifiStopPending, UkeWifiRemoved
} UKE_WIFI_PHASE;

typedef struct {
    UKE_WIFI_PHASE Phase;
    unsigned int D0;
    unsigned int Attempt;
    unsigned int Ticket;
    unsigned int InD0;
    unsigned int Fault;
    unsigned int PublishedD0;
} UKE_WIFI_LIFETIME;

static inline int UkeLifeEnter(UKE_WIFI_LIFETIME *life)
{
    if (life->Phase != UkeWifiOff || life->InD0) {
        return 0;
    }
    ++life->D0;
    life->InD0 = 1U;
    life->Ticket = 1U;
    return 1;
}

static inline int UkeLifeStart(UKE_WIFI_LIFETIME *life)
{
    if (!life->InD0 || !life->Ticket || life->Phase != UkeWifiOff) {
        return 0;
    }
    life->Ticket = 0U;
    life->Fault = 0U;
    ++life->Attempt;
    life->Phase = UkeWifiStarting;
    return 1;
}

static inline int UkeLifePublish(UKE_WIFI_LIFETIME *life, unsigned int attempt)
{
    if (!life->InD0 || life->Phase != UkeWifiStarting || attempt != life->Attempt) {
        return 0;
    }
    life->Phase = UkeWifiOnline;
    life->PublishedD0 = life->D0;
    return 1;
}

static inline void UkeLifeQuiesce(UKE_WIFI_LIFETIME *life, int leaveD0, unsigned int fault)
{
    if (fault && !life->Fault) {
        life->Fault = fault;
    }
    if (leaveD0) {
        life->InD0 = 0U;
        life->Ticket = 0U;
    }
    if (life->Phase == UkeWifiOnline || life->Phase == UkeWifiStarting) {
        life->Phase = UkeWifiQuiescing;
    }
}

static inline void UkeLifeStopped(UKE_WIFI_LIFETIME *life, int safe, int closed)
{
    if (life->Phase != UkeWifiRemoved) {
        life->Phase = safe ? UkeWifiOff : UkeWifiStopPending;
        life->Ticket = (safe && closed && life->InD0) ? 1U : 0U;
    }
}

/* A successful publication in a previous D0 permits exactly one framework
 * recovery. Neither a cold start nor a repeated open can arm this path. */
static inline int UkeLifeClaimRecovery(UKE_WIFI_LIFETIME *life, unsigned int attempt)
{
    if (life->Phase != UkeWifiOff || !life->InD0 || life->Ticket || !life->Fault ||
        !life->PublishedD0 || life->PublishedD0 == life->D0 || attempt != life->Attempt) {
        return 0;
    }
    life->PublishedD0 = 0U;
    return 1;
}

static inline void UkeLifeRemove(UKE_WIFI_LIFETIME *life)
{
    UkeLifeQuiesce(life, 1, 0U);
    life->Phase = UkeWifiRemoved;
}

/* WiFiCx delivers the task message ID in OriginalTaskOID on Windows 11.
 * Match it or the exact WDI OID. Never mask an unrelated OID down to 16 bits. */
static inline int UkeWifiAbortMatches(unsigned int message, unsigned int oid,
    unsigned int transaction, unsigned int port, unsigned int original,
    unsigned int originalTransaction, unsigned int originalPort)
{
    return (original == message || original == oid) &&
           transaction == originalTransaction && port == originalPort;
}

/* Retain contiguous DMA/PT pools across S0Idle D3 exits so runtime memory
 * fragmentation cannot fail re-allocation on resume. ReleaseHardware, cleanup,
 * surprise removal, and unconfirmed-DMA quarantine always free or quarantine. */
static inline int UkeWpssShouldRetainDmaPools(int quarantineDma, int d0Exited, int surprise)
{
    return (!quarantineDma && d0Exited && !surprise) ? 1 : 0;
}

/* Defer automatic PIL/SMMU rebuild when the device bounces back to D0 while
 * the screen is still off in Disconnected Standby; UkeWifiDisplayChanged
 * resumes it immediately on display-on. */
static inline int UkeWifiShouldDeferResumeBoot(int resumeNeeded, int displayOff)
{
    return (resumeNeeded && displayOff) ? 1 : 0;
}

/* Skip WCN6750 cold-boot RF calibration on D3->D0 resume only after a prior
 * boot completed calibration and no skip-cal boot has fallen back or failed. */
static inline int UkeWpssShouldSkipColdCal(
    int optEnabled,
    int coldCalDone,
    int fallbackLatched,
    int isResume
)
{
    return (optEnabled && coldCalDone && !fallbackLatched && isResume) ? 1 : 0;
}

/* Adaptive QMI wait poll step: poll fast during initial window, then back off
 * to reduce timer wakeups during multi-second calibration waits. */
static inline unsigned int UkeQmiPollStepUs(
    unsigned long long elapsedUs,
    unsigned int fastStepUs,
    unsigned int slowStepUs,
    unsigned long long backoffAfterUs
)
{
    return (elapsedUs < backoffAfterUs) ? fastStepUs : slowStepUs;
}
