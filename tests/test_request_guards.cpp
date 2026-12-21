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
    std::vector<KB_HEADER> requests;
    uint32_t reply_magic = KERNBRIDGE_PROTOCOL_MAGIC;
    uint32_t reply_version = KERNBRIDGE_PROTOCOL_VERSION;
    int32_t reply_status = 0;
    uint32_t reply_out_size = 0;
    uint32_t forced_out_size = UINT32_MAX;

    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Section; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { connected = false; }

    bool Call(const KB_HEADER& request, void* data, size_t capacity,
              KB_HEADER* reply, size_t* written, std::string*) override {
        ++calls;
        requests.push_back(request);
        std::memset(reply, 0, sizeof(*reply));
        reply->magic = reply_magic;
        reply->version = reply_version;
        reply->status = reply_status;
        reply->out_size = reply_out_size;
        if (request.cmd == KbDrvCmdReadMemory && reply_status == 0) {
            /* Emulate a successful kernel read of exactly what was asked. */
            reply->out_size = forced_out_size != UINT32_MAX
                                  ? forced_out_size : static_cast<uint32_t>(request.p2);
            if (data != nullptr && request.p2 <= capacity) {
                std::memset(data, 0xA5, static_cast<size_t>(request.p2));
            }
        }
        if (written) *written = reply->out_size;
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

    // 3. Writes still fit one wire region. Reads are chunked by the facade,
    //    so any size and both canonical address halves are accepted.
    {
        auto t = std::make_unique<ScriptedTransport>();
        auto* s = t.get();
        KernBridgeClient client(std::move(t));
        KB_CHECK(client.Connect());

        unsigned char byte = 0;
        std::string error;
        KB_CHECK(!client.WriteMemory(1, 0x1000, &byte, KB_MAX_DATA_SIZE + 1, &error));
        KB_CHECK(error.find("data region") != std::string::npos);
        KB_CHECK_EQ(s->calls, 0);

        // Exactly one region is one request.
        std::vector<unsigned char> big(KB_MAX_DATA_SIZE, 0);
        KB_CHECK(client.ReadMemory(1, 0x1000, big.data(), big.size(), &error));
        KB_CHECK_EQ(s->calls, 1);
        KB_CHECK(s->requests[0].cmd == KbDrvCmdReadMemory);
        KB_CHECK(s->requests[0].p1 == 0x1000 && s->requests[0].p2 == KB_MAX_DATA_SIZE);

        // Larger reads cross as many regions as needed, at advancing addresses.
        s->requests.clear();
        const size_t total = KB_MAX_DATA_SIZE * 2 + 0x1234;
        std::vector<unsigned char> huge(total, 0);
        const uint64_t base = 0x140000000ull;
        KB_CHECK(client.ReadMemory(4242, base, huge.data(), huge.size(), &error));
        KB_CHECK_EQ(s->calls, 4);
        size_t offset = 0;
        for (const KB_HEADER& h : s->requests) {
            const size_t want = (total - offset > KB_MAX_DATA_SIZE)
                                    ? KB_MAX_DATA_SIZE : total - offset;
            KB_CHECK(h.cmd == KbDrvCmdReadMemory && h.p0 == 4242);
            KB_CHECK(h.p1 == base + offset && h.p2 == want && h.out_capacity == want);
            offset += want;
        }
        KB_CHECK(offset == total);
        for (unsigned char value : huge) KB_CHECK(value == 0xA5);

        // The kernel half takes the same typed read path without a 1 MiB cap.
        s->requests.clear();
        unsigned char kernel_buf[32]{};
        KB_CHECK(client.ReadMemory(4, 0xFFFFF80001234000ull,
                                   kernel_buf, sizeof(kernel_buf), &error));
        KB_CHECK_EQ(s->calls, 5);
        KB_CHECK(s->requests.back().p1 == 0xFFFFF80001234000ull);
        KB_CHECK(s->requests.back().p2 == sizeof(kernel_buf));

        // Non-canonical, zero, wrapping and hole-crossing ranges never reach
        // the transport.
        const int before = s->calls;
        KB_CHECK(!client.ReadMemory(1, 0, &byte, 1, &error));
        KB_CHECK(!client.ReadMemory(1, 0x0000800000000000ull, &byte, 1, &error));
        KB_CHECK(!client.ReadMemory(1, 0x7FFFFFFFFFF0ull, kernel_buf, 0x20, &error));
        KB_CHECK(!client.ReadMemory(1, UINT64_MAX - 3, kernel_buf, 8, &error));
        KB_CHECK_EQ(s->calls, before);

        // A reply shorter than requested is a failure, never a silent prefix.
        std::vector<unsigned char> short_buf(8, 0);
        auto t2 = std::make_unique<ScriptedTransport>();
        auto* s2 = t2.get();
        KernBridgeClient client2(std::move(t2));
        KB_CHECK(client2.Connect());
        s2->forced_out_size = 3;
        KB_CHECK(!client2.ReadMemory(1, 0x1000, short_buf.data(), short_buf.size(), &error));
        KB_CHECK(error.find("short memory read reply") != std::string::npos);
        s2->forced_out_size = UINT32_MAX;
        s2->reply_status = KB_STATUS_PARTIAL_COPY;
        KB_CHECK(!client2.ReadMemory(1, 0x1000, short_buf.data(), short_buf.size(), &error));
        KB_CHECK(error.find("NTSTATUS") != std::string::npos);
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
