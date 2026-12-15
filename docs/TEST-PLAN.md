# KernBridge 测试分层与用例清单

三层：`unit`（每次构建跑）、`e2e-mock`（每次构建跑）、`e2e-live`（需真实驱动，手工/流水线跑）。
缺陷复盘见 `docs/AUDIT-2026-12-14.md`。

## 0. 两条工程约束

1. **断言不依赖 NDEBUG**。`build_user.bat` 用 `CMAKE_BUILD_TYPE=Release`，Ninja 传 `/DNDEBUG`，
   `assert()` 会被预处理器删掉。全部测试用 `tests/kb_check.hpp` 的 `KB_CHECK` / `KB_CHECK_EQ` / `KB_REQUIRE`。
2. **不要在测试里重写被测逻辑**。`KbValidateRequest()` 放在 `include/kernbridge/protocol.h`，内核派发和
   单元测试编译同一份源码。mock worker 也调用它，不再自带一份校验 —— 上一轮 `KbCmdWrite` 的 p2 越界
   就是因为 mock 比内核更严而漏掉的。

## 1. 分层定义

| 层 | 可执行 | 是否需驱动 | 覆盖范围 | 运行方式 |
| --- | --- | --- | --- | --- |
| unit | `test_*`（21 个，含 `test_unrestricted`） | 否 | 协议布局、头契约、**请求校验（内核同一份代码）**、**真实 dispatch.c 逐命令执行**、派发前奏、传输往返、超时失步、容量上限、回包合法性、loader 状态机与补偿、Stop 桩生命周期、页表预检与任意 VA 契约 | `ctest` |
| integration | `test_section_stop_real`（1 个） | 否 | 真实 Win32 Section/Event + worker 线程 + SectionTransport 的 Stop 生命周期 | `ctest` |
| e2e-mock | `kernbridge_e2e --mode mock` | 否 | 真实 Win32 Section/Event + **有状态 worker**（Alloc→Write→Read→Query→Protect→Free 真状态链）+ 真实 client + 27 条用例（畸形 header + 逐字节回读 + 枚举全项校验 + Free 后读失败 + Suspend/CreateThread 状态 oracle + 内核 VA 读写与调用） | `ctest` 注册为 `e2e_mock` |
| e2e-live | `kblive` / `kbstress` | 是 | kdmapper+Section 真执行：16 正向 + 7 内核负向 + 4 不受限命令 + Stop/Unload；Service+IOCTL 受签名策略限制；重复加载/并发 Stop/DriverUnload 竞争/快速重载压力 | 手工/流水线（`run_live_e2e.bat`），不进默认 ctest |

e2e-mock 能抓：头文件偏移漂移、client 漏填字段、transport 状态机错误、Stop 后继续使用、校验规则分叉、
**读写链任何一环失效**（写不存/读固定值现在会被逐字节回读抓到）、内核 switch 分叉（真实 dispatch.c 编译进单测）。
它抓不到：内核原语的真实行为（MmCopyVirtualMemory、attach、PsGetContextThread）、IRQL、驱动卸载路径 —— 那些只有 e2e-live 能验。

CTest 全量：共 23 项（21 unit + 1 integration + 1 e2e-mock）。2026-12-15 实测 `23/23 Passed`（0 失败、0 跳过）；无 `Global\` 权限的环境里 `test_section_desync` /
`test_discovery` 返回 77，`SKIP_RETURN_CODE=77` 让它们记为 SKIP 而非 FAIL。

## 2. unit 用例清单

### test_dispatch_validation.cpp（新增，最关键）
直接调用 `KbValidateRequest()`，即 `KbCoreDispatch` 开头调用的同一个函数。

1. 19 条命令的最小合法请求全部 `STATUS_SUCCESS`。
2. null header → INVALID_PARAMETER。
3. magic 错 → INVALID_DEVICE_REQUEST；version 错 → REVISION_MISMATCH。
4. cmd=0 / cmd=20（`KbCmdMax+1`）/ cmd=0xFFFFFFFF → INVALID_DEVICE_REQUEST。
5. in_size / out_capacity 超数据区 → BUFFER_TOO_SMALL。
6. **KbCmdWrite 的 p2**：`p2 = cap+1`、`p2 = 0xFFFFFFFF`、`in_size < p2`、`p2 = 0` 全部拒绝；
   `p2 = in_size = cap` 通过。
7. KbCmdRead：`p2 > out_capacity`、`p2 > cap`、`p2 = 0` 全部拒绝。
8. 结构化回包（Version/Query/ProcInfo/GetContext）容量不足 → BUFFER_TOO_SMALL；`capacity=0` 同样拒绝。
9. 64 位尺寸截断：Alloc p1=4GB、Protect p2=4GB、Free p2=4GB 拒绝；Free p2=0 通过（MEM_RELEASE 忽略大小）。
10. `KbCmdUsesDataRegionAsInput` 仅对 KbCmdWrite / KbCmdKernelWrite / KbCmdCall 为真。
11. 枚举上限 `KB_MAX_MODULE_ENTRIES` / `KB_MAX_THREAD_ENTRIES` 存在且各满额数组仍放得进一个数据区。
12. `KbIsUserVa()` 边界：0、非规范地址、`KB_USER_VA_LIMIT` 及以上拒绝，页内最高合法地址通过。
13. 命令 17/18：`p0` 地址、`p2` 尺寸、in/out 容量任一越界即拒绝；命令 19：`KB_CALL_ARGS`/`KB_CALL_RESULT`
    双结构尺寸与 `argc<=KB_CALL_MAX_ARGS` 全部校验。

### test_dispatch_execute.cpp（新增，最关键）
`#include` 真实的 `kernel/src/dispatch.c`，只在 `tests/shim/ntifs.h` 提供用户态 NTSTATUS/ULONG 垫片，
13 个原语用记录桩替身。因此测试执行的是编译进 `KernBridgeCore.lib` 的**同一份 switch**，不再可能分叉。
逐条验证：null/dead core 拒绝、19 命令路由到正确原语及参数、Write/KernelWrite/Call 前奏不清空负载、
各结构化回包 used 大小、Protect 旧值写回 p3、Alloc/Thread 回写 base/tid、Stop 不在分发帧 teardown、
原语失败传播到 header.status、校验失败不触达原语也不清零、声明 in/out 但 data=NULL 被拒且 status/out_size
写回早退路径。

