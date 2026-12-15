# 通道自动命名与会话发现

## 问题

早期通道对象用固定名（`Global\KernBridge_SharedV2` 等）。kdmapper 每次映射会启动一个新驱动实例，
固定名带来两个故障：

1. **撞名**：旧实例的命名对象还在，新实例 `ZwCreateSection` 拿 `STATUS_OBJECT_NAME_EXISTS`。
   以前靠手工把名字从 `Shared` 改成 `SharedV2` 绕开 —— 每次都要改代码、重编译。
2. **多 worker 叠加**：名字撞上后若被当成成功，两个 worker 共享一对 event，互相清对方的请求事件、
   交错回包。反复映射累积到某个 worker 访问已 `MmUnmapViewInSystemSpace` 的视图 → `0x1E / 0xC0000005`
   内核访问违例（2026-12-15 00:11 的蓝屏，minidump `121526-6671-01.dmp`，bugcheck bucket `AV_R_nt!KiDispatchException`）。

**撞名本身不会蓝屏**，只会让 `DriverEntry` 返回失败。蓝屏的根因是"旧 worker 没退休 + 新映像叠加"。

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
- `DiscoverLiveSession()`：按后缀倒序（时间戳型 nonce，新会话在后），对每个候选发 `KbCmdPing`
  （nonce `0x4B42504754594E31`），第一个应答且回显 nonce 的即为活会话。避免绑定到只剩名字的残留对象。
- `SectionTransport::Connect()` 未传显式 tag 时自动调 `DiscoverLiveSession()`。
- `loader.cpp`：`SectionAlive()` 用发现代替固定名探测；`KdMapperLoader::Load()` 在调用 km.exe 前
  先 `StopLiveSession()` 拆掉旧 worker —— 这是防止多映像叠加的**关键修复**。

### Stop 语义

`StopLiveSession()` 发 `KbCmdStop`，等对象名消失才返回成功。真实 worker 在 `KbCoreStop` 里关闭句柄、
`MmUnmapViewInSystemSpace`，名字随之消失。测试桩在收到 Stop 后也模拟拆对象，使判据可自动化验证。

## 测试

`tests/test_discovery.cpp`（unit，无需驱动）：造一个带随机后缀的 synthetic 会话 + 假 worker，
验证 `DiscoverSessions` 枚举、后缀匹配、`DiscoverLiveSession` Ping 绑定、`StopLiveSession` 拆对象全链路。
历史快照：当时 ctest 为 17/17（含此新增用例）。当前测试注册数与结果以 README 和
`docs/TEST-PLAN.md` 为准：21 个测试，权限允许时应全部通过。

## e2e-live 现状（2026-12-15）

这是 2026-12-15 的历史环境记录：当时代码层变更已构建通过（CORE/DRIVERS/USER 全部 OK）、17/17 测试通过，
但真机 e2e-live **未执行成功**，
阻塞在 kdmapper 加载它自带的 vulnerable driver：

```
[<] Loading vulnerable driver, Name: <random>
[+] NtLoadDriver Status 0xc0000001
[-] Failed to register and start service for the vulnerable driver
```

证据这是环境而非代码问题：

- 用一个内容完全无效的假 `.sys` 也在**同一处**失败（未读取目标驱动内容）。
- d7-lab 的现成加载链（`tools/injection/driverctl.py load`，用它自己 vendored 的 km.exe + d7map.sys）
  现在同样失败在 `NtLoadDriver 0xc0000001`。
- 两个来源不同、大小不同的 km.exe 构建都在同一处失败。
- Secure Boot=False、VBS/HVCI=0、`VulnerableDriverBlocklistEnable=0`，排除了 CI 策略拦截。
- 当前令牌是管理员但 `SeLoadDriverPrivilege=已禁用`（管理员默认值，kdmapper 自己 `RtlAdjustPrivilege` 提权，
  返回 0xC0000001）。

结论：蓝屏重启后 CI/PiDDBCache 状态需要一次**干净重启**复位，才能让 kdmapper 重新加载 vulnerable driver。
用户已确认主动重启。重启后验证命令见 README「验证」节与 `docs/TEST-PLAN.md` §4。
