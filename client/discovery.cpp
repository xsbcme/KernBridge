/*
 * discovery.cpp -- find the live kernel channel by enumerating object names.
 *
 * The kernel generates a per-load session suffix (see kernel/src/channel.c),
 * so no client can hard-code a section name. Discovery walks the Global
 * object directory, reconstructs the four tags from each KernBridge_Shared_*
 * name, and probes candidates until one answers Ping. This is what lets a
 * new driver load bind to the new worker without touching a stale one.
 */
#include <Windows.h>
#include <kernbridge/discovery.hpp>
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

namespace kernbridge {
namespace {

#ifndef OBJ_CASE_INSENSITIVE
#define OBJ_CASE_INSENSITIVE 0x00000040L
#endif

/* NtQueryDirectoryObject is not in the public SDK. Declare the ABI ourselves. */
typedef struct _KB_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
} KB_UNICODE_STRING;

typedef struct _KB_OBJECT_ATTRIBUTES {
    ULONG Length;
    HANDLE RootDirectory;
    KB_UNICODE_STRING* ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
} KB_OBJECT_ATTRIBUTES;

typedef struct _KB_OBJECT_DIRECTORY_INFORMATION {
    KB_UNICODE_STRING Name;
    KB_UNICODE_STRING TypeName;
} KB_OBJECT_DIRECTORY_INFORMATION;

using NtOpenDirectoryObjectFn = LONG (NTAPI *)(HANDLE*, ACCESS_MASK, KB_OBJECT_ATTRIBUTES*);
using NtQueryDirectoryObjectFn = LONG (NTAPI *)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN,
                                                ULONG*, ULONG*);
using RtlInitUnicodeStringFn = void (NTAPI *)(KB_UNICODE_STRING*, PCWSTR);

void InitUs(KB_UNICODE_STRING* us, PCWSTR text)
{
    us->Length = static_cast<USHORT>(wcslen(text) * sizeof(wchar_t));
    us->MaximumLength = static_cast<USHORT>(us->Length + sizeof(wchar_t));
    us->Buffer = const_cast<wchar_t*>(text);
}

bool IsHexSuffix(const std::wstring& s)
{
    if (s.size() != 8) return false;
    return s.find_first_not_of(L"0123456789ABCDEF") == std::wstring::npos;
}

}  // namespace

bool DiscoverSessions(std::vector<SessionTags>* out, std::string* error)
{
    if (out == nullptr) {
        if (error) *error = "null out";
        return false;
    }
    out->clear();

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        if (error) *error = "ntdll not loaded";
        return false;
    }
    auto ntOpen = reinterpret_cast<NtOpenDirectoryObjectFn>(
        GetProcAddress(ntdll, "NtOpenDirectoryObject"));
    auto ntQuery = reinterpret_cast<NtQueryDirectoryObjectFn>(
        GetProcAddress(ntdll, "NtQueryDirectoryObject"));
    if (ntOpen == nullptr || ntQuery == nullptr) {
        if (error) *error = "Nt*DirectoryObject symbols missing";
        return false;
    }

    const wchar_t* dir_path = L"\\BaseNamedObjects\\Global";
    KB_UNICODE_STRING dir_name;
    InitUs(&dir_name, dir_path);
    KB_OBJECT_ATTRIBUTES oa{};
    oa.Length = sizeof(oa);
    oa.ObjectName = &dir_name;
    oa.Attributes = OBJ_CASE_INSENSITIVE;

    HANDLE dir = nullptr;
    LONG st = ntOpen(&dir, 0x0001 /* DIRECTORY_QUERY */, &oa);  // 0 = STATUS_SUCCESS
    if (st != 0 || dir == nullptr) {
        if (error) *error = "open Global directory failed";
        return false;
    }

    /* NtQueryDirectoryObject returns STATUS_MORE_ENTRIES (0x105, SUCCESS
       severity) when the buffer holds only part of the directory. Verified
       layout on Win10 x64: entries are a fixed 32-byte stride and each
       UNICODE_STRING.Buffer is an absolute pointer already rebased for this
       process. Walk every page via Context until the status is 0. */
    constexpr LONG kStatusMoreEntries = 0x105;
    constexpr ULONG kEntrySize = sizeof(KB_OBJECT_DIRECTORY_INFORMATION);
    std::vector<unsigned char> buf(64 * 1024);
    ULONG ctx = 0;
    const wchar_t* prefix = L"KernBridge_Shared_";
    const size_t prefix_len = wcslen(prefix);
    auto* base = buf.data();
    bool first = true;

    for (;;) {
        ULONG used = 0;
        st = ntQuery(dir, base, static_cast<ULONG>(buf.size()), FALSE, first, &ctx, &used);
        first = false;
        if (st != 0 && st != kStatusMoreEntries) {
            CloseHandle(dir);
            if (error) {
                char msg[64];
                std::snprintf(msg, sizeof(msg), "query Global directory failed st=0x%08X",
                              static_cast<unsigned>(st));
                *error = msg;
            }
            return false;
        }

        size_t offset = 0;
        const uintptr_t base_addr = reinterpret_cast<uintptr_t>(base);
        while (offset + kEntrySize <= used) {
            auto* info = reinterpret_cast<KB_OBJECT_DIRECTORY_INFORMATION*>(base + offset);
            offset += kEntrySize;
            if (info->Name.Buffer == nullptr || info->Name.Length == 0) continue;
            /* Name.Buffer points into the just-returned page. Guard against a
               stale/out-of-range pointer before dereferencing. */
            uintptr_t raw = reinterpret_cast<uintptr_t>(info->Name.Buffer);
            if (raw < base_addr || raw >= base_addr + used) continue;
            if (raw + info->Name.Length > base_addr + buf.size()) continue;
            std::wstring name(info->Name.Buffer, info->Name.Length / sizeof(wchar_t));
            if (name.compare(0, prefix_len, prefix) != 0) continue;
            std::wstring suffix = name.substr(prefix_len);
            if (!IsHexSuffix(suffix)) continue;

            SessionTags t;
            t.suffix = suffix;
            t.section = L"Global\\KernBridge_Shared_" + suffix;
            t.request = L"Global\\KernBridge_Request_" + suffix;
            t.response = L"Global\\KernBridge_Response_" + suffix;
            t.stop = L"Global\\KernBridge_Stop_" + suffix;
            out->push_back(t);
        }
        if (st != kStatusMoreEntries) break;
    }
    CloseHandle(dir);
    return true;
}

