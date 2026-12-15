# KernBridge 文档中心

**中文** · [English](README.en.md)

从快速上手到协议、架构和测试记录，按主题查阅 KernBridge 文档。

## 从这里开始

| 文档 | 适合了解 |
| --- | --- |
| [项目主页](../README.md) | 项目定位、快速构建、双路径概览 |
| [项目范围](WORK-SCOPE.md) | 当前能力、支持路径与边界 |
| [贡献指南](../CONTRIBUTING.md) | 修改约定与验证方式 |
| [第三方声明](../THIRD_PARTY_NOTICES.md) | 依赖、来源与许可说明 |

## 架构与协议

| 文档 | 内容 |
| --- | --- |
| [总体架构](architecture.md) | 用户态 SDK、传输边界与内核分层 |
| [双加载架构](DUAL-LOAD-ARCHITECTURE.md) | Service/IOCTL 与 kdmapper/Section 的共用关系 |
| [统一驱动与嵌入镜像](UNIFIED-DRIVER-AND-EMBED.md) | 驱动入口、镜像生成和嵌入契约 |
| [协议说明](protocol.md) | wire ABI、请求结构与命令 |
| [原语覆盖](PRIMITIVE-COVERAGE.md) | 进程、内存和线程 API 范围 |
| [自动命名](AUTO-NAMING.md) | 设备与会话标识规则 |

## 测试与审查

| 文档 | 内容 |
| --- | --- |
| [测试覆盖评估](TEST-COVERAGE.md) | 已覆盖内容、未覆盖风险与完整性判据 |
| [测试计划](TEST-PLAN.md) | 单元、集成、Mock E2E 与实机 E2E |
| [实机 E2E 记录](LIVE-E2E-2026-12-15.md) | 2026-12-15 的运行状态及限制 |
| [审计记录](AUDIT-2026-12-14.md) | 2026-12-14 的源码审查发现 |
