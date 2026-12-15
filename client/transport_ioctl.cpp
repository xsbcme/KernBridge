/*
 * transport_ioctl.cpp -- IOCTL transport for the service facade.
 *
 * One DeviceIoControl carries KB_HEADER[72] followed by wire data. The kernel
 * dispatch writes the reply into the same buffer.
 */
#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <vector>
#include <kernbridge/transport.hpp>

namespace kernbridge {
namespace {

constexpr DWORD kIoctlCall =
    (FILE_DEVICE_UNKNOWN << 16) | (0x0003 << 14) | (0x802 << 2) | METHOD_BUFFERED;
// (FILE_READ_ACCESS | FILE_WRITE_ACCESS) == 3 -> shifted 0x0003

class IoctlTransport final : public Transport {
public:
    TransportKind kind() const override { return TransportKind::Ioctl; }

    bool Connect(std::string* error) override {
        device_ = CreateFileW(L"\\\\.\\KernBridge", GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (device_ == INVALID_HANDLE_VALUE) {
            if (error) *error = "CreateFileW(\\\\.\\KernBridge) failed";
            return false;
        }
        return true;
    }

    void Close() noexcept override {
        if (device_ != INVALID_HANDLE_VALUE) {
            CloseHandle(device_);
            device_ = INVALID_HANDLE_VALUE;
        }
    }

    bool Call(const KB_HEADER& request, void* data, size_t capacity,
              KB_HEADER* reply, size_t* bytes_written,
              std::string* error) override {
        if (device_ == INVALID_HANDLE_VALUE || reply == nullptr) {
            if (error) *error = "transport not connected";
            return false;
        }
        /* The driver validates against the buffer it was given; anything past
           the section size cannot be a valid request anyway, and the DWORD
           cast below would wrap. */
        if (capacity > KB_MAX_DATA_SIZE) {
            if (error) *error = "data exceeds IOCTL buffer limit";
            return false;
        }
        // Build one contiguous buffer: [KB_HEADER][wire data].
        const size_t total = sizeof(KB_HEADER) + capacity;
        std::vector<unsigned char> buffer(total, 0);
        std::memcpy(buffer.data(), &request, sizeof(KB_HEADER));
        if (capacity != 0 && data != nullptr) {
            std::memcpy(buffer.data() + sizeof(KB_HEADER), data, capacity);
        }

        DWORD returned = 0;
        BOOL ok = DeviceIoControl(device_, kIoctlCall,
                                  buffer.data(), static_cast<DWORD>(total),
                                  buffer.data(), static_cast<DWORD>(total),
                                  &returned, nullptr);
        if (!ok) {
            /* The facade completes every well-formed call with STATUS_SUCCESS
               and carries the command status in the header, so this path only
               means a transport-level failure (driver not present, IRP
               rejected, handle closed). */
            if (error) {
                *error = "DeviceIoControl(IOCTL_KERNBRIDGE_CALL) failed (win32 " +
                         std::to_string(GetLastError()) + ")";
            }
            return false;
        }
        if (returned < sizeof(KB_HEADER)) {
            if (error) *error = "short IOCTL reply";
            return false;
        }
        std::memcpy(reply, buffer.data(), sizeof(KB_HEADER));
        if (bytes_written != nullptr) {
            *bytes_written = returned - sizeof(KB_HEADER);
        }
        if (capacity != 0 && data != nullptr) {
            const size_t got = static_cast<size_t>(returned) - sizeof(KB_HEADER);
            if (reply->out_size > capacity || got > capacity) {
                if (error) *error = "reply exceeds caller buffer";
                return false;
            }
            std::memcpy(data, buffer.data() + sizeof(KB_HEADER), reply->out_size);
        }
        return reply->status >= 0;
    }

private:
    HANDLE device_ = INVALID_HANDLE_VALUE;
};

}  // namespace

std::unique_ptr<Transport> MakeIoctlTransport() {
    return std::make_unique<IoctlTransport>();
}

}  // namespace kernbridge
