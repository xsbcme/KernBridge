/*
 * test_unrestricted -- wire layout, capability bits and fault semantics of
 * the unrestricted kernel-access extension.
 *
 * This complements:
 *   test_dispatch_validation  (shared KbValidateRequest bounds)
 *   test_dispatch_execute     (real dispatch.c routing with stubs)
 *   test_client_api           (typed facade header construction)
 * by covering the parts only the caller sees: fixed struct sizes, discovery
 * bits and the out-of-band exception code on a faulting generic call.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

class FaultTransport final : public kernbridge::Transport {
public:
    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Ioctl; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { connected = false; }

    bool Call(const KB_HEADER& request, void* data, size_t capacity,
              KB_HEADER* reply, size_t* written, std::string*) override {
        KB_CHECK(connected);
        last = request;
        std::memset(reply, 0, sizeof(*reply));
        reply->magic = KERNBRIDGE_PROTOCOL_MAGIC;
        reply->version = KERNBRIDGE_PROTOCOL_VERSION;
        reply->status = 0;
        if (request.cmd == KbDrvCmdCallKernel && data != nullptr &&
            capacity >= sizeof(KB_CALL_ARGS)) {
            KB_CALL_ARGS args{};
            std::memcpy(&args, data, sizeof(args));
            KB_CALL_RESULT result{};
            result.return_value = 0;
            result.exception_code = (args.target == kGoodTarget) ? 0 : -1073741819;
            if (result.exception_code == 0) {
                for (uint32_t i = 0; i < args.argc; ++i) result.return_value += args.arg[i];
            }
            /* The kernel overwrites the same region after consuming args. */
            std::memcpy(data, &result, sizeof(result));
            reply->out_size = sizeof(result);
        }
        if (written) *written = reply->out_size;
        return true;
    }

    static constexpr uint64_t kGoodTarget = 0xFFFFF80001234000ull;
    KB_HEADER last{};
    bool connected = false;
};

}  // namespace

int main() {
    /* 1. Fixed wire layout: both structs are plain, version-independent data. */
    static_assert(sizeof(KB_CALL_ARGS) == 80, "KB_CALL_ARGS must be 80 bytes");
    static_assert(sizeof(KB_CALL_RESULT) == 16, "KB_CALL_RESULT must be 16 bytes");
    static_assert(KB_CALL_MAX_ARGS == 8, "call arity");
    {
        KB_CALL_ARGS args{};
        args.target = 0xFFFFF80001234000ull;
        args.argc = 8;
        for (uint32_t i = 0; i < KB_CALL_MAX_ARGS; ++i) args.arg[i] = i + 1;
        KB_CALL_RESULT result{};
        result.return_value = 0x1122334455667788ull;
        result.exception_code = -1073741819;
        KB_CHECK(args.target == 0xFFFFF80001234000ull);
        KB_CHECK(args.arg[KB_CALL_MAX_ARGS - 1] == 8);
        KB_CHECK(result.return_value == 0x1122334455667788ull);
        KB_CHECK(result.exception_code == -1073741819);
    }

    /* 2. Capability bits are distinct and never collide with v1 bits. */
    {
        const uint32_t v1 = KB_CAP_MEMORY | KB_CAP_PROCESS | KB_CAP_THREAD | KB_CAP_SECTION;
        KB_CHECK_EQ(v1, 0xFu);
        KB_CHECK((KB_CAP_KERNEL_RW & v1) == 0);
        KB_CHECK((KB_CAP_CALL & v1) == 0);
        KB_CHECK((KB_CAP_KERNEL_RW & KB_CAP_CALL) == 0);
    }

    /* 3. Command IDs are dense and the max is the last extension. */
    {
        KB_CHECK(KbDrvCmdKernelRead == KbDrvCmdStop + 1);
        KB_CHECK(KbDrvCmdKernelWrite == KbDrvCmdStop + 2);
        KB_CHECK(KbDrvCmdCallKernel == KbDrvCmdStop + 3);
        KB_CHECK(KbDrvCmdMax >= KbDrvCmdCallKernel);
    }

    /* 4. Generic call result: success path sums args; fault path reports an
          exception code and zeroes the return value without failing the wire. */
    auto transport = std::make_unique<FaultTransport>();
    FaultTransport* rec = transport.get();
    KernBridgeClient client(std::move(transport));
    std::string error;
    KB_CHECK(client.Connect(&error));

    const uint64_t args[3] = {1, 2, 3};
    uint64_t ret = 0;
    int32_t exception = 0;
    KB_CHECK(client.CallKernel(FaultTransport::kGoodTarget, args, 3,
                               &ret, &exception, &error));
    KB_CHECK_EQ(ret, 6ull);
    KB_CHECK_EQ(exception, 0);
    KB_CHECK_EQ(rec->last.cmd, static_cast<uint32_t>(KbDrvCmdCallKernel));

    ret = 0xFFFFull;
    exception = 0;
    KB_CHECK(client.CallKernel(FaultTransport::kGoodTarget + 0x1000, nullptr, 0,
                               &ret, &exception, &error));
    KB_CHECK_EQ(exception, -1073741819);
    KB_CHECK_EQ(ret, 0ull);

    /* 5. Zero-argument call is a legal wire request (argc = 0). */
    KB_CHECK(client.CallKernel(FaultTransport::kGoodTarget, nullptr, 0,
                               &ret, &exception, &error));
    KB_CHECK_EQ(ret, 0ull);

    /* 6. Facade rejects geometry it cannot express on the wire. */
    KB_CHECK(!client.CallKernel(0, nullptr, 0, &ret, &exception, &error));
    KB_CHECK(!client.CallKernel(FaultTransport::kGoodTarget, args,
                                KB_CALL_MAX_ARGS + 1, &ret, &exception, &error));
    KB_CHECK(!client.KernelRead(0x1000, nullptr, 0, &error));
    KB_CHECK(!client.KernelWrite(0x1000, nullptr, 0, &error));

    /* 7. A huge VA is still a plain uint64_t on the wire. */
    unsigned char byte = 0;
    KB_CHECK(client.KernelRead(0xFFFFFFFFFFFFF000ull, &byte, 1, &error));
    KB_CHECK_EQ(rec->last.cmd, static_cast<uint32_t>(KbDrvCmdKernelRead));
    KB_CHECK_EQ(rec->last.p0, 0xFFFFFFFFFFFFF000ull);
    KB_CHECK_EQ(rec->last.p2, 1u);

    std::puts("test_unrestricted: PASS");
    return 0;
}
