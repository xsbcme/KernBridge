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
#include <vector>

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
    if (!impl_->Invoke(MakeHeader(KbDrvCmdVersion, 0, 0, 0, 0, 0, sizeof(*info)),
                       info, sizeof(*info), &reply, error)) return false;
    if (reply.out_size < sizeof(*info)) { if (error) *error = "short version reply"; return false; }
    return reply.status >= 0;
}

bool KernBridgeClient::Ping(uint32_t nonce, KERNBRIDGE_PING* reply_out, std::string* error) const {
    if (reply_out == nullptr) { if (error) *error = "null reply"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbDrvCmdPing, nonce, 0, 0, 0, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    reply_out->nonce = static_cast<uint32_t>(reply.p0);
    reply_out->reserved = 0;
    return true;
}

bool KernBridgeClient::ReadMemory(uint32_t pid, uint64_t address, void* out,
                                  size_t size, std::string* error) const {
    if (out == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (size - 1 > UINT64_MAX - address) {
        if (error) *error = "read range wraps the address space";
        return false;
    }
    const uint64_t last = address + (size - 1);
    const bool user_range = address != 0 && last < KB_USER_VA_LIMIT;
    const bool kernel_range = address >= KB_KERNEL_VA_START;
    if (!user_range && !kernel_range) {
        if (error) *error = "read range crosses a non-canonical address";
        return false;
    }

    /* One wire reply fits in one data region; a larger caller request is
       split here so the transport limit never becomes an SDK read limit. */
    auto* cursor = static_cast<unsigned char*>(out);
    size_t done = 0;
    while (done < size) {
        size_t chunk = size - done;
        if (chunk > KB_MAX_DATA_SIZE) chunk = KB_MAX_DATA_SIZE;
        KB_HEADER reply{};
        if (!impl_->Invoke(MakeHeader(KbDrvCmdReadMemory, pid, address + done,
                                      chunk, 0, 0, static_cast<uint32_t>(chunk)),
                           cursor + done, chunk, &reply, error)) {
            if (error != nullptr && done != 0) {
                *error = "read failed after " + std::to_string(done) + " of " +
                         std::to_string(size) + " bytes: " + *error;
            }
            return false;
        }
        if (reply.out_size != chunk) {
            if (error) *error = "short memory read reply (" +
                                std::to_string(reply.out_size) + " of " +
                                std::to_string(chunk) + " bytes)";
            return false;
        }
        done += chunk;
    }
    return true;
}

bool KernBridgeClient::WriteMemory(uint32_t pid, uint64_t address, const void* in,
                                   size_t size, std::string* error) const {
    if (in == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    /* const_cast: the wire API writes only on Read commands; Write copies in. */
    return impl_->Invoke(MakeHeader(KbDrvCmdWriteMemory, pid, address, size, 0,
                                    static_cast<uint32_t>(size), 0),
                         const_cast<void*>(in), size, &reply, error);
}

bool KernBridgeClient::QueryRegion(uint32_t pid, uint64_t address, KB_REGION_INFO* info,
                                   std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdQueryRegion, pid, address, 0, 0, 0, sizeof(*info)),
                         info, sizeof(*info), &reply, error);
}

bool KernBridgeClient::ProtectMemory(uint32_t pid, uint64_t address, size_t size,
                                     uint32_t new_protect, uint32_t* old_protect,
                                     std::string* error) const {
    if (old_protect == nullptr) { if (error) *error = "null old_protect"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbDrvCmdProtectMemory, pid, address, size, new_protect, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    *old_protect = static_cast<uint32_t>(reply.p3);
    return true;
}

bool KernBridgeClient::AllocMemory(uint32_t pid, size_t size, uint32_t protect,
                                   uint64_t* base, std::string* error) const {
    if (base == nullptr) { if (error) *error = "null base"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbDrvCmdAllocMemory, pid, size, protect, 0, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    *base = reply.p1;
    return true;
}

bool KernBridgeClient::FreeMemory(uint32_t pid, uint64_t address, size_t size,
                                  std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdFreeMemory, pid, address, size, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::ProcInfo(uint32_t pid, KB_PROC_INFO* info, std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdProcInfo, pid, 0, 0, 0, 0, sizeof(*info)),
                         info, sizeof(*info), &reply, error);
}

bool KernBridgeClient::ProcessIdentity(uint32_t pid, KB_PROCESS_IDENTITY* info,
                                       std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    const KB_HEADER request = MakeHeader(KbDrvCmdProcessIdentity, pid, 0, 0, 0, 0, sizeof(*info));
    if (KbValidateRequest(&request, sizeof(*info)) != KB_STATUS_SUCCESS) {
        if (error) *error = "invalid process identity request";
        return false;
    }
    KB_HEADER reply{};
    KB_PROCESS_IDENTITY result{};
    if (!impl_->Invoke(request, &result, sizeof(result), &reply, error)) return false;
    if (reply.out_size != sizeof(result) || result.pid != pid ||
        result.image_name[15] != '\0' || result.reserved0 != 0) {
        if (error) *error = "malformed process identity reply";
        return false;
    }
    *info = result;
    return true;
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
    if (!impl_->Invoke(MakeHeader(KbDrvCmdModuleEnum, pid, 0, 0, 0, 0,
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
    if (!impl_->Invoke(MakeHeader(KbDrvCmdThreadEnum, pid, 0, 0, 0, 0,
                                  static_cast<uint32_t>(bytes)),
                       threads, bytes, &reply, error)) return false;
    *count = reply.out_size / sizeof(KB_THREAD_ENTRY);
    return true;
}

bool KernBridgeClient::RegionEnum(uint32_t pid, uint64_t cursor, KB_REGION_INFO* regions,
                                  size_t capacity, size_t* count, uint64_t* next_cursor,
                                  std::string* error) const {
    if (count != nullptr) *count = 0;
    if (next_cursor != nullptr) *next_cursor = 0;
    if (regions == nullptr || count == nullptr || next_cursor == nullptr ||
        capacity == 0 || capacity > KB_MAX_REGION_ENTRIES) {
        if (error) *error = "invalid region page buffer";
        return false;
    }
    const size_t bytes = capacity * sizeof(KB_REGION_INFO);
    const KB_HEADER request = MakeHeader(KbDrvCmdRegionEnum, pid, cursor, 0, 0, 0,
                                         static_cast<uint32_t>(bytes));
    if (KbValidateRequest(&request, static_cast<uint32_t>(bytes)) != KB_STATUS_SUCCESS) {
        if (error) *error = "invalid region cursor or PID";
        return false;
    }
    std::vector<KB_REGION_INFO> page(capacity);
    KB_HEADER reply{};
    if (!impl_->Invoke(request, page.data(), bytes, &reply, error)) return false;
    if (reply.out_size > bytes || (reply.out_size % sizeof(KB_REGION_INFO)) != 0) {
        if (error) *error = "malformed region page size";
        return false;
    }
    const size_t returned = reply.out_size / sizeof(KB_REGION_INFO);
    uint64_t position = cursor == 0 ? KB_REGION_ENUM_START : cursor;
    for (size_t i = 0; i < returned; ++i) {
        const auto& region = page[i];
        if (region.base_address > position || region.region_size == 0 ||
            region.base_address >= KB_REGION_ENUM_LIMIT ||
            region.region_size > KB_REGION_ENUM_LIMIT - region.base_address ||
            region.base_address + region.region_size <= position || region.reserved != 0) {
            if (error) *error = "malformed region entry";
            return false;
        }
        position = region.base_address + region.region_size;
    }
    const uint64_t expected_next = position == KB_REGION_ENUM_LIMIT ? 0 : position;
    if (returned == 0 || reply.p1 != expected_next) {
        if (error) *error = "malformed region continuation cursor";
        return false;
    }
    std::memcpy(regions, page.data(), reply.out_size);
    *count = returned;
    *next_cursor = reply.p1;
    return true;
}

bool KernBridgeClient::ThreadInfo(uint32_t pid, uint32_t tid, KB_THREAD_INFO* info,
                                  std::string* error) const {
    if (info == nullptr) { if (error) *error = "null info"; return false; }
    const KB_HEADER request = MakeHeader(KbDrvCmdThreadInfo, pid, tid, 0, 0, 0, sizeof(*info));
    if (KbValidateRequest(&request, sizeof(*info)) != KB_STATUS_SUCCESS) {
        if (error) *error = "invalid thread identity";
        return false;
    }
    KB_HEADER reply{};
    KB_THREAD_INFO result{};
    if (!impl_->Invoke(request, &result, sizeof(result), &reply, error)) return false;
    if (reply.out_size != sizeof(result) || result.pid != pid || result.tid != tid ||
        result.reserved0 != 0 || result.reserved1 != 0) {
        if (error) *error = "malformed thread info reply";
        return false;
    }
    *info = result;
    return true;
}

bool KernBridgeClient::GetContext(uint32_t pid, uint32_t tid, KB_CONTEXT_VIEW* view,
                                  std::string* error) const {
    if (view == nullptr) { if (error) *error = "null view"; return false; }
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdGetContext, pid, tid, 0, 0, 0, sizeof(*view)),
                         view, sizeof(*view), &reply, error);
}

bool KernBridgeClient::SetContext(uint32_t pid, uint32_t tid,
                                  const KB_CONTEXT_VIEW* view,
                                  std::string* error) const {
    if (view == nullptr) { if (error) *error = "null view"; return false; }
    /* Cast off const: Invoke uses one buffer for both directions; the kernel
       handler for SetContext reads in_size bytes and writes nothing back. */
    void* payload = const_cast<KB_CONTEXT_VIEW*>(view);
    KB_HEADER reply{};
    return impl_->Invoke(
        MakeHeader(KbDrvCmdSetContext, pid, tid, 0, 0,
                   static_cast<uint32_t>(sizeof(*view)), 0),
        payload, sizeof(*view), &reply, error);
}

bool KernBridgeClient::StashContext(uint32_t pid, uint32_t tid, uint64_t user_va,
                                    std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdStashContext, pid, tid, user_va, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::SuspendThread(uint32_t pid, uint32_t tid, std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdSuspendThread, pid, tid, 0, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::ResumeThread(uint32_t pid, uint32_t tid, std::string* error) const {
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdResumeThread, pid, tid, 0, 0, 0, 0),
                         nullptr, 0, &reply, error);
}

bool KernBridgeClient::CreateThread(uint32_t pid, uint64_t start, uint64_t arg,
                                    uint32_t flags, uint32_t* tid, std::string* error) const {
    if (tid == nullptr) { if (error) *error = "null tid"; return false; }
    KB_HEADER reply{};
    if (!impl_->Invoke(MakeHeader(KbDrvCmdCreateThread, pid, start, arg, flags, 0, 0),
                       nullptr, 0, &reply, error)) return false;
    *tid = static_cast<uint32_t>(reply.p3);
    return true;
}

bool KernBridgeClient::KernelRead(uint64_t address, void* out,
                                  size_t size, std::string* error) const {
    if (out == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdKernelRead, address, 0, size, 0, 0,
                                    static_cast<uint32_t>(size)),
                         out, size, &reply, error);
}

bool KernBridgeClient::KernelWrite(uint64_t address, const void* in,
                                   size_t size, std::string* error) const {
    if (in == nullptr || size == 0) { if (error) *error = "invalid buffer"; return false; }
    if (!FitsDataRegion(size, error)) return false;
    KB_HEADER reply{};
    return impl_->Invoke(MakeHeader(KbDrvCmdKernelWrite, address, 0, size, 0,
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
    if (!impl_->Invoke(MakeHeader(KbDrvCmdCallKernel, 0, 0, 0, 0,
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
    return impl_->Invoke(MakeHeader(KbDrvCmdStop, 0, 0, 0, 0, 0, 0),
                         nullptr, 0, &reply, error);
}
