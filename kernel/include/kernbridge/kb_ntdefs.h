/*
 * kb_ntdefs.h -- kernel APIs that WDK headers do not declare.
 *
 * Every function here was verified against the installed WDK's ntoskrnl.lib
 * export list (dumpbin /linkermember:1). Do not add a prototype for a routine
 * that is merely "known to exist" -- a previous revision declared
 * PsGetNextProcessThread / PsSuspendThread / NtCreateThreadEx, none of which
 * are exported. They linked only when unresolved calls were later replaced;
 * a runtime MmGetSystemRoutineAddress lookup for them would always return NULL.
 */
#pragma once
#include <ntifs.h>

/* Section object type, needed to turn a section handle into a PSECTION for
   MmMapViewInSystemSpace. Exported by ntoskrnl (dumpbin /linkermember:1 shows
   MmSectionObjectType + __imp_ symbol) but not declared in the km headers. */
extern POBJECT_TYPE MmSectionObjectType;

/* Copies between two processes; declared in older DDKs, omitted in WDK 10 km. */
NTSTATUS MmCopyVirtualMemory(
    PEPROCESS SourceProcess, PVOID SourceAddress,
    PEPROCESS TargetProcess, PVOID TargetAddress,
    SIZE_T BufferSize, KPROCESSOR_MODE PreviousMode,
    PSIZE_T ReturnSize);

/* Virtual memory operations in an attached process context. */
NTSTATUS ZwProtectVirtualMemory(
    HANDLE ProcessHandle, PVOID* BaseAddress, PSIZE_T RegionSize,
    ULONG Protect, PULONG OldProtect);

/* EPROCESS -> PEB. Undocumented but stable since Win7 x64. */
PVOID PsGetProcessPeb(PEPROCESS Process);

/* Identity queries: verified in the WDK 26100 ntoskrnl import library. */
HANDLE PsGetProcessInheritedFromUniqueProcessId(PEPROCESS Process);
ULONG PsGetProcessSessionId(PEPROCESS Process);
PUCHAR PsGetProcessImageFileName(PEPROCESS Process);
PVOID PsGetProcessSectionBaseAddress(PEPROCESS Process);

/* Access masks used by ObOpenObjectByPointer. wdm.h defines only a subset of
   the user-mode process/thread access constants, so define the missing ones. */
#define KB_PROCESS_QUERY_INFORMATION  (0x0400)
#define KB_PROCESS_CREATE_THREAD      (0x0002)
#define KB_PROCESS_VM_OPERATION       (0x0008)
#define KB_PROCESS_VM_READ            (0x0010)
#define KB_PROCESS_VM_WRITE           (0x0020)
#define KB_THREAD_QUERY_INFORMATION   (0x0400)
#define KB_THREAD_SET_INFORMATION     (0x0020)

/* THREAD_BASIC_INFORMATION is a user-mode definition, re-declared here with a
   stable layout for ZwQueryInformationThread(ThreadBasicInformation). */
typedef struct KB_THREAD_BASIC_INFORMATION {
    LONG    ExitStatus;
    PVOID   TebBaseAddress;
    CLIENT_ID ClientId;
    ULONG_PTR AffinityMask;
    LONG    Priority;
    LONG    BasePriority;
} KB_THREAD_BASIC_INFORMATION;

NTSTATUS ZwQueryInformationThread(
    HANDLE ThreadHandle, ULONG ThreadInformationClass,
    PVOID ThreadInformation, ULONG ThreadInformationLength,
    PULONG ReturnLength);

/* Exported by ntoskrnl but not declared in the WDK km headers. */
NTSTATUS ZwGetNextThread(
    HANDLE ProcessHandle, HANDLE ThreadHandle,
    ACCESS_MASK DesiredAccess, ULONG HandleAttributes, ULONG Flags,
    PHANDLE NewThreadHandle);

NTSTATUS PsGetContextThread(PETHREAD Thread, PCONTEXT Context, KPROCESSOR_MODE Mode);

/* Process-wide suspend/resume. Exported on all x64 Windows 10/11 and take a
   PEPROCESS directly (no handle, no ThreadInformationClass). Per-thread
   suspend has no exported primitive: KeSuspendThread / PsSuspendThread /
   ZwSuspendThread are all absent from ntoskrnl's export table, and
   ZwSetInformationThread(ThreadSuspendCount=35) returns STATUS_INVALID_INFO_CLASS
   on Win10 19045. Process-level suspend is the stable fallback for the
   thread suspend and context-capture primitives. */
VOID PsSuspendProcess(PEPROCESS Process);
VOID PsResumeProcess(PEPROCESS Process);

NTSTATUS PsSetContextThread(PETHREAD Thread, PCONTEXT Context, KPROCESSOR_MODE Mode);

NTSTATUS RtlCreateUserThread(
    HANDLE ProcessHandle, PSECURITY_DESCRIPTOR SecurityDescriptor OPTIONAL,
    BOOLEAN CreateSuspended, ULONG StackZeroBits,
    PULONG StackReserved, PULONG StackCommit,
    PVOID StartAddress, PVOID StartParameter,
    PHANDLE ThreadHandle, PCLIENT_ID ClientID OPTIONAL);
