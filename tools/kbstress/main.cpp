/*
 * kbstress -- lifecycle stress for KernBridge (live only, not in ctest).
 *
 * Four modes target the teardown/concurrency paths unit tests cannot reach:
 *   cycle          : load -> ping -> stop -> unload, repeated N times
 *   concurrent-stop: M clients connect to one section, all send KbDrvCmdStop at once
 *   unload-vs-stop : one thread sends Stop while another stops/deletes the service
 *   rapid-reload   : load/unload with no ping in between (fast-return + init
 *                    cleanup path; approximates an interrupted KbCoreInit)
 *
 * Invariants checked: exactly one Stop wins, no client hangs forever, and the
 * process never crashes. The kernel-side guarantee (stop_claimed + worker_exited)
 * is what prevents a double free when Stop and DriverUnload race.
 *
 * Exit codes: 0 = all modes PASS, 1 = setup failure, 2 = at least one FAIL.
 * NOT in ctest: needs elevation and a loadable driver.
 */
#include <Windows.h>
#include <kernbridge/client.hpp>
#include <kernbridge/discovery.hpp>
#include <kernbridge/loader.hpp>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

enum class Mode { Cycle, ConcurrentStop, UnloadVsStop, RapidReload };

struct Options {
    Mode mode = Mode::Cycle;
    int iterations = 20;
    int clients = 4;
    bool embedded = false;
    std::wstring driver_path;
    std::wstring loader_exe;
    std::wstring service_name = L"KernBridgeStress";
    std::wstring tag_section;
    std::wstring tag_request;
    std::wstring tag_response;
};

bool NextValue(int argc, wchar_t** argv, int* i, std::wstring* out) {
    if (*i + 1 >= argc) return false;
    *out = argv[++(*i)];
    return true;
}

bool Parse(int argc, wchar_t** argv, Options* o, std::string* error) {
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i], v;
        if (a == L"--mode") {
            if (!NextValue(argc, argv, &i, &v)) { *error = "--mode needs value"; return false; }
            if (v == L"cycle") o->mode = Mode::Cycle;
            else if (v == L"concurrent-stop") o->mode = Mode::ConcurrentStop;
            else if (v == L"unload-vs-stop") o->mode = Mode::UnloadVsStop;
            else if (v == L"rapid-reload") o->mode = Mode::RapidReload;
            else { *error = "unknown --mode"; return false; }
        } else if (a == L"--iterations") {
            if (!NextValue(argc, argv, &i, &v)) { *error = "--iterations needs value"; return false; }
            const long n = std::wcstol(v.c_str(), nullptr, 0);
            o->iterations = static_cast<int>(n < 1 ? 1 : (n > 200 ? 200 : n));
        } else if (a == L"--clients") {
            if (!NextValue(argc, argv, &i, &v)) { *error = "--clients needs value"; return false; }
            const long n = std::wcstol(v.c_str(), nullptr, 0);
            o->clients = static_cast<int>(n < 2 ? 2 : (n > 16 ? 16 : n));
        } else if (a == L"--embedded") {
            o->embedded = true;
        } else if (a == L"--driver") {
            NextValue(argc, argv, &i, &o->driver_path);
        } else if (a == L"--loader-exe") {
            NextValue(argc, argv, &i, &o->loader_exe);
        } else if (a == L"--service") {
            NextValue(argc, argv, &i, &o->service_name);
        } else if (a == L"--tag-section") {
            NextValue(argc, argv, &i, &o->tag_section);
        } else if (a == L"--tag-request") {
            NextValue(argc, argv, &i, &o->tag_request);
        } else if (a == L"--tag-response") {
            NextValue(argc, argv, &i, &o->tag_response);
        } else if (a == L"--help") {
            std::wcout << L"kbstress --mode cycle|concurrent-stop|unload-vs-stop|rapid-reload "
                          L"[--iterations N] [--clients M] "
                          L"[--embedded | --driver <abs .sys> --loader-exe <abs km.exe>] "
                          L"[--service <name>] [--tag-section NAME --tag-request NAME "
                          L"--tag-response NAME]\n";
            std::exit(0);
        }
    }
    return true;
}

