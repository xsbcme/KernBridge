/*
 * test_error_propagation -- failure paths in the client facade.
 * Transport failure, negative NTSTATUS reply, short reply and pre-Connect
 * calls must all surface as false + error text, never as a crash or a
 * half-initialised out-parameter.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>

namespace {

class ScriptedTransport final : public kernbridge::Transport {
public:
    // Flags describing how the next Call behaves.
    bool fail_call = false;
    int32_t reply_status = 0;
    uint32_t reply_out_size = 0;
    bool report_error = true;
    int call_count = 0;
    bool connected = false;

    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Ioctl; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { connected = false; }

    bool Call(const KB_HEADER&, void* data, size_t capacity,
              KB_HEADER* reply, size_t* written, std::string* error) override {
        KB_REQUIRE(connected);
        ++call_count;
        if (fail_call) {
            if (error && report_error) *error = "transport failed";
            return false;
        }
        std::memset(reply, 0, sizeof(*reply));
        reply->magic = KERNBRIDGE_PROTOCOL_MAGIC;
        reply->version = KERNBRIDGE_PROTOCOL_VERSION;
        reply->status = reply_status;
        reply->out_size = reply_out_size;
        if (written) *written = reply_out_size;
        if (data != nullptr && capacity != 0) {
            std::memset(data, 0xEE, capacity);
        }
        return true;
    }
};

}  // namespace

int main() {
    std::string error;

    // 1. Transport Call returns false -> method false, error propagated.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->fail_call = true;
        KB_CHECK(!client.Ping(1, nullptr, &error));  // null out checked first
        KERNBRIDGE_PING ping{};
        error.clear();
        KB_CHECK(!client.Ping(1, &ping, &error));
        KB_CHECK(error.find("transport failed") != std::string::npos);
        KB_CHECK(s->call_count == 1);
    }

    // 2. Negative NTSTATUS reply -> false, error contains status number.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->reply_status = static_cast<int32_t>(0xC0000001u);  // STATUS_UNSUCCESSFUL
        KERNBRIDGE_PING ping{};
        KB_CHECK(!client.Ping(2, &ping, &error));
        KB_CHECK(error.find("NTSTATUS") != std::string::npos);
        KB_CHECK(s->call_count == 1);
    }

    // 3. Short version reply -> false even though status==0.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->reply_out_size = sizeof(KERNBRIDGE_VERSION_INFO) - 1;
        KERNBRIDGE_VERSION_INFO info{};
        KB_CHECK(!client.GetVersion(&info, &error));
        KB_CHECK(error.find("short version reply") != std::string::npos);
    }

    // 4. Enumeration count derives from out_size, not from a header field.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->reply_out_size = static_cast<uint32_t>(2 * sizeof(KB_MODULE_ENTRY));
        KB_MODULE_ENTRY mods[4]{};
        size_t count = 99;
        KB_CHECK(client.ModuleEnum(7, mods, 4, &count, &error));
        KB_CHECK(count == 2);
        s->reply_out_size = static_cast<uint32_t>(3 * sizeof(KB_THREAD_ENTRY));
        KB_THREAD_ENTRY threads[4]{};
        KB_CHECK(client.ThreadEnum(7, threads, 4, &count, &error));
        KB_CHECK(count == 3);
    }

    // 5. Pre-Connect calls never reach the transport.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        error.clear();
        KB_CHECK(!client.Ping(3, nullptr, &error));  // null guard first
        KERNBRIDGE_PING ping{};
        KB_CHECK(!client.Ping(3, &ping, &error));
        KB_CHECK(error.find("not connected") != std::string::npos);
        KB_CHECK(s->call_count == 0);
    }

    std::puts("test_error_propagation: PASS");
    return 0;
}
