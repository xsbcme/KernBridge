# Process Memory Example

一个只依赖已安装 KernBridge SDK 的独立 C++17 示例：按 PID 对任意存活进程进行用户态内存读写，支持定宽整数、`float`、`double`、窄字符串和 UTF-16LE 字符串，并在每次访问前通过驱动判断地址范围是否有效。

## 能力边界

- **读**：`KernBridgeClient::ReadMemory` 经 `MmCopyVirtualMemory` 直接从目标 `EPROCESS` 复制，不经过 `OpenProcess` / `PROCESS_VM_READ` 权限检查；SDK 自动分块，读取长度不受单个共享内存区限制。
- **写**：`WriteMemory` 走同一 `EPROCESS` 路径；`SdkMemoryAccess::Write` 按 `KB_MAX_DATA_SIZE` 自动分块，因此示例也能写超过一个数据区的连续内存。
- **地址有效**：`ProcessMemory::CheckAddress` 调用驱动的 `QueryRegion`，逐区段检查整个范围必须已提交、不含 `PAGE_GUARD`、保护位对读/写模式合法且不跨越用户地址上限。`ReadBytes` / `WriteBytes` 在任何复制前自动执行该检查。
- **只写可写页**：示例不会擅自修改页保护；向只读页写入返回 `not_writable`。修改只读数据需要目标本身可写，或另行用 SDK 的 `ProtectMemory` 显式管理权限。
- **字符串**：读到第一个 NUL 即停止，不读取后续内存；分别提供窄字节 C 字符串和 Windows UTF-16LE 宽字符串。扫描上限默认 4096 字节 / 2048 个宽字符，可由 CLI 覆盖，硬上限 16 MiB。
- **类型布局**：整数和浮点按目标进程的原生 x64 小端布局解码。`int8/16/32/64`、`uint8/16/32/64`、IEEE-754 `float`（binary32）和 `double`（binary64）均可用；不支持用 `bool` 作为稳定存储类型。

## 架构与设计模式

```text
CLI (main.cpp)
  └─ 解析参数、格式化输出、退出码
      └─ ProcessMemory (process_memory.hpp/.cpp)         Facade
          ├─ 固定宽度模板 ReadValue<T>/WriteValue<T>     Template Method
          ├─ C 字符串 / UTF-16 扫描与编码
          ├─ CheckAddress: 逐区段内存权限判定
          └─ MemoryAccess (memory_access.hpp)            Port / Strategy
              ├─ SdkMemoryAccess                         Adapter
              │   └─ KernBridgeClient + Transport        Facade + Strategy (SDK)
              │       ├─ MakeIoctlTransport()            Service / IOCTL
              │       └─ MakeSectionTransport()          kdmapper / Section
              └─ FakeMemoryAccess (tests only)           Test Double
```

- **Facade**：调用方只看到 `Open`、`CheckAddress`、`ReadValue<T>`、`WriteValue<T>`、`ReadCString`、`ReadWString` 等方法，不接触 wire header、共享节或 IOCTL。
- **Adapter**：`SdkMemoryAccess` 把示例的 `Read/Write/QueryRegion/ProcessIdentity` 词汇适配到 `KernBridgeClient`，是唯一包含 SDK 调用细节的类。
- **Strategy / 依赖注入**：`ProcessMemory` 只持有一个 `MemoryAccess` 接口。生产环境注入驱动适配器；测试注入内存假实现，因此类型编解码、跨区段校验、越界保护都能在无驱动环境自动验证。传输后端同样由 SDK 的 `Transport` 注入，`--transport` 在运行时选择 IOCTL 或 Section。
- **Template Method**：`ReadValue<T>` / `WriteValue<T>` 在编译期限定可接受的算术类型，统一完成定长字节读取、目标布局解码和错误传播；CLI 只负责窄化到具体类型并格式化。
- **Result as value**：`Status { code, message }` 与 `Outcome<T>` 显式表达失败；没有异常跨越驱动边界，也不以 `errno` 作为 API 契约。

## 构建

前置：直接使用随项目分发的预编译 SDK `sdk/win-x64`，其中有 `include/kernbridge`、`lib/Release/kernbridge_client.lib`、`lib/Release/kernbridge_loader.lib` 与 CMake 包配置，**不需要先重新编译 KernBridge**。如果只拿到解压后的 SDK 分发目录，该目录根就是同样的安装前缀，`examples/process_memory` 也已经随包附带。

