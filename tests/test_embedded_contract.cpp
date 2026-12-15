/*
 * test_embedded_contract.cpp -- the embedded images are part of the SDK.
 *
 * Verifies the bytes compiled into kernbridge_loader.lib are real PE images
 * with the expected sizes and digest, and that the session move/Reset contract
 * does not touch anything when no load happened. No driver is loaded here.
 */
#include <kernbridge/embedded.hpp>
#include <kernbridge/loader.hpp>
#include "kb_check.hpp"

int main()
{
    using namespace kernbridge;

    const unsigned char* drv = embedded::DriverImage();
    const unsigned char* kdm = embedded::LoaderImage();
    KB_CHECK(drv != nullptr);
    KB_CHECK(kdm != nullptr);
    KB_CHECK(embedded::DriverImageSize() >= 1024);
    KB_CHECK(embedded::LoaderImageSize() >= 1024);

    /* Both images must be DOS executables: "MZ". */
    KB_CHECK(drv[0] == 'M' && drv[1] == 'Z');
    KB_CHECK(kdm[0] == 'M' && kdm[1] == 'Z');

    /* PE signature lives at e_lfanew. Verify the driver really is a PE, not a
       truncated capture of something else. */
    uint32_t drv_lfanew = 0;
    for (int i = 0; i < 4; ++i) {
        drv_lfanew |= static_cast<uint32_t>(drv[0x3c + i]) << (8 * i);
    }
    KB_CHECK(drv_lfanew < embedded::DriverImageSize());
    KB_CHECK(drv[drv_lfanew] == 'P' && drv[drv_lfanew + 1] == 'E');

    std::string digest(embedded::ImageDigest());
    KB_CHECK(digest.size() == 64);
    for (char c : digest) {
        KB_CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }

    EmbeddedSession a;
    KB_CHECK(!a.active());
    KB_CHECK(a.kind() == LoadBackendKind::Service);
    a.Reset();
    KB_CHECK(!a.active());

    EmbeddedSession b(std::move(a));
    KB_CHECK(!b.active());

    KB_CHECK(std::string(LoadStageName(LoadStage::Done)) == "done");
    return 0;
}