/* A minimal synchronous call used only for probing. Kept independent of
   SectionTransport so discovery has no dependency on the client library. */
static bool ProbeCall(const SessionTags& t, uint32_t cmd, uint64_t p0, uint32_t timeout_ms,
                      KB_HEADER* reply)
{
    HANDLE section = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, t.section.c_str());
    if (section == nullptr) return false;
    void* view = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
    HANDLE req = OpenEventW(EVENT_MODIFY_STATE, FALSE, t.request.c_str());
    HANDLE rsp = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, t.response.c_str());
    if (view == nullptr || req == nullptr || rsp == nullptr) {
        if (view) UnmapViewOfFile(view);
        if (req) CloseHandle(req);
        if (rsp) CloseHandle(rsp);
        CloseHandle(section);
        return false;
    }

    bool ok = false;
    auto* header = static_cast<KB_HEADER*>(view);
    KB_HEADER h{};
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = KB_STATUS_PENDING;
    h.p0 = p0;
    std::memcpy(header, &h, sizeof(h));
    if (ResetEvent(rsp) && SetEvent(req) &&
        WaitForSingleObject(rsp, timeout_ms) == WAIT_OBJECT_0) {
        std::memcpy(reply, header, sizeof(*reply));
        ok = reply->status == 0;
    }
    UnmapViewOfFile(view);
    CloseHandle(req);
    CloseHandle(rsp);
    CloseHandle(section);
    return ok;
}

bool DiscoverLiveSession(SessionTags* out, std::string* error)
{
    if (out == nullptr) {
        if (error) *error = "null out";
        return false;
    }
    std::vector<SessionTags> candidates;
    if (!DiscoverSessions(&candidates, error)) return false;

    /* Prefer the newest suffix (monotonic-ish from the time-based nonce). */
    std::sort(candidates.begin(), candidates.end(),
              [](const SessionTags& a, const SessionTags& b) { return a.suffix > b.suffix; });
    for (const auto& c : candidates) {
        KB_HEADER reply{};
        const uint64_t nonce = 0x4B42504754594E31ull;  // "KBPGTYN1"
        if (ProbeCall(c, KbDrvCmdPing, nonce, 400, &reply) && reply.p0 == nonce) {
            *out = c;
            return true;
        }
    }
    if (error) *error = "no live KernBridge session answered Ping";
    return false;
}

bool StopLiveSession(uint32_t timeout_ms, std::string* error)
{
    SessionTags live;
    if (!DiscoverLiveSession(&live, error)) return false;
    KB_HEADER reply{};
    if (!ProbeCall(live, KbDrvCmdStop, 0, timeout_ms, &reply)) {
        if (error) *error = "session did not acknowledge Stop";
        return false;
    }
    /* Wait until the worker closes its handles and the names disappear. */
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, live.section.c_str());
        if (h == nullptr) return true;
        CloseHandle(h);
        Sleep(25);
    }
    if (error) *error = "session objects still present after Stop";
    return false;
}

}  // namespace kernbridge
