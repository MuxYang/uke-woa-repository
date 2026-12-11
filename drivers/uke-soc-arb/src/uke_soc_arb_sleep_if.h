// SPDX-License-Identifier: MIT
#pragma once

/* Buffered ULONG (0 = disarm, 1 = arm); kernel callers at PASSIVE_LEVEL. */
#define IOCTL_UKE_ARB_SET_SLEEP_EPOCH \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x840, METHOD_BUFFERED, FILE_READ_DATA)
