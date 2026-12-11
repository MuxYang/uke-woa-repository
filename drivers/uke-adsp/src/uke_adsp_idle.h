/* SPDX-License-Identifier: MIT */
#pragma once

#define UKE_ADSP_PMIC_UCSI_OWNER 32779U
#define UKE_ADSP_PMIC_NOTIFICATION_CALLBACK L"\\Callback\\UkeAdspPmicNotificationV1"

static inline unsigned int UkeAdspIdleWaitMs(unsigned int normalMs,
                                            unsigned long long quietMs,
                                            int displayOff, int eventSeen)
{
    if (normalMs != 25U || !eventSeen || quietMs < 2000ULL) {
        return normalMs;
    }
    return displayOff || quietMs >= 10000ULL ? 1000U : 250U;
}

static inline unsigned int UkeAdspPmicReadLe32(const unsigned char *data)
{
    return (unsigned int)data[0] | ((unsigned int)data[1] << 8U) |
           ((unsigned int)data[2] << 16U) | ((unsigned int)data[3] << 24U);
}

/* Return the PMIC owner when this packet is an unsolicited notification. */
static inline unsigned int UkeAdspPmicUnsolicited(const unsigned char *data, unsigned int size)
{
    if (size < 12U) {
        return 0U;
    }
    unsigned int owner = UkeAdspPmicReadLe32(data);
    unsigned int type = UkeAdspPmicReadLe32(data + 4U);
    unsigned int opcode = UkeAdspPmicReadLe32(data + 8U);
    if ((owner == 32778U && type == 2U && opcode == 0x07U) ||
        ((type == 1U || type == 2U) &&
         ((owner == UKE_ADSP_PMIC_UCSI_OWNER && opcode == 0x13U) ||
          (owner == 32780U && (opcode & 0xffffU) == 0x16U)))) {
        return owner;
    }
    return 0U;
}

static inline int UkeAdspUcsiConnectorChanged(unsigned int cci)
{
    return ((cci >> 1U) & 0x7fU) != 0U;
}
