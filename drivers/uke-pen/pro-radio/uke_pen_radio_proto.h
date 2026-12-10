// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include "../src/uke_pen_proto.h"

inline bool UkePenFe12Matches(uint8_t request, const uint8_t *reply, std::size_t size,
                             std::size_t minimumPayload)
{
    return size >= 2 && size >= 2 + minimumPayload &&
           reply[1] <= size - 2 && reply[1] >= minimumPayload &&
           (reply[0] == request || reply[0] == (request | 0x80u));
}

inline uint8_t UkePenFe11HapticType(uint16_t waveform, uint8_t texture)
{
    if (texture == UKE_PEN_HAPTIC_DOUBLE_TAP) return 3;
    if (waveform == 0x1006u || texture == 0x14u) return 1;
    if (waveform == 0x1007u || texture == 0x13u) return 2;
    if (texture == 0x11u) return 4;
    return 3;
}
