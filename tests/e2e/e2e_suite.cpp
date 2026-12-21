/*
 * e2e_suite.cpp -- shared case body for e2e-mock and e2e-live.
 *
 * Every case returns PASS / FAIL / SKIP with a human-readable detail string.
 * Assertions go beyond "status==0": readback is compared byte-for-byte against
 * a non-uniform pattern (a fixed-value worker cannot fake it), enumeration
 * results are validated in full, and stateful side effects are checked through
 * optional worker oracles where the wire reply alone is insufficient.
 */
#include "e2e_suite.hpp"
#include <cstdio>
#include <cstring>
#include <string>

namespace kernbridge_e2e {
namespace {

struct Builder {
    std::string name;
    std::string detail;
    CaseResult result = CaseResult::Pass;

    void Fail(const std::string& reason) {
        result = CaseResult::Fail;
        if (!detail.empty()) detail += "; ";
        detail += reason;
    }
    void Skip(const std::string& reason) {
        result = CaseResult::Skip;
        detail = reason;
    }
    void Note(const std::string& note) {
        if (!detail.empty()) detail += "; ";
        detail += note;
    }
    CaseOutcome Done() { return CaseOutcome{name, result, detail}; }
};

#define KB_E2E_CHECK(b, expr, msg) \
    do { if (!(expr)) { (b).Fail(msg); } } while (0)

constexpr size_t kPatternSize = 256;

/* Non-uniform but deterministic. A worker that fills a fixed byte on Read, or
   that ignores Write, cannot satisfy the byte-for-byte comparison below. */
unsigned char PatternByte(size_t i) {
    return static_cast<unsigned char>((i * 37u + 0x5Au) & 0xFFu);
}

std::string Hex(uint64_t value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(value));
    return buf;
}

Builder Version(KernBridgeClient* c) {
    Builder b{"version"};
    std::string error;
    KERNBRIDGE_VERSION_INFO info{};
    if (!c->GetVersion(&info, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, info.magic == KERNBRIDGE_PROTOCOL_MAGIC, "bad magic");
    KB_E2E_CHECK(b, info.version == KERNBRIDGE_PROTOCOL_VERSION, "bad version");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_MEMORY) != 0, "no memory cap");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_PROCESS) != 0, "no process cap");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_THREAD) != 0, "no thread cap");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_SECTION) != 0, "no section cap");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_PROCESS_DETAIL) != 0, "no process detail cap");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_REGION_ENUM) != 0, "no region enum cap");
    KB_E2E_CHECK(b, (info.capabilities & KB_CAP_THREAD_DETAIL) != 0, "no thread detail cap");
    b.Note("v" + std::to_string(info.version) + " caps=" + Hex(info.capabilities));
    return b;
}

