/*
 * test_dispatch_execute -- execute the REAL kernel/src/dispatch.c in user mode.
 *
 * The previous test (test_write_payload) copied dispatch's preamble, and the
 * e2e mock worker re-implemented the command switch. Both could stay green
 * while the shipped switch drifted. This test #includes dispatch.c verbatim
 * behind tests/shim/ntifs.h and supplies only the 13 primitive implementations
 * as recording stubs. Every assertion therefore exercises the actual switch
 * that is compiled into KernBridgeCore.lib.
 *
 * The request validator is the shared static inline in protocol.h, unchanged.
 */
#include <ntifs.h>               /* tests/shim on include path: STATUS_* for stubs */
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

/* ---- stubs for the 13 primitives dispatch.c forwards ------------------- */
namespace stub {

struct Record {
    uint32_t calls = 0;
    uint64_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
    uint32_t size = 0;
    std::vector<unsigned char> last_payload;
};

static Record read_rec, write_rec, query_rec, protect_rec, alloc_rec, free_rec;
static Record procinfo_rec, module_rec, threadenum_rec, ctx_rec;
static Record identity_rec, region_rec, threadinfo_rec;
static Record setctx_rec, stashctx_rec;
static Record suspend_rec, resume_rec, createthread_rec;
static Record kernelread_rec, kernelwrite_rec, call_rec;

static unsigned char memory[4096];
static const uint64_t kAllocBase = 0x0000000070000000ull;
static const uint64_t kNewTid = 9876;
static NTSTATUS forced = STATUS_SUCCESS;  /* set to inject a primitive failure */

static void Reset() {
    read_rec = Record{}; write_rec = Record{}; query_rec = Record{};
    protect_rec = Record{}; alloc_rec = Record{}; free_rec = Record{};
    procinfo_rec = Record{}; module_rec = Record{}; threadenum_rec = Record{};
    identity_rec = Record{}; region_rec = Record{}; threadinfo_rec = Record{};
    setctx_rec = Record{}; stashctx_rec = Record{};
    ctx_rec = Record{}; suspend_rec = Record{}; resume_rec = Record{};
    createthread_rec = Record{};
    kernelread_rec = Record{}; kernelwrite_rec = Record{}; call_rec = Record{};
    std::memset(memory, 0, sizeof(memory));
    forced = STATUS_SUCCESS;
}

}  // namespace stub

/* These signatures must match dispatch.c's forward declarations exactly. */
NTSTATUS KbReadMemory(HANDLE pid, UINT64 address, void* output,
                      ULONG size, ULONG* bytes_done) {
    ++stub::read_rec.calls;
    stub::read_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::read_rec.p1 = address;
    stub::read_rec.size = size;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    std::memcpy(output, stub::memory, size);
    if (bytes_done) *bytes_done = size;
    return STATUS_SUCCESS;
}

NTSTATUS KbWriteMemory(HANDLE pid, UINT64 address, const void* input,
                       ULONG size, ULONG* bytes_done) {
    ++stub::write_rec.calls;
    stub::write_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::write_rec.p1 = address;
    stub::write_rec.size = size;
    stub::write_rec.last_payload.assign(
        static_cast<const unsigned char*>(input),
        static_cast<const unsigned char*>(input) + size);
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    std::memcpy(stub::memory, input, size);
    if (bytes_done) *bytes_done = size;
    return STATUS_SUCCESS;
}

NTSTATUS KbQueryRegion(HANDLE pid, UINT64 address, KB_REGION_INFO* info) {
    ++stub::query_rec.calls;
    stub::query_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::query_rec.p1 = address;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    std::memset(info, 0, sizeof(*info));
    info->base_address = address;
    info->region_size = 0x2000;
    info->state = 0x1000;
    return STATUS_SUCCESS;
}

