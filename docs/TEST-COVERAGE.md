# Test Coverage Review / 测试覆盖审查

## Verdict / 结论

The test system is strong for protocol safety, user-mode behavior, dispatch routing, Section lifecycle, and deterministic mock E2E. It is not a complete substitute for live kernel validation.

现有测试对协议安全、用户态行为、命令路由、Section 生命周期和确定性 mock E2E 覆盖较强，但不能替代真实内核验证。

The current local build registers 22 CTest entries when generated embedded images are available, or 21 entries in source-only mode. On December 15, 2026, all 22 entries completed successfully: 20 passed and the two Global named-object tests were reported as skipped by the host permission check. The mock E2E and real Section Stop integration test both passed.

存在生成嵌入镜像时，当前本地构建注册 22 个 CTest 项；源码版不含嵌入镜像契约测试，因此为 21 项。2026 年 12 月 15 日，本地 22 项全部顺利结束：20 项通过，两个 Global 命名对象测试因主机权限检查而跳过。Mock E2E 和真实 Section Stop 集成测试均通过。

## Coverage matrix / 覆盖矩阵

| Area / 区域 | Unit / 单元 | Mock E2E | Live E2E | Assessment / 评价 |
| --- | ---: | ---: | ---: | --- |
| Wire layout and version / wire 布局与版本 | Yes | Yes | Yes | Strong / 完整 |
| Request size and command validation / 请求尺寸与命令校验 | Yes | Yes | Yes | Strong; kernel and tests share `KbValidateRequest()` / 内核与测试共用校验函数 |
| Dispatch routing / 命令派发 | Yes, real `dispatch.c` | Yes | Yes | Strong / 完整 |
| Client typed facade / 客户端类型化门面 | Yes | Yes | Yes | Strong / 完整 |
| IOCTL transport / IOCTL 传输 | Negative connect only | No | Required | Live device path remains environment dependent / 真实设备路径依赖环境 |
| Section transport / Section 传输 | Yes | Yes | Yes | Strong in user mode / 用户态覆盖完整 |
| Loader state machine / 加载状态机 | Yes with injected backend | No | Required | State logic covered; physical loaders need live host / 状态机完整，物理加载仍需实机 |
| Service loader / Service 加载器 | No privileged live run | No | Required | Must run on signed-driver host / 需签名驱动主机 |
| kdmapper loader / kdmapper 加载器 | No privileged live run | No | Required | Must run with approved loader inputs / 需批准的加载器输入 |
| Memory state chain / 内存状态链 | Yes through stateful worker | Yes | Required | Mock proves client and protocol behavior; live proves kernel primitives / mock 验证客户端和协议，实机验证内核原语 |
| Process and thread primitives / 进程线程原语 | Contract and stubs | Partial mock | Required | Real target behavior is live-only / 真实目标行为只能实机验证 |
| Concurrent teardown / 并发拆除 | Stress tools | Partial | Required | Run `kbstress` on a dedicated host / 在专用主机运行 `kbstress` |
| Coverage percentage / 覆盖率百分比 | No threshold | No | No | Add instrumentation before treating percentage as a release gate / 需要加入插桩后才能作为发布门槛 |

## What “complete” means here / 这里的“完整”定义

For this repository, a release-quality test claim needs all of the following:

对于这个仓库，发布级测试结论需要同时满足：

1. All CTest tests pass, with intentional skips clearly reported.
2. `kernbridge_e2e --mode mock` reports zero failures.
3. Service + IOCTL live E2E passes on a permitted Windows host.
4. kdmapper + Section live E2E passes after the loader process exits.
5. Lifecycle stress passes for repeated load, concurrent Stop, unload-vs-Stop, and rapid reload.
6. The exact driver image, WDK build, target Windows build, and loader input are recorded.

1. 所有 CTest 通过，且有意跳过项被明确报告。
2. `kernbridge_e2e --mode mock` 报告零失败。
3. 在获准的 Windows 主机上通过 Service + IOCTL 实机 E2E。
4. 在加载器进程退出后通过 kdmapper + Section 实机 E2E。
5. 通过重复加载、并发 Stop、卸载竞争和快速重载压力测试。
6. 记录驱动镜像、WDK、目标 Windows 版本和加载器输入。

## Current limitations / 当前限制

- The local default run does not prove `MmCopyVirtualMemory`, `ZwProtectVirtualMemory`, `RtlCreateUserThread`, `PsGetContextThread`, IRQL assumptions, or real DriverUnload behavior.
- The live suite requires elevation, a compatible Windows kernel environment, and deployment-approved loading inputs.
- Generated embedded images are intentionally outside normal source control because their provenance and licensing must be reviewed separately.

- 本地默认运行不能证明 `MmCopyVirtualMemory`、`ZwProtectVirtualMemory`、`RtlCreateUserThread`、`PsGetContextThread`、IRQL 假设或真实 DriverUnload 行为。
- 实机套件需要提权、兼容的 Windows 内核环境以及经过部署审批的加载输入。
- 生成的嵌入镜像有意不纳入普通源码控制，因为其来源和许可证需要单独审查。