### test_unrestricted.cpp（新增）
钉死 `KB_CALL_ARGS`(80B)/`KB_CALL_RESULT`(16B) 布局、`KB_CAP_KERNEL_RW`/`KB_CAP_CALL` 位、
命令 17–19 的校验边界，以及类型化 client 方法 `KernelRead`/`KernelWrite`/`CallKernel` 的 wire 组装
（含 `argc`/参数槽与 fault 语义回传）。

### test_section_stop_real.cpp（新增）
用真实 `FakeSectionWorker`（线程 + 事件 + section）+ `SectionTransport` + client 跑 Stop：
worker 线程真的退出、Dispatch 见到恰好一次 KbCmdStop、之后再调用超时且传输被毒化、Disconnect 幂等。
取代旧 `test_stop_lifecycle` 只测假 Transport 的 `stopped=true` 自设标志。

### test_write_payload.cpp
复现 `KbCoreDispatch` 的三行前奏，验证数据区共享语义：

1. 写命令声明了 out_capacity，负载逐字节不变。
2. 读命令的 out_capacity 区被清零，且只清到 out_capacity 为止。
3. 其余 15 条命令都按"回包区"处理。
4. 校验失败的请求不做任何清零，也不会被派发。

### test_request_guards.cpp（新增）
client 门面的边界与回包合法性：

1. 模块/线程数组超一个数据区 → 拒发，transport 调用次数为 0。
2. 读写尺寸超数据区 → 拒发；恰好等于上限 → 正常发出。
3. 回包 magic 错 / version 错 → `malformed reply header`，不当成功。
4. 合法 header + 负 NTSTATUS → 报 `kernel rejected command (NTSTATUS n)`。

### test_section_desync.cpp（新增）
真实命名对象 + 永不回包的 worker：

1. 第一次调用 250ms 超时，错误含 `timeout`。
2. 之后每次调用 <100ms 立即失败，错误含 `desynchronised`（不读可能属于上一条命令的回包）。
3. `Close()+Connect()` 清掉毒化状态，超时路径恢复正常。

### test_error_propagation.cpp
1. transport 返回 false → 方法返回 false 且带错误文本。
2. 负 NTSTATUS → false，错误含数值。
3. 短回包 → false。
4. Enum 的 count 由 `out_size / sizeof(entry)` 推导。
5. 未 Connect 时任何方法都不触达 transport。

### test_stop_lifecycle.cpp
1. Stop 后 mock transport 拒绝后续调用。
2. Stop 请求 p0..p3 / in_size / out_capacity 全 0。
3. Disconnect 幂等、可重连。
（真实 worker/事件/线程的 Stop 覆盖见 `test_section_stop_real.cpp`。）

