/* SPDX-License-Identifier: MIT */
#pragma once

/* Boot-lifetime kernel callback name. Argument 1 is the capture sequence;
 * argument 2 is the capture kind. Subscriptions are scoped to the pen D0 session. */
#define UKE_TOUCH_PEN_CAPTURE_CALLBACK L"\\Callback\\UkeTouchPenCaptureV1"
#define UKE_TOUCH_PEN_NOTIFY_INVALID 0U
#define UKE_TOUCH_PEN_NOTIFY_OTHER   1U
#define UKE_TOUCH_PEN_NOTIFY_HAND    2U

static inline unsigned int UkeTouchPenCaptureNotice(int valid, int hand)
{
    return valid ? (hand ? UKE_TOUCH_PEN_NOTIFY_HAND : UKE_TOUCH_PEN_NOTIFY_OTHER)
                 : UKE_TOUCH_PEN_NOTIFY_INVALID;
}

#include "../../common/include/uke/touch_pen_abi.h"