在项目根目录配置并构建示例（VS 开发者环境提供 `cl.exe`；把 MSVC 自带的 Ninja 目录加入 `PATH`，或把 `-G Ninja` 换成 `-G "Visual Studio 17 2022" -A x64` 并去掉 `-DCMAKE_CXX_COMPILER`）：

```powershell
cmd /c "call tools\build\setup_vs_env.bat && cmake -S examples\process_memory -B build\process_memory -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=%CD%\sdk\win-x64 -DCMAKE_CXX_COMPILER=cl.exe && cmake --build build\process_memory"
ctest --test-dir build\process_memory --output-on-failure
```

产物：`build/process_memory/kb_process_memory.exe`。单测 `process_memory_tests` 只链接静态库 `process_memory_core.lib` 与 KernBridge SDK，不需要真实驱动。

## 使用

先加载驱动（Service/IOCTL 或 kdmapper/Section），取得目标 PID 与目标地址：

```text
kb_process_memory [--transport auto|ioctl|section] --pid <pid> info
kb_process_memory [--transport ...] --pid <pid> check <address> [size] [--write]
kb_process_memory [--transport ...] --pid <pid> read <type> <address> [--max-bytes N|--max-chars N]
kb_process_memory [--transport ...] --pid <pid> write <type> <address> <value>
```

地址始终按十六进制解析；PID 与大小按十进制。可选 `0x` 前缀。整数写入支持十进制、`0x` 十六进制或前导 `0` 八进制。程序使用 `wmain` 接收 Unicode 命令行并统一转为 UTF-8，`wstring` 写入值按 UTF-8 转 UTF-16LE，输出时切到 UTF-8 代码页。

```text
> kb_process_memory --pid 1234 read int32 0x7FF612345678
int32 @ 0x7FF612345678 = -42
> kb_process_memory --pid 1234 write int32 0x7FF612345678 -42
wrote int32 @ 0x7FF612345678 (4 bytes)
> kb_process_memory --pid 1234 read float 0x7FF612345680
float @ 0x7FF612345680 = 3.14159274
> kb_process_memory --pid 1234 write double 0x7FF612345688 3.141592653589793
wrote double @ 0x7FF612345688 (8 bytes)
> kb_process_memory --pid 1234 read string 0x7FF612345700 --max-bytes 4096
string @ 0x7FF612345700 = "hello" (5 bytes)
> kb_process_memory --pid 1234 write string 0x7FF612345700 hello
wrote string @ 0x7FF612345700 (6 bytes including NUL)
> kb_process_memory --pid 1234 read wstring 0x7FF612345800 --max-chars 256
wstring @ 0x7FF612345800 = "Hello 世界" (8 UTF-16 units)
> kb_process_memory --pid 1234 check 0x7FF612345700 6 --write
valid=true access=write range=0x7FF612345700..0x7FF612345706 reason=ok
region_base=0x7FF612345000 region_size=0x1000 state=0x1000 protect=0x4 type=0x20000
```

## 退出码

| 退出码 | 含义 |
| --- | --- |
| `0` | 成功；`check` 时表示地址范围有效 |
| `2` | 命令行用法或数值解析错误 |
| `3` | 无法连接驱动（未加载、无权限或选择的传输不可用） |
| `4` | 无法打开目标 PID |
| `5` | 驱动操作失败；`check` 时地址无效/不可读/不可写，或字符串超过扫描上限 |

## 测试覆盖

`process_memory_tests` 使用 `FakeMemoryAccess` 注入不同保护属性的页，验证：

1. 打开/关闭、无效 PID、未打开状态。
2. `CheckAddress` 对 RW、只读、reserve、guard、execute-only、未映射、零地址、内核地址、回绕、跨越用户上限和跨区段范围的判定。
3. 所有整数宽度、`float`、`double` 的往返、非对齐访问、小端原始字节，以及失败时不返回伪值。
4. 窄字符串读写、空串、缺少 NUL 上限、嵌入 NUL、只读页写入、跨区段字符串；UTF-16LE 宽字符串含非 ASCII 字符的往返和边界。

真实驱动的 `MmCopyVirtualMemory`、`QueryRegion` 和跨进程保护策略需在已加载驱动的提权实机环境中验证；本地单测不能替代该部分。
