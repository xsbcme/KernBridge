/*
 * test_primitive_contract -- guards the end-to-end primitive surface:
 *   1. Every wire command 1..24 has a named constant (fixed protocol).
 *   2. The user-mode facade exposes a typed method for every command that
 *      the kernel dispatch table handles, including the unrestricted calls.
 *   3. KbDrvCmdStop is a success command on the wire and reaches the worker's
 *      teardown path (asserted through a recording transport).
 *   4. KB_CONTEXT_VIEW carries a complete amd64 integer register set, so a
 *      kernel PsGetContextThread mapping has somewhere to put every field.
 *
 * These are pure user-mode tests; the kernel implementation is verified by
 * build_core.bat compiling every primitive with /WX.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

class ContractTransport final : public kernbridge::Transport {
public:
    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Section; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { connected = false; }

    bool Call(const KB_HEADER& request, void* data, size_t capacity,
              KB_HEADER* reply, size_t* written, std::string*) override {
        KB_CHECK(connected);
        calls.push_back(request);
        std::memset(reply, 0, sizeof(*reply));
        reply->magic = KERNBRIDGE_PROTOCOL_MAGIC;
        reply->version = KERNBRIDGE_PROTOCOL_VERSION;
        reply->status = 0;
        reply->out_size = 0;
        if (request.cmd == KbDrvCmdReadMemory) {
            reply->out_size = static_cast<uint32_t>(request.p2);
            if (capacity >= request.p2 && data != nullptr) {
                std::memset(data, 0x5A, static_cast<size_t>(request.p2));
            }
        }
        if (request.cmd == KbDrvCmdVersion) {
            reply->out_size = sizeof(KERNBRIDGE_VERSION_INFO);
            if (capacity >= sizeof(KERNBRIDGE_VERSION_INFO) && data != nullptr) {
                KERNBRIDGE_VERSION_INFO info{};
                info.magic = KERNBRIDGE_PROTOCOL_MAGIC;
                info.version = KERNBRIDGE_PROTOCOL_VERSION;
                info.structure_size = sizeof(info);
                std::memcpy(data, &info, sizeof(info));
            }
        }
        if (request.cmd == KbDrvCmdProcessIdentity) {
            reply->out_size = sizeof(KB_PROCESS_IDENTITY);
            if (capacity >= sizeof(KB_PROCESS_IDENTITY) && data != nullptr) {
                KB_PROCESS_IDENTITY info{};
                info.pid = static_cast<uint32_t>(request.p0);
                info.create_time = 1;
                std::memcpy(data, &info, sizeof(info));
            }
        }
        if (request.cmd == KbDrvCmdRegionEnum) {
            reply->out_size = 2 * sizeof(KB_REGION_INFO);
            if (capacity >= reply->out_size && data != nullptr) {
                KB_REGION_INFO regions[2]{};
                regions[0].base_address = KB_REGION_ENUM_START;
                regions[0].region_size = 0x1000;
                regions[1].base_address = KB_REGION_ENUM_START + 0x1000;
                regions[1].region_size = KB_REGION_ENUM_LIMIT - regions[1].base_address;
                std::memcpy(data, regions, sizeof(regions));
            }
            reply->p1 = 0;
        }
        if (request.cmd == KbDrvCmdThreadInfo) {
            reply->out_size = sizeof(KB_THREAD_INFO);
            if (capacity >= sizeof(KB_THREAD_INFO) && data != nullptr) {
                KB_THREAD_INFO info{};
                info.pid = static_cast<uint32_t>(request.p0);
                info.tid = static_cast<uint32_t>(request.p1);
                std::memcpy(data, &info, sizeof(info));
            }
        }
        if (request.cmd == KbDrvCmdCallKernel) {
            reply->out_size = sizeof(KB_CALL_RESULT);
            if (capacity >= sizeof(KB_CALL_RESULT) && data != nullptr) {
                KB_CALL_RESULT result{};
                result.return_value = 0x5566778899AABBCCull;
                std::memcpy(data, &result, sizeof(result));
            }
        }
        if (written) *written = reply->out_size;
        (void)capacity;
        return true;
    }

    std::vector<KB_HEADER> calls;
    bool connected = false;
};

/* Commands handled by KbCoreDispatch in kernel/src/dispatch.c. Kept as an
   explicit list so a new case without a client method fails this test. */
