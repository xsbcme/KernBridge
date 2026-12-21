#pragma once

#include <process_memory/types.hpp>
#include <kernbridge/protocol.h>

namespace kb::example {

/* Port between the typed facade and the OS/driver boundary. The production
   adapter is SdkMemoryAccess over KernBridgeClient; tests substitute an
   in-memory adapter without touching a driver. */
class MemoryAccess {
public:
    virtual ~MemoryAccess() = default;

    virtual Outcome<KB_PROCESS_IDENTITY> ProcessIdentity(uint32_t pid) const = 0;
    virtual Outcome<KB_REGION_INFO> QueryRegion(uint32_t pid, uint64_t address) const = 0;
    virtual Status Read(uint32_t pid, uint64_t address, void* out, size_t size) const = 0;
    virtual Status Write(uint32_t pid, uint64_t address, const void* in, size_t size) const = 0;
};

}  // namespace kb::example