Builder Ping(KernBridgeClient* c) {
    Builder b{"ping"};
    std::string error;
    const uint32_t nonce = 0x1234ABCDu;
    KERNBRIDGE_PING reply{};
    if (!c->Ping(nonce, &reply, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, reply.nonce == nonce, "nonce mismatch");
    return b;
}

Builder ProcInfo(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"proc_info"};
    if (cfg.pid == 0) { b.Skip("pid not provided"); return b; }
    std::string error;
    KB_PROC_INFO info{};
    if (!c->ProcInfo(cfg.pid, &info, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, info.pid == cfg.pid, "pid echo mismatch");
    KB_E2E_CHECK(b, info.image_base != 0, "image_base is zero");
    KB_E2E_CHECK(b, info.peb != 0, "peb is zero");
    KB_E2E_CHECK(b, info.threads != 0, "thread count is zero");
    b.Note("image=" + Hex(info.image_base));
    return b;
}

Builder ProcessIdentity(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"process_identity"};
    if (cfg.pid == 0) { b.Skip("pid not provided"); return b; }
    std::string error;
    KB_PROCESS_IDENTITY identity{};
    if (!c->ProcessIdentity(cfg.pid, &identity, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, identity.pid == cfg.pid, "pid mismatch");
    KB_E2E_CHECK(b, identity.image_base != 0, "image_base is zero");
    KB_E2E_CHECK(b, identity.peb != 0, "peb is zero");
    KB_E2E_CHECK(b, identity.image_name[15] == '\0', "image name is not terminated");
    return b;
}

Builder ModuleEnum(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"module_enum"};
    if (cfg.pid == 0) { b.Skip("pid not provided"); return b; }
    std::string error;
    KB_MODULE_ENTRY modules[64]{};
    size_t count = 0;
    if (!c->ModuleEnum(cfg.pid, modules, 64, &count, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, count >= 1 && count <= 64, "count out of range");
    for (size_t i = 0; i < count; ++i) {
        KB_E2E_CHECK(b, modules[i].base != 0, "entry " + std::to_string(i) + " base is zero");
        KB_E2E_CHECK(b, modules[i].size != 0, "entry " + std::to_string(i) + " size is zero");
        /* VAD carries no PE header: entry_point must never be fabricated. */
        KB_E2E_CHECK(b, modules[i].entry_point == 0,
                     "entry " + std::to_string(i) + " fabricated entry_point");
        KB_E2E_CHECK(b, modules[i].path_length <= 259,
                     "entry " + std::to_string(i) + " path_length overflow");
    }
    b.Note("count=" + std::to_string(count));
    return b;
}

Builder ThreadEnum(KernBridgeClient* c, const SuiteConfig& cfg, uint32_t* first_tid) {
    Builder b{"thread_enum"};
    if (cfg.pid == 0) { b.Skip("pid not provided"); return b; }
    std::string error;
    KB_THREAD_ENTRY threads[64]{};
    size_t count = 0;
    if (!c->ThreadEnum(cfg.pid, threads, 64, &count, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, count >= 1 && count <= 64, "count out of range");
    for (size_t i = 0; i < count; ++i) {
        KB_E2E_CHECK(b, threads[i].tid != 0, "entry " + std::to_string(i) + " tid is zero");
        KB_E2E_CHECK(b, threads[i].pid == cfg.pid,
                     "entry " + std::to_string(i) + " pid mismatch");
    }
    if (count != 0) *first_tid = threads[0].tid;
    b.Note("count=" + std::to_string(count) + " first_tid=" + std::to_string(*first_tid));
    return b;
}

Builder ThreadInfo(KernBridgeClient* c, const SuiteConfig& cfg, uint32_t tid) {
    Builder b{"thread_info"};
    if (tid == 0 || cfg.pid == 0) { b.Skip("no tid"); return b; }
    std::string error;
    KB_THREAD_INFO info{};
    if (!c->ThreadInfo(cfg.pid, tid, &info, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, info.pid == cfg.pid, "pid mismatch");
    KB_E2E_CHECK(b, info.tid == tid, "tid mismatch");
    return b;
}

Builder GetContext(KernBridgeClient* c, const SuiteConfig& cfg, uint32_t tid) {
    Builder b{"get_context"};
    if (tid == 0) { b.Skip("no tid"); return b; }
    std::string error;
    KB_CONTEXT_VIEW view{};
    if (!c->GetContext(cfg.pid, tid, &view, &error)) { b.Fail(error); return b; }
    /* amd64 user context: RIP/RSP non-zero, flat CS=0x33 / SS=0x2B. */
    KB_E2E_CHECK(b, view.rip != 0, "rip is zero");
    KB_E2E_CHECK(b, view.rsp != 0, "rsp is zero");
    KB_E2E_CHECK(b, view.seg_cs == 0x33, "bad seg_cs");
    KB_E2E_CHECK(b, view.seg_ss == 0x2B, "bad seg_ss");
    KB_E2E_CHECK(b, (view.eflags & 0x2) != 0, "reserved EFLAGS bit not set");
    b.Note("rip=" + Hex(view.rip) + " rsp=" + Hex(view.rsp));
    return b;
}

Builder Alloc(KernBridgeClient* c, SuiteConfig* cfg) {
    Builder b{"alloc"};
    if (cfg->pid == 0) { b.Skip("pid not provided"); return b; }
    std::string error;
    uint64_t base = 0;
    if (!c->AllocMemory(cfg->pid, 0x1000, 0x04, &base, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, base != 0, "base is zero");
    cfg->alloc_base = base;
    b.Note("base=" + Hex(base));
    return b;
}

Builder Write(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"write"};
    if (cfg.alloc_base == 0) { b.Skip("alloc did not produce a base"); return b; }
    unsigned char pattern[kPatternSize];
    for (size_t i = 0; i < kPatternSize; ++i) pattern[i] = PatternByte(i);
    std::string error;
    if (!c->WriteMemory(cfg.pid, cfg.alloc_base, pattern, sizeof(pattern), &error)) {
        b.Fail(error); return b;
    }
    b.Note("bytes=" + std::to_string(sizeof(pattern)));
    return b;
}

Builder Read(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"read"};
    if (cfg.alloc_base == 0) { b.Skip("alloc did not produce a base"); return b; }
    unsigned char out[kPatternSize] = {};
    std::string error;
    if (!c->ReadMemory(cfg.pid, cfg.alloc_base, out, sizeof(out), &error)) { b.Fail(error); return b; }
    size_t mismatches = 0;
    size_t first_bad = 0;
    for (size_t i = 0; i < kPatternSize; ++i) {
        if (out[i] != PatternByte(i)) { if (mismatches == 0) first_bad = i; ++mismatches; }
    }
    KB_E2E_CHECK(b, mismatches == 0,
                 "readback mismatch (" + std::to_string(mismatches) + " bytes differ, first@" +
                 std::to_string(first_bad) + " got=0x" + std::to_string(out[first_bad]) + ")");
    return b;
}

Builder Query(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"query"};
    if (cfg.alloc_base == 0) { b.Skip("alloc did not produce a base"); return b; }
    std::string error;
    KB_REGION_INFO info{};
    if (!c->QueryRegion(cfg.pid, cfg.alloc_base, &info, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, info.base_address == cfg.alloc_base, "base_address mismatch");
    KB_E2E_CHECK(b, info.allocation_base == cfg.alloc_base, "allocation_base mismatch");
    KB_E2E_CHECK(b, info.region_size >= 0x1000, "region too small");
    KB_E2E_CHECK(b, info.state == 0x1000, "region not committed");
    KB_E2E_CHECK(b, info.protect == 0x04, "region not PAGE_READWRITE");
    KB_E2E_CHECK(b, info.type == 0x20000, "region type not MEM_PRIVATE");
    b.Note("size=" + Hex(info.region_size));
    return b;
}

Builder RegionEnum(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"region_enum"};
    if (cfg.pid == 0) { b.Skip("pid not provided"); return b; }
    std::string error;
    KB_REGION_INFO regions[64]{};
    size_t count = 0;
    uint64_t cursor = 0;
    if (!c->RegionEnum(cfg.pid, cursor, regions, 64, &count, &cursor, &error)) {
        b.Fail(error); return b;
    }
    KB_E2E_CHECK(b, count >= 1 && count <= 64, "region page is empty");
    for (size_t i = 0; i < count; ++i) {
        KB_E2E_CHECK(b, regions[i].base_address != 0, "region base is zero");
        KB_E2E_CHECK(b, regions[i].region_size != 0, "region size is zero");
    }
    b.Note("count=" + std::to_string(count) + " next=" + Hex(cursor));
    return b;
}

Builder Protect(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"protect"};
    if (cfg.alloc_base == 0) { b.Skip("alloc did not produce a base"); return b; }
    std::string error;
    uint32_t old_protect = 0;
    if (!c->ProtectMemory(cfg.pid, cfg.alloc_base, 0x1000, 0x02, &old_protect, &error)) {
        b.Fail(error); return b;
    }
    KB_E2E_CHECK(b, old_protect == 0x04, "old protection mismatch");
    /* Verify the new protection took effect, not just that the call returned. */
    KB_REGION_INFO info{};
    if (c->QueryRegion(cfg.pid, cfg.alloc_base, &info, &error)) {
        KB_E2E_CHECK(b, info.protect == 0x02, "new protection not observed");
    } else {
        b.Fail("query after protect: " + error);
    }
    return b;
}

