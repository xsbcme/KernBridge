#include <process_memory/sdk_memory_access.hpp>

#include <algorithm>
#include <string>

namespace kb::example {

Outcome<KB_PROCESS_IDENTITY> SdkMemoryAccess::ProcessIdentity(uint32_t pid) const
{
    KB_PROCESS_IDENTITY identity{};
    std::string error;
    if (!client_.ProcessIdentity(pid, &identity, &error)) {
        return Outcome<KB_PROCESS_IDENTITY>::Failure(
            ErrorCode::ProcessNotFound,
            "PID " + std::to_string(pid) + ": " + error);
    }
    return Outcome<KB_PROCESS_IDENTITY>::Success(identity);
}

Outcome<KB_REGION_INFO> SdkMemoryAccess::QueryRegion(uint32_t pid, uint64_t address) const
{
    KB_REGION_INFO region{};
    std::string error;
    if (!client_.QueryRegion(pid, address, &region, &error)) {
        return Outcome<KB_REGION_INFO>::Failure(
            ErrorCode::InvalidAddress,
            "region query at " + Hex(address) + ": " + error);
    }
    return Outcome<KB_REGION_INFO>::Success(region);
}

Status SdkMemoryAccess::Read(uint32_t pid, uint64_t address, void* out, size_t size) const
{
    std::string error;
    if (!client_.ReadMemory(pid, address, out, size, &error)) {
        return Status::Failure(ErrorCode::DriverError,
                               "read at " + Hex(address) + ": " + error);
    }
    return Status::Success();
}

Status SdkMemoryAccess::Write(uint32_t pid, uint64_t address, const void* in, size_t size) const
{
    if (in == nullptr && size != 0) {
        return Status::Failure(ErrorCode::InvalidArgument, "null write buffer");
    }
    const auto* source = static_cast<const unsigned char*>(in);
    size_t done = 0;
    while (done < size) {
        /* One wire request carries at most one data region. The SDK chunks
           reads itself; writes are split here so the facade stays unlimited. */
        const size_t chunk = std::min(size - done, static_cast<size_t>(KB_MAX_DATA_SIZE));
        std::string error;
        if (!client_.WriteMemory(pid, address + done, source + done, chunk, &error)) {
            return Status::Failure(ErrorCode::DriverError,
                                   "write at " + Hex(address + done) + ": " + error);
        }
        done += chunk;
    }
    return Status::Success();
}

}  // namespace kb::example
