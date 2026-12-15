/*
 * test_loader_compensation -- EnsureDriver rollback ordering.
 * A failed Verify must undo exactly the side effects that succeeded, in LIFO
 * order. This test uses an injected backend and records the call sequence;
 * no service manager or kernel driver is touched.
 */
#include <kernbridge/loader.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <string>
#include <vector>

using namespace kernbridge;

namespace {

class RecordingBackend : public LoaderBackend {
public:
    std::vector<std::string> calls;
    bool is_loaded = false;
    bool load_succeeds = true;
    bool unload_succeeds = true;

    const char* name() const override { return "recording"; }
    bool IsLoaded(const DriverPackage&, LoadReport* report) override {
        calls.push_back("is_loaded");
        if (report) report->already_up = is_loaded;
        return is_loaded;
    }
    bool Load(const DriverPackage&, LoadReport* report) override {
        calls.push_back("load");
        if (!load_succeeds) {
            if (report) report->error = "injected load failure";
            return false;
        }
        is_loaded = true;
        return true;
    }
    bool Unload(const DriverPackage&, LoadReport*) override {
        calls.push_back("unload");
        if (unload_succeeds) is_loaded = false;
        return unload_succeeds;
    }
};

}  // namespace

int main() {
    DriverPackage pkg;
    pkg.driver_path = L"C:\\fake\\KernBridge.sys";
    pkg.verify_timeout_ms = 60;

    // 1. Load failure: no compensation (nothing succeeded).
    {
        RecordingBackend b;
        b.load_succeeds = false;
        LoadReport r;
        KB_CHECK(!EnsureDriver(pkg, &b, &r));
        KB_CHECK_EQ(r.stage, LoadStage::Failed);
        KB_CHECK_EQ(b.calls, (std::vector<std::string>{"is_loaded", "load"}));
        KB_CHECK(r.error == "injected load failure");
    }

    // 2. Verify timeout: Load succeeds but the section never appears.
    //    Compensation must attempt one Unload before stage=Failed.
    {
        class InvisibleBackend final : public RecordingBackend {
        public:
            bool IsLoaded(const DriverPackage&, LoadReport* report) override {
                calls.push_back("is_loaded");
                if (report) report->already_up = false;
                return false;  // never visible, even after Load
            }
        } b;
        LoadReport r;
        KB_CHECK(!EnsureDriver(pkg, &b, &r));
        KB_CHECK_EQ(r.stage, LoadStage::Failed);
        // Verify polls until the 60ms deadline, so the number of IsLoaded
        // calls is timing-dependent. Pin only the side-effect order.
        KB_CHECK(b.calls.front() == "is_loaded");
        KB_CHECK(b.calls.back() == "unload");
        int loads = 0, unloads = 0;
        for (const auto& call : b.calls) {
            if (call == "load") ++loads;
            if (call == "unload") ++unloads;
        }
        KB_CHECK_EQ(loads, 1);
        KB_CHECK_EQ(unloads, 1);
        KB_CHECK(r.error == "driver did not expose section in time");
    }

    // 3. Happy path: no rollback.
    {
        RecordingBackend b;
        // Make IsLoaded report true after Load, so Verify succeeds on first probe.
        class VisibleBackend final : public RecordingBackend {
        public:
            bool IsLoaded(const DriverPackage&, LoadReport* report) override {
                calls.push_back("is_loaded");
                bool result = is_loaded;
                if (report) report->already_up = result;
                return result;
            }
        } v;
        LoadReport r;
        KB_CHECK(EnsureDriver(pkg, &v, &r));
        KB_CHECK_EQ(r.stage, LoadStage::Done);
        KB_CHECK_EQ(v.calls, (std::vector<std::string>{"is_loaded", "load", "is_loaded"}));
    }

    // 4. Null backend.
    {
        LoadReport r;
        KB_CHECK(!EnsureDriver(pkg, nullptr, &r));
        KB_CHECK_EQ(r.stage, LoadStage::Failed);
        KB_CHECK(r.error == "null backend");
    }

    std::puts("test_loader_compensation: PASS");
    return 0;
}
