# kdmapper 入口契约（防蓝屏）

依据 kdmapper 上游实现中的 `MapDriver` / kernel function call 流程，以及公开驱动项目中记录的入口约定。任何接 kdmapper 的驱动入口必须遵守本文。

## 1. kdmapper 实际怎么调驱动入口

`main.cpp:203`：

```cpp
kdmapper::MapDriver(raw_image.data(), 0, 0, free, !copyHeader, mode,
                    passAllocationPtr, callbackExample, &exitCode);
```

- `param1 = 0`，`param2 = 0`：默认不传 `PassAllocationPtr` 时，驱动入口收到 `DriverEntry(NULL, NULL)`。
- `free` 默认 `false`（`main.cpp:116`），即映射内存**不释放**。这是驱动能常驻的前提。
- `destroyHeader` 默认 `true`，DOS/NT 头会被抹。运行时不要解析自身 PE 头。
- `kdmapper.cpp:247` 通过 `intel_driver::CallKernelFunction` 在漏洞驱动上下文里调用入口，同步等待返回。
- `kdmapper.cpp:258-277`：若 `free=true`，入口返回后立刻 `MmFreeIndependentPages` / `FreePool` 释放整个映像。
- `main.cpp:210`：`MapDriver` 返回后 `intel_driver::Unload()` 卸载漏洞驱动。

## 2. 由此推出的硬规则

### R1 — 入口签名必须容忍 NULL

`DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)` 两个参数都可能是 NULL。
**不要用 `DriverObject == NULL` 判定 kdmapper 模式**：`main.cpp` 的 `-p` / `PassAllocationAddressAsFirstParam`
会把映射映像基址当作 `param1` 传进来，非 NULL 且完全不是 `DRIVER_OBJECT`；按"非 NULL 即 Service"处理，
就会向 `DriverObject->MajorFunction[...]` 写函数指针，等于往自己的映像里做任意偏移写。

门面类型必须编译期决定（`KB_FACADE_KIND`，见 `driver/common/entry.h`）：kdmapper 门面对该指针只字不提，
Service 门面收到 NULL 直接返回 `STATUS_INVALID_PARAMETER`。两个参数都不要解引用。

### R2 — 入口快速返回

入口只做三件事：建共享内存/事件、启动工作线程、返回 `STATUS_SUCCESS`。耗时初始化（枚举进程、大块内存操作、等待任何事件）全部挪到工作线程。入口里的 `KeWaitForSingleObject` 会拖长漏洞驱动存活窗口，且等待条件可能依赖已进入 teardown 的状态。

### R3 — 不依赖 WDF

`WdfDriverCreate` 需要有效的 `DriverObject` 和注册表路径，kdmapper 模式下两者皆空。驱动核心必须是 WDM。两种加载方式共用同一份 `DriverEntry`，WDF 依赖会让 kdmapper 路径直接崩。

### R4 — 自管全部资源

驱动不能依赖 kdmapper 传入的任何指针（默认都是 0）。Section、Event、线程、进程引用一律自己创建、自己 `ObReferenceObjectByHandle` 持有。`PsCreateSystemThread` 返回的 handle 在 System 进程上下文，驱动后续无法 Close，必须换成对象引用（`ScyllaDumper/Driver.c:174-191`）。

**共享内存视图必须用 `MmMapViewInSystemSpace` 映射**（`kernel/src/channel.c`）。`ZwMapViewOfSection(ZwCurrentProcess(), ...)`
映射进了调用者地址空间 —— 也就是 km.exe；入口返回后 km.exe 退出，视图随地址空间释放，工作线程手里只剩野指针，
第一条命令就蓝屏。系统空间视图与进程无关，`MmUnmapViewInSystemSpace` 才是配对的释放。

### R5 — 上下文放全局映像区，不放栈

工作线程的 `StartContext` 必须指向驱动映像的全局区或池内存。入口栈在返回后回收，栈上上下文传给线程就是释放后使用。

### R6 — free 必须为 false

`--free` 会释放整个驱动映像，而工作线程的代码和全局变量都在映像里。常见蓝屏成因。loader 门面禁止传 `--free`。需要卸载时走驱动自己的 `CMD_STOP`，由工作线程自清理，不能返回到已释放地址。

### R7 — 失败路径要清干净

入口任一步失败，必须回滚已建的资源再返回错误。`ScyllaDumper/Driver.c:167-190` 的失败分支先设停止标志、清理共享内存再返回。

### R8 — 工作线程自清理不能等自己

`CMD_STOP` 从工作线程内部触发清理时，不能 `KeWaitForSingleObject(WorkerThread)`（`ScyllaDumper/Driver.c:53-59`）。正常 `DriverUnload` 从外部调用时才等待线程退出。

## 3. 两种加载方式的分工

| | 服务门面（sc / ZwLoadDriver） | kdmapper 门面 |
| --- | --- | --- |
| `DriverObject` | 有效 | 不可信（NULL，或 `-p` 下的映像基址） |
| 设备对象/符号链接 | 建 | 不建 |
| 通道 | IOCTL + 可选 section | 仅 section + 双事件 |
| `DriverUnload` | 注册，外部卸载 | 无，走 `CMD_STOP` 自清理 |
| 资源初始化 | 入口可做轻量初始化 | 入口只建通道 + 起线程 |

## 4. 验证清单

- 入口对 `(NULL, NULL)` 返回 `STATUS_SUCCESS`，不碰 WDF、不解引用入参。
- 工作线程起来后，用户态能 `OpenFileMapping` + 拿到结构化 status 返回值。
- `CMD_STOP` 后线程退出，无残留等待。
- kdmapper 输出含 `DriverEntry returned 0x0`，随后 `intel_driver::Unload()` 不崩。
- 禁止 `--free`；loader 门面参数里不出现该开关。
