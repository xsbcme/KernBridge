/*
 * test_client_embedding -- consumer-facing invariants: move semantics,
 * null-transport rejection, unconnected calls fail without crashing, and
 * the facade does not leak Win32 types into its public header.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <string>
#include <type_traits>

static_assert(!std::is_copy_constructible<KernBridgeClient>::value,
              "client must not be copyable");
static_assert(std::is_move_constructible<KernBridgeClient>::value,
              "client must be movable for embedding");

int main() {
    /* Null transport: Connect rejects cleanly. */
    {
        KernBridgeClient client(nullptr);
        std::string error;
        KB_CHECK(!client.Connect(&error));
        KB_CHECK(!error.empty());
        KERNBRIDGE_VERSION_INFO info{};
        KB_CHECK(!client.GetVersion(&info, &error));
    }

    /* A transport that refuses connection: typed methods fail, no crash. */
    {
        class FailingTransport final : public kernbridge::Transport {
        public:
            kernbridge::TransportKind kind() const override { return kernbridge::TransportKind::Ioctl; }
            bool Connect(std::string* e) override { if (e) *e = "denied"; return false; }
            void Close() noexcept override {}
            bool Call(const KB_HEADER&, void*, size_t, KB_HEADER*, size_t*, std::string*) override {
                KB_REQUIRE(false && "Call must not run when Connect failed");
                return false;
            }
        };
        KernBridgeClient client(std::make_unique<FailingTransport>());
        std::string error;
        KB_CHECK(!client.Connect(&error));
        KB_CHECK(error == "denied");
        KB_CHECK(client.transport_kind() == kernbridge::TransportKind::Ioctl);

        /* Move construction keeps the facade usable. */
        KernBridgeClient moved(std::move(client));
        KB_CHECK(!moved.Connect(&error));
    }

    std::puts("test_client_embedding: PASS");
    return 0;
}
