/*
 * fake_section_worker.hpp -- stateful user-mode mirror of the kernel Section
 * channel.
 *
 * Win32 objects and wire format are real (same objects as channel.c). Unlike
 * the previous stateless stand-in this worker keeps an actual memory map:
 * Alloc/Write/Read/Query/Protect/Free mutate one shared state, so an E2E
 * write-then-read chain fails if either primitive stops working. No
 * production code path is special-cased for tests.
 */
#pragma once

#include <Windows.h>
#include <kernbridge/protocol.h>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace kernbridge_e2e {

class FakeSectionWorker final {
public:
    struct Tags {
        std::wstring section;
        std::wstring request;
        std::wstring response;
        std::wstring stop;
    };

    /* Cumulative counters written by the worker thread. Read them only after
       WaitForExit()/Stop() so the thread's writes are visible. */
    struct Stats {
        std::atomic<uint32_t> commands{0};
        std::atomic<uint32_t> stops{0};
        std::atomic<uint32_t> allocs{0};
        std::atomic<uint32_t> frees{0};
        std::atomic<uint32_t> rejects{0};
    };

    explicit FakeSectionWorker(Tags tags);
    ~FakeSectionWorker();

    FakeSectionWorker(const FakeSectionWorker&) = delete;
    FakeSectionWorker& operator=(const FakeSectionWorker&) = delete;

    bool Start(std::string* error);
    void Stop();                 // signal stop event and join; idempotent
    bool WaitForExit(DWORD timeout_ms);

    const Tags& tags() const { return tags_; }
    const Stats& stats() const { return stats_; }

    /* Snapshot the worker-owned thread bookkeeping for E2E assertions that a
       wire reply alone cannot prove (suspend/resume actually changed state,
       CreateThread recorded the requested entry point). Safe to call from the
       main thread while the worker runs. */
    bool IsSuspended(uint32_t tid) const;
    bool ThreadStart(uint32_t tid, uint64_t* start) const;

    /* Kernel-space oracles for the unrestricted commands: register a block of
       fake kernel VA and inspect calls made through KbDrvCmdCallKernel. */
    bool AddKernelRegion(uint64_t base, const unsigned char* bytes, size_t size);
    uint32_t KernelCallCount() const;
    bool LastKernelCallTarget(uint64_t* target) const;
    bool LastKernelCallArgs(uint64_t* args, uint32_t* argc) const;

private:
    struct Region {
        uint64_t size = 0;
        uint32_t protect = 0;
        std::vector<unsigned char> bytes;
    };
    struct LocatedRegion {
        uint64_t base = 0;
        Region* region = nullptr;
    };

    static DWORD WINAPI ThreadThunk(LPVOID context);
    void Run();
    int32_t Dispatch(KB_HEADER* h, unsigned char* data, ULONG* used);

    LocatedRegion FindRegion(uint64_t address, uint64_t size);

    Tags tags_;
    HANDLE section_ = nullptr;
    HANDLE request_ = nullptr;
    HANDLE response_ = nullptr;
    HANDLE stop_ = nullptr;
    HANDLE thread_ = nullptr;
    unsigned char* view_ = nullptr;

    /* Worker-owned state. Only the worker thread touches these after Start. */
    std::map<uint64_t, Region> regions_;
    std::map<uint64_t, Region> kernel_regions_;  // fake kernel VA blocks
    std::map<uint32_t, uint64_t> threads_;  // tid -> start address
    std::map<uint32_t, bool> suspended_;
    /* Last generic call, captured for E2E assertions. */
    uint64_t last_call_target_ = 0;
    uint64_t last_call_args_[KB_CALL_MAX_ARGS] = {};
    uint32_t last_call_argc_ = 0;
    uint32_t call_count_ = 0;
    mutable std::mutex state_mutex_;        // guards the maps and call capture above
    uint64_t next_base_ = 0x0000000140000000ull;
    uint32_t next_tid_ = 4242;
    Stats stats_;
};

}  // namespace kernbridge_e2e