Builder Free(KernBridgeClient* c, SuiteConfig* cfg) {
    Builder b{"free"};
    if (cfg->alloc_base == 0) { b.Skip("alloc did not produce a base"); return b; }
    const uint64_t base = cfg->alloc_base;
    std::string error;
    if (!c->FreeMemory(cfg->pid, base, 0x1000, &error)) { b.Fail(error); return b; }
    /* A freed region must no longer be readable. This pins Free's real effect
       instead of trusting the status code alone. */
    unsigned char probe[8] = {};
    if (c->ReadMemory(cfg->pid, base, probe, sizeof(probe), &error)) {
        b.Fail("read after free unexpectedly succeeded");
    }
    cfg->alloc_base = 0;
    return b;
}

Builder Thread(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"thread"};
    if (cfg.thread_start == 0 || cfg.pid == 0) {
        b.Skip("no --thread-start / --pid provided");
        return b;
    }
    std::string error;
    uint32_t tid = 0;
    if (!c->CreateThread(cfg.pid, cfg.thread_start, 0, 0, &tid, &error)) { b.Fail(error); return b; }
    KB_E2E_CHECK(b, tid != 0, "returned tid is zero");
    /* The status reply cannot prove the entry point was recorded. Mock mode
       exposes it through the thread_start oracle; live mode verifies actual
       execution through an external counter in kblive. */
    if (cfg.thread_start) {
        uint64_t recorded = 0;
        KB_E2E_CHECK(b, cfg.thread_start_oracle &&
                     cfg.thread_start_oracle(tid, &recorded) && recorded == cfg.thread_start,
                     "CreateThread did not record the requested entry point");
    }
    /* Bottom-layer guard: a kernel-range start address must be rejected by
       the worker, not accepted and left to fault when the thread runs. */
    {
        std::string bad_error;
        uint32_t bad_tid = 0;
        const bool accepted = c->CreateThread(cfg.pid, 0xFFFFF80001234000ull,
                                              0, 0, &bad_tid, &bad_error);
        KB_E2E_CHECK(b, !accepted,
                     "CreateThread accepted a kernel-range start address");
        KB_E2E_CHECK(b, bad_tid == 0, "rejected CreateThread still returned a tid");
    }
    b.Note("tid=" + std::to_string(tid));
    return b;
}

