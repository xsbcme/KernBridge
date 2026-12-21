/*
 * kblive -- standalone live end-to-end run for KernBridge.
 *
 * This is deliberately NOT part of the ctest suite: it loads a real kernel
 * driver, talks to it over a real transport, and drives a real target process.
 * Every assertion is cross-checked from the outside (ReadProcessMemory,
 * VirtualQueryEx, GetModuleInformation, QueryThreadCycleTime) so a broken
 * kernel primitive cannot "verify itself".
 *
 * Layout of one run:
 *   1. spawn a child copy of this exe (--child) that owns two known globals
 *   2. load the driver (service or kdmapper facade)
 *   3. connect the transport (ioctl or section)
 *   4. run 18 cases through the client API, each with an independent oracle
 *   5. KbDrvCmdStop, prove the core is dead, then unload
 *
 * Exit codes: 0 = no FAIL, 1 = setup/bootstrap failure, 2 = at least one FAIL.
 */
#include <Windows.h>
#include <psapi.h>
#include <kernbridge/client.hpp>
#include <kernbridge/loader.hpp>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

/* ----------------------------- child target ----------------------------- */

/* Written once by the child, read/written by the kernel primitives. */
static unsigned char g_magic[256];

/* Incremented by TargetProc; the CreateThread case reads it back through the
   driver to prove the new thread actually executed in the target. */
static volatile LONG g_hits = 0;

static DWORD WINAPI TargetProc(LPVOID)
{
    InterlockedIncrement(&g_hits);
    return 0;
}

/* Never sleeps: the suspend case samples QueryThreadCycleTime and needs a
   thread whose cycle counter advances continuously while it runs. */
static DWORD WINAPI SpinProc(LPVOID)
{
    volatile unsigned long long acc = 0;
    for (;;) {
        for (int i = 0; i < 4096; ++i) acc += (unsigned long long)i;
    }
    return 0;
}

static int RunChild()
{
    std::memset(g_magic, 0x5A, sizeof(g_magic));
    HANDLE spin = CreateThread(nullptr, 0, SpinProc, nullptr, 0, nullptr);
    if (spin == nullptr) return 1;
    const DWORD spin_tid = GetThreadId(spin);

    std::printf("CHILD pid=%lu magic=0x%llX hits=0x%llX target=0x%llX spin_tid=%lu\n",
                static_cast<unsigned long>(GetCurrentProcessId()),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&g_magic[0])),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&g_hits)),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&TargetProc)),
                static_cast<unsigned long>(spin_tid));
    std::fflush(stdout);

    for (;;) Sleep(1000);
}

/* ------------------------------ case record ---------------------------- */

namespace {

struct Case {
    std::string name;
    std::string result;   /* PASS / FAIL / SKIP */
    std::string detail;
};

std::vector<Case> g_cases;
FILE* g_json = nullptr;

void Emit(const char* name, const char* result, const char* fmt, ...)
{
    char detail[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);

    Case c{name, result, detail};
    g_cases.push_back(c);
    std::printf("[%-4s] %-20s %s\n", result, name, detail);
    std::fflush(stdout);
    if (g_json != nullptr) {
        /* detail is generated here only, so no quote escaping is required
           beyond the ones we control; still escape backslash and quote. */
        std::string esc;
        for (const char* p = detail; *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\') esc.push_back('\\');
            esc.push_back(*p);
        }
        std::fprintf(g_json, "{\"case\":\"%s\",\"result\":\"%s\",\"detail\":\"%s\"}\n",
                     name, result, esc.c_str());
        std::fflush(g_json);
    }
}

/* ---------------------------- target process --------------------------- */

struct Target {
    PROCESS_INFORMATION pi{};
    HANDLE process = nullptr;
    uint32_t pid = 0;
    uint64_t magic = 0;
    uint64_t hits = 0;
    uint64_t target_proc = 0;
    uint32_t spin_tid = 0;
    uint64_t module_base = 0;
    uint64_t module_size = 0;
    std::wstring exe_name;

    bool Start(std::string* error)
    {
        wchar_t exe[MAX_PATH];
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0) {
            *error = "GetModuleFileNameW failed";
            return false;
        }

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE r = nullptr, w = nullptr;
        if (!CreatePipe(&r, &w, &sa, 0)) {
            *error = "CreatePipe failed";
            return false;
        }
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = w;
        si.hStdError = w;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --child";
        BOOL ok = CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        CloseHandle(w);
        if (!ok) {
            CloseHandle(r);
            *error = "CreateProcess(child) failed";
            return false;
        }

        /* Read the single CHILD line; the child never writes anything else. */
        std::string line;
        char ch = 0;
        DWORD got = 0;
        while (ReadFile(r, &ch, 1, &got, nullptr) && got == 1) {
            if (ch == '\n') break;
            if (line.size() < 400) line.push_back(ch);
        }
        CloseHandle(r);
        if (line.find("CHILD ") != 0) {
            *error = "child did not report its layout: " + line;
            return false;
        }