bool Elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD n = sizeof(e);
    BOOL ok = GetTokenInformation(token, TokenElevation, &e, n, &n);
    CloseHandle(token);
    return ok && e.TokenIsElevated != 0;
}

void Result(const char* name, bool pass, const char* fmt, ...) {
    char detail[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);
    std::printf("[%-4s] %-20s %s\n", pass ? "PASS" : "FAIL", name, detail);
    std::fflush(stdout);
}

struct Driver {
    Options* opt = nullptr;
    kernbridge::EmbeddedSession session;
    std::unique_ptr<kernbridge::LoaderBackend> backend;
    kernbridge::DriverPackage pkg;
    kernbridge::LoadBackendKind kind = kernbridge::LoadBackendKind::Service;
    bool loaded_by_us = false;

    bool Boot(std::string* error) {
        pkg.service_name = opt->service_name;
        pkg.driver_path = opt->driver_path;
        pkg.loader_path = opt->loader_exe;
        pkg.verify_timeout_ms = 5000;
        if (opt->embedded) {
            kind = (opt->mode == Mode::UnloadVsStop)
                ? kernbridge::LoadBackendKind::Service
                : kernbridge::LoadBackendKind::KdMapper;
            kernbridge::LoadReport report;
            if (!kernbridge::EnsureEmbeddedDriver(kind, opt->service_name, &report, &session)) {
                *error = "embedded bootstrap: " + report.error;
                return false;
            }
            loaded_by_us = report.loaded;
        } else {
            if (opt->driver_path.empty()) { *error = "no --driver and no --embedded"; return false; }
            backend = (opt->mode == Mode::UnloadVsStop)
                ? kernbridge::MakeServiceLoader() : kernbridge::MakeKdMapperLoader();
            kernbridge::LoadReport report;
            if (!kernbridge::EnsureDriver(pkg, backend.get(), &report)) {
                *error = "bootstrap: " + report.error;
                return false;
            }
            loaded_by_us = report.loaded;
        }
        return true;
    }

    bool Unload(std::string* error) {
        kernbridge::LoadReport report;
        if (opt->embedded) {
            auto b = (kind == kernbridge::LoadBackendKind::Service)
                ? kernbridge::MakeServiceLoader() : kernbridge::MakeKdMapperLoader();
            if (!b->Unload(pkg, &report)) { *error = report.error; return false; }
        } else if (backend != nullptr) {
            if (!backend->Unload(pkg, &report)) { *error = report.error; return false; }
        }
        session.Reset();
        return true;
    }
};

std::unique_ptr<kernbridge::Transport> MakeTransport(const Options& o) {
    if (o.tag_section.empty()) return kernbridge::MakeSectionTransport(nullptr, nullptr, nullptr, 3000);
    return kernbridge::MakeSectionTransport(o.tag_section.c_str(),
                                            o.tag_request.empty() ? nullptr : o.tag_request.c_str(),
                                            o.tag_response.empty() ? nullptr : o.tag_response.c_str(),
                                            3000);
}

