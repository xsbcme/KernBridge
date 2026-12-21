/*
 * test_stop_lifecycle -- KbDrvCmdStop is terminal for the Section worker.
 * The client facade itself does not enforce that (a service facade can keep
 * dispatching IOCTLs after Stop), so this test uses a transport that models
 * the real worker: after Stop it refuses every subsequent Call. It also pins
 * the exact wire shape of the Stop request.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>

namespace {

class StopAwareTransport final : public kernbridge::Transport {
public:
    bool connected = false;
    bool stopped = false;
    int close_calls = 0;
    KB_HEADER last_stop{};
    int calls_after_stop = 0;

    kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Section; }
    bool Connect(std::string*) override { connected = true; return true; }
    void Close() noexcept override { ++close_calls; connected = false; }

    bool Call(const KB_HEADER& request, void*, size_t,
              KB_HEADER* reply, size_t*, std::string* error) override {
        if (!connected) {
            if (error) *error = "transport not connected";
            return false;
        }
        if (stopped) {
            ++calls_after_stop;
            if (error) *error = "worker stopped";
            return false;
        }
        std::memset(reply, 0, sizeof(*reply));
        reply->magic = KERNBRIDGE_PROTOCOL_MAGIC;
        reply->version = KERNBRIDGE_PROTOCOL_VERSION;
        reply->status = 0;
        if (request.cmd == KbDrvCmdStop) {
            last_stop = request;
            stopped = true;
        }
        return true;
    }
};

}  // namespace

int main() {
    std::string error;
    auto t = std::make_unique<StopAwareTransport>();
    auto* s = t.get();
    KernBridgeClient client(std::move(t));

    KB_CHECK(client.Connect());
    KERNBRIDGE_PING ping{};
    KB_CHECK(client.Ping(0xA5A5, &ping, &error));
    KB_CHECK(!s->stopped);

    KB_CHECK(client.Stop(&error));
    KB_CHECK(s->stopped);

    // 1. Stop wire shape: all params zero, no data.
    KB_CHECK(s->last_stop.cmd == KbDrvCmdStop);
    KB_CHECK(s->last_stop.magic == KERNBRIDGE_PROTOCOL_MAGIC);
    KB_CHECK(s->last_stop.version == KERNBRIDGE_PROTOCOL_VERSION);
    KB_CHECK_EQ(s->last_stop.p0, 0u);
    KB_CHECK_EQ(s->last_stop.p1, 0u);
    KB_CHECK_EQ(s->last_stop.p2, 0u);
    KB_CHECK_EQ(s->last_stop.p3, 0u);
    KB_CHECK_EQ(s->last_stop.in_size, 0u);
    KB_CHECK_EQ(s->last_stop.out_capacity, 0u);
    KB_CHECK_EQ(s->last_stop.status, static_cast<int32_t>(0x80000000u));

    // 2. After Stop no further command reaches a live worker.
    KB_CHECK(!client.Ping(1, &ping, &error));
    KB_CHECK(error.find("worker stopped") != std::string::npos);
    KB_CHECK_EQ(s->calls_after_stop, 1);
    KB_CHECK(!client.GetVersion(nullptr, &error));  // null guard runs first
    KB_CHECK(!client.ProcInfo(1, nullptr, &error));

    // 3. Disconnect is idempotent; re-Connect resets the facade but the
    //    transport's terminal state persists (as it does in the kernel).
    client.Disconnect();
    client.Disconnect();
    KB_CHECK_EQ(s->close_calls, 2);
    KB_CHECK(client.Connect());
    KB_CHECK(!client.Ping(2, &ping, &error));
    KB_CHECK_EQ(s->calls_after_stop, 2);

    std::puts("test_stop_lifecycle: PASS");
    return 0;
}
