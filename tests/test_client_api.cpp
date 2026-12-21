/*
 * test_client_api -- inject a recording fake Transport and assert every
 * typed method builds the correct 72-byte header and routes to the right
 * command. Proves the facade is transport-agnostic and no generic Call
 * leaked into the public API.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

class RecordingTransport final : public kernbridge::Transport {
public:
    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Section; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { connected = false; }

    bool Call(const KB_HEADER& request, void* data, size_t capacity,
              KB_HEADER* reply, size_t* written, std::string*) override {
        KB_CHECK(connected);
        last = request;
        last_data.assign(static_cast<unsigned char*>(data),
                         static_cast<unsigned char*>(data) + (data ? capacity : 0));
        std::memset(reply, 0, sizeof(*reply));
        reply->status = 0;
        reply->magic = KERNBRIDGE_PROTOCOL_MAGIC;
        reply->version = KERNBRIDGE_PROTOCOL_VERSION;
        /* Echo p0/p1/p2/p3 so typed methods can extract out-params. */
        reply->p0 = request.p0;
        reply->p1 = request.p1;
        reply->p2 = request.p2;
        reply->p3 = request.p3;
        switch (request.cmd) {
        case KbDrvCmdVersion:
            reply->out_size = sizeof(KERNBRIDGE_VERSION_INFO);
            if (capacity >= sizeof(KERNBRIDGE_VERSION_INFO)) {
                KERNBRIDGE_VERSION_INFO info{};
                info.magic = KERNBRIDGE_PROTOCOL_MAGIC;
                info.version = KERNBRIDGE_PROTOCOL_VERSION;
                info.structure_size = sizeof(info);
                info.capabilities = 0xF;
                std::memcpy(data, &info, sizeof(info));
            }
            break;
        case KbDrvCmdReadMemory:
            reply->out_size = static_cast<uint32_t>(request.p2);
            if (data && capacity >= request.p2) std::memset(data, 0xAB, static_cast<size_t>(request.p2));
            break;
        case KbDrvCmdProcInfo:
            reply->out_size = sizeof(KB_PROC_INFO);
            break;
        case KbDrvCmdModuleEnum:
            reply->out_size = 2 * sizeof(KB_MODULE_ENTRY);
            break;
        case KbDrvCmdThreadEnum:
            reply->out_size = 3 * sizeof(KB_THREAD_ENTRY);
            break;
        case KbDrvCmdCallKernel: {
            reply->out_size = sizeof(KB_CALL_RESULT);
            KB_CALL_ARGS sent{};
            if (capacity >= sizeof(sent)) std::memcpy(&sent, data, sizeof(sent));
            KB_CALL_RESULT result{};
            result.return_value = sent.arg[0] + sent.arg[1];
            result.reserved0 = sent.argc;
            if (capacity >= sizeof(result)) std::memcpy(data, &result, sizeof(result));
            break;
        }
        default:
            reply->out_size = 0;
            break;
        }
        if (written) *written = reply->out_size;
        return true;
    }

    KB_HEADER last{};
    std::vector<unsigned char> last_data;
    bool connected = false;
};