NTSTATUS KbProtectMemory(HANDLE pid, UINT64 address, ULONG size,
                         ULONG new_protect, ULONG* old_protect) {
    ++stub::protect_rec.calls;
    stub::protect_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::protect_rec.p1 = address;
    stub::protect_rec.size = size;
    stub::protect_rec.p2 = new_protect;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    if (old_protect) *old_protect = 0x04;
    return STATUS_SUCCESS;
}

NTSTATUS KbAllocMemory(HANDLE pid, ULONG size, ULONG protect, UINT64* base_out) {
    ++stub::alloc_rec.calls;
    stub::alloc_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::alloc_rec.size = size;
    stub::alloc_rec.p2 = protect;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    *base_out = stub::kAllocBase;
    return STATUS_SUCCESS;
}

NTSTATUS KbFreeMemory(HANDLE pid, UINT64 address, ULONG size) {
    ++stub::free_rec.calls;
    stub::free_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::free_rec.p1 = address;
    stub::free_rec.size = size;
    return stub::forced;
}

NTSTATUS KbProcInfo(HANDLE pid, KB_PROC_INFO* info) {
    ++stub::procinfo_rec.calls;
    stub::procinfo_rec.p0 = reinterpret_cast<uint64_t>(pid);
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    std::memset(info, 0, sizeof(*info));
    info->pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pid));
    info->threads = 3;
    return STATUS_SUCCESS;
}

NTSTATUS KbProcessIdentity(HANDLE pid, KB_PROCESS_IDENTITY* info) {
    ++stub::identity_rec.calls;
    stub::identity_rec.p0 = reinterpret_cast<uint64_t>(pid);
    std::memset(info, 0, sizeof(*info));
    info->pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pid));
    info->image_name[0] = 'x';
    return STATUS_SUCCESS;
}

NTSTATUS KbModuleEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used) {
    ++stub::module_rec.calls;
    stub::module_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::module_rec.size = capacity;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    *used = 0;  /* empty is a legal VAD result */
    return STATUS_SUCCESS;
}

NTSTATUS KbRegionEnum(HANDLE pid, UINT64 start, void* output, ULONG capacity,
                      ULONG* used, UINT64* next_address) {
    ++stub::region_rec.calls;
    stub::region_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::region_rec.p1 = start;
    stub::region_rec.size = capacity;
    if (used) *used = 0;
    if (next_address) *next_address = 0;
    return STATUS_SUCCESS;
}

NTSTATUS KbThreadEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used) {
    ++stub::threadenum_rec.calls;
    stub::threadenum_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::threadenum_rec.size = capacity;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    *used = 0;
    return STATUS_SUCCESS;
}

NTSTATUS KbThreadInfo(HANDLE pid, HANDLE tid, KB_THREAD_INFO* info) {
    ++stub::threadinfo_rec.calls;
    stub::threadinfo_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::threadinfo_rec.p1 = reinterpret_cast<uint64_t>(tid);
    std::memset(info, 0, sizeof(*info));
    info->pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pid));
    info->tid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tid));
    return STATUS_SUCCESS;
}

NTSTATUS KbGetContext(HANDLE pid, HANDLE tid, KB_CONTEXT_VIEW* view) {
    ++stub::ctx_rec.calls;
    stub::ctx_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::ctx_rec.p1 = reinterpret_cast<uint64_t>(tid);
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    std::memset(view, 0, sizeof(*view));
    view->rip = 0x1234;
    return STATUS_SUCCESS;
}

NTSTATUS KbSetContext(HANDLE pid, HANDLE tid, const KB_CONTEXT_VIEW* view) {
    ++stub::setctx_rec.calls;
    stub::setctx_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::setctx_rec.p1 = reinterpret_cast<uint64_t>(tid);
    stub::setctx_rec.last_payload.assign(
        reinterpret_cast<const unsigned char*>(view),
        reinterpret_cast<const unsigned char*>(view) + sizeof(*view));
    return stub::forced;
}