Builder SuspendResume(KernBridgeClient* c, const SuiteConfig& cfg, uint32_t tid) {
    Builder b{"suspend_resume"};
    if (tid == 0 || cfg.pid == 0) { b.Skip("no --tid / --pid provided"); return b; }
    std::string error;
    if (!c->SuspendThread(cfg.pid, tid, &error)) { b.Fail(error); return b; }
    if (cfg.is_thread_suspended) {
        KB_E2E_CHECK(b, cfg.is_thread_suspended(tid), "worker did not record suspended state");
    }
    /* Resume even if a later assertion fails: never leave a suspended thread. */
    if (!c->ResumeThread(cfg.pid, tid, &error)) { b.Fail(error); return b; }
    if (cfg.is_thread_suspended) {
        KB_E2E_CHECK(b, !cfg.is_thread_suspended(tid), "worker did not clear suspended state");
    }
    b.Note("tid=" + std::to_string(tid));
    return b;
}

/* Unrestricted command chain: write a non-uniform pattern into a kernel VA,
   read it back byte-for-byte, then call a known kernel function and verify
   both the return value and the worker's captured target/arguments. */
Builder KernelReadWrite(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"kernel_read_write"};
    if (cfg.kernel_base == 0) { b.Skip("no kernel VA provided"); return b; }
    std::string error;
    unsigned char pattern[kPatternSize];
    for (size_t i = 0; i < kPatternSize; ++i) pattern[i] = PatternByte(i ^ 0x3Fu);
    if (!c->KernelWrite(cfg.kernel_base, pattern, sizeof(pattern), &error)) {
        b.Fail("kernel write: " + error); return b;
    }
    unsigned char out[kPatternSize] = {};
    if (!c->KernelRead(cfg.kernel_base, out, sizeof(out), &error)) {
        b.Fail("kernel read: " + error); return b;
    }
    size_t mismatches = 0;
    size_t first_bad = 0;
    for (size_t i = 0; i < kPatternSize; ++i) {
        if (out[i] != pattern[i]) { if (mismatches == 0) first_bad = i; ++mismatches; }
    }
    KB_E2E_CHECK(b, mismatches == 0,
                 "kernel readback mismatch (" + std::to_string(mismatches) +
                 " bytes differ, first@" + std::to_string(first_bad) + ")");
    b.Note("base=" + Hex(cfg.kernel_base));
    return b;
}

