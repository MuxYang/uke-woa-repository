/* SPDX-License-Identifier: MIT */
/*
 * uke_va_platform.h - Stage 7-B: platform abstraction for the GPU VA module.
 *
 * The same uke_va.c is compiled:
 *   - for ARM64 Windows kernel (WDK, UKE_VA_HOST_TEST not defined)
 *   - for host unit tests (MSVC x64, UKE_VA_HOST_TEST defined)
 */
#ifndef UKE_VA_PLATFORM_H
#define UKE_VA_PLATFORM_H

#ifdef UKE_VA_HOST_TEST

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef UKE_PLATFORM_BASIC_TYPES
#define UKE_PLATFORM_BASIC_TYPES
typedef uint64_t uke_u64;
typedef uint32_t uke_u32;
typedef int32_t  uke_status;
typedef uint8_t  uke_u8;
#endif /* UKE_PLATFORM_BASIC_TYPES */

#define UKE_STATUS_SUCCESS                0
#define UKE_STATUS_INVALID_PARAMETER      ((uke_status)0xC000000D)
#define UKE_STATUS_CONFLICTING_ADDRESSES  ((uke_status)0xC0000018)
#define UKE_STATUS_INSUFFICIENT_RESOURCES ((uke_status)0xC000009A)
#define UKE_STATUS_NOT_MAPPED             ((uke_status)0xC0000142)
#define UKE_STATUS_BUFFER_TOO_SMALL       ((uke_status)0xC0000023)
#define UKE_STATUS_UNSUCCESSFUL           ((uke_status)0xC0000001)
#define UKE_STATUS_NOT_IMPLEMENTED        ((uke_status)0xC0000002)

#define UKE_VA_ZERO(p, s) memset((p), 0, (s))
#define UKE_VA_LOG(fmt, ...) do { printf("[UKEVA] " fmt "\n", __VA_ARGS__); } while (0)
#define UKE_VA_LOG0(fmt)     do { printf("[UKEVA] " fmt "\n"); } while (0)
#define UKE_VA_LOGS(msg)     do { printf("[UKEVA] %s\n", (msg)); } while (0)

/* Host tests are single-threaded: locking is a no-op. */
typedef int UKE_VA_LOCK;
typedef int UKE_VA_LOCK_IRQL;
#define UKE_VA_LOCK_INIT(l)          do { *(l) = 0; } while (0)
#define UKE_VA_LOCK_ACQUIRE(l, irql) do { *(irql) = 0; (void)(l); } while (0)
#define UKE_VA_LOCK_RELEASE(l, irql) do { (void)(l); (void)(irql); } while (0)

#else /* Windows kernel build */

#include <ntddk.h>

#ifndef UKE_PLATFORM_BASIC_TYPES
#define UKE_PLATFORM_BASIC_TYPES
typedef ULONG64 uke_u64;
typedef ULONG   uke_u32;
typedef ULONG64 uke_status;
typedef UCHAR   uke_u8;
#endif /* UKE_PLATFORM_BASIC_TYPES */

#define UKE_STATUS_SUCCESS                ((uke_status)STATUS_SUCCESS)
#define UKE_STATUS_INVALID_PARAMETER      ((uke_status)STATUS_INVALID_PARAMETER)
#define UKE_STATUS_CONFLICTING_ADDRESSES  ((uke_status)STATUS_CONFLICTING_ADDRESSES)
#define UKE_STATUS_INSUFFICIENT_RESOURCES ((uke_status)STATUS_INSUFFICIENT_RESOURCES)
#define UKE_STATUS_NOT_MAPPED             ((uke_status)STATUS_NOT_FOUND)
#define UKE_STATUS_BUFFER_TOO_SMALL       ((uke_status)STATUS_BUFFER_TOO_SMALL)
#define UKE_STATUS_UNSUCCESSFUL           ((uke_status)STATUS_UNSUCCESSFUL)
#define UKE_STATUS_NOT_IMPLEMENTED        ((uke_status)STATUS_NOT_IMPLEMENTED)

#define UKE_VA_ZERO(p, s)    RtlZeroMemory((p), (s))
#define UKE_VA_LOG(fmt, ...) DbgPrint("UKEVA: " fmt "\n", __VA_ARGS__)
#define UKE_VA_LOG0(fmt)     DbgPrint("UKEVA: " fmt "\n")
#define UKE_VA_LOGS(msg)     DbgPrint("UKEVA: %s\n", (msg))

typedef KSPIN_LOCK UKE_VA_LOCK;
typedef KIRQL      UKE_VA_LOCK_IRQL;
#define UKE_VA_LOCK_INIT(l)          KeInitializeSpinLock(l)
#define UKE_VA_LOCK_ACQUIRE(l, irql) KeAcquireSpinLock((l), (irql))
#define UKE_VA_LOCK_RELEASE(l, irql) KeReleaseSpinLock((l), *(irql))

#endif /* UKE_VA_HOST_TEST */

#endif /* UKE_VA_PLATFORM_H */