bool PingOnce(const Options& options, std::string* error) {
    KernBridgeClient c(MakeTransport(options));
    if (!c.Connect(error)) return false;
    KERNBRIDGE_PING reply{};
    const bool ok = c.Ping(0x5A5A5A5Au, &reply, error);
    c.Disconnect();
    return ok && reply.nonce == 0x5A5A5A5Au;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options opt;
    std::string error;
    if (!Parse(argc, argv, &opt, &error)) {
        std::fprintf(stderr, "STRESS_CONFIG_ERROR %s\n", error.c_str());
        return 1;
    }
    if (!Elevated()) {
        std::fprintf(stderr, "STRESS_SETUP_ERROR not elevated\n");
        return 1;
    }

    int failures = 0;

    if (opt.mode == Mode::Cycle || opt.mode == Mode::RapidReload) {
        const bool with_ping = (opt.mode == Mode::Cycle);
        int ok_count = 0;
        for (int i = 0; i < opt.iterations; ++i) {
            Driver d;
            d.opt = &opt;
            if (!d.Boot(&error)) {
                std::fprintf(stderr, "STRESS_BOOT_ERROR iter=%d %s\n", i, error.c_str());
                ++failures;
                break;
            }
            bool ok = true;
            if (with_ping) {
                ok = PingOnce(opt, &error);
                if (!ok) {
                    std::fprintf(stderr, "STRESS_PING_ERROR iter=%d %s\n", i, error.c_str());
                }
            }
            /* Stop is the channel's teardown; on kdmapper Unload is a no-op. */
            {
                KernBridgeClient c(MakeTransport(opt));
                std::string stop_error;
                if (!c.Connect(&stop_error) || !c.Stop(&stop_error)) {
                    ok = false;
                    std::fprintf(stderr, "STRESS_STOP_ERROR iter=%d %s\n",
                                 i, stop_error.c_str());
                }
                c.Disconnect();
            }
            if (!d.Unload(&error)) { ok = false; std::fprintf(stderr, "STRESS_UNLOAD_ERROR %s\n", error.c_str()); }
            if (ok) ++ok_count;
        }
        Result(with_ping ? "cycle" : "rapid_reload", ok_count == opt.iterations,
               "iterations=%d ok=%d", opt.iterations, ok_count);
        if (ok_count != opt.iterations) ++failures;
        return failures == 0 ? 0 : 2;
    }

    /* concurrent-stop and unload-vs-stop need one live channel first. */
    Driver driver;
    driver.opt = &opt;
    if (!driver.Boot(&error)) {
        std::fprintf(stderr, "STRESS_BOOT_ERROR %s\n", error.c_str());
        return 1;
    }

    if (opt.mode == Mode::ConcurrentStop) {
        std::atomic<int> successes{0}, failures_local{0}, connected{0};
        std::atomic<bool> release{false};
        std::vector<std::thread> threads;
        for (int i = 0; i < opt.clients; ++i) {
            threads.emplace_back([&]() {
                KernBridgeClient c(MakeTransport(opt));
                std::string e;
                if (!c.Connect(&e)) { ++failures_local; return; }
                ++connected;
                while (!release.load()) {
                    if (connected.load() + failures_local.load() >= opt.clients) {
                        release.store(true);
                        break;
                    }
                    Sleep(1);
                }
                if (c.Stop(&e)) ++successes; else ++failures_local;
                c.Disconnect();
            });
        }
        while (connected.load() + failures_local.load() < opt.clients) Sleep(1);
        release.store(true);
        for (auto& t : threads) t.join();
        /* All clients must reach the same live channel before Stop is released.
           Exactly one Stop should win; the rest get timeout / DEVICE_NOT_READY.
           A crash here would be a double-free -- the test process would die. */
        const bool pass = connected.load() == opt.clients &&
                          successes.load() == 1 &&
                          failures_local.load() == opt.clients - 1;
        Result("concurrent_stop", pass, "clients=%d connected=%d stop_wins=%d others=%d",
               opt.clients, connected.load(), successes.load(), failures_local.load());
        if (!pass) ++failures;
    } else if (opt.mode == Mode::UnloadVsStop) {
        std::atomic<int> stop_ok{0}, unload_ok{0};
        std::thread stopper([&]() {
            KernBridgeClient c(MakeTransport(opt));
            std::string e;
            if (c.Connect(&e) && c.Stop(&e)) ++stop_ok;
            c.Disconnect();
        });
        std::thread unloader([&]() {
            std::string e;
            if (driver.Unload(&e)) ++unload_ok;
        });
        stopper.join();
        unloader.join();
        kernbridge::SessionTags remaining{};
        const bool session_gone = !kernbridge::DiscoverLiveSession(&remaining, nullptr);
        /* Both may succeed, or the Stop may lose the race; at least one teardown
           path must succeed and the session must be gone when both return. */
        const bool pass = (stop_ok.load() + unload_ok.load() >= 1) && session_gone;
        Result("unload_vs_stop", pass, "stop_ok=%d unload_ok=%d session_gone=%d",
               stop_ok.load(), unload_ok.load(), session_gone ? 1 : 0);
        if (!pass) ++failures;
    }

    return failures == 0 ? 0 : 2;
}