Builder KernelCall(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"kernel_call"};
    if (cfg.kernel_fn == 0) { b.Skip("no kernel function VA provided"); return b; }
    std::string error;
    const uint64_t args[3] = {11, 22, 33};
    uint64_t ret = 0;
    int32_t exception = -1;
    if (!c->CallKernel(cfg.kernel_fn, args, 3, &ret, &exception, &error)) {
        b.Fail("kernel call: " + error); return b;
    }
    KB_E2E_CHECK(b, exception == 0, "unexpected fault code");
    KB_E2E_CHECK(b, ret == 66, "unexpected return value");
    /* Oracle: prove the wire reached the worker with the exact target/args. */
    if (cfg.last_kernel_call) {
        uint64_t target = 0;
        uint32_t argc = 0;
        KB_E2E_CHECK(b, cfg.last_kernel_call(&target, &argc),
                     "no kernel call observed by worker");
        KB_E2E_CHECK(b, target == cfg.kernel_fn, "worker saw wrong call target");
        KB_E2E_CHECK(b, argc == 3, "worker saw wrong argc");
    }
    b.Note("ret=" + std::to_string(ret) + " calls=" +
           std::to_string(cfg.kernel_call_count ? cfg.kernel_call_count() : 0));
    return b;
}

Builder KernelCallFault(KernBridgeClient* c, const SuiteConfig& cfg) {
    Builder b{"kernel_call_fault"};
    if (cfg.kernel_fn == 0) { b.Skip("no kernel function VA provided"); return b; }
    /* An unregistered target stands in for an invalid function address. The
       command must still succeed and carry the fault in exception_code. */
    const uint64_t bad_target = cfg.kernel_fn + 0x1000ull;
    std::string error;
    uint64_t ret = 0xFFFFFFFFFFFFFFFFull;
    int32_t exception = 0;
    if (!c->CallKernel(bad_target, nullptr, 0, &ret, &exception, &error)) {
        b.Fail("faulting kernel call: " + error); return b;
    }
    KB_E2E_CHECK(b, exception != 0, "fault was not reported");
    KB_E2E_CHECK(b, ret == 0, "return value not zeroed on fault");
    return b;
}

Builder Stop(KernBridgeClient* c) {
    Builder b{"stop"};
    std::string error;
    if (!c->Stop(&error)) { b.Fail(error); return b; }
    /* Terminal: any later command must be rejected, not silently answered. */
    KERNBRIDGE_PING reply{};
    if (c->Ping(0xDEADBEEFu, &reply, &error)) {
        b.Fail("worker answered Ping after Stop");
    }
    return b;
}

/* ------------------------------------------------------------------ *
 * wire_* : malformed requests the typed facade can never produce.
 *
 * These matter because the kernel switch used to trust header->p2 for a
 * write. A single bad field meant an unbounded kernel read past the shared
 * view. The cases below pin every rejection path; in mock mode they run
 * through KbValidateRequest, the exact function dispatch.c calls.
 * ------------------------------------------------------------------ */
Builder WireReject(kernbridge::Transport* raw, const char* name, uint32_t cmd,
                   uint32_t magic, uint32_t version, uint64_t p0, uint64_t p2,
                   uint32_t in_size, uint32_t out_capacity, int32_t expected) {
    Builder b{name};
    if (raw == nullptr) { b.Skip("no raw transport"); return b; }

    KB_HEADER request{};
    request.magic = magic;
    request.version = version;
    request.cmd = cmd;
    request.status = KB_STATUS_PENDING;
    request.p0 = p0;
    request.p2 = p2;
    request.in_size = in_size;
    request.out_capacity = out_capacity;

    KB_HEADER reply{};
    size_t written = 0;
    std::string error;
    const bool ok = raw->Call(request, nullptr, 0, &reply, &written, &error);
    if (ok) {
        b.Fail("malformed request was accepted");
        return b;
    }
    if (reply.status != expected) {
        b.Fail("expected status " + std::to_string(expected) + " got " +
               std::to_string(reply.status));
        return b;
    }
    b.Note("status=" + Hex(static_cast<uint32_t>(reply.status)));
    return b;
}

}  // namespace

const char* CaseResultName(CaseResult result) {
    switch (result) {
    case CaseResult::Pass: return "PASS";
    case CaseResult::Fail: return "FAIL";
    case CaseResult::Skip: return "SKIP";
    }
    return "UNKNOWN";
}

