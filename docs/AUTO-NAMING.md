# 通道自动命名与会话发现

## 问题

早期通道对象用固定名（`Global\KernBridge_SharedV2` 等）。kdmapper 每次映射会启动一个新驱动实例，
固定名带来两个故障：

1. **撞名**：旧实例的命名对象还在，新实例 `ZwCreateSection` 拿 `STATUS_OBJECT_NAME_EXISTS`。
   以前靠手工把名字从 `Shared` 改成 `SharedV2` 绕开 —— 每次都要改代码、重编译。
2. **多 worker 叠加**：名字撞上后若被当成成功，两个 worker 可能共享一对 event，互相清对方的请求事件、
   交错回包，并在旧视图生命周期结束后继续访问失效映射。

**撞名本身会让 `DriverEntry` 返回失败**；旧 worker 未退休和新映像叠加会造成会话生命周期冲突。

## 设计

### 内核侧（`kernel/src/channel.c`）

- 每次 `KbCoreInit` 生成一个 32 位 session nonce：`KeQuerySystemTime` 高低位异或，再异或
  每映像内 `InterlockedIncrement` 计数乘黄金比例常数。`RtlIntegerToUnicodeString(...,16,...)` 输出 8 位大写 HEX。
- 四个对象名共用一个后缀：
  - `Global\KernBridge_Shared_<HEX>`
  - `Global\KernBridge_Request_<HEX>`
  - `Global\KernBridge_Response_<HEX>`
  - `Global\KernBridge_Stop_<HEX>`
- UNICODE_STRING 的 backing buffer 放在 `KB_CORE` 里（`core->*_tag[96]`），保证名字在整个会话生命周期有效。
- `KB_CORE_CONFIG` 传显式 tag 时仍可覆盖（确定性测试用）；不传则自动生成。
- 每次加载都是唯一名字 → 不再有撞名，不再需要手工改 V2/V3。

### 用户态（`client/discovery.cpp`）

- `DiscoverSessions()`：`NtOpenDirectoryObject(\BaseNamedObjects\Global)` +
  `NtQueryDirectoryObject` 枚举所有 `KernBridge_Shared_<8HEX>` 对象，派生出四个 tag。
  - 关键 ABI 细节（Win10 x64 实测）：`STATUS_MORE_ENTRIES = 0x105` 是 **成功** severity，缓冲区里已有
    部分结果，必须用 `Context` 翻页；条目是固定 32 字节步长；`UNICODE_STRING.Buffer` 是内核重定位过的
    **绝对指针**，不是相对偏移（把它当 offset 会段错误）。
- `DiscoverLiveSession()`：按后缀倒序（时间戳型 nonce，新会话在后），对每个候选发 `KbDrvCmdPing`
  （nonce `0x4B42504754594E31`），第一个应答且回显 nonce 的即为活会话。避免绑定到只剩名字的残留对象。
- `SectionTransport::Connect()` 未传显式 tag 时自动调 `DiscoverLiveSession()`。
- `loader.cpp`：`SectionAlive()` 用发现代替固定名探测；`KdMapperLoader::Load()` 在调用 km.exe 前
  先 `StopLiveSession()` 拆掉旧 worker —— 这是防止多映像叠加的**关键修复**。

### Stop 语义

`StopLiveSession()` 发 `KbDrvCmdStop`，等对象名消失才返回成功。真实 worker 在 `KbCoreStop` 里关闭句柄、
`MmUnmapViewInSystemSpace`，名字随之消失。测试桩在收到 Stop 后也模拟拆对象，使判据可自动化验证。

## 测试

`tests/test_discovery.cpp`（unit，无需驱动）：造一个带随机后缀的 synthetic 会话 + 假 worker，
验证 `DiscoverSessions` 枚举、后缀匹配、`DiscoverLiveSession` Ping 绑定、`StopLiveSession` 拆对象全链路。
历史快照：当时 ctest 为 17/17（含此新增用例）。当前测试注册数与结果以 README 和
`docs/TEST-PLAN.md` 为准：21 个测试，权限允许时应全部通过。

## 实机验证

实机验证需要兼容的 Windows x64 环境、提权执行上下文以及部署批准的驱动加载配置。
测试计划定义所需命令和通过标准；具体加载细节由部署环境提供。
