/*
 * fake_section_worker.cpp -- deterministic, stateful user-mode stand-in for
 * the kernel worker. The Win32 objects and wire format are real; only the
 * primitive effects are simulated in a private memory/thread map.
 *
 * Contract with e2e_suite: Alloc -> Write -> Read -> Query -> Protect -> Free
 * form one state chain. If Write stops storing bytes, Read returns the old
 * (zeroed) region and the E2E case fails -- the previous revision filled a
 * fixed 0xC7 for both operations and could not detect that.
 */
#include "fake_section_worker.hpp"
#include <algorithm>
#include <cstring>

namespace kernbridge_e2e {
namespace {

bool CreateNamed(HANDLE* out, bool is_section, const wchar_t* name,
                 std::string* error) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    if (is_section) {
        LARGE_INTEGER size{};
        size.QuadPart = KB_SHM_SIZE;
        *out = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE,
                                  size.HighPart, size.LowPart, name);
    } else {
        *out = CreateEventW(&sa, TRUE, FALSE, name);
    }
    if (*out == nullptr) {
        if (error) *error = "CreateFileMapping/CreateEvent failed for tag";
        return false;
    }
    return true;
}

constexpr uint32_t kMemCommit = 0x1000u;
constexpr uint32_t kMemPrivate = 0x20000u;

/* Stand-in for a fixed kernel function address. KbDrvCmdCallKernel does no symbolic
   resolution: the fake worker recognises this one VA and computes a known
   result so E2E can verify the whole wire round trip. */
constexpr uint64_t kFakeKernelFn = 0xFFFFF80001234100ull;

}  // namespace

FakeSectionWorker::FakeSectionWorker(Tags tags) : tags_(std::move(tags)) {}

FakeSectionWorker::~FakeSectionWorker() {
    Stop();
}

FakeSectionWorker::LocatedRegion FakeSectionWorker::FindRegion(uint64_t address,
                                                               uint64_t size) {
    for (auto& entry : regions_) {
        const uint64_t base = entry.first;
        if (address >= base && address - base <= entry.second.size &&
            size <= entry.second.size - (address - base)) {
            return LocatedRegion{base, &entry.second};
        }
    }
    return LocatedRegion{};
}

