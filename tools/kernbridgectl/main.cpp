/*
 * kernbridgectl -- health check / primitive probe against a running driver.
 * --transport ioctl|section ; section tags configurable.
 */
#include <Windows.h>
#include <kernbridge/client.hpp>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

static void Usage() {
    std::wcerr << L"Usage: kernbridgectl [--transport ioctl|section] "
                  L"[--pid N] [--read ADDR SIZE] [--stop]\n";
}

int wmain(int argc, wchar_t** argv) {
    std::string transport = "ioctl";
    uint32_t pid = 0;
    uint64_t address = 0;
    size_t read_size = 0;
    bool stop = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--transport" && i + 1 < argc) {
            std::wstring v = argv[++i];
            transport = (v == L"section") ? "section" : "ioctl";
        } else if (arg == L"--pid" && i + 1 < argc) {
            pid = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 0));
        } else if (arg == L"--read" && i + 2 < argc) {
            address = wcstoull(argv[++i], nullptr, 0);
            read_size = wcstoull(argv[++i], nullptr, 0);
        } else if (arg == L"--stop") {
            stop = true;
        } else if (arg == L"--help") {
            Usage();
            return 0;
        }
    }

    std::unique_ptr<kernbridge::Transport> t =
        (transport == "section")
            ? kernbridge::MakeSectionTransport()
            : kernbridge::MakeIoctlTransport();
    KernBridgeClient client(std::move(t));

    std::string error;
    if (!client.Connect(&error)) {
        std::wcerr << L"Connect failed: " << error.c_str() << L"\n";
        return 1;
    }

    KERNBRIDGE_VERSION_INFO version{};
    if (!client.GetVersion(&version, &error)) {
        std::wcerr << L"GetVersion failed: " << error.c_str() << L"\n";
        return 2;
    }
    KERNBRIDGE_PING reply{};
    if (!client.Ping(0x1234u, &reply, &error)) {
        std::wcerr << L"Ping failed: " << error.c_str() << L"\n";
        return 3;
    }
    std::wcout << L"KernBridge v" << version.version
               << L" caps=0x" << std::hex << version.capabilities
               << L" transport=" << (client.transport_kind() == kernbridge::TransportKind::Section ? L"section" : L"ioctl")
               << L" ping=0x" << reply.nonce << L"\n";

    if (pid != 0 && read_size != 0) {
        KB_PROC_INFO info{};
        if (!client.ProcInfo(pid, &info, &error)) {
            std::wcerr << L"ProcInfo failed: " << error.c_str() << L"\n";
            return 4;
        }
        std::wcout << L"pid=" << pid << L" image=0x" << std::hex
                   << info.image_base << L" threads=" << std::dec << info.threads << L"\n";

        /* One wire request carries at most one data region, so a larger read
           is chunked. Same limit the client enforces. */
        std::vector<unsigned char> chunk(KB_MAX_DATA_SIZE);
        size_t done = 0;
        while (done < read_size) {
            size_t want = read_size - done;
            if (want > chunk.size()) want = chunk.size();
            if (!client.ReadMemory(pid, address + done, chunk.data(), want, &error)) {
                std::wcerr << L"ReadMemory failed at +0x" << std::hex << done
                           << L": " << error.c_str() << L"\n";
                return 5;
            }
            if (done == 0) {
                std::wcout << L"first bytes:";
                const size_t shown = want < 32 ? want : 32;
                for (size_t i = 0; i < shown; ++i) {
                    wchar_t byte[8];
                    swprintf_s(byte, L" %02X", chunk[i]);
                    std::wcout << byte;
                }
                std::wcout << L"\n";
            }
            done += want;
        }
        std::wcout << L"read " << std::dec << done << L" bytes at 0x" << std::hex
                   << address << L"\n";
    }
    if (stop) {
        if (!client.Stop(&error)) {
            std::wcerr << L"Stop failed: " << error.c_str() << L"\n";
            client.Disconnect();
            return 6;
        }
        std::wcout << L"stopped\n";
    }
    client.Disconnect();
    return 0;
}