        unsigned long pid = 0, spin = 0;
        unsigned long long magic = 0, hits = 0, target = 0;
        if (std::sscanf(line.c_str() + 6,
                        "pid=%lu magic=0x%llX hits=0x%llX target=0x%llX spin_tid=%lu",
                        &pid, &magic, &hits, &target, &spin) != 5) {
            *error = "child layout line unparsable: " + line;
            return false;
        }
        pid = static_cast<uint32_t>(pid);
        this->pid = static_cast<uint32_t>(pid);
        this->magic = magic;
        this->hits = hits;
        this->target_proc = target;
        this->spin_tid = static_cast<uint32_t>(spin);

        process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
                              PROCESS_VM_OPERATION, FALSE, this->pid);
        if (process == nullptr) {
            *error = "OpenProcess(child) failed";
            return false;
        }

        /* Independent oracle for the module base/size. */
        HMODULE mods[64];
        DWORD needed = 0;
        if (EnumProcessModules(process, mods, sizeof(mods), &needed) && needed >= sizeof(HMODULE)) {
            MODULEINFO mi{};
            if (GetModuleInformation(process, mods[0], &mi, sizeof(mi))) {
                module_base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
                module_size = mi.SizeOfImage;
            }
            wchar_t mod_name[MAX_PATH]{};
            if (GetModuleBaseNameW(process, mods[0], mod_name, MAX_PATH) != 0) {
                exe_name = mod_name;
            }
        }
        if (module_base == 0) {
            *error = "could not resolve child module base";
            return false;
        }
        return true;
    }

    void Stop()
    {
        if (process != nullptr) { CloseHandle(process); process = nullptr; }
        if (pi.hProcess != nullptr) {
            TerminateProcess(pi.hProcess, 0);
            WaitForSingleObject(pi.hProcess, 3000);
            CloseHandle(pi.hProcess);
            pi.hProcess = nullptr;
        }
        if (pi.hThread != nullptr) { CloseHandle(pi.hThread); pi.hThread = nullptr; }
    }
};

/* ------------------------------ oracles -------------------------------- */

bool OracleRead(HANDLE process, uint64_t address, void* out, size_t size)
{
    SIZE_T got = 0;
    return ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), out, size, &got) &&
           got == size;
}

bool OracleQuery(HANDLE process, uint64_t address, MEMORY_BASIC_INFORMATION* mbi)
{
    return VirtualQueryEx(process, reinterpret_cast<LPCVOID>(address), mbi, sizeof(*mbi)) ==
           sizeof(*mbi);
}

bool OracleCycles(HANDLE thread, ULONGLONG* cycles)
{
    return QueryThreadCycleTime(thread, cycles) != FALSE;
}

/* Advance a thread's cycle counter by sampling twice; returns the delta. */
ULONGLONG CycleDelta(HANDLE thread, DWORD window_ms)
{
    ULONGLONG a = 0, b = 0;
    if (!OracleCycles(thread, &a)) return 0;
    Sleep(window_ms);
    if (!OracleCycles(thread, &b)) return 0;
    return b - a;
}

bool IsExecutableAddress(uint64_t rip, uint64_t base, uint64_t size)
{
    return rip >= base && rip < base + size;
}

/* ------------------------------- options ------------------------------- */

struct Options {
    std::string loader = "none";      /* none | service | kdmapper */
    bool embedded = false;            /* use images compiled into the SDK */
    std::string transport = "ioctl";  /* ioctl | section */
    std::wstring driver_path;
    std::wstring loader_exe;
    std::wstring service_name = L"KernBridgeLive";
    std::wstring tag_section;
    std::wstring tag_request;
    std::wstring tag_response;
    const char* json_path = nullptr;
};

bool NextValue(int argc, wchar_t** argv, int* i, std::wstring* out)
{
    if (*i + 1 >= argc) return false;
    *out = argv[++(*i)];
    return true;
}

bool Parse(int argc, wchar_t** argv, Options* opt, std::string* error)
{
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        std::wstring v;
        if (a == L"--loader") {
            if (!NextValue(argc, argv, &i, &v)) { *error = "--loader needs a value"; return false; }
            opt->loader = (v == L"service" || v == L"kdmapper") ? std::string(v.begin(), v.end()) : "none";
        } else if (a == L"--embedded") {
            /* Driver + kdmapper loader come from the SDK static library. */
            opt->embedded = true;
            if (opt->loader == "none") opt->loader = "kdmapper";
        } else if (a == L"--transport") {
            if (!NextValue(argc, argv, &i, &v)) { *error = "--transport needs a value"; return false; }
            opt->transport = (v == L"section") ? "section" : "ioctl";
        } else if (a == L"--driver") {
            if (!NextValue(argc, argv, &i, &opt->driver_path)) { *error = "--driver needs a value"; return false; }
        } else if (a == L"--loader-exe") {
            if (!NextValue(argc, argv, &i, &opt->loader_exe)) { *error = "--loader-exe needs a value"; return false; }
        } else if (a == L"--service") {
            if (!NextValue(argc, argv, &i, &opt->service_name)) { *error = "--service needs a value"; return false; }
        } else if (a == L"--tag-section") {
            NextValue(argc, argv, &i, &opt->tag_section);
        } else if (a == L"--tag-request") {
            NextValue(argc, argv, &i, &opt->tag_request);
        } else if (a == L"--tag-response") {
            NextValue(argc, argv, &i, &opt->tag_response);
        } else if (a == L"--json") {
            std::wstring p;
            if (!NextValue(argc, argv, &i, &p)) { *error = "--json needs a value"; return false; }
            static char buf[1024];
            WideCharToMultiByte(CP_UTF8, 0, p.c_str(), -1, buf, sizeof(buf), nullptr, nullptr);
            opt->json_path = buf;
        } else if (a == L"--help") {
            std::wcout << L"kblive [--embedded | --loader none|service|kdmapper "
                          L"--driver <abs .sys> --loader-exe <abs km.exe> --service <name>] "
                          L"[--transport ioctl|section] [--json <path>]\n";
            std::exit(0);
        }
    }
    return true;
}

