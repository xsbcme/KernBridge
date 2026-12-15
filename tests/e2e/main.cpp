/*
 * kernbridge_e2e -- end-to-end runner for KernBridge.
 *
 * --mode mock : user-mode fake section worker; no driver, safe in ctest.
 * --mode live : real driver; --transport ioctl (service facade) or
 *               section (kdmapper facade). Can optionally bootstrap via
 *               --loader service|kdmapper before running the suite.
 *
 * Output: one JSON line per case, then SUMMARY. Exit 0 = no FAIL,
 * 1 = connect/bootstrap failure, 2 = at least one FAIL.
 */
#include <Windows.h>
#include <kernbridge/client.hpp>
#include <kernbridge/loader.hpp>
#include "e2e_suite.hpp"
#include "fake_section_worker.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

struct Options {
    std::string mode = "mock";
    std::string transport = "section";
    std::string loader_kind = "none";
    std::wstring driver_path;
    std::wstring loader_exe;
    std::wstring service_name = L"KernBridgeE2E";
    uint32_t pid = 0;
    uint32_t tid = 0;
    uint64_t thread_start = 0;
    std::wstring tag_section;
    std::wstring tag_request;
    std::wstring tag_response;
    std::wstring tag_stop;
    const char* json_path = nullptr;
};

uint64_t ParseHex(const wchar_t* text) {
    return wcstoull(text, nullptr, 0);
}

bool NextValue(int argc, wchar_t** argv, int* i, std::wstring* out) {
    if (*i + 1 >= argc) return false;
    *out = argv[++(*i)];
    return true;
}

bool ParseOptions(int argc, wchar_t** argv, Options* opt, std::string* error) {
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        std::wstring value;
        if (arg == L"--mode") {
            if (!NextValue(argc, argv, &i, &value)) { *error = "--mode needs a value"; return false; }
            opt->mode = (value == L"live") ? "live" : "mock";
        } else if (arg == L"--transport") {
            if (!NextValue(argc, argv, &i, &value)) { *error = "--transport needs a value"; return false; }
            opt->transport = (value == L"ioctl") ? "ioctl" : "section";
        } else if (arg == L"--loader") {
            if (!NextValue(argc, argv, &i, &value)) { *error = "--loader needs a value"; return false; }
            if (value == L"service") opt->loader_kind = "service";
            else if (value == L"kdmapper") opt->loader_kind = "kdmapper";
            else opt->loader_kind = "none";
        } else if (arg == L"--driver") {
            if (!NextValue(argc, argv, &i, &opt->driver_path)) { *error = "--driver needs a value"; return false; }
        } else if (arg == L"--loader-exe") {
            if (!NextValue(argc, argv, &i, &opt->loader_exe)) { *error = "--loader-exe needs a value"; return false; }
        } else if (arg == L"--service") {
            if (!NextValue(argc, argv, &i, &opt->service_name)) { *error = "--service needs a value"; return false; }
        } else if (arg == L"--pid") {
            if (!NextValue(argc, argv, &i, &value)) { *error = "--pid needs a value"; return false; }
            opt->pid = static_cast<uint32_t>(wcstoul(value.c_str(), nullptr, 0));
        } else if (arg == L"--tid") {
            if (!NextValue(argc, argv, &i, &value)) { *error = "--tid needs a value"; return false; }
            opt->tid = static_cast<uint32_t>(wcstoul(value.c_str(), nullptr, 0));
        } else if (arg == L"--thread-start") {
            if (!NextValue(argc, argv, &i, &value)) { *error = "--thread-start needs a value"; return false; }
            opt->thread_start = ParseHex(value.c_str());
        } else if (arg == L"--tag-section") {
            NextValue(argc, argv, &i, &opt->tag_section);
        } else if (arg == L"--tag-request") {
            NextValue(argc, argv, &i, &opt->tag_request);
        } else if (arg == L"--tag-response") {
            NextValue(argc, argv, &i, &opt->tag_response);
        } else if (arg == L"--tag-stop") {
            NextValue(argc, argv, &i, &opt->tag_stop);
        } else if (arg == L"--json") {
            std::wstring path;
            if (!NextValue(argc, argv, &i, &path)) { *error = "--json needs a value"; return false; }
            // Store in a static buffer: the path is used for the whole run.
            static char json_path[1024];
            WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, json_path, sizeof(json_path),
                                nullptr, nullptr);
            opt->json_path = json_path;
        } else if (arg == L"--help") {
            std::wcout << L"kernbridge_e2e [--mode mock|live] [--transport ioctl|section] "
                          L"[--loader none|service|kdmapper --driver <abs .sys> "
                          L"--loader-exe <abs km.exe> --service <name>] "
                          L"[--pid N] [--tid N] [--thread-start 0xADDR] "
                          L"[--tag-section NAME --tag-request NAME --tag-response NAME "
                          L"--tag-stop NAME] [--json <path>]\n";
            std::exit(0);
        }
    }
    return true;
}

