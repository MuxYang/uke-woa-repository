// SPDX-License-Identifier: MIT
#include "../uke_pen_radio_proto.h"
#include <cassert>
#include <cstdio>

int main()
{
    const uint8_t squeezeAck[] = {0xDC, 0x01, 0x00};
    const uint8_t strengthAck[] = {0xDA, 0x01, 0x00};
    const uint8_t doubleTapAck[] = {0xDF, 0x01, 0x00};
    const uint8_t plainAck[] = {0x5F, 0x01, 0x00};
    const uint8_t slideAck[] = {0xE3, 0x01, 0x00};
    const uint8_t caps[] = {0x81, 0x02, 0x71, 0x03};

    assert(!UkePenFe12Matches(0x5C, doubleTapAck, sizeof(doubleTapAck), 1));
    assert(UkePenFe12Matches(0x5C, squeezeAck, sizeof(squeezeAck), 1));
    assert(!UkePenFe12Matches(0x5A, squeezeAck, sizeof(squeezeAck), 1));
    assert(UkePenFe12Matches(0x5A, strengthAck, sizeof(strengthAck), 1));
    assert(!UkePenFe12Matches(0x5F, strengthAck, sizeof(strengthAck), 1));
    assert(UkePenFe12Matches(0x5F, doubleTapAck, sizeof(doubleTapAck), 1));
    assert(UkePenFe12Matches(0x5F, plainAck, sizeof(plainAck), 1));
    assert(!UkePenFe12Matches(0x63, doubleTapAck, sizeof(doubleTapAck), 1));
    assert(UkePenFe12Matches(0x63, slideAck, sizeof(slideAck), 1));
    assert(!UkePenFe12Matches(0x59, slideAck, sizeof(slideAck), 1));
    assert(!UkePenFe12Matches(0x5F, doubleTapAck, 2, 0));
    assert(UkePenFe12Matches(0x01, caps, sizeof(caps), 2));
    assert(!UkePenFe12Matches(0x01, caps, sizeof(caps), 3));
    assert(UkePenFe11HapticType(0x1003, UKE_PEN_HAPTIC_DOUBLE_TAP) == 3);
    assert(UkePenFe11HapticType(0x1006, 0x14) == 1);
    assert(UkePenFe11HapticType(0x1007, 0x13) == 2);
    assert(UkePenFe11HapticType(0x100B, 0x11) == 4);
    std::puts("UKE_PEN_RADIO_TEST=PASS (17 assertions)");
}
