/*
 * test_section_desync -- a timed-out call must poison the transport.
 *
 * The section channel has one shared header and no request id. If a call times
 * out, the worker still owns the header and may write the reply at any later
 * moment. The next call overwrites the header, so that late reply becomes
 * indistinguishable from the answer to the new request: the client would read
 * a reply that belongs to a previous command. This test proves the transport
 * refuses to continue instead.
 *
 * A "mute worker" is used: the real named objects exist, but nothing ever
 * signals the response event, which is exactly the state after a lost worker.
 */
#include <Windows.h>
#include <kernbridge/transport.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>

namespace {

const wchar_t* kSection = L"Global\\KernBridge_UnitTest_Desync_Sec";
const wchar_t* kRequest = L"Global\\KernBridge_UnitTest_Desync_Req";
const wchar_t* kResponse = L"Global\\KernBridge_UnitTest_Desync_Rsp";

struct MuteWorker {
    HANDLE section = nullptr;
    HANDLE request = nullptr;
    HANDLE response = nullptr;

    bool Start() {
        LARGE_INTEGER size{};
        size.QuadPart = KB_SHM_SIZE;
        section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                     size.HighPart, size.LowPart, kSection);
        request = CreateEventW(nullptr, TRUE, FALSE, kRequest);
        response = CreateEventW(nullptr, TRUE, FALSE, kResponse);
        return section != nullptr && request != nullptr && response != nullptr;
    }

    void Stop() {
        if (response) CloseHandle(response);
        if (request) CloseHandle(request);
        if (section) CloseHandle(section);
        response = request = section = nullptr;
    }
};

KB_HEADER PingRequest(uint32_t nonce) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = KbDrvCmdPing;
    h.status = KB_STATUS_PENDING;
    h.p0 = nonce;
    return h;
}

}  // namespace

int main() {
    MuteWorker worker;
    if (!worker.Start()) {
        /* Restricted environments (no SeCreateGlobalPrivilege, or a session
           that cannot create Global\ objects) cannot run this test. Report
           a skip, not a failure -- CMake maps 77 to SKIP_RETURN_CODE. */
        std::fprintf(stderr, "test_section_desync: Global\\ objects unavailable (GL=%lu), skipping\n",
                     static_cast<unsigned long>(GetLastError()));
        return 77;
    }

    auto transport = kernbridge::MakeSectionTransport(kSection, kRequest, kResponse, 250);
    std::string error;
    KB_CHECK(transport->Connect(&error));

    // 1. First call times out.
    {
        KB_HEADER request = PingRequest(1);
        KB_HEADER reply{};
        size_t written = 0;
        const ULONGLONG start = GetTickCount64();
        KB_CHECK(!transport->Call(request, nullptr, 0, &reply, &written, &error));
        const ULONGLONG elapsed = GetTickCount64() - start;
        KB_CHECK(error.find("timeout") != std::string::npos);
        KB_CHECK(elapsed >= 200);
        KB_CHECK(elapsed < 3000);
    }

    // 2. Every later call fails fast: the shared header is still owned by the
    //    worker, so a reply read now could belong to the timed-out request.
    {
        KB_HEADER request = PingRequest(2);
        KB_HEADER reply{};
        size_t written = 0;
        error.clear();
        const ULONGLONG start = GetTickCount64();
        KB_CHECK(!transport->Call(request, nullptr, 0, &reply, &written, &error));
        KB_CHECK(GetTickCount64() - start < 100);
        KB_CHECK(error.find("desynchronised") != std::string::npos);
    }

    // 3. Disconnect + Connect clears the poisoned state (a real reconnect also
    //    re-syncs the events), and the timeout path still works afterwards.
    transport->Close();
    error.clear();
    KB_CHECK(transport->Connect(&error));
    {
        KB_HEADER request = PingRequest(3);
        KB_HEADER reply{};
        size_t written = 0;
        error.clear();
        KB_CHECK(!transport->Call(request, nullptr, 0, &reply, &written, &error));
        KB_CHECK(error.find("timeout") != std::string::npos);
    }

    transport->Close();
    worker.Stop();
    std::puts("test_section_desync: PASS");
    return 0;
}
