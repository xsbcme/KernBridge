/*
 * client.cpp -- KernBridgeClient implementation.
 *
 * All typed methods funnel through one Invoke helper that builds the 72-byte
 * header and calls the injected transport. This guarantees header fields are
 * filled identically for IOCTL and Section backends.
 */
#include <kernbridge/client.hpp>
#include <cstring>
#include <utility>

namespace {

using kernbridge::Transport;

KB_HEADER MakeHeader(uint32_t cmd, uint64_t p0, uint64_t p1,
                     uint64_t p2, uint64_t p3,
                     uint32_t in_size, uint32_t out_capacity) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = 0x80000000u;  // KB_STATUS_PENDING
    h.in_size = in_size;
    h.out_size = 0;
    h.out_capacity = out_capacity;
    h.p0 = p0; h.p1 = p1; h.p2 = p2; h.p3 = p3;
    return h;
}

/* A payload larger than one data region cannot be expressed on the wire; the
   capacity multiplication below would also wrap on the uint32_t cast. Reject
   it in the facade so both transports agree on the limit. */
bool FitsDataRegion(size_t bytes, std::string* error) {
    if (bytes > KB_MAX_DATA_SIZE) {
        if (error) *error = "request exceeds one data region (max " +
                            std::to_string(KB_MAX_DATA_SIZE) + " bytes)";
        return false;
    }
    return true;
}

}  // namespace

struct KernBridgeClient::Impl {
    std::unique_ptr<Transport> transport;
    bool connected = false;
    explicit Impl(std::unique_ptr<Transport> t) : transport(std::move(t)) {}

    bool Invoke(const KB_HEADER& request, void* data, size_t capacity,
                KB_HEADER* reply, std::string* error) const {
        if (!connected || transport == nullptr) {
            if (error) *error = "client not connected";
            return false;
        }
        size_t written = 0;
        if (!transport->Call(request, data, capacity, reply, &written, error)) {
            return false;
        }
        /* A reply that does not carry this protocol's magic/version is either
           stale (timeout desync) or from a different driver build. Never let
           it through as a success. */
        if (reply->magic != KERNBRIDGE_PROTOCOL_MAGIC ||
            reply->version != KERNBRIDGE_PROTOCOL_VERSION) {
            if (error) *error = "malformed reply header (magic/version mismatch)";
            return false;
        }
        if (reply->status < 0) {
            if (error) *error = "kernel rejected command (NTSTATUS " +
                                std::to_string(reply->status) + ")";
            return false;
        }
        return true;
    }
};

KernBridgeClient::KernBridgeClient(std::unique_ptr<Transport> transport)
    : impl_(std::make_unique<Impl>(std::move(transport))) {}
KernBridgeClient::~KernBridgeClient() = default;
KernBridgeClient::KernBridgeClient(KernBridgeClient&&) noexcept = default;
KernBridgeClient& KernBridgeClient::operator=(KernBridgeClient&&) noexcept = default;

bool KernBridgeClient::Connect(std::string* error) {
    if (impl_ == nullptr || impl_->transport == nullptr) {
        if (error) *error = "no transport injected";
        return false;
    }
    impl_->connected = impl_->transport->Connect(error);
    return impl_->connected;
}

void KernBridgeClient::Disconnect() noexcept {
    if (impl_ != nullptr && impl_->transport != nullptr) {
        impl_->transport->Close();
        impl_->connected = false;
    }
}

kernbridge::TransportKind KernBridgeClient::transport_kind() const {
    return impl_->transport->kind();
}

bool KernBridgeClient::GetVersion(KERNBRIDGE_VERSION_INFO* info, std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbCmdVersion, 0, 0, 0, 0, 0, sizeof(*info)),
                       info, sizeof(*info), &reply, error)) return false;
    if (reply.out_size < sizeof(*info)) { if (error) *error = "short version reply"; return false; }
    return reply.status >= 0;
}

bool KernBridgeClient::Ping(uint32_t nonce, KERNBRIDGE_PING* reply_out, std::string* error) const {
    if (reply_out == nullptr) { if (error) *error = "null reply"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbCmdPing, nonce, 0, 0, 0, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    reply_out->nonce = static_cast<uint32_t>(reply.p0);
    reply_out->reserved = 0;
    return true;
}

bool KernBridgeClient::ReadMemory(uint32_t pid, uint64_t address, void* out,
                                  size_t size, std::string* error) const {
    if (out == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdRead, pid, address, size, 0, 0,
                                    static_cast<uint32_t>(size)),
                         out, size, &reply, error);
}

bool KernBridgeClient::WriteMemory(uint32_t pid, uint64_t address, const void* in,
                                   size_t size, std::string* error) const {
    if (in == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    /* const_cast: the wire API writes only on Read commands; Write copies in. */
    return impl_->Invoke(MakeHeader(KbCmdWrite, pid, address, size, 0,
                                    static_cast<uint32_t>(size), 0),
                         const_cast<void*>(in), size, &reply, error);
}

bool KernBridgeClient::QueryRegion(uint32_t pid, uint64_t address, KB_REGION_INFO* info,
                                   std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdQuery, pid, address, 0, 0, 0, sizeof(*info)),
                         info, sizeof(*info), &reply, error);
}

