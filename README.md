# KernBridge

> **Windows x64 kernel bridge with one protocol, one core, and two complete paths.**  
> **Windows x64 内核桥接层：一套协议、一个核心、两条完整链路。**

![C++](https://img.shields.io/badge/C%2B%2B-17-4c8daa?style=flat-square)
![Windows](https://img.shields.io/badge/platform-Windows%20x64-0078d4?style=flat-square)
![Protocol](https://img.shields.io/badge/protocol-v1-7c3aed?style=flat-square)
![License](https://img.shields.io/badge/license-MIT-22c55e?style=flat-square)

KernBridge is a typed user-mode SDK and WDM kernel core for authorized Windows systems work. It exposes one fixed wire protocol through two complete operating paths:

KernBridge 面向经过授权的 Windows 系统开发，提供类型化用户态 SDK 和 WDM 内核核心。项目用一套固定 wire 协议同时支撑两条完整链路：

| Load path / 加载入口 | Transport / 传输后端 | Typical use / 典型用途 |
| --- | --- | --- |
| Service / SCM | Device + IOCTL | Normal installation, signed driver environments / 常规安装、签名驱动环境 |
| kdmapper | Section + Event | Manual mapping and lab environments / 手动映射、实验环境 |

Both paths share the same protocol, validator, kernel primitives, lifecycle rules, and `KernBridgeClient` facade. The difference is isolated to the loader and transport boundary.

两条链路共享同一协议、请求校验器、内核原语、生命周期规则和 `KernBridgeClient` 门面；差异收敛在加载器与传输层。

## Why it is interesting / 项目亮点

- **One image, two entry modes / 一个镜像，两种入口** — one unified driver detects Service and kdmapper invocation shapes at `DriverEntry`.
- **One source of truth / 单一事实来源** — `KbValidateRequest()` is compiled into both the kernel dispatch path and user-mode tests.
- **Typed API / 类型化 API** — memory, process, thread, discovery, and lifecycle operations are exposed as named methods instead of a generic kernel-call surface.
- **Stateful mock E2E / 有状态 mock E2E** — `Alloc → Write → Read → Query → Protect → Free` is verified as a real state chain with byte-for-byte readback.
- **Lifecycle first / 生命周期优先** — timeout desynchronisation, Stop, reconnect, worker exit, and cleanup paths are tested explicitly.
- **Packageable SDK / 可打包 SDK** — CMake Config-mode exports `KernBridge::Client`, `KernBridge::Loader`, and `KernBridge::Protocol`.

## Architecture / 架构

```text
                         +---------------------------+
                         |   Typed user-mode SDK     |
                         |   KernBridgeClient        |
                         +-------------+-------------+
                                       |
                    +----------------+----------------+
                    |                                 |
             Device + IOCTL                    Section + Event
             Service / SCM                     kdmapper
                    |                                 |
                    +----------------+----------------+
                                     |
                         +-----------v-----------+
                         | Unified WDM driver    |
                         | Protocol + Dispatch   |
                         | Memory / Process /    |
                         | Thread primitives    |
                         +-----------------------+
```

```text
include/kernbridge/     Public protocol, client, transport, loader headers
kernel/                  Shared WDM core and primitive implementations
driver/unified/          One DriverEntry for both load paths
client/                  IOCTL and Section transports
loader/                  ServiceLoader, KdMapperLoader, embedded bootstrap
tests/                   Unit, integration, mock E2E, and live E2E runner
tools/                   CLI tools and build scripts
docs/                    Architecture, protocol, audit, and test coverage
```

## Test status / 测试状态

The repository has a layered test system. The default CTest suite is deterministic and does not load a real driver; live kernel behavior remains a separate privileged verification stage.

仓库采用分层测试。默认 CTest 是确定性的用户态测试，不加载真实驱动；真实内核语义仍需要独立的提权验证阶段。

| Layer / 层 | Coverage / 覆盖 | Local result / 本地结果 |
| --- | --- | --- |
| Unit / 单元 | Protocol ABI, request bounds, dispatch routing, client guards, loader state, transport failures | Pass; 2 permission-gated cases may skip / 通过；2 个权限相关用例可能跳过 |
| Section integration / Section 集成 | Real Section/Event worker, Stop, worker exit, reconnect behavior | Pass |
| Mock E2E / Mock 端到端 | 21 cases including malformed wire requests and stateful memory chain | Pass |
| Live E2E / 实机端到端 | Service + IOCTL and kdmapper + Section against a real driver | Requires an elevated Windows test host |

Run the user-mode suite:

```powershell
cmake -S . -B build\user -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DBUILD_TESTING=ON -DKB_BUILD_TESTS=ON -DKB_BUILD_TOOLS=ON `
  -DKB_REQUIRE_EMBEDDED_IMAGES=OFF -DCMAKE_CXX_COMPILER=cl.exe
cmake --build build\user
ctest --test-dir build\user --output-on-failure
```

When generated embedded images are present, configure with `-DKB_REQUIRE_EMBEDDED_IMAGES=ON`. The embedded image contract test is then added automatically.

存在生成的嵌入镜像时，使用 `-DKB_REQUIRE_EMBEDDED_IMAGES=ON`；此时会自动加入嵌入镜像契约测试。

On December 15, 2026, the local 22-test run completed with 20 passed, 2 permission-gated skips, and 0 failures. See [docs/TEST-COVERAGE.md](docs/TEST-COVERAGE.md) for the completeness assessment and live-only risks.

2026 年 12 月 15 日，本地 22 项测试运行结果为 20 项通过、2 项因权限跳过、0 项失败。测试完整性评估和实机验证限制见 [docs/TEST-COVERAGE.md](docs/TEST-COVERAGE.md)。

## Build / 构建

### User-mode SDK / 用户态 SDK

```powershell
cmd /c tools\build\build_user.bat
```

The script locates Visual Studio 2022 and builds the SDK, tools, unit tests, Section integration test, and mock E2E. Install the MSVC x64 tools, CMake 3.24+, and Ninja. A clean checkout without generated driver images still builds the source-only SDK; embedded live loading requires generated images.

该脚本会自动定位 Visual Studio 2022，并构建 SDK、工具、单元测试、Section 集成测试和 mock E2E。需要安装 MSVC x64 工具、CMake 3.24+ 和 Ninja。干净 checkout 即使没有生成的驱动镜像也能构建源码版 SDK；嵌入式实机加载需要额外生成镜像。

### Driver and embedded images / 驱动与嵌入镜像

```powershell
cmd /c tools\build\build_core.bat
cmd /c tools\build\build_drivers.bat
```

The driver build requires a compatible WDK. To embed the resulting driver with an external, deployment-approved loader image, set `KB_LOADER_EXE` to that executable before running `build_drivers.bat`. The repository does not commit generated `.sys`, `.pdb`, `km.exe`, or generated C arrays.

驱动构建需要兼容的 WDK。若要将驱动和外部批准的加载器镜像一起嵌入，请在运行 `build_drivers.bat` 前将 `KB_LOADER_EXE` 设为该可执行文件路径。仓库不提交生成的 `.sys`、`.pdb`、`km.exe` 或 C 字节数组。

## SDK example / SDK 示例

```cpp
#include <kernbridge/client.hpp>
#include <kernbridge/loader.hpp>

kernbridge::EmbeddedSession session;
kernbridge::LoadReport report;

if (!kernbridge::EnsureEmbeddedDriver(
        kernbridge::LoadBackendKind::Service, L"KernBridge", &report, &session)) {
    // report.error
}

auto transport = kernbridge::MakeIoctlTransport();
KernBridgeClient client(std::move(transport));
if (client.Connect()) {
    KB_PROC_INFO info{};
    client.ProcInfo(target_pid, &info);
}
```

The same client can use `MakeSectionTransport()` after a kdmapper load. The public API remains typed and transport-agnostic.

kdmapper 加载后可以将 transport 换成 `MakeSectionTransport()`；公共 API 仍然保持类型化，并且与传输后端解耦。

## Scope and boundaries / 范围与边界

KernBridge supports bounded process, memory, and thread primitives through explicit protocol commands. It does not expose an unrestricted kernel-call API or undefined pointer dereferences.

KernBridge 支持受协议约束的进程、内存和线程原语，不提供无限制的 kernel-call 接口，也不允许未定义的指针解引用。

Service/IOCTL and kdmapper/Section support are core features. Signing, vulnerable-driver supply, host policy, and production deployment approval belong to the deployment environment. See [docs/WORK-SCOPE.md](docs/WORK-SCOPE.md) and [docs/DUAL-LOAD-ARCHITECTURE.md](docs/DUAL-LOAD-ARCHITECTURE.md).

Service/IOCTL 与 kdmapper/Section 都是核心能力；签名、易受攻击驱动供应、主机策略和生产部署审批属于部署环境。详见 [docs/WORK-SCOPE.md](docs/WORK-SCOPE.md) 与 [docs/DUAL-LOAD-ARCHITECTURE.md](docs/DUAL-LOAD-ARCHITECTURE.md)。

Use the project only on systems and processes you own or are explicitly authorized to test.

仅在你拥有或明确获准测试的系统和进程上使用本项目。

## Documentation / 文档

- [Test coverage / 测试覆盖](docs/TEST-COVERAGE.md)
- [Test plan / 测试计划](docs/TEST-PLAN.md)
- [Architecture / 架构](docs/architecture.md)
- [Dual-load architecture / 双加载架构](docs/DUAL-LOAD-ARCHITECTURE.md)
- [Protocol / 协议](docs/protocol.md)
- [Unified driver and embedded images / 统一驱动与嵌入镜像](docs/UNIFIED-DRIVER-AND-EMBED.md)
- [Audit / 审计](docs/AUDIT-2026-12-14.md)
- [Contributing / 贡献指南](CONTRIBUTING.md)
- [Third-party notices / 第三方声明](THIRD_PARTY_NOTICES.md)

## License / 许可证

Original KernBridge source is released under the MIT License. Optional generated binaries and external loader inputs remain subject to their own licenses and distribution rules.

KernBridge 原创源码采用 MIT 协议。可选的生成二进制文件和外部加载器输入仍受其各自许可证与分发规则约束。

See [LICENSE](LICENSE).