### test_section_desync.cpp（CTest skip 规则）
真实命名对象 + 永不回包的 worker：250ms 超时→毒化→快速失败→重连清除。
无 `Global\` 创建权限时返回 77，CMake `SKIP_RETURN_CODE=77` 记为 SKIP。

### test_transport_limits.cpp
1. section 几何常量（1MB / 头在 0 / 数据在 0x1000）。
2. 所有 wire 结构都小于一个数据区。
3. 命名对象不存在时 Connect 失败、Call 报 `not connected`、Close 幂等。
4. 设备不存在时 IOCTL transport Connect 失败。

### test_loader_compensation.cpp
1. Probe 命中 → 不 Load、不 Unload。
2. Load 失败 → Failed，不 Unload。
3. Verify 失败 → 一次 Unload，Compensate→Failed。
4. null backend → Failed + error。

### 其余
`test_protocol_layout`、`test_header_contract`、`test_transport_mock`、`test_client_embedding`、
`test_client_api`、`test_primitive_contract`：布局/契约/嵌入，见文件头注释。`test_primitive_contract`
另断言 19 条命令号固定、magic/version 与 pending 哨兵，并逐条确认类型化 client 方法可达。

## 3. e2e 用例清单

Mock 27 条，顺序即执行顺序。`Stop` 必须最后。Live 在其子集上追加内核负向与不受限命令用例。

以下为 `kernbridge_e2e --mode mock` 实际输出的 27 条，顺序即执行顺序：

| # | case | 断言 |
| --- | --- | --- |
| 1 | version | magic/version 正确，caps 含 MEMORY/PROCESS/THREAD/SECTION/KERNEL_RW/CALL |
| 2 | ping | nonce 回显 |
| 3 | wire_bad_magic | 返回 INVALID_DEVICE_REQUEST |
| 4 | wire_bad_version | 返回 REVISION_MISMATCH |
| 5 | wire_bad_cmd (0xFFFF) | 返回 INVALID_DEVICE_REQUEST |
| 6 | wire_write_oversize | p2 = 数据区+1 → BUFFER_TOO_SMALL |
| 7 | wire_write_short_in_size | in_size=0, p2=64 → BUFFER_TOO_SMALL |
| 8 | wire_read_oversize | out_capacity = 数据区+1 → BUFFER_TOO_SMALL |
| 9 | wire_kernel_read_oversize | 命令 17 的 p2/out_capacity 越界 → BUFFER_TOO_SMALL |
| 10 | wire_kernel_write_short | 命令 18 的 in_size 不足 → BUFFER_TOO_SMALL |
| 11 | wire_call_short_in | 命令 19 的 `KB_CALL_ARGS` 长度不足 → BUFFER_TOO_SMALL |
| 12 | proc_info | image_base != 0，threads != 0，pid 回显 |
| 13 | module_enum | count > 0，首项 base != 0 |
| 14 | thread_enum | count > 0，首项 tid != 0 |
| 15 | get_context | rip != 0 |
| 16 | alloc | base != 0 |
| 17 | write | 256B **非均匀** pattern（i*37+0x5A）写成功 |
| 18 | read | 回读与写入 pattern **逐字节一致**（固定值 worker 无法伪造）；记录首个不符字节 |
| 19 | query | base/allocation_base 匹配、region_size >= 0x1000、state=MEM_COMMIT、protect=RW、type=MEM_PRIVATE |
| 20 | protect | old_protect 匹配，且**回查**新保护已生效 |
| 21 | free | 成功，且**释放后再读必须失败** |
| 22 | thread | 返回 tid != 0；mock 下经 oracle 验证入口地址被记录，内核 VA 入口被 `KbIsUserVa()` 拒绝 |
| 23 | suspend_resume | 成对执行；mock 下经 oracle 验证 suspended 状态真置位/清除；异常也 resume |
| 24 | kernel_read_write | 独立内核 VA 区的读写入口，mock oracle 逐字节校验 |
| 25 | kernel_call | 固定 8 参数调用，target/argc 与 `KB_CALL_RESULT` 由 oracle 校验 |
| 26 | kernel_call_fault | 故障目标 → `exception_code != 0`，状态仍成功 |
| 27 | stop | 成功，且**之后再 Ping 必须被拒**；Section 通道随后终止 worker |

Live 在以上子集之外追加内核负向与三条 VA 故障用例：`neg_thread_start`（内核 VA 入口被拒）、
`kernel_read_fault` / `kernel_write_fault`（未映射 VA 被 `KbValidateVa()` 拒绝，返回失败而非 bugcheck）、
`kernel_call_fault`（未映射目标经 SEH 返回异常码）。`kernel_read` 正向用例从 `EnumDeviceDrivers`
取 ntoskrnl 基址，读回 MZ=`0x4D5A` 并与用户态 oracle 比对。

`wire_*` 绕过 typed facade 直接发 header：这是唯一能证明"内核拒绝畸形请求而不是信任它"的方式。

## 4. e2e-live

### 4.1 service / IOCTL
前置：`kernbridgeload --loader service --driver <abs>\build\drivers\KernBridge.sys --service <name>`，
`kernbridge_e2e --mode live --transport ioctl --pid <target>`。

本机实测该路径被驱动签名策略挡下（`sc start` 返回 `WIN32_EXIT_CODE 577`），需在允许加载测试签名驱动的主机上执行。
判据：全部用例 PASS（无 --thread-start/--tid 时线程类 skip），退出码 0。

Stop 语义：Service 门面的 Stop 会回包后再拆 core，之后任何 IOCTL 返回 `STATUS_DEVICE_NOT_READY`。
卸载驱动用 `sc stop <name>` / `sc delete <name>`。

### 4.2 kdmapper / Section
前置：`kernbridgeload --loader kdmapper --driver <abs>\build\drivers\KernBridge.sys --loader-exe <abs>\km.exe`，
判据 `client_tag=Global\KernBridge_Shared`。

必须遵守 `docs/KDMAPPER-ENTRY-CONTRACT.md`：`--free` 禁止；入口返回后 km.exe 立刻退出，
通道用的是系统空间视图（`MmMapViewInSystemSpace`），不随 km.exe 地址空间释放。

Stop 是唯一卸载路径；Stop 之后所有调用超时，符合设计。

2026-12-15 实测：重新编译驱动后 `kblive.exe --embedded --loader kdmapper --transport section`
得到 `SUMMARY total=29 pass=29 fail=0 skip=0`，无新增 minidump。报告见
`build/reports/live-primitives-final.json`。

### 4.3 内核负向用例（kblive，正向之后、Stop 之前）
每条负向用例必须被内核拒绝；返回成功即判 FAIL：

| case | 构造 | 期望拒绝点 |
| --- | --- | --- |
| neg_invalid_pid | `ProcInfo(0xFFFFFFFE)` | `PsLookupProcessByProcessId` |
| neg_invalid_address | `ReadMemory(pid, 0x10)` | `KbIsUserVa()` 地址下限 |
| neg_thread_start | `CreateThread(pid, 内核 VA, ...)` | `KbCreateThread` 的 `KbIsUserVa(start)` |
| neg_thread_mismatch | `GetContext(child pid, parent tid)` | `ResolveThread` 的 `IoThreadToProcess` |
| neg_protect_unallocated | `ProtectMemory(pid, 0x70000000, ...)` | `ZwProtectVirtualMemory` |
| neg_double_free | 对已释放块再次 `FreeMemory` | `ZwFreeVirtualMemory` |
| neg_cross_page_read | 读 1 已提交页 + 1 未映射页 | `MmCopyVirtualMemory` → PARTIAL_COPY |

另有三条 VA 故障用例（内核 VA 读写/调用）：`kernel_read_fault`、`kernel_write_fault` 由
`KbValidateVa()` 页表预检拒绝，`kernel_call_fault` 由 SEH 捕获并返回 `exception_code != 0`。
这三条曾触发 `0x50 PAGE_FAULT_IN_NONPAGED_AREA`（P1=`0xFFFFFFFFFFFFF000`）蓝屏，
底层加页表预检后已消除；回归判据是"返回失败 + minidump 数量不变"。

### 4.4 生命周期压力（kbstress，不进 ctest）
前置：提权 + 可加载驱动。`tools/build/run_live_e2e.bat` 一键跑全部：

| mode | 覆盖 | 判据 |
| --- | --- | --- |
| cycle | load→ping→stop→unload × N | 每轮 ok，无残留 session |
| concurrent-stop | M 客户端并发 KbCmdStop | 恰好 1 个赢，其余超时，进程不崩 |
| unload-vs-stop | DriverUnload 与 Stop 同时发生 | `stop_claimed` 单所有者，不双释放、不崩 |
| rapid-reload | 无 ping 快速 load/unload × N | 命中入口快速返回 + 中途失败清理路径 |

### 4.5 输出与退出码
- `ctest --test-dir build/ninja-x64 --output-on-failure` → `23/23 passed`。
- `kernbridge_e2e --mode mock` → `SUMMARY total=27 pass=27 fail=0 skip=0`，退出码 0。
- `kblive.exe --embedded --loader kdmapper --transport section` → `SUMMARY total=29 pass=29 fail=0 skip=0`，退出码 0。
- 任一 FAIL → 退出码 2；Connect/bootstrap 失败 → 退出码 1。
- 每条用例一行 JSON：`{"case":..,"result":PASS|FAIL|SKIP,"detail":..}`。

## 5. 不进测试范围

- 签名、驱动安装策略、Secure Boot / HVCI 兼容性。
- 业务语义（PE 解析、IAT 重建、映射顺序）。
- `SetContext` 写寄存器：协议 1.x 未开放 wire 命令，见 `PRIMITIVE-COVERAGE.md`。
- 内核原语的真实语义、IRQL、并发压力：只能靠 e2e-live，且见审计报告 §6。
