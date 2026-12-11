/* SPDX-License-Identifier: MIT */
#pragma once

#define UKE_SPMI_BUTTON_DEBOUNCE_TICKS 120000ULL

typedef struct _UKE_SPMI_BUTTON_DEBOUNCE {
    unsigned int Candidate;
    unsigned long long Due;
} UKE_SPMI_BUTTON_DEBOUNCE;

static inline int UkeSpmiButtonConfirm(UKE_SPMI_BUTTON_DEBOUNCE *state, unsigned int previous,
                                      unsigned int sampled, unsigned long long now)
{
    if (sampled == previous) {
        state->Due = 0;
        return 0;
    }
    if (state->Due == 0 || state->Candidate != sampled) {
        state->Candidate = sampled;
        state->Due = now + UKE_SPMI_BUTTON_DEBOUNCE_TICKS;
        return 0;
    }
    if (now < state->Due) {
        return 0;
    }
    state->Due = 0;
    return 1;
}


/* A key already down when input starts again belongs to the previous epoch.
 * Read errors never count as a release. */
static inline uke_u8 UkeSpmiButtonFilterHeld(uke_u8 *held, uke_u8 pressed, uke_u8 readable)
{
    *held &= (uke_u8)(pressed | (uke_u8)~readable);
    return (uke_u8)(pressed & (uke_u8)~*held);
}

static inline uke_u64 UkeSpmiButtonNextSampleDelay(
    int irqMode, uke_u64 due, uke_u64 now, uke_u64 fallbackInterval)
{
    if (!irqMode) {
        return fallbackInterval;
    }
    return due == 0U ? 0U : (due > now ? due - now : 1U);
}
