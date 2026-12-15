# 双加载门面架构（现行设计）

替换 `docs/WORK-SCOPE.md` §4 的路线决策：KMDF + 不 kdmapper 的错误约束取消。两种加载方式都支撑，差异只落在门面层。

## 1. 冲突根因与解法

kdmapper 手动映射调用驱动的 `DriverEntry(DriverObject, RegistryPath)`，但不走 `ZwLoadDriver` / SCM。KMDF 的 `WdfDriverCreate` 依赖框架全局状态和有效的注册表路径，手动映射时这些前提不成立。所以冲突在**驱动是否依赖 WDF**，不在用户态怎么加载。

解法：驱动核心写成 **WDM**，不链接 Wdf。`DriverEntry` 只做三件不依赖加载路径的事——建设备、建符号链接、注册分发。同一份 `DriverEntry` 既能被 `ZwLoadDriver` 走服务加载，也能被 kdmapper 映射后直接调用。

用户态同理：SDK facade 只有一份，传输后端可插拔。IOCTL 后端配常规加载，Section+Event 后端配 kdmapper 场景。

## 2. 分层：一分二合

```
                  业务层（d7-lab / ScyllaDumper / 其它）
                              │
                              ▼
                  KernBridge::Client（单一 facade）
                              │
              ┌───────────────┴───────────────┐
              ▼                               ▼
     TransportIoctl                    TransportSection
     CreateFile + DeviceIoControl      Section + 双 Event
              │                               │
              └───────────────┬───────────────┘
                              ▼  统一 72B wire header
                   内核 BridgeDispatch（唯一原语入口）
                              │
              ┌───────────────┴───────────────┐
              ▼                               ▼
        IRP_MJ_DEVICE_CONTROL            工作线程 + section
        从 IRP 取 SystemBuffer            从共享区取 header
              └───────────────┬───────────────┘
                              ▼
                     primitives.c（原语实现，唯一一份）
```

加载侧完全独立于上图，是进程外一次性动作：

```
              LoaderBackend（统一接口）
                    │
        ┌───────────┴───────────┐
        ▼                       ▼
  ServiceLoader            KdMapperLoader
  SCM + ZwLoadDriver       CreateProcess km.exe + .sys 映射
        └───────────┬───────────┘
                    ▼
         EnsureDriver（状态机 + 补偿栈）
         → 加载后 SDK 用任一 transport 连同一个设备
```

## 3. 目录结构

```text
KernBridge/
├── include/kernbridge/
│   ├── protocol.h              # C wire ABI，两种加载/两种传输共用
│   ├── bridge.h                # 内核原语核心接口（仅 driver 内部）
│   ├── client.hpp              # SDK 唯一 facade
│   ├── transport.hpp           # Transport 抽象基类
│   ├── transport_ioctl.hpp     # IOCTL 后端声明
│   ├── transport_section.hpp   # Section+Event 后端声明
│   ├── errors.hpp              # NTSTATUS → 语义错误
│   ├── loader.hpp              # LoaderBackend / DriverPackage / LoadReport
│   ├── loader_service.hpp      # ServiceLoader 门面声明
│   └── loader_kdmapper.hpp     # KdMapperLoader 门面声明
├── driver/
│   ├── main.c                  # WDM DriverEntry：建设备 + 符号链接 + 分发注册
│   ├── dispatch.c              # IRP_MJ_DEVICE_CONTROL → BridgeDispatch
│   ├── shared.c                # 工作线程 + Section/Event → BridgeDispatch
│   ├── primitives.c            # 原语实现（唯一一份）
│   ├── process.c               # 进程/线程内核查询
│   ├── ioctl.h                 # 控制码（WDM CTL_CODE）
│   ├── shared_layout.h         # 共享内存布局，与 protocol.h 对齐
│   ├── KernBridge.vcxproj      # 改 DriverType=WDM，去掉 WDF 引用
│   └── KernBridge.inf          # 新增：仅 ServiceLoader 门面用
├── client/
│   ├── client.cpp              # KernBridgeClient PIMPL，注入 Transport
│   ├── transport_ioctl.cpp
│   ├── transport_section.cpp
│   └── errors.cpp
├── loader/
│   ├── ensure.cpp              # EnsureDriver 状态机 + 补偿动作栈
│   ├── service.cpp             # ServiceLoader：创建服务 + ZwLoadDriver + 回滚
│   ├── kdmapper.cpp            # KdMapperLoader：外部 km.exe 封装
│   └── CMakeLists.txt          # 独立子目标
├── tools/
│   ├── kernbridgectl/main.cpp  # 加 --transport ioctl|section
│   └── kernbridgeload/main.cpp # 加 --loader service|kdmapper，独立 CLI
├── tests/
│   ├── protocol_test.cpp       # wire 布局 static_assert（已有，扩展）
│   ├── transport_test.cpp      # 假设备/假共享区，验证两种后端同契约
│   ├── loader_test.cpp         # 状态机 + 回滚 + 幂等 stop
│   └── primitive_test.cpp      # 每种原语的边界/错误码契约
└── docs/
    ├── architecture.md         # 修正 KMDF/不 kdmapper 的错误陈述
    ├── protocol.md
    ├── WORK-SCOPE.md
    └── DUAL-LOAD-ARCHITECTURE.md
```

