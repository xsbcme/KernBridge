#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace kb::example {

/* Small, exception-free result vocabulary shared by the backend adapter and
   the facade. Failures are values: callers never depend on errno or on an
   exception crossing the driver boundary. */
enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    NotOpen,
    ProcessNotFound,
    InvalidAddress,
    NotReadable,
    NotWritable,
    DriverError,
    StringTooLong,
    EncodingError,
};

const char* ErrorCodeName(ErrorCode code) noexcept;

inline std::string Hex(uint64_t value)
{
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string text = "0x";
    bool seen = false;
    for (int shift = 60; shift >= 0; shift -= 4) {
        const unsigned digit = static_cast<unsigned>((value >> shift) & 0xFu);
        if (digit != 0 || seen || shift == 0) {
            text.push_back(kDigits[digit]);
            seen = true;
        }
    }
    return text;
}

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    Status() = default;
    Status(ErrorCode c, std::string text) : code(c), message(std::move(text)) {}

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status Success() { return {}; }
    static Status Failure(ErrorCode code, std::string message)
    {
        return Status{code, std::move(message)};
    }
};

template <typename T>
struct Outcome {
    Status status;
    T value{};

    bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return ok(); }

    static Outcome Success(T result)
    {
        Outcome out;
        out.status = Status::Success();
        out.value = std::move(result);
        return out;
    }

    static Outcome Failure(Status failure)
    {
        Outcome out;
        out.status = std::move(failure);
        return out;
    }

    static Outcome Failure(ErrorCode code, std::string message)
    {
        return Failure(Status::Failure(code, std::move(message)));
    }
};

enum class AccessMode {
    Read,
    Write,
};

/* Address validation is deliberately more than "the copy did not fail":
   the caller gets the reason and the region metadata that made the decision. */
struct AddressCheck {
    bool valid = false;
    AccessMode mode = AccessMode::Read;
    uint64_t address = 0;
    size_t size = 0;
    uint64_t region_base = 0;
    uint64_t region_size = 0;
    uint32_t state = 0;
    uint32_t protect = 0;
    uint32_t type = 0;
    ErrorCode code = ErrorCode::InvalidAddress;
    std::string message;

    explicit operator bool() const noexcept { return valid; }
};

}  // namespace kb::example
