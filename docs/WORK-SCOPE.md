# Project Scope / 项目范围

This document describes the implemented project and the boundaries for future changes. The repository is a Windows x64 WDM core with a typed user-mode SDK and two supported load/transport paths.

本文描述当前已实现的项目和后续修改边界。仓库包含 Windows x64 WDM 核心、类型化用户态 SDK，以及两种受支持的加载与传输路径。

## Current baseline / 当前基线

| Area / 领域 | Implemented / 已实现 |
| --- | --- |
| Driver / 驱动 | One unified x64 driver image with a shared WDM core / 一个统一 x64 驱动镜像，共用 WDM 核心 |
| Load paths / 加载路径 | Service/SCM and kdmapper facades / Service/SCM 与 kdmapper facade |
| Transports / 传输 | Device + IOCTL and Section + Event / Device + IOCTL 与 Section + Event |
| Protocol / 协议 | v1, 72-byte header, commands 1–24 (1–16 typed, 17–19 unrestricted, 20–22 typed queries, 23–24 context control) / v1、72 字节请求头、命令 1–24（1–16 类型化，17–19 不受限，20–22 类型化查询，23–24 上下文控制） |
| User SDK / 用户态 SDK | Typed memory, process, thread, discovery, and lifecycle API / 类型化内存、进程、线程、发现和生命周期 API |
| Packaging / 打包 | CMake targets `KernBridge::Protocol`, `KernBridge::Client`, `KernBridge::Loader` / CMake 导出三个 SDK target |
| Tests / 测试 | 23 CTest entries with embedded inputs; source-only mode has 22 and omits the image contract / 有嵌入输入时 23 项；源码模式 22 项，不含镜像契约项 |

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

Keep the v1 wire layout typed and fixed-width. Commands 17–19 intentionally remove the address/call boundary: `KbDrvCmdKernelRead`, `KbDrvCmdKernelWrite` and `KbDrvCmdCallKernel` operate on caller-supplied absolute VAs. They are additive (version stays 1), discovered through `KB_CAP_KERNEL_RW` / `KB_CAP_CALL`, and every byte still lives inside the declared data region. The kernel validates every VA before touching it: `KbValidateVa()` rejects non-canonical ranges, walks CR3→PML4(→PML5)→PDPT→PD→PT and checks effective RW/NX permission at every level, with `MmCopyMemory(MM_COPY_MEMORY_PHYSICAL)` reading page-table frames. SEH is a second line of defense for check-to-use races only. `ReadMemory` accepts any readable user or kernel VA of any live PID: user-half reads use `MmCopyVirtualMemory` from the referenced `EPROCESS`, with no handle or protection-level filter, and SDK buffers larger than one data region are chunked. Write-side typed commands and thread creation keep `KbIsUserVa()`; field reads use `KbSafeReadField()`; no address check is delegated to the caller.

保持 v1 wire 布局类型化、定宽。命令 17–19 有意移除地址/调用边界：`KbDrvCmdKernelRead`、`KbDrvCmdKernelWrite` 和 `KbDrvCmdCallKernel` 直接操作调用方给出的绝对虚拟地址。它们是增量扩展（版本仍为 1），通过 `KB_CAP_KERNEL_RW` / `KB_CAP_CALL` 发现，所有字节仍位于声明的数据区边界内。内核在触碰地址前由底层完成校验：`KbValidateVa()` 拒绝非规范地址，逐级遍历 CR3→PML4(→PML5)→PDPT→PD→PT 并检查每一级的有效 RW/NX 权限，页表帧用 `MmCopyMemory(MM_COPY_MEMORY_PHYSICAL)` 读取；SEH 仅作为检查与使用之间竞态的第二道防线。`ReadMemory` 接受任意存活 PID 的任意可读用户或内核 VA：用户半区直接引用 `EPROCESS` 后调用 `MmCopyVirtualMemory`，不经过句柄或保护级别过滤；SDK 自动拆分超过单个数据区的缓冲。写侧类型化命令与线程创建仍使用 `KbIsUserVa()`，字段读取使用 `KbSafeReadField()`；地址校验不下放给调用方。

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
