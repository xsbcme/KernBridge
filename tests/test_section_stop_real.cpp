/*
 * test_section_stop_real -- Stop through the REAL channel, not a fake transport.
 *
 * The previous test_stop_lifecycle used a Transport whose Call() simply set
 * stopped=true. It could not detect a broken worker thread, an unhandled
 * KbDrvCmdStop, or a transport that kept reading a stale reply. This test builds
 * the actual Win32 Section/Event objects with FakeSectionWorker, sends KbDrvCmdStop
 * through the real SectionTransport and client facade, then checks:
 *   1. the worker thread really exited (not just a flag flip);
 *   2. Dispatch saw exactly one KbDrvCmdStop;
 *   3. once the worker is gone, further calls time out and the transport is
 *      poisoned instead of returning a stale reply;
 *   4. Disconnect/Stop are idempotent and do not crash after teardown.
 */
#include <Windows.h>
#include <kernbridge/client.hpp>
#include <kernbridge/transport.hpp>
#include "fake_section_worker.hpp"
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>

namespace {

std::wstring UniqueStem() {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "KernBridge_StopReal_%08X",
                  static_cast<unsigned>(GetTickCount64() & 0xFFFFFFFFu));
    return std::wstring(buf, buf + std::strlen(buf));
}

}  // namespace

int main() {
    const std::wstring stem = UniqueStem();
    kernbridge_e2e::FakeSectionWorker::Tags tags{
        stem, stem + L"_Req", stem + L"_Rsp", stem + L"_Stop"};

    kernbridge_e2e::FakeSectionWorker worker(tags);
    std::string error;
    KB_CHECK(worker.Start(&error));

    /* Short timeout so a dead worker is detected quickly, not after 5s. */
    auto transport = kernbridge::MakeSectionTransport(
        tags.section.c_str(), tags.request.c_str(), tags.response.c_str(), 400);
    KB_CHECK(transport->Connect(&error));

    KernBridgeClient client(std::move(transport));
    KB_CHECK(client.Connect(&error));

    /* 1. Live before Stop: ping must round-trip. */
    KERNBRIDGE_PING reply{};
    KB_CHECK(client.Ping(0xABCD1234u, &reply, &error));
    KB_CHECK_EQ(reply.nonce, 0xABCD1234u);
    KB_CHECK_EQ(worker.stats().stops.load(), 0u);

    /* 2. Stop: the worker dispatches KbDrvCmdStop, replies, then leaves its loop. */
    KB_CHECK(client.Stop(&error));
    KB_CHECK(worker.WaitForExit(2000));
    KB_CHECK(worker.stats().stops.load() == 1);
    KB_CHECK(worker.stats().commands.load() >= 2);

    /* 3. Subsequent calls have no worker to answer them: timeout, no stale
       reply accepted as success. */
    {
        KERNBRIDGE_PING after{};
        const bool alive = client.Ping(0xDEADBEEFu, &after, &error);
        KB_CHECK(!alive);
        KB_CHECK(error.find("timeout") != std::string::npos);
    }
    /* 4. The transport is now poisoned; the next call fails fast and says so. */
    {
        KERNBRIDGE_PING after{};
        error.clear();
        KB_CHECK(!client.Ping(1, &after, &error));
        KB_CHECK(error.find("desynchronised") != std::string::npos);
    }

    /* 5. Disconnect after teardown is safe; Stop is not re-sent to a dead worker
       by the facade (it is a blocking Call that now fails fast). */
    client.Disconnect();
    client.Disconnect();  // idempotent

    worker.Stop();  // idempotent after the worker already exited
    std::puts("test_section_stop_real: PASS (real worker exited on KbDrvCmdStop)");
    return 0;
}