int32_t FakeSectionWorker::Dispatch(KB_HEADER* h, unsigned char* data,
                                    ULONG* used) {
    *used = 0;
    int32_t status = KbValidateRequest(h, KB_MAX_DATA_SIZE);
    if (status != KB_STATUS_SUCCESS) {
        stats_.rejects.fetch_add(1);
        return status;
    }

    stats_.commands.fetch_add(1);

    if (h->out_capacity != 0 && !KbDrvUsesDataRegionAsInput(h->cmd)) {
        std::memset(data, 0, h->out_capacity);
    }

    switch (h->cmd) {
    case KbDrvCmdPing:
        break;

    case KbDrvCmdVersion: {
        KERNBRIDGE_VERSION_INFO info{};
        info.magic = KERNBRIDGE_PROTOCOL_MAGIC;
        info.version = KERNBRIDGE_PROTOCOL_VERSION;
        info.structure_size = static_cast<uint16_t>(sizeof(info));
        info.capabilities = KB_CAP_MEMORY | KB_CAP_PROCESS | KB_CAP_THREAD | KB_CAP_SECTION |
                             KB_CAP_PROCESS_DETAIL | KB_CAP_REGION_ENUM |
                             KB_CAP_THREAD_DETAIL;
        std::memcpy(data, &info, sizeof(info));
        *used = sizeof(info);
        break;
    }

    case KbDrvCmdReadMemory: {
        /* Bounds were checked by KbValidateRequest. A read of an address that
           was never allocated (or was freed) must fail: a real kernel would
           surface STATUS_ACCESS_VIOLATION here. */
        LocatedRegion loc = FindRegion(h->p1, h->p2);
        if (loc.region == nullptr) return KB_STATUS_ACCESS_VIOLATION;
        std::memcpy(data, loc.region->bytes.data() + (h->p1 - loc.base),
                    static_cast<size_t>(h->p2));
        *used = static_cast<ULONG>(h->p2);
        break;
    }

    case KbDrvCmdWriteMemory: {
        LocatedRegion loc = FindRegion(h->p1, h->p2);
        if (loc.region == nullptr) return KB_STATUS_ACCESS_VIOLATION;
        std::memcpy(loc.region->bytes.data() + (h->p1 - loc.base),
                    data, static_cast<size_t>(h->p2));
        *used = static_cast<ULONG>(h->p2);
        break;
    }

    case KbDrvCmdQueryRegion: {
        LocatedRegion loc = FindRegion(h->p1, 1);
        if (loc.region == nullptr) return KB_STATUS_ACCESS_VIOLATION;
        KB_REGION_INFO info{};
        info.base_address = loc.base;
        info.allocation_base = loc.base;
        info.region_size = loc.region->size;
        info.state = kMemCommit;
        info.protect = loc.region->protect;
        info.type = kMemPrivate;
        std::memcpy(data, &info, sizeof(info));
        *used = sizeof(info);
        break;
    }

    case KbDrvCmdProtectMemory: {
        LocatedRegion loc = FindRegion(h->p1, h->p2);
        if (loc.region == nullptr) return KB_STATUS_ACCESS_VIOLATION;
        /* Wire contract: p3 carries the new protection in, old protection out
           (dispatch.c: header->p3 = old_protect after the call). */
        const uint32_t new_protect = static_cast<uint32_t>(h->p3);
        h->p3 = loc.region->protect;
        loc.region->protect = new_protect;
        break;
    }

    case KbDrvCmdAllocMemory: {
        const uint64_t base = next_base_;
        next_base_ += 0x20000ull;
        Region region;
        region.size = h->p1;
        region.protect = static_cast<uint32_t>(h->p2);
        region.bytes.assign(static_cast<size_t>(h->p1), 0);
        regions_[base] = std::move(region);
        h->p1 = base;
        stats_.allocs.fetch_add(1);
        break;
    }

    case KbDrvCmdFreeMemory: {
        LocatedRegion loc = FindRegion(h->p1, 1);
        if (loc.region == nullptr) return KB_STATUS_INVALID_PARAMETER;
        regions_.erase(loc.base);
        stats_.frees.fetch_add(1);
        break;
    }

    case KbDrvCmdCreateThread: {
        /* Mirror the kernel's bottom-layer guard: a thread entry point must
           be a user VA. A kernel-range start cannot execute in user mode and
           would fault the new thread, so reject it before creating one. */
        if (!KbIsUserVa(h->p1)) return KB_STATUS_INVALID_PARAMETER;
        const uint32_t tid = next_tid_++;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            threads_[tid] = h->p1;
            suspended_[tid] = false;
        }
        h->p3 = tid;
        break;
    }

    case KbDrvCmdProcInfo: {
        KB_PROC_INFO proc{};
        proc.image_base = 0x0000000140000000ull;
        proc.peb = 0x00007FF000001000ull;
        proc.pid = static_cast<uint32_t>(h->p0);
        proc.threads = static_cast<uint32_t>(threads_.size() + 2);
        proc.handles = 42;
        std::memcpy(data, &proc, sizeof(proc));
        *used = sizeof(proc);
        break;
    }

    case KbDrvCmdProcessIdentity: {
        KB_PROCESS_IDENTITY identity{};
        identity.pid = static_cast<uint32_t>(h->p0);
        identity.parent_pid = 1;
        identity.session_id = 1;
        identity.image_base = 0x0000000140000000ull;
        identity.peb = 0x00007FF000001000ull;
        identity.create_time = 1;
        const char image[] = "mock.exe";
        std::memcpy(identity.image_name, image, sizeof(image));
        std::memcpy(data, &identity, sizeof(identity));
        *used = sizeof(identity);
        break;
    }

    case KbDrvCmdModuleEnum: {
        const ULONG count = 2;
        for (ULONG i = 0; i < count; ++i) {
            KB_MODULE_ENTRY module{};
            module.base = 0x0000000140000000ull + i * 0x10000;
            module.size = 0x8000;
            module.entry_point = 0;  // VAD scan never fabricates a PE entry point
            module.path_length = 8;
            const wchar_t path[] = L"vad.dll";
            std::memcpy(module.path, path, sizeof(path));
            std::memcpy(data + i * sizeof(KB_MODULE_ENTRY), &module, sizeof(module));
        }
        *used = count * sizeof(KB_MODULE_ENTRY);
        break;
    }

    case KbDrvCmdRegionEnum: {
        ULONG count = 0;
        const uint64_t cursor = h->p1 == 0 ? KB_REGION_ENUM_START : h->p1;
        uint64_t next = cursor;
        auto append_region = [&](uint64_t base, uint64_t size, uint32_t state,
                                 uint32_t protect, uint32_t type) {
            if (count * sizeof(KB_REGION_INFO) + sizeof(KB_REGION_INFO) > h->out_capacity ||
                size == 0) return false;
            KB_REGION_INFO info{};
            info.base_address = base;
            info.allocation_base = type == kMemPrivate ? base : 0;
            info.region_size = size;
            info.state = state;
            info.protect = protect;
            info.type = type;
            std::memcpy(data + count * sizeof(KB_REGION_INFO), &info, sizeof(info));
            ++count;
            next = base + size;
            return true;
        };
        for (const auto& entry : regions_) {
            if (entry.first + entry.second.size <= cursor) continue;
            const uint64_t free_end = entry.first;
            if (next < free_end && !append_region(next, free_end - next, 0, 0, 0)) break;
            if (!append_region(entry.first, entry.second.size, kMemCommit,
                               entry.second.protect, kMemPrivate)) break;
        }
        if (count == 0) append_region(cursor, KB_REGION_ENUM_LIMIT - cursor, 0, 0, 0);
        if (next >= KB_REGION_ENUM_LIMIT) next = 0;
        h->p1 = next;
        *used = count * sizeof(KB_REGION_INFO);
        break;
    }

    case KbDrvCmdThreadEnum: {
        std::vector<KB_THREAD_ENTRY> list;
        list.reserve(threads_.size() + 2);
        list.push_back(KB_THREAD_ENTRY{1000, static_cast<uint32_t>(h->p0),
                                       0x00007FF000000000ull, 1, 0});
        list.push_back(KB_THREAD_ENTRY{1001, static_cast<uint32_t>(h->p0),
                                       0x00007FF000000100ull, 1, 0});
        for (const auto& t : threads_) {
            list.push_back(KB_THREAD_ENTRY{t.first, static_cast<uint32_t>(h->p0),
                                           t.second, 1, 0});
        }
        const ULONG count = static_cast<ULONG>(std::min<size_t>(list.size(),
                               h->out_capacity / sizeof(KB_THREAD_ENTRY)));
        for (ULONG i = 0; i < count; ++i) {
            std::memcpy(data + i * sizeof(KB_THREAD_ENTRY), &list[i], sizeof(KB_THREAD_ENTRY));
        }
        *used = count * sizeof(KB_THREAD_ENTRY);
        break;
    }

    case KbDrvCmdThreadInfo: {
        KB_THREAD_INFO info{};
        info.tid = static_cast<uint32_t>(h->p1);
        info.pid = static_cast<uint32_t>(h->p0);
        auto it = threads_.find(info.tid);
        info.start_address = it != threads_.end() ? it->second : 0x00007FF000001234ull;
        info.teb = 0x0000000000120000ull;
        info.priority = 8;
        info.base_priority = 8;
        std::memcpy(data, &info, sizeof(info));
        *used = sizeof(info);
        break;
    }

    case KbDrvCmdGetContext: {
        KB_CONTEXT_VIEW view{};
        const uint64_t start = threads_.count(static_cast<uint32_t>(h->p1))
                                   ? threads_[static_cast<uint32_t>(h->p1)] : 0;
        view.rip = start != 0 ? start : 0x00007FF000001234ull;
        view.rsp = 0x000000000012F000ull;
        view.rax = 0x1122334455667788ull;
        view.eflags = 0x246;
        view.seg_cs = 0x33;
        view.seg_ss = 0x2B;
        std::memcpy(data, &view, sizeof(view));
        *used = sizeof(view);
        break;
    }

    case KbDrvCmdSuspendThread:
    case KbDrvCmdResumeThread: {
        std::lock_guard<std::mutex> lock(state_mutex_);
        suspended_[static_cast<uint32_t>(h->p1)] = (h->cmd == KbDrvCmdSuspendThread);
        break;
    }

    case KbDrvCmdStop:
        stats_.stops.fetch_add(1);
        break;

    /* Unrestricted commands: absolute VA, no pid. The fake kernel regions are
       separate from the process regions so the E2E case can prove a kernel VA
       is reachable without an Alloc in the process map. */
    case KbDrvCmdKernelRead: {
        LocatedRegion loc;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto& entry : kernel_regions_) {
                const uint64_t base = entry.first;
                if (h->p0 >= base && h->p0 - base <= entry.second.size &&
                    h->p2 <= entry.second.size - (h->p0 - base)) {
                    loc = LocatedRegion{base, &entry.second};
                    break;
                }
            }
        }
        if (loc.region == nullptr) return KB_STATUS_ACCESS_VIOLATION;
        std::memcpy(data, loc.region->bytes.data() + (h->p0 - loc.base),
                    static_cast<size_t>(h->p2));
        *used = static_cast<ULONG>(h->p2);
        break;
    }

    case KbDrvCmdKernelWrite: {
        LocatedRegion loc;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto& entry : kernel_regions_) {
                const uint64_t base = entry.first;
                if (h->p0 >= base && h->p0 - base <= entry.second.size &&
                    h->p2 <= entry.second.size - (h->p0 - base)) {
                    loc = LocatedRegion{base, &entry.second};
                    break;
                }
            }
        }
        if (loc.region == nullptr) return KB_STATUS_ACCESS_VIOLATION;
        std::memcpy(loc.region->bytes.data() + (h->p0 - loc.base),
                    data, static_cast<size_t>(h->p2));
        *used = static_cast<ULONG>(h->p2);
        break;
    }

    case KbDrvCmdCallKernel: {
        KB_CALL_ARGS args{};
        std::memcpy(&args, data, sizeof(args));
        if (args.argc > KB_CALL_MAX_ARGS) return KB_STATUS_INVALID_PARAMETER;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ++call_count_;
            last_call_target_ = args.target;
            last_call_argc_ = args.argc;
            for (uint32_t i = 0; i < KB_CALL_MAX_ARGS; ++i) {
                last_call_args_[i] = args.arg[i];
            }
        }
        KB_CALL_RESULT result{};
        if (args.target == kFakeKernelFn) {
            /* Deterministic: sum of supplied args, no fault. */
            for (uint32_t i = 0; i < args.argc; ++i) result.return_value += args.arg[i];
        } else {
            /* Unknown target stands in for a faulting call: report an SEH
               code through the out-of-band field, command still succeeds. */
            result.exception_code = static_cast<int32_t>(0xC0000005u);
        }
        std::memcpy(data, &result, sizeof(result));
        *used = static_cast<ULONG>(sizeof(result));
        break;
    }

    default:
        return KB_STATUS_INVALID_DEVICE_REQUEST;
    }
    return KB_STATUS_SUCCESS;
}

