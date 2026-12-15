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
| 3 | Read | `p0=pid`, `p1=address`, `p2=size`; bytes returned in data region / 数据区返回读取字节 |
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

Command IDs 1–16 are fixed in v1. `KbCmdNone` and IDs above `KbCmdStop` are invalid.

v1 固定使用命令编号 1–16。`KbCmdNone` 和大于 `KbCmdStop` 的编号均无效。

## Bounds and validation / 边界与校验

The shared memory is 1 MiB. The header begins at offset 0, and the data region begins at `0x1000`, leaving `KB_MAX_DATA_SIZE` bytes for payload. The kernel calls `KbValidateRequest()` before dispatch; the same inline validator is compiled into unit tests and the stateful mock worker.

共享内存为 1 MiB。请求头位于偏移 0，数据区从 `0x1000` 开始，负载容量为 `KB_MAX_DATA_SIZE`。内核在派发前调用 `KbValidateRequest()`；单元测试和有状态 mock worker 编译同一份内联校验函数。

Reserved fields must be zero. Fixed-width wire structures do not carry user pointers, handles, C++ objects, or compiler-dependent bitfields. Existing field meaning or layout changes require a protocol-version change; new command IDs require explicit bounds, authorization, output, and compatibility rules.

保留字段必须为零。wire 结构不携带用户指针、句柄、C++ 对象或依赖编译器的位域。已有字段语义或布局变化时必须升级协议版本；新增命令必须定义容量边界、授权、输出和兼容规则。

## Transport mapping / 传输映射

| Load path / 加载入口 | Transport / 传输 | Data path / 数据通道 |
| --- | --- | --- |
| Service / SCM | Device + buffered IOCTL | Header and payload share the system buffer / 请求头与负载共用系统缓冲区 |
| kdmapper | Named Section + request/response Events | Header at offset 0, payload at `KB_DATA_OFFSET` / 请求头在偏移 0，负载在 `KB_DATA_OFFSET` |

Both transports preserve the same header, command IDs, validation behavior, and NTSTATUS response semantics.

两种传输保持相同的请求头、命令编号、校验行为和 NTSTATUS 响应语义。
