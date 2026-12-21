# KernBridge 原语覆盖清单

协议命令号定义在 `include/kernbridge/protocol.h`，内核分发在 `kernel/src/dispatch.c`，实现在
`kernel/src/primitives.c`（内存/进程）与 `kernel/src/process.c`（进程/线程/模块）。

## 24 条命令的实际状态

| # | 命令 | 实现函数 | 状态 | 验证 |
| --- | --- | --- | --- | --- |
| 1 | `KbDrvCmdPing` | dispatch 内 p0 回显 | 可用 | `test_client_api` |
| 2 | `KbDrvCmdVersion` | `KbCoreBuildVersion` | 可用 | `test_client_api` |
| 3 | `KbDrvCmdReadMemory` | `KbReadMemory` | 可用 | `test_client_api` |
| 4 | `KbDrvCmdWriteMemory` | `KbWriteMemory` | 可用 | `test_client_api` |
| 5 | `KbDrvCmdQueryRegion` | `KbQueryRegion` | 可用 | `test_primitive_contract` |
| 6 | `KbDrvCmdProtectMemory` | `KbProtectMemory` | 可用 | `test_client_api` |
| 7 | `KbDrvCmdAllocMemory` | `KbAllocMemory` | 可用 | `test_client_api` |
| 8 | `KbDrvCmdFreeMemory` | `KbFreeMemory` | 可用 | `test_client_api` |
| 9 | `KbDrvCmdCreateThread` | `KbCreateThread` | 已修复 | 见下方 |
| 10 | `KbDrvCmdProcInfo` | `KbProcInfo` | 可用 | `test_client_api` |
| 11 | `KbDrvCmdModuleEnum` | `KbModuleEnum`（VAD 扫描） | 唯一路径 | `test_module_enum_vad` |
| 12 | `KbDrvCmdThreadEnum` | `KbThreadEnum` | 已修复 | 见下方 |
| 13 | `KbDrvCmdGetContext` | `KbGetContext` | 已修复 | 用户态 CONTEXT 缓冲 + 真机 E2E |
| 14 | `KbDrvCmdSuspendThread` | `KbSuspendThread` | 已修复 | 见下方 |
| 15 | `KbDrvCmdResumeThread` | `KbResumeThread` | 已修复 | 见下方 |
| 16 | `KbDrvCmdStop` | worker teardown | 已修复 | 见下方 |
| 17 | `KbDrvCmdKernelRead` | `KbKernelRead`（`KbValidateVa` 预检 + MmCopyMemory） | 增量扩展 | `test_unrestricted`, `e2e_mock`, 实机 |
| 18 | `KbDrvCmdKernelWrite` | `KbKernelWrite`（`KbValidateVa` 预检 + SEH 包裹 RtlCopyMemory） | 增量扩展 | `test_unrestricted`, `e2e_mock`, 实机 |
| 19 | `KbDrvCmdCallKernel` | `KbCallKernel`（`KbValidateVa` 预检 + 固定 8 参数间接调用 + SEH） | 增量扩展 | `test_unrestricted`, `e2e_mock`, 实机 |
| 20 | `KbDrvCmdProcessIdentity` | `KbProcessIdentity`（PID、父 PID、会话、镜像名、基址、PEB、创建时间） | 增量扩展 | `test_primitive_contract`, `test_dispatch_execute`, 实机待补 |
| 21 | `KbDrvCmdRegionEnum` | `KbRegionEnum`（`ZwQueryVirtualMemory` 分页遍历 + 游标续传） | 增量扩展 | `test_primitive_contract`, `test_dispatch_execute`, 实机待补 |
| 22 | `KbDrvCmdThreadInfo` | `KbThreadInfo`（线程归属校验 + `ThreadBasicInformation`） | 增量扩展 | `test_primitive_contract`, `test_dispatch_execute`, 实机待补 |
| 23 | `KbDrvCmdSetContext` | `KbSetContext`（现场抓完整 CONTEXT，只覆盖整数/控制寄存器，XMM/FPU 保留；`PsSetContextThread`） | 增量扩展 | `test_client_api`, `test_dispatch_validation`, 真机 hijack |
| 24 | `KbDrvCmdStashContext` | `KbStashContext`（抓完整 CONTEXT 直写目标用户 VA，供 `NtContinue` 恢复） | 增量扩展 | `test_client_api`, `test_dispatch_validation`, 真机 hijack |

