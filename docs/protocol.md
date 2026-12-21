# KernBridge Wire Protocol v1 / KernBridge Wire 协议 v1

KernBridge uses one fixed-width, C-compatible protocol for both transport paths: Service/IOCTL and kdmapper/Section+Event. The 72-byte `KB_HEADER` and all payload structures are declared in `include/kernbridge/protocol.h` and shared by the user-mode client and kernel core.

KernBridge 的 Service/IOCTL 与 kdmapper/Section+Event 两条传输路径共用一套固定宽度、兼容 C 的协议。72 字节 `KB_HEADER` 及所有负载结构定义在 `include/kernbridge/protocol.h`，供用户态客户端与内核核心共同使用。

## Header / 请求头

| Field / 字段 | Wire type / 类型 | Offset / 偏移 |
| --- | --- | ---: |
| magic | `uint32_t` | 0 |
| version | `uint32_t` | 4 |
| cmd | `uint32_t` | 8 |
| status | `int32_t` | 12 |
| in_size | `uint32_t` | 16 |
| out_size | `uint32_t` | 20 |
| out_capacity | `uint32_t` | 24 |
| reserved0 | `uint32_t` | 28 |
| p0..p3 | `uint64_t[4]` | 32..63 |
| reserved1 | `uint64_t` | 64 |

`sizeof(KB_HEADER) == 72`. The magic is `0x4744524B`, and the current protocol version is `1`. Clients set `status` to `KB_STATUS_PENDING` before dispatch. The kernel writes the resulting NTSTATUS into the response header.

`sizeof(KB_HEADER) == 72`。magic 为 `0x4744524B`，当前协议版本为 `1`。客户端派发前将 `status` 设为 `KB_STATUS_PENDING`，内核在响应头写入最终 NTSTATUS。

## Commands / 命令

| ID | Command / 命令 | Parameters and result / 参数与结果 |
| ---: | --- | --- |
| 1 | Ping | Nonce echo / nonce 回显 |
| 2 | Version | `KERNBRIDGE_VERSION_INFO` |
| 3 | Read | `p0=pid`, `p1=address`, `p2=size`; any readable user or kernel VA of any live process; bytes returned in data region / 读取任意存活进程的任意可读用户或内核虚拟地址，数据区返回读取字节 |
| 4 | Write | `p0=pid`, `p1=address`, `p2=size`; input bytes in data region / 数据区携带写入字节 |
| 5 | Query | `p0=pid`, `p1=address`; returns `KB_REGION_INFO` |
| 6 | Protect | `p0=pid`, `p1=address`, `p2=size`, `p3=new protection`; old protection returned in `p3` |
| 7 | Alloc | `p0=pid`, `p1=size`, `p2=protection`; allocated base returned in `p1` |
| 8 | Free | `p0=pid`, `p1=address`, `p2=size` |
| 9 | Thread | `p0=pid`, `p1=start`, `p2=argument`, `p3=flags`; TID returned in `p3` |
| 10 | ProcInfo | `p0=pid`; returns `KB_PROC_INFO` |
| 11 | ModuleEnum | `p0=pid`; returns bounded `KB_MODULE_ENTRY[]` |
| 12 | ThreadEnum | `p0=pid`; returns bounded `KB_THREAD_ENTRY[]` |
| 13 | GetContext | `p0=pid`, `p1=tid`; returns `KB_CONTEXT_VIEW` |
| 14 | Suspend | `p0=pid`, `p1=tid` |
| 15 | Resume | `p0=pid`, `p1=tid` |
| 16 | Stop | Retires the worker and channel / 停止 worker 并回收通道 |
| 17 | KernelRead | `p0=address`, `p2=size`; arbitrary user or kernel VA, bytes in data region / 任意用户或内核虚拟地址，字节在数据区 |
| 18 | KernelWrite | `p0=address`, `p2=size`; input bytes in data region / 数据区携带写入字节 |
| 19 | Call | `in=data=KB_CALL_ARGS`, `out=data=KB_CALL_RESULT`; invokes an absolute kernel VA / 调用绝对内核地址 |
| 20 | ProcessIdentity | `p0=pid`; returns `KB_PROCESS_IDENTITY` with parent/session/image identity |
| 21 | RegionEnum | `p0=pid`, `p1=cursor`; returns one page of `KB_REGION_INFO[]`, and writes the continuation cursor back to `p1` |
| 22 | ThreadInfo | `p0=pid`, `p1=tid`; returns `KB_THREAD_INFO` |
| 23 | SetContext | `p0=pid`, `p1=tid`; data region carries a `KB_CONTEXT_VIEW` (integer/control registers) |
| 24 | StashContext | `p0=pid`, `p1=tid`, `p2=user_va`; writes the full captured CONTEXT into the target at `user_va` |

