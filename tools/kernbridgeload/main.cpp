/*
 * kernbridgeload -- one-shot driver bootstrap per facade.
 * service: uses SCM; kdmapper: spawns km.exe (never with --free).
 * EAC service stop is done here, not in the static library.
 */
#include <Windows.h>
#include <kernbridge/loader.hpp>
#include <iostream>
#include <string>

static void Usage() {
    std::wcerr << L"Usage: kernbridgeload --loader service|kdmapper "
                  L"--driver <abs .sys> [--loader-exe <abs km.exe>] "
                  L"[--service <name>] [--stop-service <name>]\n";
}

int wmain(int argc, wchar_t** argv) {
    std::string loader_kind = "service";
    std::wstring driver_path, loader_exe, service_name = L"KernBridge";
    std::vector<std::wstring> stop_services;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--loader" && i + 1 < argc) {
            std::wstring v = argv[++i];
            loader_kind = (v == L"kdmapper") ? "kdmapper" : "service";
        }
        else if (arg == L"--driver" && i + 1 < argc) driver_path = argv[++i];
        else if (arg == L"--loader-exe" && i + 1 < argc) loader_exe = argv[++i];
        else if (arg == L"--service" && i + 1 < argc) service_name = argv[++i];
        else if (arg == L"--stop-service" && i + 1 < argc) stop_services.push_back(argv[++i]);
        else if (arg == L"--help") { Usage(); return 0; }
    }
    if (driver_path.empty() || (loader_kind == "kdmapper" && loader_exe.empty())) {
        Usage();
        return 1;
    }

    /* Stop protected-driver holders via Stop-Service (no wait). */
    for (const auto& svc : stop_services) {
        std::wstring ps = L"Get-Service -Name '" + svc +
                          L"' -ErrorAction SilentlyContinue | "
                          L"Stop-Service -Force -NoWait -ErrorAction SilentlyContinue";
        STARTUPINFOW si{}; PROCESS_INFORMATION pi{};
        si.cb = sizeof(si);
        std::wstring cmd = L"powershell -NoProfile -Command \"" + ps + L"\"";
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 15000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    kernbridge::DriverPackage pkg;
    pkg.driver_path = driver_path;
    pkg.loader_path = loader_exe;
    pkg.service_name = service_name;
    pkg.services_to_stop = stop_services;
    pkg.verify_timeout_ms = 5000;

    auto backend = (loader_kind == "kdmapper")
        ? kernbridge::MakeKdMapperLoader()
        : kernbridge::MakeServiceLoader();

    kernbridge::LoadReport report;
    bool ok = kernbridge::EnsureDriver(pkg, backend.get(), &report);
    std::wcout << L"loader=" << backend->name()
               << L" stage=" << kernbridge::LoadStageName(report.stage)
               << L" loaded=" << (report.loaded ? L"yes" : L"no")
               << (report.already_up ? L" (already up)" : L"")
               << L"\n";
    if (!ok) {
        std::wcerr << L"error: " << report.error.c_str() << L"\n";
        return 2;
    }
    if (!report.client_tag.empty()) {
        std::wcout << L"client_tag=" << report.client_tag.c_str() << L"\n";
    }
    return 0;
}
