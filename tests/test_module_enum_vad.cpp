/*
 * test_module_enum_vad -- contract for the only module-enumeration path.
 *
 * KbDrvCmdModuleEnum (11) is implemented by a MEM_IMAGE VAD scan in the kernel.
 * There is no V1/V2 pair and no PEB/LDR fallback. This test pins:
 *   1. command 11 stays fixed and command 17 keeps its KernelRead contract;
 *   2. KB_MODULE_ENTRY layout is unchanged;
 *   3. the typed client call uses p0=pid and reply.out_size for count;
 *   4. entry_point is always 0 -- VAD carries no PE header data;
 *   5. capacity is bounded by one data region with no 32-bit wrap.
 *
 * Pure user-mode test: the kernel VAD walk itself is built by build_core.bat
 * with /WX. This file pins everything visible across the wire boundary.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace {

class ModuleRecordingTransport final : public kernbridge::Transport {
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
        if (request.cmd != KbDrvCmdModuleEnum) {
            if (written) *written = 0;
            return true;
        }
        const uint32_t count = 2;
        reply->out_size = count * static_cast<uint32_t>(sizeof(KB_MODULE_ENTRY));
        if (capacity >= reply->out_size && data != nullptr) {
            for (uint32_t i = 0; i < count; ++i) {
                KB_MODULE_ENTRY entry{};
                entry.base = 0x0000000140000000ull + i * 0x10000;
                entry.size = 0x8000;
                entry.entry_point = 0;
                const wchar_t path[] = L"vad.dll";
                std::memcpy(entry.path, path, sizeof(path));
                entry.path_length = 7;
                std::memcpy(static_cast<unsigned char*>(data) + i * sizeof(entry),
                            &entry, sizeof(entry));
            }
        }
        if (written) *written = reply->out_size;
        return true;
    }

    std::vector<KB_HEADER> calls;
    bool connected = false;
};

KB_HEADER Make(uint32_t cmd, uint32_t out_capacity) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = KB_STATUS_PENDING;
    h.out_capacity = out_capacity;
    h.p0 = 4242;
    return h;
}

}  // namespace

int main() {
    /* 1. Typed module enumeration keeps ID 11; ID 17 is the unrestricted
          KernelRead command and must be validated by its own size rules. */
    KB_CHECK(KbDrvCmdModuleEnum == 11);
    KB_CHECK(KbDrvCmdStop == 16);
    KB_HEADER kernel_read = Make(KbDrvCmdKernelRead, 1);
    kernel_read.p2 = 1;
    KB_CHECK_EQ(KbValidateRequest(&kernel_read, 0x1000), KB_STATUS_SUCCESS);
    kernel_read.p2 = 0;
    KB_CHECK_EQ(KbValidateRequest(&kernel_read, 0x1000), KB_STATUS_BUFFER_TOO_SMALL);
    static_assert(sizeof(KB_MODULE_ENTRY) == 552, "module entry layout drift");
    static_assert(KERNBRIDGE_PROTOCOL_VERSION == 1, "protocol version drift");

    /* 2. Validator: module enum only has global out_capacity/in_size bounds. */
    KB_CHECK_EQ(KbValidateRequest(&Make(KbDrvCmdModuleEnum, 0), 0x1000), KB_STATUS_SUCCESS);
    KB_CHECK_EQ(KbValidateRequest(&Make(KbDrvCmdModuleEnum, 2 * sizeof(KB_MODULE_ENTRY)), 0x1000),
                KB_STATUS_SUCCESS);
    {
        KB_HEADER h = Make(KbDrvCmdModuleEnum, 0x1000 + 1);
        KB_CHECK_EQ(KbValidateRequest(&h, 0x1000), KB_STATUS_BUFFER_TOO_SMALL);
    }

    /* 3. Typed facade: pid in p0, capacity in out_capacity, count from
          reply.out_size. */
    auto transport = std::make_unique<ModuleRecordingTransport>();
    ModuleRecordingTransport* rec = transport.get();
    KernBridgeClient client(std::move(transport));
    std::string error;
    KB_CHECK(client.Connect());
    KB_CHECK(client.ModuleEnum(4242, nullptr, 4, nullptr, &error) == false);

    KB_MODULE_ENTRY modules[4]{};
    size_t count = 0;
    KB_CHECK(client.ModuleEnum(4242, modules, 4, &count, &error));
    KB_CHECK(rec->calls.size() == 1);
    KB_CHECK(rec->calls[0].cmd == KbDrvCmdModuleEnum);
    KB_CHECK(rec->calls[0].p0 == 4242);
    KB_CHECK(rec->calls[0].out_capacity == 4 * sizeof(KB_MODULE_ENTRY));
    KB_CHECK(rec->calls[0].status == 0x80000000u);  // pending sentinel
    KB_CHECK(count == 2);
    KB_CHECK(modules[0].base != 0 && modules[1].base > modules[0].base);
    KB_CHECK(modules[0].size == 0x8000);
    KB_CHECK(modules[0].path_length == 7);
    KB_CHECK(std::wcscmp(modules[0].path, L"vad.dll") == 0);
    /* VAD scan has no PE header: zero, never a fabricated start address. */
    KB_CHECK(modules[0].entry_point == 0 && modules[1].entry_point == 0);

    /* 4. Capacity guard: one data region max, no 32-bit wrap. */
    KB_CHECK(client.ModuleEnum(1, modules, KB_MAX_DATA_SIZE / sizeof(KB_MODULE_ENTRY) + 1,
                               &count, &error) == false);

    std::puts("test_module_enum_vad: PASS");
    return 0;
}
