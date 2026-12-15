/*
 * test_transport_limits -- section geometry and transport preconditions.
 * The shared-memory layout is fixed; if the header ever grows past the data
 * page or the data capacity formula drifts, both kernel and user transports
 * would corrupt each other's buffers.
 */
#include <kernbridge/client.hpp>
#include "kb_check.hpp"
#include <cstdio>
#include <string>

int main() {
    // 1. Fixed geometry.
    KB_CHECK_EQ(static_cast<uint64_t>(KB_SHM_SIZE), 1024ull * 1024ull);
    KB_CHECK_EQ(static_cast<uint64_t>(KB_HEADER_OFFSET), 0ull);
    KB_CHECK_EQ(static_cast<uint64_t>(KB_DATA_OFFSET), 0x1000ull);
    KB_CHECK_EQ(static_cast<uint64_t>(KB_MAX_DATA_SIZE),
                static_cast<uint64_t>(KB_SHM_SIZE - KB_DATA_OFFSET));
    KB_CHECK(sizeof(KB_HEADER) < KB_DATA_OFFSET);

    // 2. Every wire structure that uses out_capacity fits in one data region.
    KB_CHECK(sizeof(KERNBRIDGE_VERSION_INFO) <= KB_MAX_DATA_SIZE);
    KB_CHECK(sizeof(KB_PROC_INFO) <= KB_MAX_DATA_SIZE);
    KB_CHECK(sizeof(KB_REGION_INFO) <= KB_MAX_DATA_SIZE);
    KB_CHECK(sizeof(KB_CONTEXT_VIEW) <= KB_MAX_DATA_SIZE);
    KB_CHECK(sizeof(KB_MODULE_ENTRY) <= KB_MAX_DATA_SIZE);
    KB_CHECK(sizeof(KB_THREAD_ENTRY) <= KB_MAX_DATA_SIZE);

    // 3. kdmapper/Section transport with a tag that does not exist: Connect
    //    must fail with a message and never give the client a live facade.
    auto t = kernbridge::MakeSectionTransport(
        L"Global\\KernBridge_UnitTest_Missing_7F3A1C",
        L"Global\\KernBridge_UnitTest_Missing_7F3A1C_Req",
        L"Global\\KernBridge_UnitTest_Missing_7F3A1C_Rsp");
    KB_CHECK(t->kind() == kernbridge::TransportKind::Section);
    std::string error;
    KB_CHECK(!t->Connect(&error));
    KB_CHECK(!error.empty());
    KB_HEADER request{};
    KB_HEADER reply{};
    size_t written = 0;
    error.clear();
    KB_CHECK(!t->Call(request, nullptr, 0, &reply, &written, &error));
    KB_CHECK(error.find("not connected") != std::string::npos);
    t->Close();  // idempotent after failed Connect

    // 4. IOCTL transport against a device that is not installed.
    auto ioctl = kernbridge::MakeIoctlTransport();
    KB_CHECK(ioctl->kind() == kernbridge::TransportKind::Ioctl);
    error.clear();
    KB_CHECK(!ioctl->Connect(&error));
    KernBridgeClient client(kernbridge::MakeIoctlTransport());
    error.clear();
    KB_CHECK(!client.Connect(&error));
    KERNBRIDGE_PING ping{};
    KB_CHECK(!client.Ping(1, &ping, &error));

    std::puts("test_transport_limits: PASS");
    return 0;
}