## 4. 关键接口

### 4.1 `include/kernbridge/bridge.h`（内核唯一原语入口）

```c
#pragma once
#include <kernbridge/protocol.h>

// 两种传输后端最终都调这一个函数。header 为 72B 扁平头，data 为页对齐数据区。
// 不传用户态指针；data 是内核已探测过的 SystemBuffer 或共享区映射地址。
NTSTATUS BridgeDispatch(
    const KB_HEADER* header,
    void* data,
    size_t data_capacity,
    size_t* bytes_written);
```

### 4.2 `include/kernbridge/transport.hpp`（用户态可插拔传输）

```cpp
#pragma once
#include <cstddef>
#include <cstdint>
#include <kernbridge/protocol.h>

enum class TransportKind { Ioctl, Section };

class Transport {
public:
    virtual ~Transport() = default;
    virtual TransportKind kind() const = 0;
    virtual bool Connect() = 0;
    virtual void Close() noexcept = 0;
    virtual bool Call(KB_HEADER& header, void* data, size_t capacity) = 0;
};
```

`Call` 统一填 `magic/version`，两条后端共用同一份头构造逻辑，协议差异为零。

### 4.3 `include/kernbridge/loader.hpp`（加载门面统一接口）

```cpp
#pragma once
#include <cstdint>
#include <memory>
#include <string>

enum class LoadStage { Idle, Probe, StopService, Map, Verify, Compensate, Done, Failed };

struct DriverPackage {
    std::wstring driver_path;       // .sys 绝对路径，两个门面都用
    std::wstring loader_path;       // kdmapper exe，ServiceLoader 忽略
    std::wstring service_name;      // ServiceLoader 用
    std::vector<std::wstring> services_to_stop;
    uint32_t verify_timeout_ms = 5000;
};

struct LoadReport {
    LoadStage stage = LoadStage::Idle;
    bool loaded = false;
    bool already_up = false;
    std::string error;
    std::string client_tag;         // 加载后 SDK 该用哪个 tag 连
};

class LoaderBackend {
public:
    virtual ~LoaderBackend() = default;
    virtual const char* name() const = 0;
    virtual bool IsLoaded(const DriverPackage& pkg, LoadReport* report) = 0;
    virtual bool Load(const DriverPackage& pkg, LoadReport* report) = 0;
    virtual bool Unload(const DriverPackage& pkg, LoadReport* report) = 0;
};

std::unique_ptr<LoaderBackend> MakeServiceLoader();
std::unique_ptr<LoaderBackend> MakeKdMapperLoader();

// 探测→（按需停服务）→加载→验证活头；任一步失败逆序补偿。
bool EnsureDriver(const DriverPackage& pkg, LoaderBackend* backend, LoadReport* report);
```

服务门面与 kdmapper 门面只实现 `Load`/`Unload` 的物理动作；状态机与回滚在 `EnsureDriver` 一处，不重复。

### 4.4 `include/kernbridge/client.hpp`（facade 不变，注入 transport）

```cpp
class KernBridgeClient final {
public:
    explicit KernBridgeClient(std::unique_ptr<Transport> transport);
    ~KernBridgeClient();
    bool Connect();
    void Disconnect() noexcept;
    bool GetVersion(KB_VERSION_INFO* info) const;
    // 原语逐个加类型化方法，不暴露 Call(cmd, buffer)
    bool ReadMemory(uint32_t pid, uint64_t address, void* out, size_t size) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
```

构造时注入 transport，业务侧只换一个参数即可切换两种传输，facade 本身零改动。

## 5. 驱动侧：单入口双通道

`driver/main.c` 的 `DriverEntry`：