**24/24 命令均有内核实现与用户态类型化方法**，端到端覆盖由 `tests/test_primitive_contract.cpp`
逐条断言（命令号、magic/version、pending 哨兵、24 条全可达）。命令 17–19 为不受限扩展，
通过 `KB_CAP_KERNEL_RW` / `KB_CAP_CALL` 通告；命令 20–22 通过进程详情、区域枚举和线程详情能力位通告；
命令 23–24 通过 `KB_CAP_CONTEXT` 通告；旧驱动将新增命令作为未知命令拒绝。

### 底层地址与字段校验

- `include/kernbridge/protocol.h` 的 `KbIsUserVa()` / `KB_USER_VA_LIMIT` 是写侧用户地址边界，
  被 `KbWriteMemory`、`KbCreateThread(start)` 与 e2e mock worker 共用。`ReadMemory` 是例外：它同时接受
  用户半区和 `KbIsKernelVa()` 内核半区，拒绝回绕、零地址、跨区和非规范范围；SDK 自动分块读取任意长度。
- `kernel/src/primitives.c` 的 `KbReadMemory()` 按 PID 直接取得 `EPROCESS`，用户半区调用
  `MmCopyVirtualMemory`，没有进程句柄、`PROCESS_VM_READ` 或保护级别过滤；内核半区转交 `KbKernelRead()`。
- `kernel/src/unrestricted.c` 的 `KbValidateVa()` 在任意内核 VA 读写/调用前先校验规范地址，再遍历
  CR3→PML4(→PML5)→PDPT→PD→PT，校验每一级有效 RW/NX 与 2 MB/1 GB 大页；页表帧用
  `MmCopyMemory(MM_COPY_MEMORY_PHYSICAL)` 读取。SEH 只兜检查与使用之间的竞态。
- `kernel/src/primitives.c` 的 `KbSafeReadField()` 经 `MmCopyMemory` 读 PEB+0x10 与
  EPROCESS 字段，未映射页返回 NTSTATUS 而不是 0x50 bugcheck。
- `kernel/src/dispatch.c` 对声明了 in/out 区但 `data==NULL` 的请求直接拒绝，并在所有早退路径
  写回 `header->status` / `out_size`。

E2E 验证覆盖 `kernel_read`、`kernel_read_fault`、`kernel_write_fault`、`kernel_call_fault` 四个
用例；`neg_thread_start` 验证内核 VA 入口会被底层拒绝。

### 模块枚举：单一 VAD 路径

命令 11 是唯一的模块枚举入口。内核 `KbModuleEnum` 直接扫 `MEM_IMAGE` VAD 区：

- `ZwQueryVirtualMemory(MemoryBasicInformation)` 扫目标进程全部 `MEM_IMAGE` 区域，
  `AllocationBase` 去重；大小由同基址连续 `MEM_IMAGE` 区域累加得到。
- 路径用 `ZwQueryVirtualMemory(MemorySectionName=2)` 读取。返回的 `UNICODE_STRING.Buffer`
  指向调用方传入的缓冲区（内核栈地址），按缓冲区范围校验。
- 所需 API `ZwQueryVirtualMemory` / `ObOpenObjectByPointer` / `PsLookupProcessByProcessId`
  全部是 `ntoskrnl.lib` 导出函数；`ObjectType` 传 NULL，不引入 `PsProcessType` 数据符号。
- 不读 PEB、不读 LDR、不读 `LDR_DATA_TABLE_ENTRY`，没有偏移表，也没有 `KbSetPebOffsets`。
  手工映射/卸载模块留下的 `FullDllName.Buffer == (PVOID)-1` 不再进入代码路径。
- `entry_point = 0`：VAD 不含 PE 头信息，不伪造起始地址；需要时由调用方组合 `KbDrvCmdReadMemory`
  自行解析 PE。
- 容量上限 `KB_MAX_MODULE_ENTRIES=1024`；缓冲区不足时保留已写入条目并返回
  `STATUS_BUFFER_TOO_SMALL`。

协议层只有 `KbDrvCmdModuleEnum = 11`。`ModuleEnumV2`
已从协议、内核、客户端、测试与 e2e mock 中删除，不存在兼容兜底路径。

## 本轮修复的 6 条死原语

上一版有 6 条命令"有分发、无可用实现"。根因：5 个函数用 `MmGetSystemRoutineAddress` 动态解析，
但用 `dumpbin /exports C:\Windows\System32\ntoskrnl.exe` 核对，这 5 个名字在 x64 Windows 10/11
的 ntoskrnl 导出表里**根本不存在**，运行时必然返回 NULL → `STATUS_PROCEDURE_NOT_FOUND`。

