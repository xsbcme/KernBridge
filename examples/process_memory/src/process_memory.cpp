#include <process_memory/process_memory.hpp>

#include <algorithm>
#include <limits>
#include <utility>

namespace kb::example {

namespace {

static_assert(sizeof(wchar_t) == 2, "the UTF-16LE helpers assume a 16-bit wchar_t");

constexpr uint32_t kMemCommit = 0x1000u;
constexpr uint32_t kPageGuard = 0x100u;
constexpr uint32_t kPageProtectionMask = 0xFFu;
constexpr size_t kMaxStringScanBytes = 16u * 1024u * 1024u;

bool IsReadableProtection(uint32_t protect) noexcept
{
    switch (protect & kPageProtectionMask) {
    case 0x02u:  // PAGE_READONLY
    case 0x04u:  // PAGE_READWRITE
    case 0x08u:  // PAGE_WRITECOPY
    case 0x20u:  // PAGE_EXECUTE_READ
    case 0x40u:  // PAGE_EXECUTE_READWRITE
    case 0x80u:  // PAGE_EXECUTE_WRITECOPY
        return true;
    default:
        return false;
    }
}

bool IsWritableProtection(uint32_t protect) noexcept
{
    switch (protect & kPageProtectionMask) {
    case 0x04u:  // PAGE_READWRITE
    case 0x08u:  // PAGE_WRITECOPY
    case 0x40u:  // PAGE_EXECUTE_READWRITE
    case 0x80u:  // PAGE_EXECUTE_WRITECOPY
        return true;
    default:
        return false;
    }
}

}  // namespace

const char* ErrorCodeName(ErrorCode code) noexcept
{
    switch (code) {
    case ErrorCode::Ok: return "ok";
    case ErrorCode::InvalidArgument: return "invalid_argument";
    case ErrorCode::NotOpen: return "not_open";
    case ErrorCode::ProcessNotFound: return "process_not_found";
    case ErrorCode::InvalidAddress: return "invalid_address";
    case ErrorCode::NotReadable: return "not_readable";
    case ErrorCode::NotWritable: return "not_writable";
    case ErrorCode::DriverError: return "driver_error";
    case ErrorCode::StringTooLong: return "string_too_long";
    case ErrorCode::EncodingError: return "encoding_error";
    }
    return "unknown";
}

ProcessMemory::ProcessMemory(std::shared_ptr<MemoryAccess> access)
    : access_(std::move(access))
{
}

Status ProcessMemory::Open(uint32_t pid)
{
    if (access_ == nullptr) {
        return Status::Failure(ErrorCode::InvalidArgument, "no memory backend");
    }
    if (pid == 0) {
        return Status::Failure(ErrorCode::InvalidArgument, "PID 0 has no user address space");
    }
    auto identity = access_->ProcessIdentity(pid);
    if (!identity.ok()) return identity.status;
    pid_ = pid;
    identity_ = identity.value;
    return Status::Success();
}

void ProcessMemory::Close() noexcept
{
    pid_ = 0;
    identity_ = KB_PROCESS_IDENTITY{};
}

Status ProcessMemory::RequireOpen() const
{
    if (!is_open() || access_ == nullptr) {
        return Status::Failure(ErrorCode::NotOpen, "no process is open");
    }
    return Status::Success();
}

AddressCheck ProcessMemory::CheckAddress(uint64_t address, size_t size, AccessMode mode) const
{
    AddressCheck report;
    report.mode = mode;
    report.address = address;
    report.size = size;

    if (!is_open() || access_ == nullptr) {
        report.code = ErrorCode::NotOpen;
        report.message = "no process is open";
        return report;
    }
    if (size == 0) {
        report.code = ErrorCode::InvalidArgument;
        report.message = "size must be non-zero";
        return report;
    }
    if (address == 0 || address >= KB_USER_VA_LIMIT ||
        static_cast<uint64_t>(size) - 1 > std::numeric_limits<uint64_t>::max() - address) {
        report.code = ErrorCode::InvalidAddress;
        report.message = "range is outside the target user address space or wraps";
        return report;
    }
    const uint64_t last = address + (static_cast<uint64_t>(size) - 1);
    if (last >= KB_USER_VA_LIMIT) {
        report.code = ErrorCode::InvalidAddress;
        report.message = "range crosses the end of the target user address space";
        return report;
    }

    bool first = true;
    uint64_t cursor = address;
    for (;;) {
        auto queried = access_->QueryRegion(pid_, cursor);
        if (!queried.ok()) {
            report.code = ErrorCode::InvalidAddress;
            report.message = queried.status.message;
            return report;
        }
        const KB_REGION_INFO& region = queried.value;
        if (region.region_size == 0 || region.base_address > cursor ||
            region.region_size > std::numeric_limits<uint64_t>::max() - region.base_address) {
            report.code = ErrorCode::InvalidAddress;
            report.message = "driver returned malformed region geometry";
            return report;
        }
        const uint64_t region_end = region.base_address + region.region_size;
        if (region_end <= cursor) {
            report.code = ErrorCode::InvalidAddress;
            report.message = "region does not advance past the query address";
            return report;
        }
        if (first) {
            report.region_base = region.base_address;
            report.region_size = region.region_size;
            report.state = region.state;
            report.protect = region.protect;
            report.type = region.type;
            first = false;
        }

        const bool guard = (region.protect & kPageGuard) != 0;
        if (region.state != kMemCommit || guard) {
            report.code = (mode == AccessMode::Read) ? ErrorCode::NotReadable
                                                     : ErrorCode::NotWritable;
            report.message = (region.state != kMemCommit)
                                 ? "memory is not committed at " + Hex(cursor)
                                 : "guard page at " + Hex(cursor);
            return report;
        }
        if (mode == AccessMode::Read && !IsReadableProtection(region.protect)) {
            report.code = ErrorCode::NotReadable;
            report.message = "protection " + Hex(region.protect) + " is not readable at " +
                             Hex(cursor);
            return report;
        }
        if (mode == AccessMode::Write && !IsWritableProtection(region.protect)) {
            report.code = ErrorCode::NotWritable;
            report.message = "protection " + Hex(region.protect) + " is not writable at " +
                             Hex(cursor);
            return report;
        }
        if (region_end > last) break;
        cursor = region_end;
    }

    report.valid = true;
    report.code = ErrorCode::Ok;
    return report;
}

Outcome<std::vector<uint8_t>> ProcessMemory::ReadBytes(uint64_t address, size_t size) const
{
    Status open = RequireOpen();
    if (!open.ok()) return Outcome<std::vector<uint8_t>>::Failure(std::move(open));
    if (size == 0) return Outcome<std::vector<uint8_t>>::Success({});

    const AddressCheck check = CheckAddress(address, size, AccessMode::Read);
    if (!check.valid) {
        return Outcome<std::vector<uint8_t>>::Failure(check.code, check.message);
    }
    std::vector<uint8_t> bytes(size);
    Status read = access_->Read(pid_, address, bytes.data(), size);
    if (!read.ok()) return Outcome<std::vector<uint8_t>>::Failure(std::move(read));
    return Outcome<std::vector<uint8_t>>::Success(std::move(bytes));
}

Status ProcessMemory::WriteBytes(uint64_t address, const void* data, size_t size) const
{
    Status open = RequireOpen();
    if (!open.ok()) return open;
    if (size == 0) return Status::Success();
    if (data == nullptr) {
        return Status::Failure(ErrorCode::InvalidArgument, "null write buffer");
    }
    const AddressCheck check = CheckAddress(address, size, AccessMode::Write);
    if (!check.valid) return Status::Failure(check.code, check.message);
    return access_->Write(pid_, address, data, size);
}

Outcome<std::string> ProcessMemory::ReadCString(uint64_t address, size_t max_bytes) const
{
    Status open = RequireOpen();
    if (!open.ok()) return Outcome<std::string>::Failure(std::move(open));
    if (max_bytes == 0 || max_bytes > kMaxStringScanBytes) {
        return Outcome<std::string>::Failure(
            ErrorCode::InvalidArgument,
            "max_bytes must be in 1.." + std::to_string(kMaxStringScanBytes));
    }

    std::string result;
    result.reserve(std::min<size_t>(max_bytes, 256));
    uint64_t cursor = address;
    size_t scanned = 0;
    while (scanned < max_bytes) {
        const AddressCheck check = CheckAddress(cursor, 1, AccessMode::Read);
        if (!check.valid) return Outcome<std::string>::Failure(check.code, check.message);
        const uint64_t region_end = check.region_base + check.region_size;
        const size_t span = static_cast<size_t>(std::min<uint64_t>(
            region_end - cursor, static_cast<uint64_t>(max_bytes - scanned)));
        auto chunk = ReadBytes(cursor, span);
        if (!chunk.ok()) return Outcome<std::string>::Failure(std::move(chunk.status));
        const auto* data = reinterpret_cast<const char*>(chunk.value.data());
        for (size_t i = 0; i < chunk.value.size(); ++i) {
            if (data[i] == '\0') {
                result.append(data, i);
                return Outcome<std::string>::Success(std::move(result));
            }
        }
        result.append(data, span);
        cursor += span;
        scanned += span;
    }
    return Outcome<std::string>::Failure(
        ErrorCode::StringTooLong,
        "no NUL terminator within " + std::to_string(max_bytes) + " bytes at " + Hex(address));
}

Outcome<std::wstring> ProcessMemory::ReadWString(uint64_t address, size_t max_characters) const
{
    Status open = RequireOpen();
    if (!open.ok()) return Outcome<std::wstring>::Failure(std::move(open));
    if ((address & 1u) != 0) {
        return Outcome<std::wstring>::Failure(ErrorCode::InvalidArgument,
                                               "UTF-16 address must be 2-byte aligned");
    }
    if (max_characters == 0 || max_characters > kMaxStringScanBytes / 2) {
        return Outcome<std::wstring>::Failure(
            ErrorCode::InvalidArgument,
            "max_characters must be in 1.." + std::to_string(kMaxStringScanBytes / 2));
    }

    const size_t max_bytes = max_characters * 2;
    std::wstring result;
    result.reserve(std::min<size_t>(max_characters, 128));
    uint64_t cursor = address;
    size_t scanned = 0;
    while (scanned < max_bytes) {
        const AddressCheck check = CheckAddress(cursor, 2, AccessMode::Read);
        if (!check.valid) return Outcome<std::wstring>::Failure(check.code, check.message);
        const uint64_t region_end = check.region_base + check.region_size;
        const uint64_t available = (region_end - cursor) & ~uint64_t{1};
        if (available < 2) {
            return Outcome<std::wstring>::Failure(
                ErrorCode::InvalidAddress, "region ends inside a UTF-16 code unit at " + Hex(cursor));
        }
        const size_t span = static_cast<size_t>(std::min<uint64_t>(
            available, static_cast<uint64_t>(max_bytes - scanned))) & ~size_t{1};
        auto chunk = ReadBytes(cursor, span);
        if (!chunk.ok()) return Outcome<std::wstring>::Failure(std::move(chunk.status));
        for (size_t i = 0; i < chunk.value.size(); i += 2) {
            const uint16_t unit = static_cast<uint16_t>(
                static_cast<uint16_t>(chunk.value[i]) |
                (static_cast<uint16_t>(chunk.value[i + 1]) << 8));
            if (unit == 0) return Outcome<std::wstring>::Success(std::move(result));
            result.push_back(static_cast<wchar_t>(unit));
        }
        cursor += span;
        scanned += span;
    }
    return Outcome<std::wstring>::Failure(
        ErrorCode::StringTooLong,
        "no UTF-16 NUL within " + std::to_string(max_characters) + " characters at " +
            Hex(address));
}

Status ProcessMemory::WriteCString(uint64_t address, std::string_view text,
                                   bool null_terminate) const
{
    if (text.find('\0') != std::string_view::npos) {
        return Status::Failure(ErrorCode::InvalidArgument, "text contains an embedded NUL");
    }
    std::vector<uint8_t> bytes;
    bytes.reserve(text.size() + (null_terminate ? 1u : 0u));
    bytes.insert(bytes.end(), reinterpret_cast<const uint8_t*>(text.data()),
                 reinterpret_cast<const uint8_t*>(text.data()) + text.size());
    if (null_terminate) bytes.push_back(0u);
    return WriteBytes(address, bytes.data(), bytes.size());
}

Status ProcessMemory::WriteWString(uint64_t address, std::wstring_view text,
                                   bool null_terminate) const
{
    if ((address & 1u) != 0) {
        return Status::Failure(ErrorCode::InvalidArgument,
                               "UTF-16 address must be 2-byte aligned");
    }
    if (text.find(L'\0') != std::wstring_view::npos) {
        return Status::Failure(ErrorCode::InvalidArgument, "text contains an embedded NUL");
    }
    std::vector<uint8_t> bytes;
    bytes.reserve((text.size() + (null_terminate ? 1u : 0u)) * 2u);
    for (wchar_t character : text) {
        const uint16_t unit = static_cast<uint16_t>(character);
        bytes.push_back(static_cast<uint8_t>(unit & 0xFFu));
        bytes.push_back(static_cast<uint8_t>((unit >> 8) & 0xFFu));
    }
    if (null_terminate) {
        bytes.push_back(0u);
        bytes.push_back(0u);
    }
    return WriteBytes(address, bytes.data(), bytes.size());
}

}  // namespace kb::example
