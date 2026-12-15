# Project Scope / 项目范围

This document describes the implemented project and the boundaries for future changes. The repository is a Windows x64 WDM core with a typed user-mode SDK and two supported load/transport paths.

本文描述当前已实现的项目和后续修改边界。仓库包含 Windows x64 WDM 核心、类型化用户态 SDK，以及两种受支持的加载与传输路径。

## Current baseline / 当前基线

| Area / 领域 | Implemented / 已实现 |
| --- | --- |
| Driver / 驱动 | One unified x64 driver image with a shared WDM core / 一个统一 x64 驱动镜像，共用 WDM 核心 |
| Load paths / 加载路径 | Service/SCM and kdmapper facades / Service/SCM 与 kdmapper facade |
| Transports / 传输 | Device + IOCTL and Section + Event / Device + IOCTL 与 Section + Event |
| Protocol / 协议 | v1, 72-byte header, commands 1–16 / v1、72 字节请求头、命令 1–16 |
| User SDK / 用户态 SDK | Typed memory, process, thread, discovery, and lifecycle API / 类型化内存、进程、线程、发现和生命周期 API |
| Packaging / 打包 | CMake targets `KernBridge::Protocol`, `KernBridge::Client`, `KernBridge::Loader` / CMake 导出三个 SDK target |
| Tests / 测试 | 22 CTest entries with embedded inputs; source-only mode has 21 and omits the image contract / 有嵌入输入时 22 项；源码模式 21 项，不含镜像契约项 |

The two paths use the same wire protocol, request validation, command dispatch, primitive implementation, and client facade. `EnsureDriver()` coordinates probing, loading, verification, and compensation.

两条路径共用 wire 协议、请求校验、命令派发、原语实现和客户端门面。`EnsureDriver()` 负责探测、加载、验证与失败补偿。

## Supported paths / 支持路径

| Load facade / 加载 facade | Transport / 传输 | Intended environment / 适用环境 |
| --- | --- | --- |
| ServiceLoader / SCM | Device + IOCTL | Conventional Windows driver deployment / 常规 Windows 驱动部署 |
| KdMapperLoader | Section + Event | Authorized research and lab environments / 获准的研究和实验环境 |

Both are core project features. Choosing one does not create a separate protocol or primitive implementation.

两者都是项目核心能力。选择不同路径不会产生另一套协议或原语实现。

## Change requirements / 修改要求

Any new protocol operation must specify:

任何新增协议操作都必须说明：

1. Authorization and expected caller / 授权模型与调用方。
2. Exact input and output bounds / 精确的输入输出边界。
3. Status and failure behavior / 状态码与失败语义。
4. Compatibility and versioning / 兼容性与版本规则。
5. Concurrency and lifecycle behavior / 并发与生命周期行为。
6. Tests that exercise the shared implementation or a meaningful system boundary / 能覆盖共享实现或真实系统边界的测试。

Keep public APIs typed. Do not add an unrestricted kernel-call method, compiler-dependent wire fields, or user pointers that the kernel dereferences.

公共 API 保持类型化。不要增加无限制的 kernel-call 方法、依赖编译器的 wire 字段，或由内核解引用的用户指针。

## Deployment boundary / 部署边界

The repository contains both loader facades and both transport implementations. Signing, Windows policy, the provenance and license of external loader inputs, and production deployment approval remain properties of the deployment environment. The source repository intentionally excludes generated driver images, PDBs, and external loader executables.

仓库包含两种加载 facade 和两种传输实现。驱动签名、Windows 策略、外部加载器输入的来源与许可证，以及生产部署审批由部署环境负责。源码仓库有意不包含生成的驱动镜像、PDB 和外部加载器可执行文件。

Default CTest and mock E2E validate user-mode contracts and the shared protocol/dispatch paths. Real kernel primitives, service loading, kdmapper loading, and lifecycle stress require a dedicated Windows host and are documented in [TEST-COVERAGE.md](TEST-COVERAGE.md).

默认 CTest 和 mock E2E 验证用户态契约及共享协议/派发路径。真实内核原语、服务加载、kdmapper 加载和生命周期压力测试需要专用 Windows 主机，详见 [TEST-COVERAGE.md](TEST-COVERAGE.md)。

## Application boundary / 应用层边界

The SDK provides reusable transport, loading, protocol, and primitive APIs. Application-specific policy, PE analysis, injection strategy, and business workflows belong in consumer applications.

SDK 提供可复用的传输、加载、协议和原语 API。应用特有策略、PE 分析、注入策略和业务流程由消费方实现。

Use KernBridge only on systems and processes you own or are explicitly authorized to test.

仅在你拥有或明确获准测试的系统和进程上使用 KernBridge。