NTSTATUS KbStashContext(HANDLE pid, HANDLE tid, UINT64 user_va) {
    ++stub::stashctx_rec.calls;
    stub::stashctx_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::stashctx_rec.p1 = reinterpret_cast<uint64_t>(tid);
    stub::stashctx_rec.p2 = user_va;
    return stub::forced;
}

NTSTATUS KbSuspendThread(HANDLE pid, HANDLE tid) {
    ++stub::suspend_rec.calls;
    stub::suspend_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::suspend_rec.p1 = reinterpret_cast<uint64_t>(tid);
    return stub::forced;
}

NTSTATUS KbResumeThread(HANDLE pid, HANDLE tid) {
    ++stub::resume_rec.calls;
    stub::resume_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::resume_rec.p1 = reinterpret_cast<uint64_t>(tid);
    return stub::forced;
}

NTSTATUS KbCreateThread(HANDLE pid, UINT64 start, UINT64 arg, ULONG flags,
                        HANDLE* tid_out) {
    ++stub::createthread_rec.calls;
    stub::createthread_rec.p0 = reinterpret_cast<uint64_t>(pid);
    stub::createthread_rec.p1 = start;
    stub::createthread_rec.p2 = arg;
    stub::createthread_rec.p3 = flags;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    *tid_out = reinterpret_cast<HANDLE>(stub::kNewTid);
    return STATUS_SUCCESS;
}

NTSTATUS KbKernelRead(UINT64 address, void* output, ULONG size, ULONG* bytes_done) {
    ++stub::kernelread_rec.calls;
    stub::kernelread_rec.p0 = address;
    stub::kernelread_rec.size = size;
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    std::memset(output, 0x7E, size);
    if (bytes_done) *bytes_done = size;
    return STATUS_SUCCESS;
}

NTSTATUS KbKernelWrite(UINT64 address, const void* input, ULONG size, ULONG* bytes_done) {
    ++stub::kernelwrite_rec.calls;
    stub::kernelwrite_rec.p0 = address;
    stub::kernelwrite_rec.size = size;
    stub::kernelwrite_rec.last_payload.assign(
        static_cast<const unsigned char*>(input),
        static_cast<const unsigned char*>(input) + size);
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    if (bytes_done) *bytes_done = size;
    return STATUS_SUCCESS;
}

NTSTATUS KbCallKernel(const KB_CALL_ARGS* args, KB_CALL_RESULT* result) {
    ++stub::call_rec.calls;
    stub::call_rec.p0 = args->target;
    stub::call_rec.size = args->argc;
    stub::call_rec.last_payload.assign(
        reinterpret_cast<const unsigned char*>(args->arg),
        reinterpret_cast<const unsigned char*>(args->arg) + KB_CALL_MAX_ARGS);
    if (stub::forced != STATUS_SUCCESS) return stub::forced;
    result->return_value = 0xABCDEF0123456789ull;
    result->exception_code = 0;
    /* Echo argc back through a known result slot so the test can prove the
       data region was not zeroed before the call (args survived dispatch). */
    result->reserved0 = args->argc;
    return STATUS_SUCCESS;
}

/* Compile the production switch as-is. core.h is reachable via kernel/include. */
#include "../../kernel/src/dispatch.c"

namespace {

KB_HEADER Make(uint32_t cmd) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = KB_STATUS_PENDING;
    return h;
}

constexpr ULONG kCap = 0x1000;
KB_CORE g_core;

/* Run one command through the real dispatcher and return its NTSTATUS. */
NTSTATUS Call(KB_HEADER* h, unsigned char* data) {
    ULONG written = 12345;
    NTSTATUS status = KbCoreDispatch(&g_core, h, data, kCap, &written);
    if (written != h->out_size) return (NTSTATUS)0xDEAD0001;  /* sentinel: mismatch */
    return status;
}

}  // namespace