```c
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);  // kdmapper 下可能为 NULL，不依赖
    // 1. IoCreateDevice + IoCreateSymbolicLink（tag 可由注册表/启动参数覆盖）
    // 2. DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] =KbDispatchDeviceControl;
    // 3. 启动 Section 后端工作线程（仅在 section 通道启用时）
    // 两条通道都只调 BridgeDispatch，不在入口区分加载方式
}
```

要点：

- 不引用 `wdf.h`、不调 `WdfDriverCreate`。`vcxproj` 的 `DriverType` 改 `WDM`，删 `WindowsKernelModeDriver10.0`/`KMDF` 相关属性。
- `KernBridge.inf` 只服务 ServiceLoader 门面；kdmapper 门面不需要 INF。
- 设备/符号链接名支持编译期或启动参数覆盖，两种加载可并存（不同 tag）。
- `DriverUnload` 只做设备/线程回收；kdmapper 场景可能不调用，靠 `RawCmdStop` 收摊。

## 6. 构建目标（CMake 组件化）

```cmake
option(KB_BUILD_CLIENT        "Build user-mode SDK"            ON)
option(KB_BUILD_TRANSPORT_IOCTL  "IOCTL transport backend"    ON)
option(KB_BUILD_TRANSPORT_SECTION "Section+Event backend"     ON)
option(KB_BUILD_LOADER_SERVICE   "Service loader facade"      ON)
option(KB_BUILD_LOADER_KDMAPPER  "kdmapper loader facade"     ON)   # live use may need external loader inputs
option(KB_BUILD_TESTS         "Build tests"                   ON)

# 用户态
add_library(kernbridge_protocol INTERFACE)                    # 已有
add_library(kernbridge_client STATIC ...)                     # 已有，加 transport 注入
add_library(kernbridge_transport_ioctl STATIC ...)            # 新
add_library(kernbridge_transport_section STATIC ...)          # 新
add_library(kernbridge_loader_core STATIC loader/ensure.cpp)  # 新：状态机
add_library(kernbridge_loader_service STATIC loader/service.cpp)
add_library(kernbridge_loader_kdmapper STATIC loader/kdmapper.cpp)
add_library(KernBridge::Full INTERFACE)                       # 聚合全部已启用组件

# 修 WORK-SCOPE 记录的缺陷：install 按 $<CONFIG> 分目录
install(TARGETS ... ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/$<CONFIG>")
```

OFF 的目标不参与编译，业务侧按需要链接。驱动 `.sys` 由 vcxproj 单独构建，不进 CMake 静态库。

## 7. 从当前骨架迁移

1. `driver/Driver.c` → 拆成 `main.c` + `dispatch.c`；去 WDF 依赖，`vcxproj` 改 WDM。
2. `include/kernbridge/protocol.h` 保留 v1 两个结构，追加 72B `KB_HEADER` 与原语结构；`magic/version` 不变，追加命令不升版本。
3. `include/kernbridge/client.hpp` 构造签名加 `unique_ptr<Transport>`；CLI 默认 IOCTL 后端。
4. `CMakeLists.txt` 按 §6 重排目标，修 install 路径。
5. 新增 `loader/` 与两份门面，先落 `ServiceLoader`（改动小），再落 `KdMapperLoader`。
6. 测试补齐：协议布局、两种 transport 同契约、loader 回滚、原语边界。

## 8. 验证口径

```bash
# 用户态：两种 transport 跑同一套 client 契约
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure   # protocol/transport/loader/primitive 全绿

# 服务门面：ZwLoadDriver 加载 → IOCTL 通道
kernbridgeload --loader service --driver <abs>/KernBridge.sys --service KernBridge
kernbridgectl --transport ioctl --ping
# 判据：version.v1 + ping nonce 一致

# kdmapper 门面：映射 → Section 通道
kernbridgeload --loader kdmapper --driver <abs>/KernBridge.sys --loader-exe <abs>/km.exe
kernbridgectl --transport section --ping
# 判据：同一份 DriverEntry、同一组原语，ping nonce 一致

# 原语一致性：两种加载各跑一遍 primitive_test
# 判据：Read/Write/Query/ProcInfo 返回结构与错误码逐项一致
```

## 9. 不变的边界

- 原语核心只有一份，两个传输后端和两个加载门面都不复制业务逻辑。
- 代码层同时提供 ServiceLoader、KdMapperLoader 和统一 `EnsureDriver`；构建时是否嵌入 `.sys` / `km.exe` 取决于部署方提供的输入和第三方许可证。公开源码不强制提交这些二进制。
- 业务语义（PE 解析、IAT 重建、映射顺序）留在消费方。
- 新原语仍走 `WORK-SCOPE.md` §2 的五道门槛。