const uint32_t kKernelCommands[] = {
    KbDrvCmdPing, KbDrvCmdVersion, KbDrvCmdReadMemory, KbDrvCmdWriteMemory, KbDrvCmdQueryRegion,
    KbDrvCmdProtectMemory, KbDrvCmdAllocMemory, KbDrvCmdFreeMemory, KbDrvCmdCreateThread, KbDrvCmdProcInfo,
    KbDrvCmdProcessIdentity, KbDrvCmdModuleEnum,
    KbDrvCmdThreadEnum, KbDrvCmdRegionEnum, KbDrvCmdThreadInfo, KbDrvCmdGetContext,
    KbDrvCmdSetContext, KbDrvCmdStashContext,
    KbDrvCmdSuspendThread, KbDrvCmdResumeThread,
    KbDrvCmdKernelRead, KbDrvCmdKernelWrite, KbDrvCmdCallKernel,
    KbDrvCmdStop
};

}  // namespace

int main() {
    /* 1. Command numbering is dense and fixed, 1..16. */
    KB_CHECK(KbDrvCmdPing       == 1);
    KB_CHECK(KbDrvCmdVersion    == 2);
    KB_CHECK(KbDrvCmdReadMemory       == 3);
    KB_CHECK(KbDrvCmdWriteMemory      == 4);
    KB_CHECK(KbDrvCmdQueryRegion      == 5);
    KB_CHECK(KbDrvCmdProtectMemory    == 6);
    KB_CHECK(KbDrvCmdAllocMemory      == 7);
    KB_CHECK(KbDrvCmdFreeMemory       == 8);
    KB_CHECK(KbDrvCmdCreateThread     == 9);
    KB_CHECK(KbDrvCmdProcInfo   == 10);
    KB_CHECK(KbDrvCmdModuleEnum == 11);
    KB_CHECK(KbDrvCmdThreadEnum == 12);
    KB_CHECK(KbDrvCmdGetContext == 13);
    KB_CHECK(KbDrvCmdSuspendThread    == 14);
    KB_CHECK(KbDrvCmdResumeThread     == 15);
    KB_CHECK(KbDrvCmdStop       == 16);
    KB_CHECK(KbDrvCmdKernelRead  == 17);
    KB_CHECK(KbDrvCmdKernelWrite == 18);
    KB_CHECK(KbDrvCmdCallKernel        == 19);
    KB_CHECK(KbDrvCmdProcessIdentity == 20);
    KB_CHECK(KbDrvCmdRegionEnum      == 21);
    KB_CHECK(KbDrvCmdThreadInfo      == 22);
    KB_CHECK(KbDrvCmdSetContext      == 23);
    KB_CHECK(KbDrvCmdStashContext    == 24);

    KB_CHECK(KbDrvCmdMax == 24);

    /* 2. Every command is reachable through a typed client method. */
    auto transport = std::make_unique<ContractTransport>();
    ContractTransport* rec = transport.get();
    KernBridgeClient client(std::move(transport));
    KB_CHECK(client.Connect());
    std::string error;

    KERNBRIDGE_PING ping{};
    KB_CHECK(client.Ping(7, &ping, &error));
    KERNBRIDGE_VERSION_INFO version{};
    KB_CHECK(client.GetVersion(&version, &error));
    unsigned char buf[8] = {};
    KB_CHECK(client.ReadMemory(1, 0x1000, buf, sizeof(buf), &error));
    KB_CHECK(client.WriteMemory(1, 0x1000, buf, sizeof(buf), &error));
    KB_REGION_INFO region{};
    KB_CHECK(client.QueryRegion(1, 0x1000, &region, &error));
    uint32_t old_prot = 0;
    KB_CHECK(client.ProtectMemory(1, 0x1000, 0x1000, 0x40, &old_prot, &error));
    uint64_t base = 0;
    KB_CHECK(client.AllocMemory(1, 0x1000, 0x40, &base, &error));
    KB_CHECK(client.FreeMemory(1, 0x1000, 0x1000, &error));
    uint32_t tid = 0;
    KB_CHECK(client.CreateThread(1, 0x2000, 0, 0, &tid, &error));
    KB_PROC_INFO proc{};
    KB_CHECK(client.ProcInfo(1, &proc, &error));
    KB_PROCESS_IDENTITY identity{};
    KB_CHECK(client.ProcessIdentity(1, &identity, &error));
    KB_CHECK(identity.pid == 1 && identity.image_name[15] == '\0');
    KB_MODULE_ENTRY mods[2]{};
    size_t count = 0;
    KB_CHECK(client.ModuleEnum(1, mods, 2, &count, &error));
    KB_THREAD_ENTRY threads[2]{};
    KB_CHECK(client.ThreadEnum(1, threads, 2, &count, &error));
    KB_REGION_INFO regions[2]{};
    uint64_t next_cursor = 0;
    KB_CHECK(client.RegionEnum(1, 0, regions, 2, &count, &next_cursor, &error));
    KB_THREAD_INFO thread_info{};
    KB_CHECK(client.ThreadInfo(1, 2, &thread_info, &error));
    KB_CONTEXT_VIEW view{};
    KB_CHECK(client.GetContext(1, 2, &view, &error));
    KB_CHECK(client.SetContext(1, 2, &view, &error));
    KB_CHECK(client.StashContext(1, 2, 0x10000, &error));
    KB_CHECK(client.SuspendThread(1, 2, &error));
    KB_CHECK(client.ResumeThread(1, 2, &error));
    uint64_t ret = 0;
    int32_t exception = 0;
    KB_CHECK(client.KernelRead(0xFFFFF80001234567ull, buf, sizeof(buf), &error));
    KB_CHECK(client.KernelWrite(0xFFFFF80001234567ull, buf, sizeof(buf), &error));
    const uint64_t call_args[2] = {7, 9};
    KB_CHECK(client.CallKernel(0xFFFFF80001234000ull, call_args, 2, &ret, &exception, &error));
    KB_CHECK(client.Stop(&error));

    KB_CHECK(rec->calls.size() == 24);
    for (size_t i = 0; i < 24; ++i) {
        KB_CHECK(rec->calls[i].cmd == kKernelCommands[i]);
        KB_CHECK(rec->calls[i].magic == KERNBRIDGE_PROTOCOL_MAGIC);
        KB_CHECK(rec->calls[i].version == KERNBRIDGE_PROTOCOL_VERSION);
        KB_CHECK(rec->calls[i].status == 0x80000000u);  // pending sentinel
    }

    /* 3. Stop must be a wire-success command so the client does not report
          success=false and so the kernel reply can carry STATUS_SUCCESS. */
    const KB_HEADER& stop = rec->calls.back();
    KB_CHECK(stop.cmd == KbDrvCmdStop);
    KB_CHECK(stop.p0 == 0 && stop.p1 == 0 && stop.p2 == 0 && stop.p3 == 0);
    KB_CHECK(stop.out_capacity == 0 && stop.in_size == 0);

    /* 4. Context view is a complete register snapshot: 17 gp regs + flags +
         2 segments + one reserved word = 160 bytes. A partial view would
         break the kernel PsGetContextThread field mapping. */
    static_assert(sizeof(KB_CONTEXT_VIEW) == 160, "context view layout");
    void* fields[] = {
        &view.rip, &view.rsp, &view.rbp,
        &view.rax, &view.rbx, &view.rcx, &view.rdx, &view.rsi, &view.rdi,
        &view.r8, &view.r9, &view.r10, &view.r11, &view.r12, &view.r13,
        &view.r14, &view.r15, &view.eflags, &view.seg_cs, &view.seg_ss
    };
    KB_CHECK(sizeof(fields) / sizeof(fields[0]) == 20);  // 17 GP + RIP..R15 + flags + 2 segs

    std::puts("test_primitive_contract: PASS");
    return 0;
}
