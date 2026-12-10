/* SPDX-License-Identifier: MIT */
#pragma once

/* Fixed, boot-lifetime callback names. Registration and context references
 * still follow device power and removal. Either peer may create the names. */
#define UKE_IPCC_LPASS_NOTIFICATIONS L"\\Callback\\UkeIpccLpassV1"
#define UKE_IPCC_LPASS_REQUESTS      L"\\Callback\\UkeIpccLpassSubscribeV1"
#define UKE_IPCC_LPASS_SUBSCRIBE     1U
#define UKE_IPCC_LPASS_UNSUBSCRIBE   2U
#define UKE_IPCC_LPASS_OFFLINE       0U
#define UKE_IPCC_LPASS_ONLINE        1U
#define UKE_IPCC_LPASS_ACTIVITY      2U

#define UKE_IPCC_LPASS_GLINK_ID      0x00030000U
#define UKE_IPCC_LPASS_SMP2P_ID      0x00030002U
#define UKE_IPCC_LPASS_GLINK         1U
#define UKE_IPCC_LPASS_SMP2P         2U
#define UKE_IPCC_DRAIN_BUDGET        32U

static inline unsigned int UkeIpccLpassPending(unsigned int id)
{
    if (id == UKE_IPCC_LPASS_GLINK_ID) {
        return UKE_IPCC_LPASS_GLINK;
    }
    return id == UKE_IPCC_LPASS_SMP2P_ID ? UKE_IPCC_LPASS_SMP2P : 0U;
}

/* Doorbells shorten the wait. A periodic scan also covers coalesced or missed signals. */
static inline unsigned int UkeIpccLpassWaitMs(int ready, int active, int provider)
{
    if (!ready) {
        return 2U;
    }
    if (active) {
        return 5U;
    }
    return provider ? 25U : 50U;
}
