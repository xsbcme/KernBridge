/*
 * loader.cpp -- two load facades plus the shared state machine.
 *
 * ServiceLoader uses the SCM. KdMapperLoader spawns km.exe; it NEVER passes
 * --free (see docs/KDMAPPER-ENTRY-CONTRACT.md R6). EnsureDriver owns all
 * compensation so neither backend duplicates rollback logic.
 */
#include <Windows.h>
#include <winsvc.h>
#include <kernbridge/discovery.hpp>
#include <kernbridge/loader.hpp>
#include <algorithm>
#include <functional>
#include <vector>

namespace kernbridge {

const char* LoadStageName(LoadStage s) {
    switch (s) {
    case LoadStage::Idle: return "idle";
    case LoadStage::Probe: return "probe";
    case LoadStage::Prepare: return "prepare";
    case LoadStage::Load: return "load";
    case LoadStage::Verify: return "verify";
    case LoadStage::Compensate: return "compensate";
    case LoadStage::Done: return "done";
    case LoadStage::Failed: return "failed";
    }
    return "unknown";
}

namespace {

/* LoadReport.client_tag is a narrow string; convert the wide section name. */
std::string ToNarrow(const std::wstring& value)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) {
        WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                            &out[0], n, nullptr, nullptr);
    }
    return out;
}

/* Any live KernBridge session counts as "loaded". The name carries a random
   suffix now, so presence is determined by discovery, not a fixed section. */
bool SectionAlive(std::wstring* tag) {
    SessionTags live;
    if (!DiscoverLiveSession(&live, nullptr)) return false;
    if (tag != nullptr) *tag = live.section;
    return true;
}

/* ---------------------------- service facade ---------------------------- */
class ServiceLoader final : public LoaderBackend {
public:
    const char* name() const override { return "service"; }

    bool IsLoaded(const DriverPackage& pkg, LoadReport* report) override {
        (void)pkg;
        std::wstring tag;
        if (SectionAlive(&tag)) {
            if (report) {
                report->already_up = true;
                report->client_tag = ToNarrow(tag);
            }
            return true;
        }
        return false;
    }

    bool Load(const DriverPackage& pkg, LoadReport* report) override {
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
        if (manager == nullptr) {
            if (report) report->error = "OpenSCManager failed";
            return false;
        }
        SC_HANDLE service = CreateServiceW(
            manager, pkg.service_name.c_str(), pkg.service_name.c_str(),
            SERVICE_ALL_ACCESS, SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
            SERVICE_ERROR_NORMAL, pkg.driver_path.c_str(),
            nullptr, nullptr, nullptr, nullptr, nullptr);
        if (service == nullptr && GetLastError() == ERROR_SERVICE_EXISTS) {
            service = OpenServiceW(manager, pkg.service_name.c_str(), SERVICE_ALL_ACCESS);
        }
        if (service == nullptr) {
            if (report) report->error = "CreateService/OpenService failed";
            CloseServiceHandle(manager);
            return false;
        }
        BOOL ok = StartServiceW(service, 0, nullptr);
        if (!ok && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
            if (report) report->error = "StartService failed";
            CloseServiceHandle(service);
            CloseServiceHandle(manager);
            return false;
        }
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        return true;
    }

    bool Unload(const DriverPackage& pkg, LoadReport* report) override {
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (manager == nullptr) {
            if (report) report->error = "OpenSCManager failed";
            return false;
        }
        SC_HANDLE service = OpenServiceW(manager, pkg.service_name.c_str(),
                                         SERVICE_STOP | DELETE);
        if (service == nullptr) {
            CloseServiceHandle(manager);
            return true;  /* nothing to undo */
        }
        SERVICE_STATUS status{};
        ControlService(service, SERVICE_CONTROL_STOP, &status);
        DeleteService(service);
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        return true;
    }
};

/* ---------------------------- kdmapper facade --------------------------- */
class KdMapperLoader final : public LoaderBackend {
public:
    const char* name() const override { return "kdmapper"; }

    bool IsLoaded(const DriverPackage& pkg, LoadReport* report) override {
        (void)pkg;
        std::wstring tag;
        if (SectionAlive(&tag)) {
            if (report) {
                report->already_up = true;
                report->client_tag = ToNarrow(tag);
            }
            return true;
        }
        return false;
    }

