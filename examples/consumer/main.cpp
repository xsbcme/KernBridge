/*
 * Minimal out-of-tree consumer of the installed KernBridge SDK.
 *
 * Proof of concept: an executable built from this directory links only
 * against find_package(KernBridge) imported targets. It exercises the public
 * headers, the protocol contract, the transport interface and the loader
 * interface. No driver is loaded and no live channel is required, so the
 * example runs on any machine with the SDK installed.
 */
#include <kernbridge/client.hpp>
#include <kernbridge/discovery.hpp>
#include <kernbridge/embedded.hpp>
#include <kernbridge/loader.hpp>
#include <kernbridge/protocol.h>
#include <kernbridge/transport.hpp>

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

static int Fail(const char* what)
{
    std::printf("CONSUMER_FAIL %s\n", what);
    return 1;
}

int main()
{
    /* Protocol header comes from the SDK, with the same packed layout the
       kernel sees. Linking this translation unit pulls protocol.h only. */
    if (KERNBRIDGE_PROTOCOL_VERSION != 1u) return Fail("protocol version");
    if (sizeof(KB_HEADER) != 72u) return Fail("KB_HEADER layout");

    KB_HEADER req{};
    req.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    req.version = KERNBRIDGE_PROTOCOL_VERSION;
    req.cmd = KbDrvCmdPing;
    const int32_t validated = KbValidateRequest(&req, KB_MAX_DATA_SIZE);
    if (validated != KB_STATUS_SUCCESS) return Fail("KbValidateRequest");

    /* Client lib: make a transport, inject it into the facade. Connect() is
       deliberately not called -- no driver is needed to prove the link. */
    std::unique_ptr<kernbridge::Transport> ioctl = kernbridge::MakeIoctlTransport();
    if (!ioctl || ioctl->kind() != kernbridge::TransportKind::Ioctl) {
        return Fail("MakeIoctlTransport");
    }
    KernBridgeClient client(std::move(ioctl));
    if (client.transport_kind() != kernbridge::TransportKind::Ioctl) {
        return Fail("client transport_kind");
    }

    std::unique_ptr<kernbridge::Transport> section =
        kernbridge::MakeSectionTransport(L"Global\\KernBridge_Example_Test");
    if (!section || section->kind() != kernbridge::TransportKind::Section) {
        return Fail("MakeSectionTransport");
    }

    /* Loader lib: both backends construct and expose their names. */
    std::unique_ptr<kernbridge::LoaderBackend> svc = kernbridge::MakeServiceLoader();
    std::unique_ptr<kernbridge::LoaderBackend> kdm = kernbridge::MakeKdMapperLoader();
    if (!svc || !kdm) return Fail("loader backends");
    if (std::string(svc->name()).empty() || std::string(kdm->name()).empty()) {
        return Fail("loader names");
    }

    /* Embedded images: both the merged driver and the kdmapper loader live in
       kernbridge_loader.lib. A real consumer calls EnsureEmbeddedDriver() and
       ships nothing but its own EXE. Here we only prove the bytes are linked
       and valid, so the example stays runnable without elevation. */
    if (kernbridge::embedded::DriverImageSize() < 1024 ||
        kernbridge::embedded::LoaderImageSize() < 1024) {
        return Fail("embedded images");
    }
    if (kernbridge::embedded::DriverImage()[0] != 'M' ||
        kernbridge::embedded::DriverImage()[1] != 'Z') {
        return Fail("embedded driver PE");
    }
    std::string digest(kernbridge::embedded::ImageDigest());
    if (digest.size() != 64) return Fail("embedded digest");
    kernbridge::EmbeddedSession session;
    if (session.active()) return Fail("fresh session active");

    kernbridge::LoadReport report;
    if (std::string(kernbridge::LoadStageName(report.stage)).empty()) {
        return Fail("LoadStageName");
    }

    /* Discovery lives in the client lib; with no driver up it must return an
       empty list and no error, proving the symbol resolves and runs. */
    std::vector<kernbridge::SessionTags> sessions;
    std::string error;
    if (!kernbridge::DiscoverSessions(&sessions, &error)) return Fail("DiscoverSessions");
    if (!sessions.empty()) return Fail("unexpected live session");

    std::printf("CONSUMER_OK version=%u header=%u stages=%s/%s sessions=%zu "
                "embedded=%u/%u digest=%s\n",
                KERNBRIDGE_PROTOCOL_VERSION,
                static_cast<unsigned>(sizeof(KB_HEADER)),
                svc->name(), kdm->name(), sessions.size(),
                static_cast<unsigned>(kernbridge::embedded::DriverImageSize()),
                static_cast<unsigned>(kernbridge::embedded::LoaderImageSize()),
                digest.substr(0, 16).c_str());
    return 0;
}
