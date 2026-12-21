/*
 * cfg.cpp -- user-mode Control Flow Guard target registration.
 *
 * CFG metadata is owned by the Windows memory manager. Keep registration in
 * user mode and use the documented API instead of adding a driver primitive
 * that attempts to rewrite the CFG bitmap or page tables.
 */
#include <kernbridge/client.hpp>

#include <limits>
#include <vector>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <Windows.h>
#include <memoryapi.h>
#endif

bool KernBridgeClient::RegisterValidCallTargets(
    uint32_t pid, uint64_t region_base, size_t region_size,
    const uint64_t* offsets, size_t count, std::string* error) const {
#ifndef _WIN32
    (void)pid;
    (void)region_base;
    (void)region_size;
    (void)offsets;
    (void)count;
    if (error) *error = "CFG target registration is Windows-only";
    return false;
#else
    if (pid == 0 || region_base == 0 || region_size == 0 ||
        offsets == nullptr || count == 0) {
        if (error) *error = "invalid CFG target registration arguments";
        return false;
    }
    if (region_base % 0x1000ull != 0 ||
        region_base > (std::numeric_limits<uintptr_t>::max)() ||
        region_size > (std::numeric_limits<SIZE_T>::max)() ||
        count > (std::numeric_limits<ULONG>::max)()) {
        if (error) *error = "CFG target registration geometry is not representable";
        return false;
    }

    std::vector<CFG_CALL_TARGET_INFO> targets;
    targets.reserve(count);
    uint64_t previous = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint64_t offset = offsets[i];
        if ((offset & 0x0Full) != 0 || offset >= region_size ||
            (i != 0 && offset <= previous)) {
            if (error) *error = "CFG target offsets must be aligned, in range, and sorted";
            return false;
        }
        CFG_CALL_TARGET_INFO target{};
        target.Offset = static_cast<ULONG_PTR>(offset);
        target.Flags = CFG_CALL_TARGET_VALID;
        targets.push_back(target);
        previous = offset;
    }

    HANDLE process = OpenProcess(PROCESS_VM_OPERATION, FALSE, pid);
    if (process == nullptr) {
        if (error) *error = "OpenProcess for CFG registration failed (win32 " +
                            std::to_string(GetLastError()) + ")";
        return false;
    }

    const BOOL ok = SetProcessValidCallTargets(
        process, reinterpret_cast<PVOID>(static_cast<ULONG_PTR>(region_base)),
        static_cast<SIZE_T>(region_size), static_cast<ULONG>(targets.size()),
        targets.data());
    const DWORD last_error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(process);

    if (!ok) {
        if (error) *error = "SetProcessValidCallTargets failed (win32 " +
                            std::to_string(last_error) + ")";
        return false;
    }
    return true;
#endif
}