    bool Load(const DriverPackage& pkg, LoadReport* report) override {
        /* Retire any previously mapped worker before stacking a new image.
           kdmapper has no unload callback; without this, every load leaves a
           live worker + channel behind and repeated loads accumulate until
           one dereferences a torn-down view -> bugcheck. Stop is idempotent
           and a no-op when nothing is live. */
        {
            std::string stop_error;
            if (!StopLiveSession(3000, &stop_error)) {
                /* "no live session" is the normal first-load case. Only fail
                   on a real Stop that was acknowledged but did not retire. */
                SessionTags any;
                if (DiscoverLiveSession(&any, nullptr)) {
                    if (report) report->error = "stale worker did not retire: " + stop_error;
                    return false;
                }
            }
        }

        /* cwd must be km.exe's directory: it resolves iqvw64e.sys relatively. */
        std::wstring dir = pkg.loader_path;
        size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir.resize(slash);

        std::wstring cmd = L"\"" + pkg.loader_path + L"\" \"" + pkg.driver_path + L"\"";
        /* Deliberately no --free: it would unmap our worker's code (R6). */
        STARTUPINFOW si{};
        PROCESS_INFORMATION pi{};
        si.cb = sizeof(si);
        BOOL ok = CreateProcessW(pkg.loader_path.c_str(), cmd.data(), nullptr, nullptr,
                                 FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi);
        if (!ok) {
            if (report) report->error = "CreateProcess(kdmapper) failed";
            return false;
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (code != 0) {
            if (report) report->error = "kdmapper exited non-zero";
            return false;
        }
        std::wstring tag;
        if (SectionAlive(&tag) && report) {
            report->client_tag = ToNarrow(tag);
        }
        return true;
    }

    bool Unload(const DriverPackage& pkg, LoadReport* report) override {
        /* kdmapper has no unload API; ask the worker to stop via control call.
           Kept as a no-op here; EnsureDriver's compensation only needs
           "revert prepared services", not "unmap the image". */
        (void)pkg;
        (void)report;
        return true;
    }
};

}  // namespace

std::unique_ptr<LoaderBackend> MakeServiceLoader() {
    return std::make_unique<ServiceLoader>();
}
std::unique_ptr<LoaderBackend> MakeKdMapperLoader() {
    return std::make_unique<KdMapperLoader>();
}

bool EnsureDriver(const DriverPackage& pkg, LoaderBackend* backend, LoadReport* report) {
    if (backend == nullptr) {
        if (report) { report->stage = LoadStage::Failed; report->error = "null backend"; }
        return false;
    }
    if (report) { report->stage = LoadStage::Probe; report->error.clear(); }

    if (backend->IsLoaded(pkg, report)) {
        if (report) { report->stage = LoadStage::Done; report->loaded = true; }
        return true;
    }

    /* Compensation stack: LIFO undo of successful side effects. */
    std::vector<std::function<void()>> undo;
    auto compensate = [&]() {
        if (report) report->stage = LoadStage::Compensate;
        for (auto it = undo.rbegin(); it != undo.rend(); ++it) (*it)();
        undo.clear();
    };

    if (report) report->stage = LoadStage::Prepare;
    /* Service stop is applied by the CLI layer (PowerShell Stop-Service);
       backend.Compensate would restart them. Kept out of the library so the
       static lib has no process-kill dependency. */

    if (report) report->stage = LoadStage::Load;
    if (!backend->Load(pkg, report)) {
        compensate();
        if (report) report->stage = LoadStage::Failed;
        return false;
    }
    undo.push_back([&]() { backend->Unload(pkg, nullptr); });

    if (report) report->stage = LoadStage::Verify;
    /* Verify through the backend so tests can inject a fake "now loaded"
       state without needing a real kernel driver. */
    ULONGLONG deadline = static_cast<ULONGLONG>(GetTickCount64()) + pkg.verify_timeout_ms;
    bool verified = false;
    while (static_cast<ULONGLONG>(GetTickCount64()) < deadline) {
        LoadReport probe{};
        if (backend->IsLoaded(pkg, &probe)) { verified = true; break; }
        Sleep(50);
    }
    if (!verified) {
        if (report) report->error = "driver did not expose section in time";
        compensate();
        if (report) report->stage = LoadStage::Failed;
        return false;
    }

    if (report) {
        report->stage = LoadStage::Done;
        report->loaded = true;
    }
    return true;
}

}  // namespace kernbridge
