#pragma once

#include <process_memory/memory_access.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace kb::example {

/* Facade for one target process. Public operations speak in values, byte
   ranges and strings; address validation and the backend port stay hidden.
   Instances are move-only and not synchronized: use one per thread. */
class ProcessMemory final {
public:
    explicit ProcessMemory(std::shared_ptr<MemoryAccess> access);

    Status Open(uint32_t pid);
    void Close() noexcept;
    bool is_open() const noexcept { return pid_ != 0; }
    uint32_t pid() const noexcept { return pid_; }
    const KB_PROCESS_IDENTITY& identity() const noexcept { return identity_; }

    /* Checks every region overlapped by [address, address + size). A valid
       range must be committed, readable (and writable for AccessMode::Write),
       non-guard, and inside the target's user address space. */
    AddressCheck CheckAddress(uint64_t address, size_t size, AccessMode mode) const;

    Outcome<std::vector<uint8_t>> ReadBytes(uint64_t address, size_t size) const;
    Status WriteBytes(uint64_t address, const void* data, size_t size) const;

    /* Native little-endian layout of the target. Works for every fixed-width
       integer and for IEEE-754 float/double; bool is excluded because its
       size and representation are not a stable wire contract. */
    template <typename T>
    Outcome<T> ReadValue(uint64_t address) const
    {
        static_assert(std::is_arithmetic<T>::value && !std::is_same<T, bool>::value,
                      "ReadValue supports arithmetic types except bool");
        auto bytes = ReadBytes(address, sizeof(T));
        if (!bytes.ok()) return Outcome<T>::Failure(std::move(bytes.status));
        T value{};
        std::memcpy(&value, bytes.value.data(), sizeof(T));
        return Outcome<T>::Success(value);
    }

    template <typename T>
    Status WriteValue(uint64_t address, T value) const
    {
        static_assert(std::is_arithmetic<T>::value && !std::is_same<T, bool>::value,
                      "WriteValue supports arithmetic types except bool");
        return WriteBytes(address, &value, sizeof(T));
    }

    /* Narrow (single-byte/ANSI/UTF-8 bytes) and UTF-16LE NUL-terminated
       strings. Scanning stops at the first NUL and never reads past it. */
    Outcome<std::string> ReadCString(uint64_t address, size_t max_bytes = 4096) const;
    Outcome<std::wstring> ReadWString(uint64_t address, size_t max_characters = 2048) const;
    Status WriteCString(uint64_t address, std::string_view text,
                        bool null_terminate = true) const;
    Status WriteWString(uint64_t address, std::wstring_view text,
                        bool null_terminate = true) const;

private:
    Status RequireOpen() const;

    std::shared_ptr<MemoryAccess> access_;
    uint32_t pid_ = 0;
    KB_PROCESS_IDENTITY identity_{};
};

}  // namespace kb::example