bool Elevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, size, &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

}  // namespace

/* -------------------------------- main --------------------------------- */

int wmain(int argc, wchar_t** argv)
{
    for (int i = 1; i < argc; ++i) {
        if (std::wcscmp(argv[i], L"--child") == 0) return RunChild();
    }

    Options opt;
    std::string error;
    if (!Parse(argc, argv, &opt, &error)) {
        std::fprintf(stderr, "LIVE_CONFIG_ERROR %s\n", error.c_str());
        return 1;
    }
    if (opt.json_path != nullptr) g_json = std::fopen(opt.json_path, "w");

    std::printf("KBLIVE mode=live loader=%s transport=%s embedded=%d\n",
                opt.loader.c_str(), opt.transport.c_str(), opt.embedded ? 1 : 0);

    if (!Elevated()) {
        std::fprintf(stderr, "LIVE_SETUP_ERROR not elevated (driver load and cross-process "
                             "access need an elevated token)\n");
        return 1;
    }

    /* 1. target process. */
    Target target;
    if (!target.Start(&error)) {
        std::fprintf(stderr, "LIVE_SETUP_ERROR %s\n", error.c_str());
        return 1;
    }
    std::printf("TARGET pid=%u magic=0x%llX hits=0x%llX target=0x%llX spin_tid=%u "
                "module=0x%llX+0x%llX %ls\n",
                target.pid,
                static_cast<unsigned long long>(target.magic),
                static_cast<unsigned long long>(target.hits),
                static_cast<unsigned long long>(target.target_proc),
                target.spin_tid,
                static_cast<unsigned long long>(target.module_base),
                static_cast<unsigned long long>(target.module_size),
                target.exe_name.c_str());
    std::fflush(stdout);

    /* 2. driver. Two entry points:
          --embedded: images are inside this EXE (via kernbridge_loader.lib);
                      no --driver / --loader-exe needed.
          otherwise:  explicit paths via --driver / --loader-exe. */
    kernbridge::DriverPackage pkg;
    pkg.driver_path = opt.driver_path;
    pkg.loader_path = opt.loader_exe;
    pkg.service_name = opt.service_name;
    pkg.verify_timeout_ms = 5000;

    std::unique_ptr<kernbridge::LoaderBackend> backend;
    kernbridge::EmbeddedSession embedded_session;   /* alive until main returns */
    bool bootstrapped = false;
    const char* loader_name = "none";

    if (opt.embedded) {
        kernbridge::LoadBackendKind kind = (opt.loader == "service")
            ? kernbridge::LoadBackendKind::Service
            : kernbridge::LoadBackendKind::KdMapper;
        kernbridge::LoadReport report;
        if (!kernbridge::EnsureEmbeddedDriver(kind, opt.service_name,
                                              &report, &embedded_session)) {
            std::fprintf(stderr, "LIVE_BOOTSTRAP_ERROR stage=%s %s\n",
                         kernbridge::LoadStageName(report.stage), report.error.c_str());
            target.Stop();
            return 1;
        }
        bootstrapped = report.loaded;
        loader_name = (kind == kernbridge::LoadBackendKind::Service)
                    ? "service(embedded)" : "kdmapper(embedded)";
        std::printf("BOOTSTRAP loader=%s stage=%s already_up=%d\n", loader_name,
                    kernbridge::LoadStageName(report.stage), report.already_up ? 1 : 0);
        Emit("bootstrap", report.stage == kernbridge::LoadStage::Done ? "PASS" : "FAIL",
             "loader=%s already_up=%d", loader_name, report.already_up ? 1 : 0);
    } else if (opt.loader == "service" || opt.loader == "kdmapper") {
        backend = (opt.loader == "service") ? kernbridge::MakeServiceLoader()
                                            : kernbridge::MakeKdMapperLoader();
        kernbridge::LoadReport report;
        if (!kernbridge::EnsureDriver(pkg, backend.get(), &report)) {
            std::fprintf(stderr, "LIVE_BOOTSTRAP_ERROR stage=%s %s\n",
                         kernbridge::LoadStageName(report.stage), report.error.c_str());
            target.Stop();
            return 1;
        }
        bootstrapped = report.loaded;
        loader_name = backend->name();
        std::printf("BOOTSTRAP loader=%s stage=%s already_up=%d\n", loader_name,
                    kernbridge::LoadStageName(report.stage), report.already_up ? 1 : 0);
        Emit("bootstrap", report.stage == kernbridge::LoadStage::Done ? "PASS" : "FAIL",
             "loader=%s already_up=%d", loader_name, report.already_up ? 1 : 0);
    }

    /* 3. transport. */
    std::unique_ptr<kernbridge::Transport> transport;
    if (opt.transport == "ioctl") {
        transport = kernbridge::MakeIoctlTransport();
    } else {
        const wchar_t* s = opt.tag_section.empty() ? nullptr : opt.tag_section.c_str();
        const wchar_t* q = opt.tag_request.empty() ? nullptr : opt.tag_request.c_str();
        const wchar_t* r = opt.tag_response.empty() ? nullptr : opt.tag_response.c_str();
        transport = kernbridge::MakeSectionTransport(s, q, r, 3000);
    }
    kernbridge::Transport* raw = transport.get();
    KernBridgeClient client(std::move(transport));

    if (!client.Connect(&error)) {
        Emit("connect", "FAIL", "transport=%s error=%s", opt.transport.c_str(), error.c_str());
        if (backend != nullptr && bootstrapped) backend->Unload(pkg, nullptr);
        target.Stop();
        if (g_json != nullptr) std::fclose(g_json);
        return 1;
    }
    Emit("connect", "PASS", "transport=%s", opt.transport.c_str());

    const uint32_t pid = target.pid;
    const uint64_t magic = target.magic;

    /* 4. version + ping. */
    {
        KERNBRIDGE_VERSION_INFO info{};
        if (!client.GetVersion(&info, &error)) {
            Emit("version", "FAIL", "GetVersion: %s", error.c_str());
        } else if (info.version != KERNBRIDGE_PROTOCOL_VERSION) {
            Emit("version", "FAIL", "version=%u want=%u", info.version,
                 KERNBRIDGE_PROTOCOL_VERSION);
        } else {
            Emit("version", "PASS", "v=%u caps=0x%X size=%u", info.version,
                 info.capabilities, info.structure_size);
        }
    }
    {
        const uint32_t nonce = 0xA5A5F00Du;
        KERNBRIDGE_PING reply{};
        if (!client.Ping(nonce, &reply, &error)) {
            Emit("ping", "FAIL", "Ping: %s", error.c_str());
        } else if (reply.nonce != nonce) {
            Emit("ping", "FAIL", "nonce=0x%X want=0x%X", reply.nonce, nonce);
        } else {
            Emit("ping", "PASS", "nonce=0x%X", reply.nonce);
        }
    }

    /* 5. ProcInfo cross-checked against GetModuleInformation. */
    {
        KB_PROC_INFO info{};
        if (!client.ProcInfo(pid, &info, &error)) {
            Emit("proc_info", "FAIL", "ProcInfo: %s", error.c_str());
        } else if (info.pid != pid) {
            Emit("proc_info", "FAIL", "pid=%u want=%u", info.pid, pid);
        } else if (info.image_base != target.module_base) {
            Emit("proc_info", "FAIL",
                 "image_base=0x%llX oracle=0x%llX (PEB image base mismatch)",
                 static_cast<unsigned long long>(info.image_base),
                 static_cast<unsigned long long>(target.module_base));
        } else if (info.threads == 0) {
            Emit("proc_info", "FAIL", "threads=0 (child always has >=2)");
        } else {
            Emit("proc_info", "PASS", "image=0x%llX threads=%u handles=%u peb=0x%llX",
                 static_cast<unsigned long long>(info.image_base), info.threads,
                 info.handles, static_cast<unsigned long long>(info.peb));
        }
    }

    /* 6. Read: pattern written by the child must come back unchanged. */
    {
        unsigned char buf[256]{};
        if (!client.ReadMemory(pid, magic, buf, sizeof(buf), &error)) {
            Emit("read", "FAIL", "ReadMemory: %s", error.c_str());
        } else {
            bool all = true;
            for (unsigned char v : buf) all = all && (v == 0x5A);
            Emit("read", all ? "PASS" : "FAIL",
                 "first=0x%02X last=0x%02X %s", buf[0], buf[sizeof(buf) - 1],
                 all ? "pattern intact" : "pattern corrupted");
        }
    }
    /* 7. Write: the oracle reads the change with its own handle. */
    {
        unsigned char pattern[256];
        std::memset(pattern, 0xC3, sizeof(pattern));
        if (!client.WriteMemory(pid, magic, pattern, sizeof(pattern), &error)) {
            Emit("write", "FAIL", "WriteMemory: %s", error.c_str());
        } else {
            unsigned char back[256]{};
            if (!OracleRead(target.process, magic, back, sizeof(back))) {
                Emit("write", "FAIL", "oracle ReadProcessMemory failed");
            } else {
                bool all = true;
                for (unsigned char v : back) all = all && (v == 0xC3);
                Emit("write", all ? "PASS" : "FAIL",
                     "oracle first=0x%02X %s", back[0],
                     all ? "change visible to ReadProcessMemory" : "change missing");
            }
        }
    }

    /* 8. QueryRegion vs VirtualQueryEx. */
    {
        KB_REGION_INFO info{};
        MEMORY_BASIC_INFORMATION mbi{};
        if (!client.QueryRegion(pid, magic, &info, &error)) {
            Emit("query_region", "FAIL", "QueryRegion: %s", error.c_str());
        } else if (!OracleQuery(target.process, magic, &mbi)) {
            Emit("query_region", "FAIL", "oracle VirtualQueryEx failed");
        } else if (info.base_address != reinterpret_cast<uint64_t>(mbi.BaseAddress) ||
                   info.region_size != static_cast<uint64_t>(mbi.RegionSize)) {
            Emit("query_region", "FAIL",
                 "kernel base=0x%llX size=0x%llX oracle base=0x%llX size=0x%llX",
                 static_cast<unsigned long long>(info.base_address),
                 static_cast<unsigned long long>(info.region_size),
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(mbi.BaseAddress)),
                 static_cast<unsigned long long>(mbi.RegionSize));
        } else if (info.state != mbi.State || info.protect != mbi.Protect) {
            Emit("query_region", "FAIL", "state/protect differ kernel=0x%X/0x%X oracle=0x%X/0x%X",
                 info.state, info.protect, mbi.State, mbi.Protect);
        } else {
            Emit("query_region", "PASS", "base=0x%llX size=0x%llX state=0x%X prot=0x%X",
                 static_cast<unsigned long long>(info.base_address),
                 static_cast<unsigned long long>(info.region_size), info.state, info.protect);
        }
    }

    /* 9. Protect: flip to read-only, prove it with VirtualQueryEx, restore. */
    {
        MEMORY_BASIC_INFORMATION before{};
        uint32_t old_protect = 0;
        if (!OracleQuery(target.process, magic, &before)) {
            Emit("protect", "FAIL", "oracle VirtualQueryEx failed");
        } else if (!client.ProtectMemory(pid, magic, sizeof(g_magic), PAGE_READONLY,
                                         &old_protect, &error)) {
            Emit("protect", "FAIL", "ProtectMemory: %s", error.c_str());
        } else {
            MEMORY_BASIC_INFORMATION after{};
            bool queried = OracleQuery(target.process, magic, &after);
            bool applied = queried && after.Protect == PAGE_READONLY;
            uint32_t restored_old = 0;
            client.ProtectMemory(pid, magic, sizeof(g_magic), before.Protect,
                                 &restored_old, &error);
            if (!applied) {
                Emit("protect", "FAIL", "protect=0x%X want=0x%X (PAGE_READONLY)",
                     queried ? after.Protect : 0, PAGE_READONLY);
            } else if (old_protect != before.Protect) {
                Emit("protect", "FAIL", "old_protect=0x%X oracle_before=0x%X",
                     old_protect, before.Protect);
            } else {
                Emit("protect", "PASS", "0x%X -> PAGE_READONLY -> restored 0x%X",
                     old_protect, before.Protect);
            }
        }
    }

    /* 10/11. Alloc + free, both verified through VirtualQueryEx. */
    uint64_t remote_block = 0;
    {
        const uint64_t want = 0x2000;
        if (!client.AllocMemory(pid, want, PAGE_READWRITE, &remote_block, &error)) {
            Emit("alloc", "FAIL", "AllocMemory: %s", error.c_str());
        } else if (remote_block == 0) {
            Emit("alloc", "FAIL", "AllocMemory returned base=0");
        } else {
            MEMORY_BASIC_INFORMATION mbi{};
            bool ok = OracleQuery(target.process, remote_block, &mbi);
            if (!ok) {
                Emit("alloc", "FAIL", "base=0x%llX not visible to VirtualQueryEx",
                     static_cast<unsigned long long>(remote_block));
            } else if (mbi.State != MEM_COMMIT || mbi.Protect != PAGE_READWRITE ||
                       mbi.Type != MEM_PRIVATE) {
                Emit("alloc", "FAIL", "base=0x%llX state=0x%X prot=0x%X type=0x%X",
                     static_cast<unsigned long long>(remote_block), mbi.State, mbi.Protect,
                     mbi.Type);
            } else if (mbi.RegionSize < want) {
                Emit("alloc", "FAIL", "base=0x%llX region=0x%llX want>=0x%llX",
                     static_cast<unsigned long long>(remote_block),
                     static_cast<unsigned long long>(mbi.RegionSize),
                     static_cast<unsigned long long>(want));
            } else {
                Emit("alloc", "PASS", "base=0x%llX region=0x%llX rw private",
                     static_cast<unsigned long long>(remote_block),
                     static_cast<unsigned long long>(mbi.RegionSize));
            }
        }
    }
    {
        if (remote_block == 0) {
            Emit("free", "SKIP", "alloc did not produce a block");
        } else if (!client.FreeMemory(pid, remote_block, 0x2000, &error)) {
            Emit("free", "FAIL", "FreeMemory: %s", error.c_str());
        } else {
            MEMORY_BASIC_INFORMATION mbi{};
            bool ok = OracleQuery(target.process, remote_block, &mbi);
            if (ok && mbi.State != MEM_FREE) {
                Emit("free", "FAIL", "base=0x%llX still state=0x%X",
                     static_cast<unsigned long long>(remote_block), mbi.State);
            } else {
                Emit("free", "PASS", "base=0x%llX released (state=%s)",
                     static_cast<unsigned long long>(remote_block),
                     ok ? "MEM_FREE" : "unmapped");
            }
        }
    }

    /* 12. ModuleEnum: the main module must match the oracle exactly. */
    {
        std::vector<KB_MODULE_ENTRY> mods(256);
        size_t count = 0;
        std::string enum_error;
        if (!client.ModuleEnum(pid, mods.data(), mods.size(), &count, &enum_error)) {
            Emit("module_enum", "FAIL", "ModuleEnum: %s", enum_error.c_str());
        } else if (count == 0) {
            Emit("module_enum", "FAIL", "count=0");
        } else {
            bool found = false;
            KB_MODULE_ENTRY main{};
            for (size_t i = 0; i < count; ++i) {
                if (mods[i].base == target.module_base) { main = mods[i]; found = true; break; }
            }
            if (!found) {
                Emit("module_enum", "FAIL", "count=%zu no entry at oracle base 0x%llX",
                     count, static_cast<unsigned long long>(target.module_base));
            } else if (main.size != target.module_size) {
                Emit("module_enum", "FAIL", "size=0x%llX oracle=0x%llX",
                     static_cast<unsigned long long>(main.size),
                     static_cast<unsigned long long>(target.module_size));
            } else if (!target.exe_name.empty() &&
                       std::wstring(main.path, main.path_length).find(target.exe_name) ==
                           std::wstring::npos) {
                Emit("module_enum", "FAIL", "name mismatch path_len=%u", main.path_length);
            } else {
                Emit("module_enum", "PASS", "count=%zu main=0x%llX+0x%llX ep=0x%llX",
                     count, static_cast<unsigned long long>(main.base),
                     static_cast<unsigned long long>(main.size),
                     static_cast<unsigned long long>(main.entry_point));
            }
        }
    }

    /* 13. ThreadEnum: the child's spin thread must be listed. */
    {
        std::vector<KB_THREAD_ENTRY> threads(256);
        size_t count = 0;
        std::string enum_error;
        if (!client.ThreadEnum(pid, threads.data(), threads.size(), &count, &enum_error)) {
            Emit("thread_enum", "FAIL", "ThreadEnum: %s", enum_error.c_str());
        } else {
            bool found = false;
            for (size_t i = 0; i < count; ++i) {
                if (threads[i].tid == target.spin_tid) { found = true; break; }
            }
            if (count < 2) {
                Emit("thread_enum", "FAIL", "count=%zu (child has main + spin)", count);
            } else if (!found) {
                Emit("thread_enum", "FAIL", "count=%zu spin tid=%u missing", count,
                     target.spin_tid);
            } else {
                Emit("thread_enum", "PASS", "count=%zu spin tid=%u present", count,
                     target.spin_tid);
            }
        }
    }

    /* 14. GetContext: RIP must sit inside the child's own image. */
    {
        KB_CONTEXT_VIEW view{};
        if (!client.GetContext(pid, target.spin_tid, &view, &error)) {
            Emit("get_context", "FAIL", "GetContext: %s", error.c_str());
        } else if (view.rsp == 0 || view.seg_cs != 0x33) {
            Emit("get_context", "FAIL", "rsp=0x%llX cs=0x%X",
                 static_cast<unsigned long long>(view.rsp), view.seg_cs);
        } else if (!IsExecutableAddress(view.rip, target.module_base, target.module_size)) {
            Emit("get_context", "FAIL",
                 "rip=0x%llX outside image [0x%llX,0x%llX)",
                 static_cast<unsigned long long>(view.rip),
                 static_cast<unsigned long long>(target.module_base),
                 static_cast<unsigned long long>(target.module_base + target.module_size));
        } else {
            Emit("get_context", "PASS", "rip=0x%llX rsp=0x%llX cs=0x%X",
                 static_cast<unsigned long long>(view.rip),
                 static_cast<unsigned long long>(view.rsp), view.seg_cs);
        }
    }

    /* 15. Suspend / resume measured by the thread's own cycle counter. */
    {
        HANDLE spin = OpenThread(THREAD_QUERY_INFORMATION, FALSE, target.spin_tid);
        if (spin == nullptr) {
            Emit("suspend_resume", "FAIL", "OpenThread failed");
        } else {
            ULONGLONG running = CycleDelta(spin, 60);
            bool suspended = client.SuspendThread(pid, target.spin_tid, &error);
            ULONGLONG parked = suspended ? CycleDelta(spin, 60) : 0;
            bool resumed = suspended && client.ResumeThread(pid, target.spin_tid, &error);
            ULONGLONG after = resumed ? CycleDelta(spin, 60) : 0;
            CloseHandle(spin);

            if (!suspended) {
                Emit("suspend_resume", "FAIL", "SuspendThread: %s", error.c_str());
            } else if (!resumed) {
                Emit("suspend_resume", "FAIL", "ResumeThread: %s", error.c_str());
            } else if (running == 0) {
                Emit("suspend_resume", "FAIL", "baseline cycles did not advance (bad victim)");
            } else if (parked > running / 4) {
                Emit("suspend_resume", "FAIL", "cycles advanced while suspended: run=%llu parked=%llu",
                     running, parked);
            } else if (after <= parked) {
                Emit("suspend_resume", "FAIL", "cycles did not resume: parked=%llu after=%llu",
                     parked, after);
            } else {
                Emit("suspend_resume", "PASS", "run=%llu parked=%llu resumed=%llu",
                     running, parked, after);
            }
        }
    }

    /* 16. CreateThread: run TargetProc inside the child and read back the
       counter it increments. The address is the child's own mapped copy. */
    {
        uint32_t tid = 0;
        if (target.target_proc == 0) {
            Emit("create_thread", "SKIP", "child did not expose a start address");
        } else if (!client.CreateThread(pid, target.target_proc, 0, 0, &tid, &error)) {
            Emit("create_thread", "FAIL", "CreateThread: %s", error.c_str());
        } else if (tid == 0) {
            Emit("create_thread", "FAIL", "tid=0");
        } else {
            Sleep(400);
            uint32_t hits = 0;
            if (!client.ReadMemory(pid, target.hits, &hits, sizeof(hits), &error)) {
                Emit("create_thread", "FAIL", "read back hits: %s", error.c_str());
            } else if (hits == 0) {
                Emit("create_thread", "FAIL", "tid=%u created but TargetProc did not run", tid);
            } else {
                Emit("create_thread", "PASS", "tid=%u hits=%u", tid, hits);
            }
        }
    }

    /* 16b. Real kernel negative cases. Each must be rejected by the driver;
       a success here is a genuine primitive/validation bug, not a flaky test.
       All use the live child pid and check failure through the typed facade. */
    {
        /* Invalid pid: PsLookupProcessByProcessId must reject. */
        KB_PROC_INFO info{};
        bool accepted = client.ProcInfo(0xFFFFFFFEu, &info, &error);
        Emit("neg_invalid_pid", accepted ? "FAIL" : "PASS",
             "ProcInfo(0xFFFFFFFE) %s", accepted ? "was accepted" : "rejected");
    }
    {
        /* Invalid address: page 0 / kernel range cannot be a user read. */
        unsigned char buf[8]{};
        bool accepted = client.ReadMemory(pid, 0x10, buf, sizeof(buf), &error);
        Emit("neg_invalid_address", accepted ? "FAIL" : "PASS",
             "ReadMemory(0x10) %s", accepted ? "was accepted" : "rejected");
    }
    {
        /* KbCreateThread rejects a kernel-range entry point at the bottom:
           RtlCreateUserThread can only enter user VA, so a kernel start would
           fault the new thread. The same KbIsUserVa predicate guards the typed
           Read/Write commands and this check proves it is enforced live. */
        uint32_t bad_tid = 0;
        bool accepted = client.CreateThread(pid, 0xFFFFF80001234000ull, 0, 0,
                                            &bad_tid, &error);
        Emit("neg_thread_start", accepted || bad_tid != 0 ? "FAIL" : "PASS",
             "CreateThread(kernel VA) %s tid=%u",
             accepted ? "was accepted" : "rejected", bad_tid);
    }
    {
        /* Wrong thread ownership: spin_tid belongs to pid, not to pid+1's
           lookup. A tid from this process passed with the child pid must be
           rejected by ResolveThread's IoThreadToProcess check. */
        const uint32_t own_tid = static_cast<uint32_t>(GetCurrentThreadId());
        KB_CONTEXT_VIEW view{};
        bool accepted = client.GetContext(pid, own_tid, &view, &error);
        Emit("neg_thread_mismatch", accepted ? "FAIL" : "PASS",
             "GetContext(child pid, parent tid=%u) %s", own_tid,
             accepted ? "was accepted" : "rejected");
    }
    {
        /* Protect a page that was never allocated in the child. */
        uint32_t old = 0;
        bool accepted = client.ProtectMemory(pid, 0x70000000ull, 0x1000,
                                             PAGE_READONLY, &old, &error);
        Emit("neg_protect_unallocated", accepted ? "FAIL" : "PASS",
             "ProtectMemory(0x70000000) %s", accepted ? "was accepted" : "rejected");
    }
    {
        /* Double free: the block was released in case 11. Releasing again
           must fail; ZwFreeVirtualMemory on an unmapped base returns error. */
        if (remote_block == 0) {
            Emit("neg_double_free", "SKIP", "no block was allocated");
        } else {
            bool accepted = client.FreeMemory(pid, remote_block, 0x2000, &error);
            Emit("neg_double_free", accepted ? "FAIL" : "PASS",
                 "FreeMemory(base=0x%llX) twice %s",
                 static_cast<unsigned long long>(remote_block),
                 accepted ? "was accepted" : "rejected");
        }
    }
    {
        /* Cross-page read spanning a committed page and an unmapped page.
           MmCopyVirtualMemory returns STATUS_PARTIAL_COPY; the client must
           surface failure rather than hand back a half-filled buffer. */
        uint64_t block = 0;
        std::string alloc_error;
        if (!client.AllocMemory(pid, 0x1000, PAGE_READWRITE, &block, &alloc_error)) {
            Emit("neg_cross_page_read", "SKIP", "alloc failed: %s", alloc_error.c_str());
        } else {
            unsigned char buf[0x2000]{};
            bool accepted = client.ReadMemory(pid, block, buf, sizeof(buf), &error);
            client.FreeMemory(pid, block, 0x1000, nullptr);
            Emit("neg_cross_page_read", accepted ? "FAIL" : "PASS",
                 "ReadMemory(one committed page + one unmapped) %s",
                 accepted ? "was accepted" : "rejected");
        }
    }

    /* 16c. Unrestricted kernel VA read against the real driver. The base of
       ntoskrnl.exe is obtained from EnumDeviceDrivers (a documented user-mode
       API) and must be a mapped, readable kernel VA; its first two bytes are
       the MZ signature. This cross-checks the result against a known value
       instead of trusting the driver's own status. */
    {
        LPVOID modules[64] = {};
        DWORD needed = 0;
        if (!EnumDeviceDrivers(modules, sizeof(modules), &needed) || needed == 0) {
            Emit("kernel_read", "SKIP", "EnumDeviceDrivers unavailable");
        } else {
            const uint64_t ntoskrnl = reinterpret_cast<uint64_t>(modules[0]);
            unsigned char mz[2] = {};
            if (!client.KernelRead(ntoskrnl, mz, sizeof(mz), &error)) {
                Emit("kernel_read", "FAIL",
                     "KernelRead(ntoskrnl 0x%llX): %s",
                     static_cast<unsigned long long>(ntoskrnl), error.c_str());
            } else {
                const bool ok = (mz[0] == 'M' && mz[1] == 'Z');
                Emit("kernel_read", ok ? "PASS" : "FAIL",
                     "ntoskrnl=0x%llX MZ=0x%02X%02X",
                     static_cast<unsigned long long>(ntoskrnl), mz[0], mz[1]);
            }
        }
    }
    /* 16d. Fault cases run live again: KbValidateVa walks the page tables and
       rejects unmapped/incompatible VAs before any copy or indirect call, so
       these must fail cleanly instead of raising BugCheck 0x50. */
    {
        constexpr uint64_t bad_va = 0xFFFFFFFFFFFFF000ull;
        unsigned char buf[16] = {};
        bool accepted = client.KernelRead(bad_va, buf, sizeof(buf), &error);
        Emit("kernel_read_fault", accepted ? "FAIL" : "PASS",
             "KernelRead(0x%llX) %s",
             static_cast<unsigned long long>(bad_va),
             accepted ? "was accepted" : "rejected cleanly");
    }
    {
        constexpr uint64_t bad_va = 0xFFFFFFFFFFFFF000ull;
        unsigned char src[16] = {};
        bool accepted = client.KernelWrite(bad_va, src, sizeof(src), &error);
        Emit("kernel_write_fault", accepted ? "FAIL" : "PASS",
             "KernelWrite(0x%llX) %s",
             static_cast<unsigned long long>(bad_va),
             accepted ? "was accepted" : "rejected cleanly");
    }
    {
        constexpr uint64_t bad_fn = 0xFFFFFFFFFFFFF000ull;
        const uint64_t args[3] = {0x1122334455667788ull,
                                  0x8877665544332211ull,
                                  0x0123456789ABCDEFull};
        uint64_t ret = 0;
        int32_t exception_code = 0;
        bool accepted = client.CallKernel(bad_fn, args, 3, &ret, &exception_code, &error);
        Emit("kernel_call_fault", accepted ? "FAIL" : "PASS",
             "CallKernel(0x%llX) %s",
             static_cast<unsigned long long>(bad_fn),
             accepted ? "was accepted" : "rejected cleanly");
    }

    /* 17. Stop: must succeed, and the core must be dead afterwards. */
    {
        if (!client.Stop(&error)) {
            Emit("stop", "FAIL", "Stop: %s", error.c_str());
        } else {
            KERNBRIDGE_PING reply{};
            std::string after_error;
            bool alive = client.Ping(0xDEADBEEFu, &reply, &after_error);
            if (alive) {
                Emit("stop", "FAIL", "core answered Ping after Stop");
            } else {
                Emit("stop", "PASS", "stopped; next call rejected: %s", after_error.c_str());
            }
        }
    }

    /* 18. teardown: disconnect, drop the target, unload the driver. */
    client.Disconnect();
    target.Stop();
    if (bootstrapped) {
        /* In embedded mode there is no retained backend; construct the right
           one just for Unload. kdmapper's Unload is a no-op (the core was
           already retired by KbDrvCmdStop), service stops+deletes the service. */
        std::unique_ptr<kernbridge::LoaderBackend> unload_backend = std::move(backend);
        if (opt.embedded) {
            unload_backend = (std::string(loader_name).find("service") != std::string::npos)
                           ? kernbridge::MakeServiceLoader()
                           : kernbridge::MakeKdMapperLoader();
        }
        kernbridge::LoadReport unload_report;
        bool ok = unload_backend->Unload(pkg, &unload_report);
        Emit("unload", ok ? "PASS" : "FAIL", "loader=%s %s", loader_name,
             ok ? "driver removed" : unload_report.error.c_str());
    } else {
        Emit("unload", "SKIP", "no loader was used");
    }

    int pass = 0, fail = 0, skip = 0;
    for (const auto& c : g_cases) {
        if (c.result == "PASS") ++pass;
        else if (c.result == "FAIL") ++fail;
        else ++skip;
    }
    char summary[256];
    std::snprintf(summary, sizeof(summary), "SUMMARY total=%zu pass=%d fail=%d skip=%d",
                  g_cases.size(), pass, fail, skip);
    std::printf("%s\n", summary);
    if (g_json != nullptr) {
        std::fprintf(g_json, "{\"case\":\"summary\",\"result\":\"%s\",\"detail\":\"%s\"}\n",
                     fail == 0 ? "PASS" : "FAIL", summary);
        std::fclose(g_json);
    }
    return fail == 0 ? 0 : 2;
}
