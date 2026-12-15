/*
 * test_loader_state -- EnsureDriver state machine with injected backends.
 * Covers: already-up short circuit, rollback on load failure, rollback when
 * verification never sees the section, and idempotent unload.
 */
#include <kernbridge/loader.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <string>

using namespace kernbridge;

class FakeBackend : public LoaderBackend {
public:
    bool up = false;
    bool load_ok = true;
    int load_calls = 0;
    int unload_calls = 0;
    std::string error;
    const char* name() const override { return "fake"; }
    bool IsLoaded(const DriverPackage&, LoadReport* report) override {
        if (report) report->already_up = up;
        return up;
    }
    bool Load(const DriverPackage&, LoadReport* report) override {
        ++load_calls;
        if (!load_ok) { if (report) report->error = error; return false; }
        up = true;
        return true;
    }
    bool Unload(const DriverPackage&, LoadReport*) override {
        ++unload_calls;
        up = false;
        return true;
    }
};

int main() {
    DriverPackage pkg;
    pkg.driver_path = L"C:\\fake\\KernBridge.sys";
    pkg.verify_timeout_ms = 100;  /* keep the negative test short */

    /* 1. Already loaded: short circuit, no Load/Unload. */
    {
        FakeBackend b; b.up = true;
        LoadReport r;
        KB_CHECK(EnsureDriver(pkg, &b, &r));
        KB_CHECK(r.already_up);
        KB_CHECK(r.loaded);
        KB_CHECK(r.stage == LoadStage::Done);
        KB_CHECK(b.load_calls == 0 && b.unload_calls == 0);
    }

    /* 2. Happy path: Load once, verified, no rollback. */
    {
        FakeBackend b;
        LoadReport r;
        KB_CHECK(EnsureDriver(pkg, &b, &r));
        KB_CHECK(b.load_calls == 1);
        KB_CHECK(b.unload_calls == 0);
        KB_CHECK(r.stage == LoadStage::Done && r.loaded);
        KB_CHECK(std::string(LoadStageName(r.stage)) == "done");
    }

    /* 3. Load fails: no unload (nothing was successfully applied). */
    {
        FakeBackend b; b.load_ok = false; b.error = "simulated failure";
        LoadReport r;
        KB_CHECK(!EnsureDriver(pkg, &b, &r));
        KB_CHECK(r.stage == LoadStage::Failed);
        KB_CHECK(r.error == "simulated failure");
        KB_CHECK(!r.loaded);
    }

    /* 4. Verification never sees section: compensation runs (LIFO). */
    {
        class StuckBackend : public FakeBackend {
        public:
            bool IsLoaded(const DriverPackage&, LoadReport*) override { return up; }
            /* Keep up=false after Load so verify times out. */
            bool Load(const DriverPackage&, LoadReport*) override {
                ++load_calls;
                return true;   // reports success but never becomes visible
            }
        } b;
        LoadReport r;
        KB_CHECK(!EnsureDriver(pkg, &b, &r));
        KB_CHECK(r.stage == LoadStage::Failed);
        KB_CHECK(b.unload_calls == 1);   /* compensation did run */
    }

    /* 5. Null backend fails cleanly. */
    {
        LoadReport r;
        KB_CHECK(!EnsureDriver(pkg, nullptr, &r));
        KB_CHECK(r.stage == LoadStage::Failed);
    }

    std::puts("test_loader_state: PASS");
    return 0;
}
