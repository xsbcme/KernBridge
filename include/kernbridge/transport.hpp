#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <kernbridge/protocol.h>

namespace kernbridge {

enum class TransportKind { Ioctl, Section };

struct CallResult {
    int32_t status = 0;   // wired NTSTATUS, negative on failure
    uint32_t out_size = 0;
};

// Transport is injected into KernBridgeClient. Both backends carry the same
// 72-byte header, so the facade and all primitives are transport-agnostic.
class Transport {
public:
    virtual ~Transport() = default;
    virtual TransportKind kind() const = 0;
    virtual bool Connect(std::string* error) = 0;
    virtual void Close() noexcept = 0;
    virtual bool Call(const KB_HEADER& request, void* data, size_t capacity,
                      KB_HEADER* reply, size_t* bytes_written,
                      std::string* error) = 0;
};

std::unique_ptr<Transport> MakeIoctlTransport();
/* timeout_ms is the per-call reply budget. A call that times out leaves the
   shared header owned by the worker, so the transport marks itself
   desynchronised and refuses further calls instead of reading a stale reply
   from the next request's buffer. */
std::unique_ptr<Transport> MakeSectionTransport(
    const wchar_t* section_tag = nullptr,
    const wchar_t* request_tag = nullptr,
    const wchar_t* response_tag = nullptr,
    uint32_t timeout_ms = 5000);

}  // namespace kernbridge
