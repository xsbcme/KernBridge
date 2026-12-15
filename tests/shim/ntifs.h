/*
 * ntifs.h -- minimal user-mode shim for compiling the REAL kernel/src/dispatch.c
 * inside a unit test. Only the types dispatch.c and core.h touch are declared.
 *
 * This is a TEST shim, never linked into the driver. Its purpose is to remove
 * the "test re-implements the production switch" blind spot: test_dispatch_execute
 * #includes dispatch.c verbatim, so a change to the kernel switch changes the
 * test's behavior too. The protocol validator remains the shared inline in
 * protocol.h (same source the kernel compiles).
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

typedef long NTSTATUS;
/* core.h declares KbCoreCapabilities() as `unsigned long`; ULONG must match
   that exact type in MSVC or the two declarations become distinct overloads. */
typedef unsigned long ULONG;
typedef unsigned short USHORT;
typedef unsigned char UCHAR;
typedef UCHAR* PUCHAR;
typedef void* PVOID;
typedef void* HANDLE;
typedef int BOOLEAN;
typedef uint64_t UINT64;
/* dispatch.c casts wire p0..p3 through ULONG_PTR to HANDLE. */
typedef uintptr_t ULONG_PTR;
typedef uintptr_t UINT_PTR;
typedef intptr_t INT_PTR;

#define STATUS_SUCCESS              ((NTSTATUS)0x00000000L)
#define STATUS_DEVICE_NOT_READY     ((NTSTATUS)0xC0000001L)
#define STATUS_INVALID_PARAMETER    ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#define STATUS_BUFFER_TOO_SMALL     ((NTSTATUS)0xC0000023L)
#define STATUS_UNSUCCESSFUL         ((NTSTATUS)0xC0000001L)
#define NT_SUCCESS(Status)          (((NTSTATUS)(Status)) >= 0)

#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))

/* core.h embeds a KEVENT by value; dispatch.c only reads core->ready, so a
   trivial placeholder is enough to compile the struct layout. */
typedef struct KEVENT { void* unused; } KEVENT;