Command IDs 1–24 are fixed in v1. Commands 17–24 are additive: an older driver rejects them with `STATUS_INVALID_DEVICE_REQUEST`, and a v1 client never emits them. `KbDrvCmdNone` and IDs above `KbDrvCmdMax` are invalid. Commands 17–19 are advertised by `KB_CAP_KERNEL_RW` and `KB_CAP_CALL`; commands 20–22 by `KB_CAP_PROCESS_DETAIL`, `KB_CAP_REGION_ENUM`, and `KB_CAP_THREAD_DETAIL`; commands 23–24 by `KB_CAP_CONTEXT`.

v1 固定使用命令编号 1–24。17–24 为增量扩展：旧驱动以 `STATUS_INVALID_DEVICE_REQUEST` 拒绝，v1 客户端不会发出。`KbDrvCmdNone` 和大于 `KbDrvCmdMax` 的编号无效。17–19 通过 `KB_CAP_KERNEL_RW` 与 `KB_CAP_CALL` 通告，20–22 通过 `KB_CAP_PROCESS_DETAIL`、`KB_CAP_REGION_ENUM` 与 `KB_CAP_THREAD_DETAIL` 通告，23–24 通过 `KB_CAP_CONTEXT` 通告。

`ProcessIdentity` returns the kernel image name, PID, parent PID, session ID, image base, PEB, and process creation time. `RegionEnum` walks the target address space in pages. Start with `p1=0`; the driver returns the next cursor in `p1`, and returns `0` when the walk is complete. The cursor is validated and must advance monotonically. `ThreadInfo` returns the thread's TEB, start address, affinity, priority, base priority, and exit status after verifying that the TID belongs to the supplied PID.

`ProcessIdentity` 返回内核提供的镜像名、PID、父 PID、会话 ID、镜像基址、PEB 和进程创建时间。`RegionEnum` 以分页方式遍历目标地址空间：首次调用将 `p1` 设为 `0`，驱动在 `p1` 返回下一游标，返回 `0` 表示遍历结束；游标会在内核中校验并保证单调前进。`ThreadInfo` 在确认 TID 属于指定 PID 后，返回 TEB、起始地址、亲和掩码、优先级、基础优先级和退出状态。

`SetContext` overlays only the integer and control registers carried by the 160-byte `KB_CONTEXT_VIEW`; XMM/FPU state is captured live and preserved. `StashContext` writes the full amd64 `CONTEXT` (not the reduced view) into a caller-supplied user VA of the target, so an in-target resume stub can call `NtContinue` with a complete register set. Together they enable driver-level thread hijack: change RIP to an entry stub without creating a new thread object, then restore the original context. Both freeze the process while capturing/writing, and both verify the TID belongs to the PID.

`SetContext` 只覆盖 160 字节 `KB_CONTEXT_VIEW` 携带的整数和控制寄存器；XMM/FPU 现场捕获并保留。`StashContext` 把完整的 amd64 `CONTEXT`（不是精简视图）写入调用方指定的目标进程用户地址，供目标内的恢复桩用 `NtContinue` 恢复全部寄存器。两者共同支撑驱动级线程劫持：不新建线程对象就把 RIP 改到入口桩，随后恢复原上下文。二者在捕获/写入期间冻结进程，并校验 TID 属于指定 PID。

### Unrestricted commands / 不受限命令

`KbDrvCmdKernelRead` / `KbDrvCmdKernelWrite` take an absolute virtual address in `p0` and a byte count in `p2`. Before touching the range, the kernel calls `KbValidateVa()` to walk the active page tables (4-/5-level, 2 MB/1 GB large pages) and confirm the mapping and RW permissions; page-table frames are read with `MmCopyMemory(MM_COPY_MEMORY_PHYSICAL)`. Reads then use `MmCopyMemory`, writes use `RtlCopyMemory` under SEH. An unmapped or non-writable address returns `STATUS_ACCESS_VIOLATION` before any access; SEH only covers the check-to-use race. No pid is involved.

`KbDrvCmdCallKernel` carries `KB_CALL_ARGS` (80 bytes: target VA, `argc` 0–8, `arg[8]`) in the data region and returns `KB_CALL_RESULT` (16 bytes: 64-bit return value, 32-bit exception code). `KbValidateVa()` checks the target is executable before invocation. The target is then called through a fixed 8-argument x64 function pointer; extra slots are zero-filled. A faulting target yields `exception_code != 0` with a zero return value while the command status stays success.