std::vector<CaseOutcome> RunSuite(KernBridgeClient* client, const SuiteConfig& config) {
    SuiteConfig cfg = config;
    std::vector<CaseOutcome> results;
    uint32_t first_tid = cfg.tid;

    results.push_back(Version(client).Done());
    results.push_back(Ping(client).Done());

    /* Malformed-wire cases: same list in mock and live mode. */
    results.push_back(WireReject(cfg.raw, "wire_bad_magic", KbDrvCmdPing, 0xDEADBEEF, 1,
                                 0, 0, 0, 0,
                                 KB_STATUS_INVALID_DEVICE_REQUEST).Done());
    results.push_back(WireReject(cfg.raw, "wire_bad_version", KbDrvCmdPing,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION + 1u,
                                 0, 0, 0, 0, KB_STATUS_REVISION_MISMATCH).Done());
    results.push_back(WireReject(cfg.raw, "wire_bad_cmd", 0xFFFFu,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 0, 0, 0, 0, KB_STATUS_INVALID_DEVICE_REQUEST).Done());
    results.push_back(WireReject(cfg.raw, "wire_write_oversize", KbDrvCmdWriteMemory,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 4242, static_cast<uint64_t>(KB_MAX_DATA_SIZE) + 1u,
                                 KB_MAX_DATA_SIZE, 0,
                                 KB_STATUS_BUFFER_TOO_SMALL).Done());
    results.push_back(WireReject(cfg.raw, "wire_write_short_in_size", KbDrvCmdWriteMemory,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 4242, 64, 0, 0,
                                 KB_STATUS_BUFFER_TOO_SMALL).Done());
    results.push_back(WireReject(cfg.raw, "wire_read_oversize", KbDrvCmdReadMemory,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 4242, 0x1000, 0,
                                 static_cast<uint32_t>(KB_MAX_DATA_SIZE) + 1u,
                                 KB_STATUS_BUFFER_TOO_SMALL).Done());
    results.push_back(WireReject(cfg.raw, "wire_kernel_read_oversize", KbDrvCmdKernelRead,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 0xFFFFF80000000000ull,
                                 static_cast<uint64_t>(KB_MAX_DATA_SIZE) + 1u, 0,
                                 static_cast<uint32_t>(KB_MAX_DATA_SIZE) + 1u,
                                 KB_STATUS_BUFFER_TOO_SMALL).Done());
    results.push_back(WireReject(cfg.raw, "wire_kernel_write_short", KbDrvCmdKernelWrite,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 0xFFFFF80000000000ull, 64, 0, 0,
                                 KB_STATUS_BUFFER_TOO_SMALL).Done());
    results.push_back(WireReject(cfg.raw, "wire_call_short_in", KbDrvCmdCallKernel,
                                 KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
                                 0, 0, 0, sizeof(KB_CALL_RESULT),
                                 KB_STATUS_BUFFER_TOO_SMALL).Done());

    results.push_back(ProcInfo(client, cfg).Done());
    results.push_back(ProcessIdentity(client, cfg).Done());
    results.push_back(ModuleEnum(client, cfg).Done());
    results.push_back(ThreadEnum(client, cfg, &first_tid).Done());
    if (first_tid == 0) first_tid = cfg.tid;
    results.push_back(ThreadInfo(client, cfg, first_tid).Done());
    results.push_back(GetContext(client, cfg, first_tid).Done());
    results.push_back(Alloc(client, &cfg).Done());
    results.push_back(Write(client, cfg).Done());
    results.push_back(Read(client, cfg).Done());
    results.push_back(Query(client, cfg).Done());
    results.push_back(RegionEnum(client, cfg).Done());
    results.push_back(Protect(client, cfg).Done());
    results.push_back(Free(client, &cfg).Done());
    results.push_back(Thread(client, cfg).Done());
    results.push_back(SuspendResume(client, cfg, first_tid).Done());
    results.push_back(KernelReadWrite(client, cfg).Done());
    results.push_back(KernelCall(client, cfg).Done());
    results.push_back(KernelCallFault(client, cfg).Done());
    results.push_back(Stop(client).Done());  // terminal: must be last
    return results;
}

}  // namespace kernbridge_e2e
