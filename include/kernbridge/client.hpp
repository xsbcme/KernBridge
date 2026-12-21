#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <kernbridge/protocol.h>
#include <kernbridge/transport.hpp>

class KernBridgeClient final {
public:
    explicit KernBridgeClient(std::unique_ptr<kernbridge::Transport> transport);
    ~KernBridgeClient();

    KernBridgeClient(const KernBridgeClient&) = delete;
    KernBridgeClient& operator=(const KernBridgeClient&) = delete;
    KernBridgeClient(KernBridgeClient&&) noexcept;
    KernBridgeClient& operator=(KernBridgeClient&&) noexcept;

    bool Connect(std::string* error = nullptr);
    void Disconnect() noexcept;
    kernbridge::TransportKind transport_kind() const;

    /* Typed primitives -- no generic Call(cmd, buffer) on the public facade. */
    bool GetVersion(KERNBRIDGE_VERSION_INFO* info, std::string* error = nullptr) const;
    bool Ping(uint32_t nonce, KERNBRIDGE_PING* reply, std::string* error = nullptr) const;
    /* Read any readable virtual address of any live process. User ranges use
       a direct EPROCESS copy (no handle access check, no protection filter);
       kernel ranges use the page-table-validated kernel read. The call is not
       capped at one data region: larger buffers are chunked automatically.
       The full request must be readable; a short copy fails the call. */
    bool ReadMemory(uint32_t pid, uint64_t address, void* out, size_t size,
                    std::string* error = nullptr) const;
    bool WriteMemory(uint32_t pid, uint64_t address, const void* in, size_t size,
                     std::string* error = nullptr) const;
    bool QueryRegion(uint32_t pid, uint64_t address, KB_REGION_INFO* info,
                     std::string* error = nullptr) const;
    bool ProtectMemory(uint32_t pid, uint64_t address, size_t size,
                       uint32_t new_protect, uint32_t* old_protect,
                       std::string* error = nullptr) const;
    bool AllocMemory(uint32_t pid, size_t size, uint32_t protect,
                     uint64_t* base, std::string* error = nullptr) const;
    bool FreeMemory(uint32_t pid, uint64_t address, size_t size,
                    std::string* error = nullptr) const;
    bool ProcInfo(uint32_t pid, KB_PROC_INFO* info, std::string* error = nullptr) const;
    bool ProcessIdentity(uint32_t pid, KB_PROCESS_IDENTITY* info,
                         std::string* error = nullptr) const;
    /* Kernel walks MEM_IMAGE VAD regions; entry_point is 0 because VAD
       carries no PE header data. No alternate module-enumeration path. */
    bool ModuleEnum(uint32_t pid, KB_MODULE_ENTRY* modules, size_t capacity,
                    size_t* count, std::string* error = nullptr) const;
    bool ThreadEnum(uint32_t pid, KB_THREAD_ENTRY* threads, size_t capacity,
                    size_t* count, std::string* error = nullptr) const;
    /* One page per call. Start with cursor=0; next_cursor=0 marks completion.
       Regions include free/reserved/committed ranges; this is a live walk. */
    bool RegionEnum(uint32_t pid, uint64_t cursor, KB_REGION_INFO* regions,
                    size_t capacity, size_t* count, uint64_t* next_cursor,
                    std::string* error = nullptr) const;
    bool ThreadInfo(uint32_t pid, uint32_t tid, KB_THREAD_INFO* info,
                    std::string* error = nullptr) const;
    bool GetContext(uint32_t pid, uint32_t tid, KB_CONTEXT_VIEW* view,
                    std::string* error = nullptr) const;
    /* Driver-level hijack primitives. SetContext overlays the integer/control
       registers of a thread (XMM/FPU preserved). StashContext writes the full
       kernel-captured CONTEXT into a user VA of the target, for NtContinue. */
    bool SetContext(uint32_t pid, uint32_t tid, const KB_CONTEXT_VIEW* view,
                    std::string* error = nullptr) const;
    bool StashContext(uint32_t pid, uint32_t tid, uint64_t user_va,
                      std::string* error = nullptr) const;
    bool SuspendThread(uint32_t pid, uint32_t tid, std::string* error = nullptr) const;
    bool ResumeThread(uint32_t pid, uint32_t tid, std::string* error = nullptr) const;
    bool CreateThread(uint32_t pid, uint64_t start, uint64_t arg,
                      uint32_t flags, uint32_t* tid, std::string* error = nullptr) const;
    /* Register indirect-call targets through the Windows CFG API. This is a
       user-mode operation and does not add a wire command or modify the CFG
       bitmap from the driver. Offsets must be 16-byte aligned, strictly
       increasing, and relative to an executable region in the target. */
    bool RegisterValidCallTargets(uint32_t pid, uint64_t region_base,
                                  size_t region_size, const uint64_t* offsets,
                                  size_t count, std::string* error = nullptr) const;

    /* Unrestricted kernel access (requires KB_CAP_KERNEL_RW / KB_CAP_CALL).
       No pid: the address is an absolute VA in the current kernel address
       space. These commands do not attach to an arbitrary target process;
       use ReadMemory/WriteMemory for a target user process. */
    bool KernelRead(uint64_t address, void* out, size_t size,
                    std::string* error = nullptr) const;
    bool KernelWrite(uint64_t address, const void* in, size_t size,
                     std::string* error = nullptr) const;
    /* args == nullptr means "call with zero arguments". argc must be <= 8.
       exception_code != 0 means the target faulted; the call itself still
       succeeded and return_value is zero in that case. */
    bool CallKernel(uint64_t target, const uint64_t* args, size_t argc,
                    uint64_t* return_value, int32_t* exception_code,
                    std::string* error = nullptr) const;

    bool Stop(std::string* error = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