bool FakeSectionWorker::AddKernelRegion(uint64_t base, const unsigned char* bytes,
                                        size_t size) {
    if (base == 0 || bytes == nullptr || size == 0) return false;
    Region region;
    region.size = size;
    region.protect = 0x04;
    region.bytes.assign(bytes, bytes + size);
    std::lock_guard<std::mutex> lock(state_mutex_);
    kernel_regions_[base] = std::move(region);
    return true;
}

uint32_t FakeSectionWorker::KernelCallCount() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return call_count_;
}

bool FakeSectionWorker::LastKernelCallTarget(uint64_t* target) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (call_count_ == 0) return false;
    if (target != nullptr) *target = last_call_target_;
    return true;
}

bool FakeSectionWorker::LastKernelCallArgs(uint64_t* args, uint32_t* argc) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (call_count_ == 0) return false;
    for (uint32_t i = 0; i < KB_CALL_MAX_ARGS; ++i) args[i] = last_call_args_[i];
    *argc = last_call_argc_;
    return true;
}

bool FakeSectionWorker::IsSuspended(uint32_t tid) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const auto it = suspended_.find(tid);
    return it != suspended_.end() && it->second;
}

bool FakeSectionWorker::ThreadStart(uint32_t tid, uint64_t* start) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const auto it = threads_.find(tid);
    if (it == threads_.end()) return false;
    if (start != nullptr) *start = it->second;
    return true;
}