std::string EscapeJson(const std::string& text) {
    std::string out;
    for (char ch : text) {
        if (ch == '"' || ch == '\\') { out.push_back('\\'); out.push_back(ch); }
        else if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else out.push_back(ch);
    }
    return out;
}

void Emit(const std::string& line, FILE* json_file) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    if (json_file != nullptr) {
        std::fprintf(json_file, "%s\n", line.c_str());
        std::fflush(json_file);
    }
}

bool Bootstrap(const Options& opt, std::string* error) {
    if (opt.loader_kind == "none") return true;
    kernbridge::DriverPackage pkg;
    pkg.driver_path = opt.driver_path;
    pkg.loader_path = opt.loader_exe;
    pkg.service_name = opt.service_name;
    pkg.verify_timeout_ms = 5000;
    auto backend = (opt.loader_kind == "kdmapper")
        ? kernbridge::MakeKdMapperLoader() : kernbridge::MakeServiceLoader();
    kernbridge::LoadReport report;
    if (!kernbridge::EnsureDriver(pkg, backend.get(), &report)) {
        *error = "bootstrap failed at stage " +
                 std::string(kernbridge::LoadStageName(report.stage)) + ": " + report.error;
        return false;
    }
    std::printf("BOOTSTRAP loader=%s stage=%s loaded=%d already_up=%d\n",
                backend->name(), kernbridge::LoadStageName(report.stage),
                report.loaded ? 1 : 0, report.already_up ? 1 : 0);
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options opt;
    std::string error;
    if (!ParseOptions(argc, argv, &opt, &error)) {
        std::fprintf(stderr, "E2E_CONFIG_ERROR %s\n", error.c_str());
        return 1;
    }

    FILE* json_file = nullptr;
    if (opt.json_path != nullptr) {
        json_file = std::fopen(opt.json_path, "w");
        if (json_file == nullptr) {
            std::fprintf(stderr, "E2E_CONFIG_ERROR cannot open --json path\n");
            return 1;
        }
    }

    std::unique_ptr<kernbridge_e2e::FakeSectionWorker> worker;
    if (opt.mode == "mock") {
        const std::wstring stem = opt.tag_section.empty()
            ? L"KernBridge_E2E_Mock" : opt.tag_section;
        kernbridge_e2e::FakeSectionWorker::Tags tags{
            stem,
            opt.tag_request.empty() ? stem + L"_Req" : opt.tag_request,
            opt.tag_response.empty() ? stem + L"_Rsp" : opt.tag_response,
            opt.tag_stop.empty() ? stem + L"_Stop" : opt.tag_stop
        };
        worker = std::make_unique<kernbridge_e2e::FakeSectionWorker>(tags);
        if (!worker->Start(&error)) {
            std::fprintf(stderr, "E2E_SETUP_ERROR %s\n", error.c_str());
            return 1;
        }
        // The transport must open exactly the objects the worker created.
        opt.tag_section = tags.section;
        opt.tag_request = tags.request;
        opt.tag_response = tags.response;
        opt.transport = "section";
    } else {
        if (!Bootstrap(opt, &error)) {
            std::fprintf(stderr, "E2E_BOOTSTRAP_ERROR %s\n", error.c_str());
            return 1;
        }
    }

    std::unique_ptr<kernbridge::Transport> transport;
    if (opt.transport == "ioctl") {
        transport = kernbridge::MakeIoctlTransport();
    } else {
        const wchar_t* section_tag = opt.tag_section.empty() ? nullptr : opt.tag_section.c_str();
        const wchar_t* request_tag = opt.tag_request.empty() ? nullptr : opt.tag_request.c_str();
        const wchar_t* response_tag = opt.tag_response.empty() ? nullptr : opt.tag_response.c_str();
        transport = kernbridge::MakeSectionTransport(section_tag, request_tag, response_tag);
    }

    kernbridge::Transport* raw_transport = transport.get();
    KernBridgeClient client(std::move(transport));
    if (!client.Connect(&error)) {
        std::fprintf(stderr, "E2E_CONNECT_ERROR %s\n", error.c_str());
        Emit("{\"event\":\"connect\",\"result\":\"FAIL\",\"detail\":\"" +
             EscapeJson(error) + "\"}", json_file);
        return 1;
    }

    kernbridge_e2e::SuiteConfig cfg;
    cfg.mock = (opt.mode == "mock");
    cfg.pid = opt.pid;
    cfg.tid = opt.tid;
    cfg.thread_start = opt.thread_start;
    cfg.raw = raw_transport;
    if (cfg.mock) {
        // Mock mode drives every case with deterministic values.
        if (cfg.pid == 0) cfg.pid = 4242;
        if (cfg.tid == 0) cfg.tid = 1000;
        if (cfg.thread_start == 0) cfg.thread_start = 0x0000000140001000ull;
        /* Wire the stateful worker's bookkeeping as oracles so SuspendResume
           and CreateThread assertions check real effects, not just status. */
        kernbridge_e2e::FakeSectionWorker* w = worker.get();
        cfg.is_thread_suspended = [w](uint32_t tid) { return w->IsSuspended(tid); };
        cfg.thread_start_oracle = [w](uint32_t tid, uint64_t* start) {
            return w->ThreadStart(tid, start);
        };
        /* Register a fake kernel VA block and a stand-in kernel function.
           No real kernel state is touched in mock mode. */
        constexpr uint64_t kMockKernelBase = 0xFFFFF80001234000ull;
        std::vector<unsigned char> kernel_block(256, 0);
        if (!w->AddKernelRegion(kMockKernelBase, kernel_block.data(), kernel_block.size())) {
            std::fprintf(stderr, "E2E_SETUP_ERROR cannot register fake kernel VA\n");
            return 1;
        }
        cfg.kernel_base = kMockKernelBase;
        cfg.kernel_fn = 0xFFFFF80001234100ull;  /* recognised by the fake worker */
        cfg.kernel_call_count = [w]() { return w->KernelCallCount(); };
        cfg.last_kernel_call = [w](uint64_t* target, uint32_t* argc) {
            uint64_t ignored[KB_CALL_MAX_ARGS] = {};
            return w->LastKernelCallTarget(target) &&
                   w->LastKernelCallArgs(ignored, argc);
        };
    }

    const auto results = kernbridge_e2e::RunSuite(&client, cfg);
    int pass = 0, fail = 0, skip = 0;
    for (const auto& r : results) {
        if (r.result == kernbridge_e2e::CaseResult::Pass) ++pass;
        else if (r.result == kernbridge_e2e::CaseResult::Fail) ++fail;
        else ++skip;
        Emit("{\"case\":\"" + r.name + "\",\"result\":\"" +
             kernbridge_e2e::CaseResultName(r.result) + "\",\"detail\":\"" +
             EscapeJson(r.detail) + "\"}", json_file);
    }
    char summary[256];
    std::snprintf(summary, sizeof(summary),
                  "SUMMARY total=%zu pass=%d fail=%d skip=%d",
                  results.size(), pass, fail, skip);
    Emit(summary, json_file);

    client.Disconnect();
    if (worker != nullptr) {
        if (!worker->WaitForExit(2000)) {
            Emit("{\"event\":\"worker_exit\",\"result\":\"FAIL\",\"detail\":\"timeout\"}",
                 json_file);
            ++fail;
        }
        worker->Stop();
    }
    if (json_file != nullptr) std::fclose(json_file);
    return fail == 0 ? 0 : 2;
}