| 命令 | 上一版（失效） | 本版（ntoskrnl.lib 实导） |
| --- | --- | --- |
| Thread(9) | `NtCreateThreadEx` 动态解析 | `RtlCreateUserThread` |
| ThreadEnum(12) | `PsGetNextProcessThread` 动态解析 | `ZwGetNextThread` + `ZwQueryInformationThread(ThreadBasicInformation)` |
| GetContext(13) | 只回传 start address 当 RIP，其余全 0 | `PsGetContextThread` + amd64 CONTEXT 全字段映射 |
| Suspend(14) | `PsSuspendThread` 动态解析 | `PsSuspendProcess` |
| Resume(15) | `PsResumeThread` 动态解析 | `PsResumeProcess` |
| Stop(16) | dispatch 无 case，返回 `STATUS_INVALID_DEVICE_REQUEST` | dispatch 返回成功，worker 侧 teardown |

`PsGetThreadStartAddress` 同样不存在，ThreadEnum 改用
`ZwQueryInformationThread(ThreadQuerySetWin32StartAddress)` 取起始地址。

替代符号全部经 `dumpbin /linkermember:1 ...\Lib\10.0.26100.0\km\x64\ntoskrnl.lib` 确认存在；
`kernel/include/kernbridge/kb_ntdefs.h` 集中声明这些 WDK 头未覆盖的原型。
`kernel/src/resolve.c` 与 `kb_resolve.h` 因无调用者已删除，从 `build_core.bat` 与 vcxproj 同步移除。

## 关键实现约束

- `KbGetContext` 返回完整 amd64 整数寄存器集（RIP/RSP/RBP/RAX..R15/EFLAGS/CS/SS），
  `KB_CONTEXT_VIEW` 160 字节，`test_protocol_layout` + `test_primitive_contract` 双重钉死布局。
  `PsGetContextThread(..., UserMode)` 把 `CONTEXT` 当用户地址探测，内核栈缓冲返回 `0xC0000005`；
  `KernelMode` 返回 `0xC0000001`。现改为在目标进程分配一页用户态 `CONTEXT`，写入 flags 后
  `KeStackAttachProcess` 调用，再拷回内核。真机 E2E 返回真实 RIP/RSP/CS。
- `KbSuspendThread` / `KbResumeThread` 是进程级挂起/恢复：调用 `PsSuspendProcess` /
  `PsResumeProcess`。x64 Windows 10/11 没有稳定的按线程挂起导出。
- `KbCreateThread` bit0 flags 映射为 `CreateSuspended`；返回 tid（`CLIENT_ID.UniqueThread`），
  线程句柄随即关闭，不泄漏。
- `KbDrvCmdStop` 在两条通道上都是终态：
  - Section：worker 回包后自清理（`KbCoreStop(core, from_worker=1)`），之后调用全部超时；
  - IOCTL：Service 门面回包后拆 core，之后任何命令返回 `STATUS_DEVICE_NOT_READY`（`core->ready == 0`）。
  dispatch 里只返回成功——在分发帧释放会 double-free。
- 释放只用一次（`stop_claimed` 交换），`DriverUnload` 与 `CMD_STOP` 并发也不会双释放；
  `KbCoreStop` 等的是 `worker_exited` 事件，不是线程对象，因此初始化中途失败（线程引用未取得）也能安全回收。
- 参数校验统一在 `KbValidateRequest()`：`p2`（读/写/保护/释放的字节数）、`in_size`、`out_capacity`
  全部与数据区容量比较，`Alloc.p1` / `Protect.p2` 超 32 位直接拒绝。上一版写命令没有 `p2` 上界，
  可让内核从 1MB 视图里连读 4GB。

## 未做（真缺口，非"有分发无实现"）

- `ProcInfo` 仍使用 init 期可配置的 EPROCESS/PEB 偏移表，换 Windows 大版本需要调用方通过
  `KbSetProcessOffsets` 更新。字段读取已改为 `KbSafeReadField()`，坏偏移只会返回 NTSTATUS，
  不再触发内核页故障。模块枚举已不走 PEB，不受该项影响。
- 跨进程实机加载支持 `kblive --loader kdmapper --transport section`；WDK `/kernel /WX /W4` 构建与
  24 条命令的真实 `dispatch.c` 路由均纳入验证流程，避免 mock 重实现 switch 造成的分叉盲区。
- `SetContext`(23) / `StashContext`(24) 已开放为 wire 命令，支撑不建线程的驱动级 hijack：
  同一目标页既放桩又放完整 CONTEXT，改 RIP 后 `NtContinue` 恢复全部寄存器，绕开 CFG 起址检查
  与 EAC 线程创建回调。内核实现在 `kernel/src/process.c`，与 `KbGetContext` 共用"进程冻结 +
  目标用户页 + KeStackAttachProcess"的验证过路径。