int main() {
    auto transport = std::make_unique<RecordingTransport>();
    RecordingTransport* rec = transport.get();
    KernBridgeClient client(std::move(transport));
    KB_CHECK(client.transport_kind() == kernbridge::TransportKind::Section);
    KB_CHECK(client.Connect());
    std::string error;

    KERNBRIDGE_VERSION_INFO version{};
    KB_CHECK(client.GetVersion(&version, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdVersion);
    KB_CHECK(rec->last.magic == KERNBRIDGE_PROTOCOL_MAGIC);
    KB_CHECK(rec->last.status == 0x80000000u);
    KB_CHECK(version.version == KERNBRIDGE_PROTOCOL_VERSION);
    KB_CHECK(version.capabilities == 0xF);

    KERNBRIDGE_PING ping{};
    KB_CHECK(client.Ping(0x1234, &ping, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdPing);
    KB_CHECK(rec->last.p0 == 0x1234);
    KB_CHECK(ping.nonce == 0x1234);

    unsigned char buffer[16] = {};
    KB_CHECK(client.ReadMemory(100, 0x140001000ull, buffer, sizeof(buffer), &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdReadMemory);
    KB_CHECK(rec->last.p0 == 100);
    KB_CHECK(rec->last.p1 == 0x140001000ull);
    KB_CHECK(rec->last.p2 == 16);
    KB_CHECK(rec->last.out_capacity == 16);
    KB_CHECK(rec->last.status == 0x80000000u);
    KB_CHECK(buffer[0] == 0xAB && buffer[15] == 0xAB);

    const unsigned char payload[4] = {1, 2, 3, 4};
    KB_CHECK(client.WriteMemory(100, 0x2000, payload, sizeof(payload), &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdWriteMemory);
    KB_CHECK(rec->last.in_size == 4);
    KB_CHECK(rec->last_data.size() == 4 && rec->last_data[0] == 1);

    KB_PROC_INFO info{};
    KB_CHECK(client.ProcInfo(100, &info, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdProcInfo);
    KB_CHECK(rec->last.out_capacity == sizeof(KB_PROC_INFO));

    KB_MODULE_ENTRY modules[4]{};
    size_t count = 0;
    KB_CHECK(client.ModuleEnum(100, modules, 4, &count, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdModuleEnum);
    KB_CHECK(count == 2);

    KB_THREAD_ENTRY threads[4]{};
    KB_CHECK(client.ThreadEnum(100, threads, 4, &count, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdThreadEnum);
    KB_CHECK(count == 3);

    uint32_t old_protect = 0;
    KB_CHECK(client.ProtectMemory(100, 0x3000, 0x1000, 0x40, &old_protect, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdProtectMemory);
    KB_CHECK(rec->last.p3 == 0x40);

    uint64_t base = 0;
    KB_CHECK(client.AllocMemory(100, 0x1000, 0x40, &base, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdAllocMemory);
    KB_CHECK(base == rec->last.p1);

    KB_CHECK(client.FreeMemory(100, 0x3000, 0x1000, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdFreeMemory);

    KB_CHECK(client.SuspendThread(100, 55, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdSuspendThread && rec->last.p1 == 55);
    KB_CHECK(client.ResumeThread(100, 55, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdResumeThread && rec->last.p1 == 55);

    /* Context control: SetContext sends a full view in the data region;
       StashContext passes the destination VA in p2 with no payload. */
    KB_CONTEXT_VIEW view{};
    view.rip = 0x140001000ull;
    view.rsp = 0x1000ull;
    view.rax = 0x2Aull;
    KB_CHECK(client.SetContext(100, 55, &view, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdSetContext);
    KB_CHECK(rec->last.p0 == 100 && rec->last.p1 == 55);
    KB_CHECK(rec->last.in_size == sizeof(KB_CONTEXT_VIEW));
    KB_CHECK(rec->last_data.size() == sizeof(KB_CONTEXT_VIEW));
    {
        KB_CONTEXT_VIEW sent{};
        std::memcpy(&sent, rec->last_data.data(), sizeof(sent));
        KB_CHECK(sent.rip == view.rip && sent.rsp == view.rsp && sent.rax == view.rax);
    }
    KB_CHECK(client.StashContext(100, 55, 0x20000000ull, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdStashContext);
    KB_CHECK(rec->last.p2 == 0x20000000ull && rec->last.in_size == 0);

    uint32_t tid = 0;
    KB_CHECK(client.CreateThread(100, 0x4000, 0x123, 0, &tid, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdCreateThread);

    /* Unrestricted kernel access: address in p0, no pid in p0. */
    KB_CHECK(client.KernelRead(0xFFFFF80001234567ull, buffer, sizeof(buffer), &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdKernelRead);
    KB_CHECK(rec->last.p0 == 0xFFFFF80001234567ull);
    KB_CHECK(rec->last.p2 == sizeof(buffer));
    KB_CHECK(rec->last.out_capacity == sizeof(buffer));

    KB_CHECK(client.KernelWrite(0xFFFFF80001234567ull, payload, sizeof(payload), &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdKernelWrite);
    KB_CHECK(rec->last.p0 == 0xFFFFF80001234567ull);
    KB_CHECK(rec->last.in_size == sizeof(payload));

    uint64_t ret = 0;
    int32_t exception = -1;
    const uint64_t args[2] = {20, 22};
    KB_CHECK(client.CallKernel(0xFFFFF80001234000ull, args, 2, &ret, &exception, &error));
    KB_CHECK(rec->last.cmd == KbDrvCmdCallKernel);
    KB_CHECK(ret == 42);
    KB_CHECK(exception == 0);
    KB_CHECK(rec->last.in_size == sizeof(KB_CALL_ARGS));
    KB_CHECK(rec->last.out_capacity == sizeof(KB_CALL_RESULT));
    KB_CALL_ARGS sent{};
    if (rec->last_data.size() >= sizeof(sent)) {
        std::memcpy(&sent, rec->last_data.data(), sizeof(sent));
    }
    KB_CHECK(sent.target == 0xFFFFF80001234000ull);
    KB_CHECK(sent.argc == 2);
    KB_CHECK(sent.arg[0] == 20 && sent.arg[1] == 22);

    /* Facade argument guards. */
    KB_CHECK(!client.CallKernel(0x1000, args, KB_CALL_MAX_ARGS + 1, &ret, &exception, &error));
    KB_CHECK(!client.CallKernel(0x1000, nullptr, 1, &ret, &exception, &error));
    KB_CHECK(!client.CallKernel(0, nullptr, 0, &ret, &exception, &error));
    KB_CHECK(!client.KernelRead(0x1000, nullptr, 8, &error));
    KB_CHECK(!client.KernelWrite(0x1000, nullptr, 8, &error));

    KB_CHECK(client.Stop(&error));
    KB_CHECK(rec->last.cmd == KbDrvCmdStop);

    client.Disconnect();
    KB_CHECK(!rec->connected);

    std::puts("test_client_api: PASS");
    return 0;
}
