#pragma once

#include <process_memory/memory_access.hpp>
#include <kernbridge/client.hpp>

namespace kb::example {

/* Adapter: maps the example's narrow memory vocabulary onto the public
   KernBridgeClient facade. No raw IOCTL, shared-memory layout or wire header
   is visible above this boundary. */
class SdkMemoryAccess final : public MemoryAccess {
public:
    explicit SdkMemoryAccess(KernBridgeClient& client) : client_(client) {}

    Outcome<KB_PROCESS_IDENTITY> ProcessIdentity(uint32_t pid) const override;
    Outcome<KB_REGION_INFO> QueryRegion(uint32_t pid, uint64_t address) const override;
    Status Read(uint32_t pid, uint64_t address, void* out, size_t size) const override;
    Status Write(uint32_t pid, uint64_t address, const void* in, size_t size) const override;

private:
    KernBridgeClient& client_;
};

}  // namespace kb::example