int main() {
    std::memset(&g_core, 0, sizeof(g_core));
    g_core.ready = 1;
    unsigned char data[kCap];

    /* 0. Lifecycle guards: a dead or null core never reaches a primitive. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdPing);
        KB_CHECK(KbCoreDispatch(nullptr, &h, data, kCap, nullptr) == STATUS_DEVICE_NOT_READY);
        g_core.ready = 0;
        KB_CHECK(Call(&h, data) == STATUS_DEVICE_NOT_READY);
        KB_CHECK_EQ(stub::read_rec.calls + stub::write_rec.calls, 0u);
        g_core.ready = 1;
    }

    /* 0b. NULL data region with a command that declares in/out bytes must be
          rejected before any primitive writes through the NULL buf. This is a
          kernel-mode write to address 0 if the guard is missing. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdVersion);
        h.out_capacity = sizeof(KERNBRIDGE_VERSION_INFO);
        KB_CHECK(KbCoreDispatch(&g_core, &h, nullptr, kCap, nullptr)
                 == STATUS_INVALID_PARAMETER);
        KB_CHECK_EQ(h.status, static_cast<int32_t>(STATUS_INVALID_PARAMETER));

        KB_HEADER w = Make(KbDrvCmdWriteMemory);
        w.p0 = 1; w.p1 = 0x1000; w.p2 = 16; w.in_size = 16;
        KB_CHECK(KbCoreDispatch(&g_core, &w, nullptr, kCap, nullptr)
                 == STATUS_INVALID_PARAMETER);
        KB_CHECK_EQ(stub::write_rec.calls, 0u);

        /* A pure header-only command (Ping) needs no data region and must
           still succeed with a NULL buf. */
        KB_HEADER p = Make(KbDrvCmdPing);
        p.p0 = 7;
        KB_CHECK(KbCoreDispatch(&g_core, &p, nullptr, 0, nullptr) == STATUS_SUCCESS);
        KB_CHECK_EQ(p.p0, 7ull);
    }

    /* 1. Ping: p0 round-trips, no primitive runs. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdPing);
        h.p0 = 0x1234ABCD;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(h.p0, 0x1234ABCDull);
        KB_CHECK_EQ(stub::read_rec.calls, 0u);
    }

    /* 2. Version: real KbCoreBuildVersion output, correct used size. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdVersion);
        h.out_capacity = sizeof(KERNBRIDGE_VERSION_INFO);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KERNBRIDGE_VERSION_INFO info{};
        std::memcpy(&info, data, sizeof(info));
        KB_CHECK_EQ(info.magic, KERNBRIDGE_PROTOCOL_MAGIC);
        KB_CHECK_EQ(info.version, KERNBRIDGE_PROTOCOL_VERSION);
        KB_CHECK_EQ(info.capabilities, KbCoreCapabilities());
        KB_CHECK_EQ(h.out_size, static_cast<uint32_t>(sizeof(KERNBRIDGE_VERSION_INFO)));
    }

    /* 3. Read: routes to KbReadMemory with wire params; data region filled. */
    {
        stub::Reset();
        std::memset(stub::memory, 0x3C, sizeof(stub::memory));
        KB_HEADER h = Make(KbDrvCmdReadMemory);
        h.p0 = 4242; h.p1 = 0x1000; h.p2 = 64; h.out_capacity = 64;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::read_rec.calls, 1u);
        KB_CHECK_EQ(stub::read_rec.p0, 4242ull);
        KB_CHECK_EQ(stub::read_rec.p1, 0x1000ull);
        KB_CHECK_EQ(stub::read_rec.size, 64u);
        for (int i = 0; i < 64; ++i) KB_CHECK_EQ(data[i], 0x3Cu);
        KB_CHECK_EQ(h.out_size, 64u);
    }

    /* 4. Write: preamble must NOT zero the payload; bytes reach the stub. */
    {
        stub::Reset();
        unsigned char pattern[64];
        for (int i = 0; i < 64; ++i) pattern[i] = static_cast<unsigned char>(i + 1);
        std::memcpy(data, pattern, sizeof(pattern));
        KB_HEADER h = Make(KbDrvCmdWriteMemory);
        h.p0 = 4242; h.p1 = 0x2000; h.p2 = 64; h.in_size = 64; h.out_capacity = 64;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::write_rec.calls, 1u);
        KB_CHECK_EQ(stub::write_rec.p1, 0x2000ull);
        KB_CHECK(stub::write_rec.last_payload.size() == 64);
        for (int i = 0; i < 64; ++i)
            KB_CHECK_EQ(stub::write_rec.last_payload[i], pattern[i]);
        KB_CHECK(std::memcmp(stub::memory, pattern, 64) == 0);
    }

    /* 5. Query: struct reply, used size set. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdQueryRegion);
        h.p0 = 7; h.p1 = 0x3000; h.out_capacity = sizeof(KB_REGION_INFO);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::query_rec.calls, 1u);
        KB_CHECK_EQ(h.out_size, static_cast<uint32_t>(sizeof(KB_REGION_INFO)));
        KB_REGION_INFO info{};
        std::memcpy(&info, data, sizeof(info));
        KB_CHECK_EQ(info.base_address, 0x3000ull);
    }

    /* 6. Protect: new protect in p2/p3-in, OLD protect written back to p3. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdProtectMemory);
        h.p0 = 9; h.p1 = 0x4000; h.p2 = 0x1000; h.p3 = 0x02;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::protect_rec.calls, 1u);
        KB_CHECK_EQ(stub::protect_rec.p2, 0x02u);
        KB_CHECK_EQ(h.p3, 0x04ull);  /* old protection from stub */
    }

    /* 7. Alloc: base written back to p1. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdAllocMemory);
        h.p0 = 11; h.p1 = 0x1000; h.p2 = 0x04;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::alloc_rec.calls, 1u);
        KB_CHECK_EQ(h.p1, stub::kAllocBase);
    }

    /* 8. Free: size 0 (MEM_RELEASE) still routes with address. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdFreeMemory);
        h.p0 = 13; h.p1 = 0x5000; h.p2 = 0;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::free_rec.calls, 1u);
        KB_CHECK_EQ(stub::free_rec.p1, 0x5000ull);
        KB_CHECK_EQ(stub::free_rec.size, 0u);
    }

    /* 9. Thread: tid written back to p3. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdCreateThread);
        h.p0 = 15; h.p1 = 0x6000; h.p2 = 0; h.p3 = 0;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::createthread_rec.calls, 1u);
        KB_CHECK_EQ(stub::createthread_rec.p1, 0x6000ull);
        KB_CHECK_EQ(h.p3, stub::kNewTid);
    }

    /* 10. ProcInfo / ModuleEnum / ThreadEnum / GetContext routing. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdProcInfo);
        h.p0 = 17; h.out_capacity = sizeof(KB_PROC_INFO);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::procinfo_rec.calls, 1u);
        KB_CHECK_EQ(h.out_size, static_cast<uint32_t>(sizeof(KB_PROC_INFO)));
    }
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdModuleEnum);
        h.p0 = 19; h.out_capacity = 512;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::module_rec.calls, 1u);
        KB_CHECK_EQ(stub::module_rec.size, 512u);
    }
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdThreadEnum);
        h.p0 = 21; h.out_capacity = 512;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::threadenum_rec.calls, 1u);
        KB_CHECK_EQ(stub::threadenum_rec.size, 512u);
    }
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdGetContext);
        h.p0 = 23; h.p1 = 1000; h.out_capacity = sizeof(KB_CONTEXT_VIEW);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::ctx_rec.calls, 1u);
        KB_CHECK_EQ(stub::ctx_rec.p1, 1000ull);
        KB_CHECK_EQ(h.out_size, static_cast<uint32_t>(sizeof(KB_CONTEXT_VIEW)));
    }

    /* 11. Suspend / Resume: correct tid, no reply payload. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdSuspendThread);
        h.p0 = 25; h.p1 = 2000;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::suspend_rec.calls, 1u);
        KB_CHECK_EQ(stub::suspend_rec.p1, 2000ull);
    }
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdResumeThread);
        h.p0 = 25; h.p1 = 2000;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::resume_rec.calls, 1u);
    }

    /* 12. Stop: dispatch returns success but does NOT tear down here (the
       worker does it after the reply). No primitive runs. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdStop);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(h.out_size, 0u);
        KB_CHECK_EQ(stub::read_rec.calls + stub::write_rec.calls +
                    stub::free_rec.calls, 0u);
        KB_CHECK_EQ(g_core.ready, 1);  /* still ready: teardown is elsewhere */
    }

    /* 13. Primitive failure propagates into header.status, not hidden. */
    {
        stub::Reset();
        stub::forced = STATUS_INVALID_PARAMETER;
        KB_HEADER h = Make(KbDrvCmdReadMemory);
        h.p0 = 1; h.p1 = 0x1000; h.p2 = 16; h.out_capacity = 16;
        KB_CHECK(Call(&h, data) == STATUS_INVALID_PARAMETER);
        KB_CHECK_EQ(h.status, static_cast<int32_t>(STATUS_INVALID_PARAMETER));
    }

    /* 14. A rejected request never reaches a primitive and is not cleared. */
    {
        stub::Reset();
        std::memset(data, 0xA5, kCap);
        KB_HEADER h = Make(KbDrvCmdWriteMemory);
        h.p2 = kCap + 1; h.in_size = kCap + 1;
        KB_CHECK(Call(&h, data) == STATUS_BUFFER_TOO_SMALL);
        KB_CHECK_EQ(stub::write_rec.calls, 0u);
        KB_CHECK_EQ(data[0], 0xA5u);
    }

    /* 15. KernelRead: absolute VA out of p0, no pid, data region filled. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdKernelRead);
        h.p0 = 0xFFFFF80001234567ull; h.p2 = 32; h.out_capacity = 32;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::kernelread_rec.calls, 1u);
        KB_CHECK_EQ(stub::kernelread_rec.p0, 0xFFFFF80001234567ull);
        KB_CHECK_EQ(stub::kernelread_rec.size, 32u);
        for (int i = 0; i < 32; ++i) KB_CHECK_EQ(data[i], 0x7Eu);
        KB_CHECK_EQ(h.out_size, 32u);
    }

    /* 16. KernelWrite: preamble must NOT zero the payload, VA routed raw. */
    {
        stub::Reset();
        unsigned char pattern[32];
        for (int i = 0; i < 32; ++i) pattern[i] = static_cast<unsigned char>(0xF0u + i);
        std::memcpy(data, pattern, sizeof(pattern));
        KB_HEADER h = Make(KbDrvCmdKernelWrite);
        h.p0 = 0xFFFFF80001234567ull; h.p2 = 32; h.in_size = 32; h.out_capacity = 32;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::kernelwrite_rec.calls, 1u);
        KB_CHECK_EQ(stub::kernelwrite_rec.p0, 0xFFFFF80001234567ull);
        KB_CHECK(stub::kernelwrite_rec.last_payload.size() == 32);
        for (int i = 0; i < 32; ++i)
            KB_CHECK_EQ(stub::kernelwrite_rec.last_payload[i], pattern[i]);
    }

    /* 17. Call: KB_CALL_ARGS survives the preamble, KB_CALL_RESULT is written
          back into the same data region with the exact struct size. */
    {
        stub::Reset();
        KB_CALL_ARGS args{};
        args.target = 0xFFFFF80001234000ull;
        args.argc = 3;
        args.arg[0] = 11; args.arg[1] = 22; args.arg[2] = 33;
        std::memcpy(data, &args, sizeof(args));
        KB_HEADER h = Make(KbDrvCmdCallKernel);
        h.in_size = sizeof(args); h.out_capacity = sizeof(KB_CALL_RESULT);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::call_rec.calls, 1u);
        KB_CHECK_EQ(stub::call_rec.p0, args.target);
        KB_CHECK_EQ(stub::call_rec.size, 3u);
        /* argc survived: the stub echoed it through reserved0. */
        KB_CALL_RESULT result{};
        std::memcpy(&result, data, sizeof(result));
        KB_CHECK_EQ(result.return_value, 0xABCDEF0123456789ull);
        KB_CHECK_EQ(result.exception_code, 0);
        KB_CHECK_EQ(result.reserved0, 3u);
        KB_CHECK_EQ(h.out_size, static_cast<uint32_t>(sizeof(KB_CALL_RESULT)));
    }

    /* 18. A rejected kernel-write request never reaches the primitive and
          does not clear the caller's data region. */
    {
        stub::Reset();
        std::memset(data, 0xA5, kCap);
        KB_HEADER h = Make(KbDrvCmdKernelWrite);
        h.p0 = 0x1000; h.p2 = kCap + 1; h.in_size = kCap + 1;
        KB_CHECK(Call(&h, data) == STATUS_BUFFER_TOO_SMALL);
        KB_CHECK_EQ(stub::kernelwrite_rec.calls, 0u);
        KB_CHECK_EQ(data[0], 0xA5u);
    }

    /* 19. New typed queries route through the production switch. */
    {
        stub::Reset();
        KB_HEADER h = Make(KbDrvCmdProcessIdentity);
        h.p0 = 1234;
        h.out_capacity = sizeof(KB_PROCESS_IDENTITY);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::identity_rec.calls, 1u);
        KB_CHECK_EQ(h.out_size, static_cast<uint32_t>(sizeof(KB_PROCESS_IDENTITY)));

        h = Make(KbDrvCmdRegionEnum);
        h.p0 = 1234;
        h.out_capacity = sizeof(KB_REGION_INFO);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::region_rec.calls, 1u);

        h = Make(KbDrvCmdThreadInfo);
        h.p0 = 1234;
        h.p1 = 5678;
        h.out_capacity = sizeof(KB_THREAD_INFO);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::threadinfo_rec.calls, 1u);
    }

    /* 20. Context-control commands route through the production switch with
          their payload intact and the user VA forwarded verbatim. */
    {
        stub::Reset();
        KB_CONTEXT_VIEW view{};
        view.rip = 0x140001000ull;
        view.rsp = 0x9000ull;
        std::memcpy(data, &view, sizeof(view));
        KB_HEADER h = Make(KbDrvCmdSetContext);
        h.p0 = 1234; h.p1 = 5678;
        h.in_size = sizeof(view);
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::setctx_rec.calls, 1u);
        KB_CHECK_EQ(stub::setctx_rec.p0, 1234u);
        KB_CHECK_EQ(stub::setctx_rec.p1, 5678u);
        KB_CHECK_EQ(stub::setctx_rec.last_payload.size(), sizeof(KB_CONTEXT_VIEW));
        KB_CONTEXT_VIEW forwarded{};
        std::memcpy(&forwarded, stub::setctx_rec.last_payload.data(), sizeof(forwarded));
        KB_CHECK_EQ(forwarded.rip, 0x140001000ull);
        KB_CHECK_EQ(forwarded.rsp, 0x9000ull);

        h = Make(KbDrvCmdStashContext);
        h.p0 = 1234; h.p1 = 5678; h.p2 = 0x20000000ull;
        KB_CHECK(Call(&h, data) == STATUS_SUCCESS);
        KB_CHECK_EQ(stub::stashctx_rec.calls, 1u);
        KB_CHECK_EQ(stub::stashctx_rec.p2, 0x20000000ull);
    }

    std::puts("test_dispatch_execute: PASS (real dispatch.c, extended commands routed)");
    return 0;
}
