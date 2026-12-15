/*
 * embedded.cpp -- zero-configuration driver bootstrap.
 *
 * The consumer links kernbridge_loader.lib and calls EnsureEmbeddedDriver().
 * The driver image and the kdmapper loader are inside that .lib, so nothing
 * has to be shipped next to the consumer executable. This file materialises
 * the bytes in a private temp directory, builds a DriverPackage, and reuses
 * the existing backend state machine (probe/load/verify/compensate).
 *
 * Materialisation is a one-shot write inside %TEMP%; kdmapper needs a real
 * file path (it reads the image with ifstream), and the Windows service
 * loader needs one for CreateService ImagePath. There is no way to load a
 * kernel image without a file path on either path.
 */
#include <Windows.h>
#include <kernbridge/embedded.hpp>
#include <kernbridge/loader.hpp>

#include <string>
#include <utility>

namespace kernbridge {

namespace {

std::wstring TempRoot()
{
    wchar_t buf[MAX_PATH] = {0};
    DWORD n = GetTempPathW(MAX_PATH, buf);
    if (n == 0 || n >= MAX_PATH) return L"C:\\Windows\\Temp\\";
    return std::wstring(buf, n);
}

std::wstring UniqueDir()
{
    /* GetTempFileName creates the file; delete it and reuse the name as a
       directory so concurrent consumers cannot collide. */
    wchar_t file[MAX_PATH] = {0};
    if (!GetTempFileNameW(TempRoot().c_str(), L"KBD", 0, file)) return L"";
    std::wstring dir(file);
    DeleteFileW(file);
    if (!CreateDirectoryW(dir.c_str(), nullptr)) return L"";
    return dir;
}

bool WriteBytes(const std::wstring& path, const unsigned char* data, size_t size,
                std::string* error)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "CreateFile for embedded image failed";
        return false;
    }
    size_t done = 0;
    while (done < size) {
        DWORD want = static_cast<DWORD>((size - done) > 0xFFFFFFFFull
                                        ? 0xFFFFFFFFull : (size - done));
        DWORD written = 0;
        if (!WriteFile(h, data + done, want, &written, nullptr) || written == 0) {
            CloseHandle(h);
            if (error) *error = "WriteFile for embedded image failed";
            return false;
        }
        done += written;
    }
    CloseHandle(h);
    return true;
}

void RemoveTree(const std::wstring& dir)
{
    /* Only our own two files live here; no recursive delete needed. */
    std::wstring driver = dir + L"\\KernBridge.sys";
    std::wstring loader = dir + L"\\km.exe";
    DeleteFileW(driver.c_str());
    DeleteFileW(loader.c_str());
    RemoveDirectoryW(dir.c_str());
}

}  // namespace

void EmbeddedSession::Reset()
{
    if (!dir_.empty()) {
        RemoveTree(dir_);
        dir_.clear();
    }
}

bool EnsureEmbeddedDriver(LoadBackendKind kind,
                          const std::wstring& service_name,
                          LoadReport* report,
                          EmbeddedSession* session)
{
    if (report) { report->stage = LoadStage::Failed; report->error.clear(); }
    if (session == nullptr) {
        if (report) report->error = "null EmbeddedSession";
        return false;
    }
    session->Reset();

    if (embedded::DriverImageSize() < 1024 || embedded::LoaderImageSize() < 1024) {
        if (report) report->error = "embedded images empty; rebuild with gen_embedded.py";
        return false;
    }

    std::wstring dir = UniqueDir();
    if (dir.empty()) {
        if (report) report->error = "cannot create temp directory for embedded images";
        return false;
    }
    std::wstring driver_path = dir + L"\\KernBridge.sys";
    std::wstring loader_path = dir + L"\\km.exe";
    if (!WriteBytes(driver_path, embedded::DriverImage(), embedded::DriverImageSize(),
                    report ? &report->error : nullptr) ||
        !WriteBytes(loader_path, embedded::LoaderImage(), embedded::LoaderImageSize(),
                    report ? &report->error : nullptr)) {
        RemoveTree(dir);
        return false;
    }

    DriverPackage pkg;
    pkg.driver_path = driver_path;
    pkg.loader_path = loader_path;
    pkg.service_name = service_name.empty() ? L"KernBridgeEmbedded" : service_name;

    std::unique_ptr<LoaderBackend> backend =
        (kind == LoadBackendKind::KdMapper) ? MakeKdMapperLoader() : MakeServiceLoader();

    if (!EnsureDriver(pkg, backend.get(), report)) {
        RemoveTree(dir);
        return false;
    }

    /* Keep the temp files alive for the session lifetime: kdmapper has no
       unload callback, and a service stop/start cycle may need the path. */
    session->dir_ = dir;
    session->kind_ = kind;
    if (report) report->stage = LoadStage::Done;
    return true;
}

}  // namespace kernbridge
