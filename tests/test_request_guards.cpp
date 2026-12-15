/*
 * test_request_guards -- facade-side bounds and reply sanity.
 *
 * Two classes of defect are pinned here:
 *   1. A caller passing a capacity larger than one data region. The wire
 *      out_capacity is a uint32_t computed as capacity * sizeof(entry); with
 *      an unbounded capacity that multiplication wraps and the request goes
 *      out claiming a smaller buffer than the caller actually owns.
 *   2. A reply whose header does not carry this protocol's magic/version.
 *      That is what a stale reply or a foreign producer looks like, and it
 *      must never be reported as success.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

class ScriptedTransport final : public kernbridge::Transport {
public:
    bool connected = false;
    int calls = 0;
    uint32_t reply_magic = KERNBRIDGE_PROTOCOL_MAGIC;
    uint32_t reply_version = KERNBRIDGE_PROTOCOL_VERSION;
    int32_t reply_status = 0;
    uint32_t reply_out_size = 0;

    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Section; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { connected = false; }

    bool Call(const KB_HEADER&, void*, size_t,
              KB_HEADER* reply, size_t* written, std::string*) override {
        ++calls;
        std::memset(reply, 0, sizeof(*reply));
        reply->magic = reply_magic;
        reply->version = reply_version;
        reply->status = reply_status;
        reply->out_size = reply_out_size;
        if (written) *written = reply_out_size;
        return true;
    }
};

}  // namespace

int main() {
    // 1. Oversized module array: rejected before it reaches the transport.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());

        const size_t capacity = KB_MAX_DATA_SIZE / sizeof(KB_MODULE_ENTRY) + 1;
        KB_MODULE_ENTRY* modules = new KB_MODULE_ENTRY[capacity];
        size_t count = 0;
        std::string error;
        KB_CHECK(!client.ModuleEnum(1, modules, capacity, &count, &error));
        KB_CHECK(error.find("data region") != std::string::npos);
        KB_CHECK_EQ(s->calls, 0);
        delete[] modules;
    }

    // 2. Oversized thread array: same guard, no transport call.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());

        const size_t capacity = KB_MAX_DATA_SIZE / sizeof(KB_THREAD_ENTRY) + 1;
        KB_THREAD_ENTRY* threads = new KB_THREAD_ENTRY[capacity];
        size_t count = 0;
        std::string error;
        KB_CHECK(!client.ThreadEnum(1, threads, capacity, &count, &error));
        KB_CHECK_EQ(s->calls, 0);
        delete[] threads;
    }

    // 3. Oversized read/write size: refused at the facade, not silently
    //    truncated by the uint32_t cast.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());

        unsigned char byte = 0;
        std::string error;
        KB_CHECK(!client.ReadMemory(1, 0x1000, &byte, KB_MAX_DATA_SIZE + 1, &error));
        KB_CHECK(!client.WriteMemory(1, 0x1000, &byte, KB_MAX_DATA_SIZE + 1, &error));
        KB_CHECK(error.find("data region") != std::string::npos);
        KB_CHECK_EQ(s->calls, 0);

        // The exact limit is accepted and does reach the transport.
        std::vector<unsigned char> big(KB_MAX_DATA_SIZE, 0);
        KB_CHECK(client.ReadMemory(1, 0x1000, big.data(), big.size(), &error));
        KB_CHECK_EQ(s->calls, 1);
    }

    // 4. Reply with a foreign magic is rejected as malformed.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->reply_magic = 0xDEADBEEFu;
        KERNBRIDGE_PING ping{};
        std::string error;
        KB_CHECK(!client.Ping(1, &ping, &error));
        KB_CHECK(error.find("malformed") != std::string::npos);
    }

    // 5. Reply with a mismatched version is rejected as malformed.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->reply_version = KERNBRIDGE_PROTOCOL_VERSION + 1u;
        KERNBRIDGE_PING ping{};
        std::string error;
        KB_CHECK(!client.Ping(1, &ping, &error));
        KB_CHECK(error.find("malformed") != std::string::npos);
    }

    // 6. A negative status still wins over a well-formed header.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());
        s->reply_status = KB_STATUS_BUFFER_TOO_SMALL;
        KERNBRIDGE_PING ping{};
        std::string error;
        KB_CHECK(!client.Ping(1, &ping, &error));
        KB_CHECK(error.find("NTSTATUS") != std::string::npos);
    }

    std::puts("test_request_guards: PASS");
    return 0;
}