bool FakeSectionWorker::Start(std::string* error) {
    if (!CreateNamed(&section_, true, tags_.section.c_str(), error)) return false;
    view_ = static_cast<unsigned char*>(MapViewOfFile(section_, FILE_MAP_READ | FILE_MAP_WRITE,
                                                     0, 0, KB_SHM_SIZE));
    if (view_ == nullptr) {
        if (error) *error = "MapViewOfFile failed";
        Stop();
        return false;
    }
    std::memset(view_, 0, KB_SHM_SIZE);
    if (!CreateNamed(&request_, false, tags_.request.c_str(), error) ||
        !CreateNamed(&response_, false, tags_.response.c_str(), error) ||
        !CreateNamed(&stop_, false, tags_.stop.c_str(), error)) {
        Stop();
        return false;
    }
    thread_ = CreateThread(nullptr, 0, ThreadThunk, this, 0, nullptr);
    if (thread_ == nullptr) {
        if (error) *error = "CreateThread(worker) failed";
        Stop();
        return false;
    }
    return true;
}

void FakeSectionWorker::Stop() {
    if (stop_ != nullptr) SetEvent(stop_);
    if (thread_ != nullptr) {
        WaitForSingleObject(thread_, 2000);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (view_ != nullptr) { UnmapViewOfFile(view_); view_ = nullptr; }
    if (stop_ != nullptr) { CloseHandle(stop_); stop_ = nullptr; }
    if (response_ != nullptr) { CloseHandle(response_); response_ = nullptr; }
    if (request_ != nullptr) { CloseHandle(request_); request_ = nullptr; }
    if (section_ != nullptr) { CloseHandle(section_); section_ = nullptr; }
}

bool FakeSectionWorker::WaitForExit(DWORD timeout_ms) {
    if (thread_ == nullptr) return true;
    return WaitForSingleObject(thread_, timeout_ms) == WAIT_OBJECT_0;
}

DWORD WINAPI FakeSectionWorker::ThreadThunk(LPVOID context) {
    static_cast<FakeSectionWorker*>(context)->Run();
    return 0;
}

void FakeSectionWorker::Run() {
    KB_HEADER* header = reinterpret_cast<KB_HEADER*>(view_ + KB_HEADER_OFFSET);
    unsigned char* data = view_ + KB_DATA_OFFSET;
    HANDLE waits[2] = {request_, stop_};

    for (;;) {
        DWORD wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0 + 1) break;
        if (wait != WAIT_OBJECT_0) continue;
        ResetEvent(request_);

        if (header->status != KB_STATUS_PENDING) continue;

        ULONG used = 0;
        int32_t status = Dispatch(header, data, &used);
        header->status = status;
        header->out_size = used;

        const bool terminal = (header->cmd == KbDrvCmdStop && status == KB_STATUS_SUCCESS);
        SetEvent(response_);
        if (terminal) break;  // same as KbDispatchStop in channel.c
    }
}

}  // namespace kernbridge_e2e
