#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kernbridge {

enum class LoadStage {
    Idle, Probe, Prepare, Load, Verify, Compensate, Done, Failed
};

const char* LoadStageName(LoadStage stage);

enum class LoadBackendKind { Service = 0, KdMapper = 1 };

struct DriverPackage {
    std::wstring driver_path;        // .sys absolute path (both facades)
    std::wstring loader_path;        // kdmapper exe (service facade ignores)
    std::wstring service_name;       // service facade only
    std::vector<std::wstring> services_to_stop;
    uint32_t verify_timeout_ms = 5000;
};

struct LoadReport {
    LoadStage stage = LoadStage::Idle;
    bool loaded = false;
    bool already_up = false;
    std::string error;
    std::string client_tag;          // Global\ section tag for kdmapper
};

class LoaderBackend {
public:
    virtual ~LoaderBackend() = default;
    virtual const char* name() const = 0;
    virtual bool IsLoaded(const DriverPackage& pkg, LoadReport* report) = 0;
    virtual bool Load(const DriverPackage& pkg, LoadReport* report) = 0;
    virtual bool Unload(const DriverPackage& pkg, LoadReport* report) = 0;
};

std::unique_ptr<LoaderBackend> MakeServiceLoader();
std::unique_ptr<LoaderBackend> MakeKdMapperLoader();

/* Probe -> (optional stop) -> load -> verify; reverse-order compensation on
   failure. Idempotent: already-loaded short-circuits without re-mapping. */
bool EnsureDriver(const DriverPackage& pkg, LoaderBackend* backend, LoadReport* report);

/* Owns the temporary files materialised from the embedded images. Keep one
   alive while the driver is in use; destruction removes both files. */
class EmbeddedSession {
public:
    EmbeddedSession() = default;
    ~EmbeddedSession() { Reset(); }
    EmbeddedSession(EmbeddedSession&& other) noexcept
        : dir_(std::move(other.dir_)), kind_(other.kind_) { other.dir_.clear(); }
    EmbeddedSession& operator=(EmbeddedSession&& other) noexcept {
        if (this != &other) {
            Reset();
            dir_ = std::move(other.dir_);
            kind_ = other.kind_;
            other.dir_.clear();
        }
        return *this;
    }
    EmbeddedSession(const EmbeddedSession&) = delete;
    EmbeddedSession& operator=(const EmbeddedSession&) = delete;

    void Reset();
    bool active() const { return !dir_.empty(); }
    LoadBackendKind kind() const { return kind_; }

private:
    std::wstring dir_;
    LoadBackendKind kind_ = LoadBackendKind::Service;

    friend bool EnsureEmbeddedDriver(LoadBackendKind kind,
                                     const std::wstring& service_name,
                                     LoadReport* report,
                                     EmbeddedSession* session);
};

/* Zero-config bootstrap: the driver and the kdmapper loader both come from
   kernbridge_loader.lib. No loose .sys / km.exe is needed by the consumer. */
bool EnsureEmbeddedDriver(LoadBackendKind kind,
                          const std::wstring& service_name,
                          LoadReport* report,
                          EmbeddedSession* session);

}  // namespace kernbridge