bool KernBridgeClient::ProtectMemory(uint32_t pid, uint64_t address, size_t size,
                                     uint32_t new_protect, uint32_t* old_protect,
                                     std::string* error) const {
    if (old_protect == nullptr) { if (error) *error = "null old_protect"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbCmdProtect, pid, address, size, new_protect, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    *old_protect = static_cast<uint32_t>(reply.p3);
    return true;
}

bool KernBridgeClient::AllocMemory(uint32_t pid, size_t size, uint32_t protect,
                                   uint64_t* base, std::string* error) const {
    if (base == nullptr) { if (error) *error = "null base"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbCmdAlloc, pid, size, protect, 0, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    *base = reply.p1;
    return true;
}

bool KernBridgeClient::FreeMemory(uint32_t pid, uint64_t address, size_t size,
                                  std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdFree, pid, address, size, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::ProcInfo(uint32_t pid, KB_PROC_INFO* info, std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdProcInfo, pid, 0, 0, 0, 0, sizeof(*info)),
                         info, sizeof(*info), &reply, error);
}

/* Single module-enumeration path: the kernel scans MEM_IMAGE VAD regions.
   entry_point stays 0; callers that need PE data combine this with ReadMemory. */
bool KernBridgeClient::ModuleEnum(uint32_t pid, KB_MODULE_ENTRY* modules,
                                  size_t capacity, size_t* count, std::string* error) const {
    if (modules == nullptr || count == nullptr) { if (error) *error = "null arg"; return false; }
    if (capacity > KB_MAX_DATA_SIZE / sizeof(KB_MODULE_ENTRY)) {
        if (error) *error = "module capacity exceeds one data region";
        return false;
    }
    KB_HEADER reply{};
    size_t bytes = capacity * sizeof(KB_MODULE_ENTRY);
    if (!impl_->Invoke(MakeHeader(KbCmdModuleEnum, pid, 0, 0, 0, 0,
                                  static_cast<uint32_t>(bytes)),
                       modules, bytes, &reply, error)) return false;
    *count = reply.out_size / sizeof(KB_MODULE_ENTRY);
    return true;
}

bool KernBridgeClient::ThreadEnum(uint32_t pid, KB_THREAD_ENTRY* threads,
                                  size_t capacity, size_t* count, std::string* error) const {
    if (threads == nullptr || count == nullptr) { if (error) *error = "null arg"; return false; }
    if (capacity > KB_MAX_DATA_SIZE / sizeof(KB_THREAD_ENTRY)) {
        if (error) *error = "thread capacity exceeds one data region";
        return false;
    }
    KB_HEADER reply{};
    size_t bytes = capacity * sizeof(KB_THREAD_ENTRY);
    if (!impl_->Invoke(MakeHeader(KbCmdThreadEnum, pid, 0, 0, 0, 0,
                                  static_cast<uint32_t>(bytes)),
                       threads, bytes, &reply, error)) return false;
    *count = reply.out_size / sizeof(KB_THREAD_ENTRY);
    return true;
}

bool KernBridgeClient::GetContext(uint32_t pid, uint32_t tid, KB_CONTEXT_VIEW* view,
                                  std::string* error) const {
    if (view == nullptr) { if (error) *error = "null view"; return false; }
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdGetContext, pid, tid, 0, 0, 0, sizeof(*view)),
                         view, sizeof(*view), &reply, error);
}

bool KernBridgeClient::SuspendThread(uint32_t pid, uint32_t tid, std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdSuspend, pid, tid, 0, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::ResumeThread(uint32_t pid, uint32_t tid, std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdResume, pid, tid, 0, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::CreateThread(uint32_t pid, uint64_t start, uint64_t arg,
                                    uint32_t flags, uint32_t* tid, std::string* error) const {
    if (tid == nullptr) { if (error) *error = "null tid"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbCmdThread, pid, start, arg, flags, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    *tid = static_cast<uint32_t>(reply.p3);
    return true;
}

bool KernBridgeClient::KernelRead(uint64_t address, void* out,
                                  size_t size, std::string* error) const {
    if (out == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdKernelRead, address, 0, size, 0, 0,
                                    static_cast<uint32_t>(size)),
                         out, size, &reply, error);
}

bool KernBridgeClient::KernelWrite(uint64_t address, const void* in,
                                   size_t size, std::string* error) const {
    if (in == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdKernelWrite, address, 0, size, 0,
                                    static_cast<uint32_t>(size), 0),
                         const_cast<void*>(in), size, &reply, error);
}

bool KernBridgeClient::CallKernel(uint64_t target, const uint64_t* args, size_t argc,
                                  uint64_t* return_value, int32_t* exception_code,
                                  std::string* error) const {
    if (target == 0) { if (error) *error = "null call target"; return false; }
    if (argc > KB_CALL_MAX_ARGS) {
        if (error) *error = "argc exceeds KB_CALL_MAX_ARGS";
        return false;
    }
    if (argc != 0 && args == nullptr) {
        if (error) *error = "null argument array with non-zero argc";
        return false;
    }

    KB_CALL_ARGS request{};
    request.target = target;
    request.argc = static_cast<uint32_t>(argc);
    for (size_t i = 0; i < argc; ++i) request.arg[i] = args[i];

    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbCmdCall, 0, 0, 0, 0,
                                  static_cast<uint32_t>(sizeof(request)),
                                  static_cast<uint32_t>(sizeof(KB_CALL_RESULT))),
                       &request, sizeof(request), &reply, error)) return false;
    if (reply.out_size < sizeof(KB_CALL_RESULT)) {
        if (error) *error = "short kernel call reply";
        return false;
    }
    /* The transport copied the data region (which now holds KB_CALL_RESULT)
       back into `request`'s storage. */
    KB_CALL_RESULT result{};
    std::memcpy(&result, &request, sizeof(result));
    if (exception_code != nullptr) *exception_code = result.exception_code;
    if (return_value != nullptr) *return_value = result.return_value;
    return true;
}

bool KernBridgeClient::Stop(std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbCmdStop, 0, 0, 0, 0, 0, 0),
                         nullptr, 0, &reply, error);
}
