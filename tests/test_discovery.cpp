/*
 * test_discovery.cpp -- user-mode validation of session discovery.
 *
 * Creates a synthetic KernBridge session (section + 3 events with a random
 * 8-hex suffix), a fake worker thread that answers Ping and honours Stop,
 * then verifies DiscoverSessions / DiscoverLiveSession / StopLiveSession.
 * No kernel driver required; runs anywhere a named Global\ object can be
 * created (admin not needed on a normal desktop session).
 */
#include <Windows.h>
#include <kernbridge/discovery.hpp>
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace {

struct FakeSession {
    HANDLE section = nullptr;
    HANDLE request = nullptr;
    HANDLE response = nullptr;
    HANDLE stop = nullptr;
    void* view = nullptr;
    std::thread worker;
    volatile bool running = true;
    bool closed_by_worker = false;
    std::wstring suffix;

    static std::wstring MakeSuffix() {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%08X",
                      static_cast<unsigned>(GetTickCount64() & 0xFFFFFFFFu));
        return std::wstring(buf, buf + std::strlen(buf));
    }

    bool Create() {
        suffix = MakeSuffix();
        std::wstring sec = L"Global\\KernBridge_Shared_" + suffix;
        std::wstring req = L"Global\\KernBridge_Request_" + suffix;
        std::wstring rsp = L"Global\\KernBridge_Response_" + suffix;
        std::wstring stp = L"Global\\KernBridge_Stop_" + suffix;

        LARGE_INTEGER size{};
        size.QuadPart = KB_SHM_SIZE;
        section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                     size.HighPart, size.LowPart, sec.c_str());
        request = CreateEventW(nullptr, TRUE, FALSE, req.c_str());
        response = CreateEventW(nullptr, TRUE, FALSE, rsp.c_str());
        stop = CreateEventW(nullptr, TRUE, FALSE, stp.c_str());
        if (!section || !request || !response || !stop) return false;
        view = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (!view) return false;

        worker = std::thread([this]() {
            HANDLE waits[2] = { request, stop };
            while (running) {
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, 100);
                if (w == WAIT_OBJECT_0 + 1 || !running) break;
                if (w != WAIT_OBJECT_0) continue;
                ResetEvent(request);
                auto* h = static_cast<KB_HEADER*>(view);
                if (h->status == KB_STATUS_PENDING) {
                    uint64_t p0 = h->p0;
                    uint32_t cmd = h->cmd;
                    h->status = 0;
                    h->out_size = 0;
                    if (cmd == KbDrvCmdPing) h->p0 = p0;
                    if (cmd == KbDrvCmdStop) running = false;
                }
                SetEvent(response);
                if (!running) {
                    /* Mirror the real worker: tear down the channel so the
                       object names disappear after acknowledging Stop. */
                    if (view) { UnmapViewOfFile(view); view = nullptr; }
                    if (stop) { CloseHandle(stop); stop = nullptr; }
                    if (response) { CloseHandle(response); response = nullptr; }
                    if (request) { CloseHandle(request); request = nullptr; }
                    if (section) { CloseHandle(section); section = nullptr; }
                    closed_by_worker = true;
                    break;
                }
            }
        });
        return true;
    }

    void TearDownHandles() {
        running = false;
        if (worker.joinable()) worker.join();
        if (view) { UnmapViewOfFile(view); view = nullptr; }
        if (stop) { CloseHandle(stop); stop = nullptr; }
        if (response) { CloseHandle(response); response = nullptr; }
        if (request) { CloseHandle(request); request = nullptr; }
        if (section) { CloseHandle(section); section = nullptr; }
    }

    ~FakeSession() { TearDownHandles(); }
};

}  // namespace

int main() {
    /* 1. Discovery finds a session with a generated suffix. */
    FakeSession fake;
    if (!fake.Create()) {
        std::fprintf(stderr, "cannot create synthetic session (Global objects unavailable)\n");
        return 77;  // skip marker
    }

    std::vector<kernbridge::SessionTags> sessions;
    std::string error;
    if (!kernbridge::DiscoverSessions(&sessions, &error)) {
        std::fprintf(stderr, "DiscoverSessions failed: %s (count=%zu)\n",
                     error.c_str(), sessions.size());
        return 1;
    }
    bool found = false;
    for (const auto& s : sessions) {
        if (s.suffix == fake.suffix) {
            found = true;
            KB_CHECK(s.section.find(fake.suffix) != std::wstring::npos);
            KB_CHECK(s.request.find(fake.suffix) != std::wstring::npos);
            KB_CHECK(s.response.find(fake.suffix) != std::wstring::npos);
            KB_CHECK(s.stop.find(fake.suffix) != std::wstring::npos);
        }
    }
    if (!found) {
        std::fprintf(stderr, "not found. suffix=%ls sessions=%zu\n",
                     fake.suffix.c_str(), sessions.size());
        for (const auto& s2 : sessions)
            std::fprintf(stderr, "  [%ls]\n", s2.suffix.c_str());
        return 1;
    }

    /* 2. Live discovery probes Ping and binds to the answering worker. */
    kernbridge::SessionTags live;
    KB_CHECK(kernbridge::DiscoverLiveSession(&live, &error));
    KB_CHECK(live.suffix.find_first_not_of(L"0123456789ABCDEF") == std::wstring::npos);

    /* 3. Stop retires the worker and the objects disappear. */
    KB_CHECK(kernbridge::StopLiveSession(2000, &error));
    HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, live.section.c_str());
    if (probe != nullptr) CloseHandle(probe);
    KB_CHECK(probe == nullptr);

    fake.TearDownHandles();
    std::printf("discovery OK (synthetic session %ls)\n", fake.suffix.c_str());
    return 0;
}
