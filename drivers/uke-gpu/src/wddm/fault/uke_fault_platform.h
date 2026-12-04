/* SPDX-License-Identifier: MIT */
/* uke_fault_platform.h - Stage 7-C4: platform layer for Fault/TDR core. */
#ifndef UKE_FAULT_PLATFORM_H
#define UKE_FAULT_PLATFORM_H

#ifdef UKE_FAULT_HOST_TEST

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef UKE_PLATFORM_BASIC_TYPES
#define UKE_PLATFORM_BASIC_TYPES
typedef uint64_t uke_u64;
typedef uint32_t uke_u32;
typedef int32_t  uke_status;
typedef uint8_t  uke_u8;
#endif

#define UKE_STATUS_SUCCESS                0
#define UKE_STATUS_INVALID_PARAMETER      ((uke_status)0xC000000D)
#define UKE_STATUS_INVALID_STATE          ((uke_status)0xC0000184)
#define UKE_STATUS_HARDWARE_FAULT         ((uke_status)0xC0000185)
#define UKE_STATUS_TIMEOUT                ((uke_status)0xC00000B5)
#define UKE_STATUS_INSUFFICIENT_RESOURCES ((uke_status)0xC000009A)

#define UKE_FAULT_ZERO(p, s) memset((p), 0, (s))
#define UKE_FAULT_LOG(fmt, ...) do { printf("[UKEFAULT] " fmt "\n", __VA_ARGS__); } while (0)
#define UKE_FAULT_LOG0(fmt)     do { printf("[UKEFAULT] " fmt "\n"); } while (0)

#else

#include <ntddk.h>

#ifndef UKE_PLATFORM_BASIC_TYPES
#define UKE_PLATFORM_BASIC_TYPES
typedef ULONG64 uke_u64;
typedef ULONG   uke_u32;
typedef LONG64  uke_status;
typedef UCHAR   uke_u8;
#endif

#define UKE_STATUS_SUCCESS                ((uke_status)STATUS_SUCCESS)
#define UKE_STATUS_INVALID_PARAMETER      ((uke_status)STATUS_INVALID_PARAMETER)
#define UKE_STATUS_INVALID_STATE          ((uke_status)STATUS_INVALID_DEVICE_STATE)
#define UKE_STATUS_HARDWARE_FAULT         ((uke_status)STATUS_DEVICE_HARDWARE_ERROR)
#define UKE_STATUS_TIMEOUT                ((uke_status)STATUS_IO_TIMEOUT)
#define UKE_STATUS_INSUFFICIENT_RESOURCES ((uke_status)STATUS_INSUFFICIENT_RESOURCES)

#define UKE_FAULT_ZERO(p, s) RtlZeroMemory((p), (s))
#define UKE_FAULT_LOG(fmt, ...) DbgPrint("UKEFAULT: " fmt "\n", __VA_ARGS__)
#define UKE_FAULT_LOG0(fmt)     DbgPrint("UKEFAULT: " fmt "\n")

#endif
#endif /* UKE_FAULT_PLATFORM_H */
