# 单一驱动镜像 + 驱动字节内嵌（2026-12-15）

## 为什么原来是两个 `.sys`

两种加载方式对 `DriverEntry` 第一个参数的约定不同：

| 加载方式 | `DriverObject` | 允许的动作 |
| --- | --- | --- |
| service / `ZwLoadDriver` | 真实 `DRIVER_OBJECT` | 建设备、符号链接、`MajorFunction`、`DriverUnload` |
| kdmapper 手工映射 | `NULL`，或 `-p` 下的映像基址（不是 `DRIVER_OBJECT`） | 只能起共享内存 + 工作线程，绝不能解引用该指针 |

历史上编成两个二进制，各自在编译期固定 `KB_FACADE_KIND`。代价是业务侧要分发两个 `.sys`，且必须选对，否则 kdmapper 加载 service 镜像会往自身映像写 `MajorFunction`。

## 合并为一个镜像

`driver/unified/unified.c` 只有一个 `DriverEntry`，运行时判别入口：

```c
static BOOLEAN IsServiceDriverObject(PDRIVER_OBJECT object)
{
    if (object == NULL) return FALSE;          /* 正常 kdmapper 调用 */
    __try {
        return object->Type == IO_TYPE_DRIVER &&
               object->Size == sizeof(DRIVER_OBJECT);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return FALSE;
    }
}
```

不使用 `DriverObject == NULL` 作为 service 判据：kdmapper `-p` 传映像基址（非 NULL，但 `Type/Size` 落在 MZ/PE 字段上，不匹配）。SEH 是必须的，因为 `(NULL, NULL)` 是合法调用。

- 判别为 service：`KbFacadeInit` 建 `\\Device\\KernBridge` + `\\DosDevices\\KernBridge`，注册 IRP_MJ_DEVICE_CONTROL/CREATE/CLOSE/CLEANUP/READ/WRITE 与 `DriverUnload`，IOCTL 通道可用。
- 判别为 kdmapper：`KbFacadeInit` 不接该参数（`KbDriverEntryCommon` 按 kind 跳过），无设备、无卸载回调，只走 Section+Event 通道。
- 两条路径都只调 `KbCoreInit`（建对象 + 起线程，微秒级返回），见 `KDMAPPER-ENTRY-CONTRACT.md`。

`tools/build/build_drivers.bat` 现在只产出 `build/drivers/KernBridge.sys`。`driver/service/` 与 `driver/kdmapper/` 源码保留作历史参考，不再编译。

## 驱动字节内嵌进静态库

`tools/build/gen_embedded.py` 在构建期把两个 PE 转成 C 字节数组：

- `build/drivers/KernBridge.sys` → `embedded::DriverImage()`
- `km.exe`（自包含 iqvw64e 漏洞驱动资源）→ `embedded::LoaderImage()`

生成文件 `build/generated/embedded_images.cpp` 编进 `kernbridge_loader.lib`，头文件 `include/kernbridge/embedded.hpp` 随 SDK 安装。sha256 同时导出，供构建复现核对。

业务侧调 `kernbridge::EnsureEmbeddedDriver(kind, service_name, &report, &session)`：

1. 在 `%TEMP%` 建私有目录（唯一名），写出两个 PE 字节。
2. 构造 `DriverPackage`，复用既有 `EnsureDriver` 状态机（probe/load/verify/compensate）。
3. `EmbeddedSession` 持有临时目录，析构时删除两个文件。

为什么必须落到临时文件：kdmapper 用 `ifstream` 读镜像，service 用 `CreateService` 的 ImagePath；两条加载路径都要求磁盘文件路径，这是 Windows 加载器的接口约束，不是实现选择。业务侧不需要知道路径。

文件落盘是内嵌方案的固有可观测面；与显式路径模式相比没有增加新类型暴露，只是把路径从命令行参数移到了库内部。

## 验证

- CTest 覆盖真实 dispatch switch、命令 17–19 契约、Section 通道 Stop 和嵌入镜像契约。
- `build_consumer.bat` 验证消费者可以链接 SDK，并核对嵌入镜像摘要。
- `kblive` 同时支持嵌入镜像和显式路径两种调用方式，二者进入同一套内核原语和传输验证流程。
