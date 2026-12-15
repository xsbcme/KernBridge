/*
 * transport_section.cpp -- shared-memory transport for the kdmapper facade.
 *
 * Protocol: write KB_HEADER with status=KB_STATUS_PENDING, signal request
 * event, wait response event, read header.status / out_size back.
 * The kernel worker owns the data region after the request event is signalled.
 *
 * Timeout policy: the header and data region are one shared buffer with no
 * request id, so a reply that arrives after the client gave up cannot be told
 * apart from the next request's reply. Once a call times out the transport is
 * poisoned; the caller must Close() and reconnect, which also re-syncs the
 * events. Returning stale data would be worse than failing.
 */
#include <Windows.h>
#include <cstring>
#include <string>
#include <kernbridge/discovery.hpp>
#include <kernbridge/transport.hpp>

namespace kernbridge {
namespace {

class SectionTransport final : public Transport {
public:
    SectionTransport(const wchar_t* section_tag,
                     const wchar_t* request_tag,
                     const wchar_t* response_tag,
                     uint32_t timeout_ms)
        : section_tag_(section_tag ? section_tag : L""),
          request_tag_(request_tag ? request_tag : L""),
          response_tag_(response_tag ? response_tag : L""),
          timeout_ms_(timeout_ms ? timeout_ms : 5000) {}

    TransportKind kind() const override { return TransportKind::Section; }

    bool Connect(std::string* error) override {
        Close();
        desynced_ = false;
        /* No explicit tag: discover the live kernel session by probing Ping.
           Explicit tags (tests, pinned deployments) skip discovery. */
        if (section_tag_.empty()) {
            SessionTags live;
            if (!DiscoverLiveSession(&live, error)) return false;
            section_tag_ = live.section;
            request_tag_ = live.request;
            response_tag_ = live.response;
        }
        section_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, section_tag_.c_str());
        if (section_ == nullptr) {
            if (error) *error = "OpenFileMapping failed";
            return false;
        }
        view_ = MapViewOfFile(section_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (view_ == nullptr) {
            if (error) *error = "MapViewOfFile failed";
            Close();
            return false;
        }
        /* The client resets the response event before each call, so it needs
           EVENT_MODIFY_STATE there too.  SYNCHRONIZE alone makes ResetEvent
           fail with ERROR_ACCESS_DENIED, leaving the event permanently
           signalled and causing the next Call to read a stale reply. */
        request_event_ = OpenEventW(EVENT_MODIFY_STATE, FALSE, request_tag_.c_str());
        response_event_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
                                     response_tag_.c_str());
        if (request_event_ == nullptr || response_event_ == nullptr) {
            if (error) *error = "OpenEvent failed";
            Close();
            return false;
        }
        header_ = static_cast<KB_HEADER*>(view_);
        data_ = static_cast<unsigned char*>(view_) + KB_DATA_OFFSET;
        return true;
    }

    void Close() noexcept override {
        if (response_event_ != nullptr) { CloseHandle(response_event_); response_event_ = nullptr; }
        if (request_event_ != nullptr) { CloseHandle(request_event_); request_event_ = nullptr; }
        if (view_ != nullptr) { UnmapViewOfFile(view_); view_ = nullptr; }
        if (section_ != nullptr) { CloseHandle(section_); section_ = nullptr; }
        header_ = nullptr;
        data_ = nullptr;
    }

    bool Call(const KB_HEADER& request, void* data, size_t capacity,
              KB_HEADER* reply, size_t* bytes_written,
              std::string* error) override {
        if (header_ == nullptr || reply == nullptr) {
            if (error) *error = "transport not connected";
            return false;
        }
        if (desynced_) {
            /* A late reply may still be in flight; reconnecting is the only
               correct recovery. See the file header. */
            if (error) *error = "transport desynchronised after timeout; reconnect";
            return false;
        }
        if (capacity > KB_MAX_DATA_SIZE) {
            if (error) *error = "data exceeds section capacity";
            return false;
        }
        // Copy request into shared header, mark pending last (release semantics).
        std::memcpy(header_, &request, sizeof(KB_HEADER));
        header_->status = KB_STATUS_PENDING;
        if (capacity != 0 && data != nullptr) {
            std::memcpy(data_, data, capacity);
        }
        if (!ResetEvent(response_event_)) {
            if (error) *error = "ResetEvent(response) failed";
            return false;
        }
        if (!SetEvent(request_event_)) {
            if (error) *error = "SetEvent(request) failed";
            return false;
        }

        DWORD wait = WaitForSingleObject(response_event_, timeout_ms_);
        if (wait != WAIT_OBJECT_0) {
            /* The worker still owns the header; do not read it back. */
            desynced_ = true;
            if (error) *error = "worker response timeout";
            return false;
        }
        std::memcpy(reply, header_, sizeof(KB_HEADER));
        if (bytes_written != nullptr) {
            *bytes_written = reply->out_size;
        }
        if (capacity != 0 && data != nullptr) {
            if (reply->out_size > capacity) {
                /* Never hand back a truncated reply as if it were complete. */
                if (error) *error = "reply exceeds caller buffer";
                return false;
            }
            std::memcpy(data, data_, reply->out_size);
        }
        if (reply->status < 0) {
            /* Propagate the kernel NTSTATUS as text. Without this, Call()
               returns false with an empty error and every caller reports a
               bare "GetContext: " / "SuspendThread: " with no root cause. */
            if (error) {
                *error = "kernel rejected command (NTSTATUS " +
                         std::to_string(reply->status) + ")";
            }
            return false;
        }
        return true;
    }

private:
    std::wstring section_tag_;
    std::wstring request_tag_;
    std::wstring response_tag_;
    uint32_t timeout_ms_ = 5000;
    bool desynced_ = false;
    HANDLE section_ = nullptr;
    HANDLE request_event_ = nullptr;
    HANDLE response_event_ = nullptr;
    void* view_ = nullptr;
    KB_HEADER* header_ = nullptr;
    unsigned char* data_ = nullptr;
};

}  // namespace

std::unique_ptr<Transport> MakeSectionTransport(
    const wchar_t* section_tag,
    const wchar_t* request_tag,
    const wchar_t* response_tag,
    uint32_t timeout_ms) {
    return std::make_unique<SectionTransport>(section_tag, request_tag, response_tag,
                                              timeout_ms);
}

}  // namespace kernbridge
