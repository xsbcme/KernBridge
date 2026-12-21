![KernBridge — 一套协议，一个内核核心，两条完整链路](docs/assets/brand/kernbridge-banner.svg)

**中文** | [English](README.en.md)

![C++17](https://img.shields.io/badge/C%2B%2B-17-4c8daa?style=flat-square) ![Windows x64](https://img.shields.io/badge/Windows-x64-0078d4?style=flat-square) ![Protocol v1](https://img.shields.io/badge/Protocol-v1-7c3aed?style=flat-square) ![MIT License](https://img.shields.io/badge/License-MIT-22c55e?style=flat-square)

**Topics / 主题：** `windows` · `kernel` · `wdm` · `ioctl` · `kdmapper` · `section-object` · `cpp17`

**导航：** [项目亮点](#亮点) · [架构](#架构) · [快速开始](#快速开始) · [测试状态](#测试状态) · [完整文档](docs/README.md)

**KernBridge** 是一套面向 Windows x64 的内核通信与原语访问框架。它由 C++17 用户态 SDK、WDM 驱动核心和版本化 wire 协议组成，将进程、内存、线程、模块查询以及低级内核访问统一到同一条命令通道中。

协议在类型化命令之外提供三类低级能力：任意虚拟地址读取、任意虚拟地址写入，以及通用内核函数调用。调用方提交的地址、长度、目标和参数通过统一协议传入；内核侧在访问前执行页表映射与权限预检，并以异常处理覆盖检查与使用之间的竞态。这样既保留驱动原语的直接性，也让不同加载路径共享同一套请求格式、状态返回和错误语义。

框架支持两种可替换的加载与传输组合：

| 加载入口 | 传输后端 | 常见场景 |
| --- | --- | --- |
| Service / SCM | Device + IOCTL | 常规驱动部署与签名环境 |
| kdmapper | Section + Event | 获准的研究与实验环境 |

两条链路最终进入同一个驱动核心、请求校验器和命令派发器，并共享 `KernBridgeClient` 门面。加载方式与传输方式只在边界层切换，协议语义和内核原语保持一致。

仓库同时提供单元测试、Section 集成测试、模拟端到端测试和实机端到端测试工具，并附带协议、架构、测试覆盖与实测记录，方便从 wire ABI、命令派发一路追踪到真实内核行为。

> **许可**：KernBridge 原创代码采用 [MIT](LICENSE)。外部加载器输入和生成二进制文件仍受各自来源、许可及分发规则约束，详见[第三方声明](THIRD_PARTY_NOTICES.md)。

## 亮点

- **统一核心**：Service/IOCTL 与 kdmapper/Section 共用固定 wire 协议、请求校验和内核原语。
- **类型化 SDK**：通过明确的内存、进程、线程和生命周期方法表达操作。
- **有状态测试**：Mock E2E 覆盖 `Alloc → Write → Read → Query → Protect → Free`，并逐字节验证读回结果。
- **生命周期覆盖**：验证超时失步、Stop、重连、工作线程退出与清理路径。
- **可消费构建**：CMake 导出 `KernBridge::Client`、`KernBridge::Loader` 和 `KernBridge::Protocol`。

## 架构

![KernBridge 统一核心架构](docs/assets/diagrams/system-architecture.zh.svg)

| 目录 | 职责 |
| --- | --- |
| `include/kernbridge/` | 公共协议、客户端、传输与加载接口 |
| `driver/`、`kernel/` | 统一驱动入口、派发和内核核心 |
| `client/`、`loader/` | 用户态 SDK、双传输与双加载门面 |
| `tests/` | 单元、集成、Mock E2E 与实机 E2E 工具 |
| `docs/` | 架构、协议、测试覆盖与范围说明 |

## 快速开始

### 构建用户态 SDK 与测试

需要 Windows x64、Visual Studio 2022 C++ 工具、CMake 3.24+ 和 Ninja。源码构建不要求仓库内已有生成的驱动镜像。

```powershell
cmd /c tools\build\build_user.bat
```

脚本会自动定位 Visual Studio，并构建 SDK、工具、单元测试、Section 集成测试和 Mock E2E。

也可以直接使用 CMake：

```powershell
cmake -S . -B build\user -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DBUILD_TESTING=ON -DKB_BUILD_TESTS=ON -DKB_BUILD_TOOLS=ON `
  -DKB_REQUIRE_EMBEDDED_IMAGES=OFF -DCMAKE_CXX_COMPILER=cl.exe
cmake --build build\user
ctest --test-dir build\user --output-on-failure
```

### 构建驱动

驱动构建需要兼容的 Windows Driver Kit (WDK)：

```powershell
cmd /c tools\build\build_core.bat
cmd /c tools\build\build_drivers.bat
```

如需嵌入外部批准的加载器镜像，请在运行驱动构建脚本前设置 `KB_LOADER_EXE`。生成的 `.sys`、`.pdb`、`km.exe` 和嵌入字节数组不纳入源码仓库。

## SDK 示例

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

kdmapper 加载后可使用 `MakeSectionTransport()`；客户端 API 和协议语义保持相同。

## 测试状态

默认 CTest 和 Mock E2E 验证确定性的用户态行为，不会加载真实驱动。实机内核行为需要独立的提权 Windows 测试环境。

| 测试层 | 覆盖内容 | 状态 |
| --- | --- | --- |
| 单元测试 | 协议 ABI、请求边界、命令路由、客户端与加载状态 | 通过 |
| Section 集成 | 真实 Section/Event 工作线程、Stop、退出与重连 | 通过 |
| Mock E2E | 畸形请求、状态链、读回校验与内核 VA/通用调用 | 通过 |
| 实机 E2E | Service/IOCTL、kdmapper/Section、真实内核原语与无效地址拦截 | 提供完整运行工具与用例；结果取决于测试环境与部署配置 |

CTest、Mock E2E 和实机 E2E 均提供可复现的测试入口；其中实机测试需要兼容的 Windows x64 测试环境、提权上下文和对应的驱动加载配置。详见[测试覆盖评估](docs/TEST-COVERAGE.md)及[实机 E2E 记录](docs/LIVE-E2E-2026-12-15.md)。

## 发布

推送语义化版本标签后，GitHub Actions 会自动创建 Release，并附加对应版本的源码压缩包：

```powershell
git tag -a v0.2.0 -m "KernBridge v0.2.0"
git push origin v0.2.0
```

发布工作流只响应 `v*.*.*` 标签，并使用 GitHub 自动生成变更说明。

## 范围与安全边界

KernBridge 提供类型化的进程/内存/线程命令（1–16）、不受限的内核访问扩展（17–19）、进程/区域/线程查询（20–22）与上下文控制（23–24）。`ReadMemory` 支持读取任意存活进程的任意可读虚拟地址：用户半区按 PID 直接引用 `EPROCESS` 后调用 `MmCopyVirtualMemory`，不经过进程句柄或保护级别过滤；内核半区经 `KbValidateVa()` 校验后调用 `MmCopyMemory`。SDK 自动拆分大于单个数据区的读取，不把传输容量变成读取长度上限。所有命令共用 72 字节请求头，单次传输的输入输出仍受数据区容量约束；写命令继续只接受用户态地址。地址逐级校验包含每级 RW/NX 有效权限与规范地址检查，字段读取经 `MmCopyMemory`；异常通过 NTSTATUS / KB_CALL_RESULT 返回。Service/IOCTL 和 kdmapper/Section 都是项目支持的核心路径，加载方式由部署环境配置。

仅在你拥有或明确获准测试的系统和进程上使用本项目。更多信息见[项目范围](docs/WORK-SCOPE.md)与[双加载架构](docs/DUAL-LOAD-ARCHITECTURE.md)。

## 文档

- [文档目录](docs/README.md) · [测试覆盖](docs/TEST-COVERAGE.md) · [测试计划](docs/TEST-PLAN.md)
- [架构](docs/architecture.md) · [双加载架构](docs/DUAL-LOAD-ARCHITECTURE.md) · [统一驱动与嵌入镜像](docs/UNIFIED-DRIVER-AND-EMBED.md)
- [协议](docs/protocol.md) · [原语覆盖](docs/PRIMITIVE-COVERAGE.md) · [命名规则](docs/AUTO-NAMING.md)
- [审计记录](docs/AUDIT-2026-12-14.md) · [贡献指南](CONTRIBUTING.md) · [第三方声明](THIRD_PARTY_NOTICES.md)

## 许可证

KernBridge 原创源码以 MIT 许可证发布。查看 [LICENSE](LICENSE)。
