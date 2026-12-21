![KernBridge — one protocol, one kernel core, two complete paths](docs/assets/brand/kernbridge-banner.svg)

[中文](README.md) | **English**

![C++17](https://img.shields.io/badge/C%2B%2B-17-4c8daa?style=flat-square) ![Windows x64](https://img.shields.io/badge/Windows-x64-0078d4?style=flat-square) ![Protocol v1](https://img.shields.io/badge/Protocol-v1-7c3aed?style=flat-square) ![MIT License](https://img.shields.io/badge/License-MIT-22c55e?style=flat-square)

**Topics:** `windows` · `kernel` · `wdm` · `ioctl` · `kdmapper` · `section-object` · `cpp17`

**Navigation:** [Highlights](#highlights) · [Architecture](#architecture) · [Quick start](#quick-start) · [Test status](#test-status) · [Documentation](docs/README.en.md)

**KernBridge** is a Windows x64 kernel communication and primitive-access framework. It combines a C++17 user-mode SDK, a WDM driver core, and a versioned wire protocol to bring process, memory, thread, module, and low-level kernel access into one command channel.

Beyond typed commands, the protocol provides three low-level capabilities: arbitrary virtual-address reads, arbitrary virtual-address writes, and generic kernel function calls. Callers submit the address, size, target, and arguments through the shared protocol; the kernel performs page-table mapping and permission checks before access, with exception handling covering check-to-use races. This keeps driver primitives direct while giving both load paths the same request format, status model, and error semantics.

The framework supports two interchangeable load and transport combinations:

| Load entry | Transport | Typical environment |
| --- | --- | --- |
| Service / SCM | Device + IOCTL | Conventional driver deployment and signed-driver environments |
| kdmapper | Section + Event | Authorized research and lab environments |

Both paths enter the same driver core, request validator, and command dispatcher, and share the `KernBridgeClient` facade. Loading and transport choices are made at their respective boundaries while protocol semantics and kernel primitives remain consistent.

The repository also includes unit tests, Section integration tests, mock end-to-end tests, and live end-to-end tooling, together with protocol, architecture, coverage, and live-run records that trace behavior from the wire ABI and dispatch path to a real kernel environment.

> **License** — Original KernBridge code is released under the [MIT License](LICENSE). External loader inputs and generated binaries remain subject to their own provenance, license, and distribution rules. See [third-party notices](THIRD_PARTY_NOTICES.md).

## Highlights

- **Unified core** — Service/IOCTL and kdmapper/Section share a fixed wire protocol, request validation, and kernel primitives.
- **Typed SDK** — Operations use explicit memory, process, thread, and lifecycle methods.
- **Stateful tests** — Mock E2E covers `Alloc → Write → Read → Query → Protect → Free` and verifies readback byte for byte.
- **Lifecycle coverage** — Timeout desynchronization, Stop, reconnect, worker exit, and cleanup paths are exercised.
- **Consumable build** — CMake exports `KernBridge::Client`, `KernBridge::Loader`, and `KernBridge::Protocol`.

## Architecture

![KernBridge unified core architecture](docs/assets/diagrams/system-architecture.en.svg)

| Directory | Responsibility |
| --- | --- |
| `include/kernbridge/` | Public protocol, client, transport, and loader interfaces |
| `driver/`, `kernel/` | Unified driver entry, dispatch, and kernel core |
| `client/`, `loader/` | User-mode SDK, both transports, and both loader facades |
| `tests/` | Unit, integration, mock E2E, and live E2E tools |
| `docs/` | Architecture, protocol, test coverage, and project scope |

## Quick start

### Build the user-mode SDK and tests

Requirements: Windows x64, Visual Studio 2022 C++ tools, CMake 3.24+, and Ninja. Generated driver images are not required for a source-only build.

```powershell
cmd /c tools\build\build_user.bat
```

The script locates Visual Studio and builds the SDK, tools, unit tests, Section integration test, and mock E2E.

You can also configure CMake directly:

```powershell
cmake -S . -B build\user -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DBUILD_TESTING=ON -DKB_BUILD_TESTS=ON -DKB_BUILD_TOOLS=ON `
  -DKB_REQUIRE_EMBEDDED_IMAGES=OFF -DCMAKE_CXX_COMPILER=cl.exe
cmake --build build\user
ctest --test-dir build\user --output-on-failure
```

### Build the driver

Driver builds require a compatible Windows Driver Kit (WDK):

```powershell
cmd /c tools\build\build_core.bat
cmd /c tools\build\build_drivers.bat
```

To embed an externally supplied, deployment-approved loader image, set `KB_LOADER_EXE` before running the driver build script. Generated `.sys`, `.pdb`, `km.exe`, and embedded byte arrays are not committed to the source repository.

## SDK example

```cpp
#include <kernbridge/client.hpp>
#include <kernbridge/loader.hpp>

kernbridge::EmbeddedSession session;
kernbridge::LoadReport report;
if (!kernbridge::EnsureEmbeddedDriver(
        kernbridge::LoadBackendKind::Service, L"KernBridge", &report, &session)) {
    // Inspect report.error
}

auto transport = kernbridge::MakeIoctlTransport();
KernBridgeClient client(std::move(transport));
if (client.Connect()) {
    KB_PROC_INFO info{};
    client.ProcInfo(target_pid, &info);
}
```

After a kdmapper load, use `MakeSectionTransport()`. The client API and protocol semantics remain the same.

## Test status

Default CTest and mock E2E validate deterministic user-mode behavior and do not load a real driver. Live kernel behavior requires a separate elevated Windows test host.

| Test layer | Coverage | Status |
| --- | --- | --- |
| Unit | Protocol ABI, request bounds, command routing, client and loader state | Pass |
| Section integration | Real Section/Event worker, Stop, exit, and reconnect | Pass |
| Mock E2E | Malformed requests, state chain, readback, and kernel VA/generic call | Pass |
| Live E2E | Service/IOCTL, kdmapper/Section, real kernel primitives, and invalid-address rejection | Full tooling and cases are included; results depend on the test environment and deployment configuration |

CTest, mock E2E, and live E2E entry points are included for reproducible validation. Live tests require a compatible Windows x64 test environment, elevated execution, and the corresponding driver loading configuration. See the [test coverage review](docs/TEST-COVERAGE.md) and [live E2E record](docs/LIVE-E2E-2026-12-15.md).

## Releases

Pushing a semantic version tag automatically creates a GitHub Release with a source archive for that version:

```powershell
git tag -a v0.2.0 -m "KernBridge v0.2.0"
git push origin v0.2.0
```

The release workflow responds only to `v*.*.*` tags and uses GitHub generated release notes.

## Scope and safety boundary

KernBridge provides typed process/memory/thread commands (1-16), an unrestricted kernel-access extension (17-19), process/region/thread queries (20-22), and context control (23-24). `ReadMemory` reads any readable virtual address of any live process: user-half reads reference the target `EPROCESS` directly by PID and use `MmCopyVirtualMemory`, with no process handle or protection-level filter; kernel-half reads pass `KbValidateVa()` and use `MmCopyMemory`. The SDK automatically splits reads larger than one data region, so transport capacity is not a read-length limit. All commands share the 72-byte header, and each transfer's input/output remains bounded by the data region; write commands still accept user-mode addresses only. Address validation checks canonical form and effective RW/NX permission at every paging level, and field reads use `MmCopyMemory`. Faults are reported through NTSTATUS / KB_CALL_RESULT. Service/IOCTL and kdmapper/Section are both supported core paths, with the loading configuration supplied by the deployment environment.

Use this project only on systems and processes you own or are explicitly authorized to test. See [project scope](docs/WORK-SCOPE.md) and the [dual-load architecture](docs/DUAL-LOAD-ARCHITECTURE.md).

## Documentation

- [Documentation index](docs/README.en.md) · [Test coverage](docs/TEST-COVERAGE.md) · [Test plan](docs/TEST-PLAN.md)
- [Architecture](docs/architecture.md) · [Dual-load architecture](docs/DUAL-LOAD-ARCHITECTURE.md) · [Unified driver and embedded images](docs/UNIFIED-DRIVER-AND-EMBED.md)
- [Protocol](docs/protocol.md) · [Primitive coverage](docs/PRIMITIVE-COVERAGE.md) · [Auto naming](docs/AUTO-NAMING.md)
- [Audit record](docs/AUDIT-2026-12-14.md) · [Contributing](CONTRIBUTING.md) · [Third-party notices](THIRD_PARTY_NOTICES.md)

## License

Original KernBridge source is released under the MIT License. See [LICENSE](LICENSE).