`KbDrvCmdKernelRead` / `KbDrvCmdKernelWrite` 使用 `p0` 中的绝对虚拟地址和 `p2` 中的字节数。触碰内存前，内核调用 `KbValidateVa()` 遍历当前页表（4/5 级、2 MB/1 GB 大页），确认映射与 RW 权限；页表帧通过 `MmCopyMemory(MM_COPY_MEMORY_PHYSICAL)` 读取。随后读走 `MmCopyMemory`、写在 SEH 内走 `RtlCopyMemory`。未映射或不可写的地址在任何访问之前返回 `STATUS_ACCESS_VIOLATION`；SEH 只覆盖检查与使用之间的竞态。不涉及 pid。

`KbDrvCmdCallKernel` 在数据区携带 `KB_CALL_ARGS`（80 字节：目标 VA、`argc` 0–8、`arg[8]`），返回 `KB_CALL_RESULT`（16 字节：64 位返回值、32 位异常码）。调用前由 `KbValidateVa()` 确认目标可执行。随后通过固定 8 参数的 x64 函数指针调用，未使用的参数槽置零。目标故障时返回 `exception_code != 0`、返回值为 0，而命令状态仍为成功。

The public SDK's `RegisterValidCallTargets` method is separate from commands 17–19. It calls the Windows CFG API from user mode for a caller-owned executable region; the driver does not expose a command for rewriting CFG bitmap or page-table state.

SDK 的 `RegisterValidCallTargets` 方法独立于命令 17–19。它在用户态调用 Windows CFG API，为调用方拥有的可执行区域登记目标；驱动不提供重写 CFG bitmap 或页表状态的命令。

## Bounds and validation / 边界与校验

The shared memory is 1 MiB. The header begins at offset 0, and the data region begins at `0x1000`, leaving `KB_MAX_DATA_SIZE` bytes for payload. The kernel calls `KbValidateRequest()` before dispatch; the same inline validator is compiled into unit tests and the stateful mock worker.

共享内存为 1 MiB。请求头位于偏移 0，数据区从 `0x1000` 开始，负载容量为 `KB_MAX_DATA_SIZE`。内核在派发前调用 `KbValidateRequest()`；单元测试和有状态 mock worker 编译同一份内联校验函数。

Reserved fields must be zero. Fixed-width wire structures do not carry user pointers, handles, C++ objects, or compiler-dependent bitfields. Existing field meaning or layout changes require a protocol-version change; new command IDs require explicit bounds, authorization, output, and compatibility rules.

Address validation lives in the kernel, not in the caller. `ReadMemory` is deliberately the widest typed read: the target is resolved directly to an `EPROCESS` by PID, so no process handle, `PROCESS_VM_READ` right or protection-level filter sits in the path. User-half reads use `MmCopyVirtualMemory` from that process; upper-half kernel reads go through `KbValidateVa()` and `MmCopyMemory`. The client accepts both canonical halves, rejects ranges that wrap or cross the non-canonical hole, and splits buffers larger than one data region into sequential requests. The full range must be readable. `WriteMemory`, allocation, protection, and `KbDrvCmdCreateThread` still use `KbIsUserVa()`. `KbProcInfo` reads PEB and EPROCESS fields through `KbSafeReadField()`; `KbCoreDispatch()` rejects a NULL data view when the header declares an input or output region and writes the status back on every early return.

地址校验位于内核而非调用端。`ReadMemory` 是有意开放到最大范围的类型化读取：内核按 PID 直接取得 `EPROCESS` 引用，不经过进程句柄、`PROCESS_VM_READ` 权限或保护级别过滤。用户半区通过 `MmCopyVirtualMemory` 从该进程复制，内核半区走 `KbValidateVa()` 预检和 `MmCopyMemory`。客户端接受两个规范地址半区，拒绝回绕或跨非规范空洞的范围，并把大于一个数据区的缓冲拆成连续请求；整个范围必须可读。`WriteMemory`、内存分配/保护及 `KbDrvCmdCreateThread` 仍使用 `KbIsUserVa()`。`KbProcInfo` 通过 `KbSafeReadField()` 读取字段；`KbCoreDispatch()` 在请求头声明输入/输出区而数据视图为 NULL 时直接拒绝，所有早退路径均写回 status。

## Transport mapping / 传输映射

| Load path / 加载入口 | Transport / 传输 | Data path / 数据通道 |
| --- | --- | --- |
| Service / SCM | Device + buffered IOCTL | Header and payload share the system buffer / 请求头与负载共用系统缓冲区 |
| kdmapper | Named Section + request/response Events | Header at offset 0, payload at `KB_DATA_OFFSET` / 请求头在偏移 0，负载在 `KB_DATA_OFFSET` |

Both transports preserve the same header, command IDs, validation behavior, and NTSTATUS response semantics.

两种传输保持相同的请求头、命令编号、校验行为和 NTSTATUS 响应语义。
