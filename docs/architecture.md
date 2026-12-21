# Architecture

![KernBridge system architecture](assets/diagrams/system-architecture.en.svg)

## Targets and dependencies

The public client reaches the same WDM core through either the Service/IOCTL path or the kdmapper/Section path. Both paths use the same fixed wire protocol, validation rules, dispatch boundary, and primitive implementation.

The shared header contains only fixed-width wire data. It does not include Windows kernel headers, C++ standard-library types, pointers, handles, or compiler-dependent bitfields. Both loading paths reach the same command validator and primitive implementation.

### Public client API

Applications include include/kernbridge/client.hpp. The public class uses a private implementation object, so Win32 handles and DeviceIoControl details stay in client/. Keep application adapters above this facade and keep application-specific business logic outside KernBridge.

The facade exposes connection lifecycle, version negotiation, memory, process, thread, discovery, and stop operations through typed methods. The current typed query surface includes `ProcessIdentity`, paged `RegionEnum`, and `ThreadInfo`; unrestricted kernel access remains available through `KernelRead`, `KernelWrite`, and `CallKernel`, gated by the corresponding capability bits. `ReadMemory` is the unified arbitrary reader: it resolves the PID straight to an `EPROCESS` reference, reads user-half addresses with `MmCopyVirtualMemory` without a handle or protection-level filter, reads upper-half kernel addresses through `KbValidateVa()` and `MmCopyMemory`, and chunks caller buffers larger than one data region. Write, allocation, protection, and thread creation remain user-VA-only. Adding a primitive requires its own request/response contract, input limits, error behavior, and tests. All wire structs stay fixed-width; no user pointer is dereferenced by the kernel. `KbSafeReadField()` reads process fields through `MmCopyMemory`. SEH is only the second line of defense for check-to-use races.

The SDK also exposes `RegisterValidCallTargets`, a user-mode wrapper around the documented Windows CFG API. It registers 16-byte-aligned offsets in an executable region and deliberately stays outside the driver protocol; CFG bitmap and page-table state remain owned by Windows.

### driver/ and kernel/

The WDM driver entry detects the Service/IOCTL and kdmapper invocation shape. The Service path creates the device and IOCTL handlers; the kdmapper path creates the Section/Event channel. Both paths call the same kernel core, request validator, primitive implementations, and stop lifecycle. Keep request validation at the dispatch boundary; split future approved operations into focused modules with narrow interfaces instead of growing one large switch.

### include/kernbridge/

protocol.h is the C-compatible wire ABI; client.hpp is the C++ application facade. Increment the protocol version when an existing field changes meaning or layout. Use fixed-width request/response structures and never pass user pointers for the kernel to dereference.

## Selective reference use

The D7M source is useful as a catalog of responsibilities: protocol definitions, command dispatch, per-operation code, transport object lifecycle, and cleanup. KernBridge keeps those responsibilities in separate targets/files so that a protocol change, client change, or driver lifecycle change can be reviewed independently.

The current architecture supports both Service/IOCTL and kdmapper/Section operation. They share one WDM core, one fixed wire protocol, and one typed user-mode facade. The repository includes the loader facades and the shared load state machine; deployment still owns signing, policy, and the choice of an approved mapping tool or external loader image.

## Security and concurrency

- The Service device applies an ACL limited to LocalSystem and built-in Administrators.
- The IOCTL transport uses the driver's buffered system buffer; the Section transport uses a named shared section and events.
- Input and output sizes are checked before accessing buffers.
- The Section worker serializes requests; IOCTL dispatch reaches the same core through the Service device path.
- Commands 17–19 deliberately expose absolute-address and generic-call primitives; commands 20–22 add typed process, region, and thread queries. Keep all extensions additive, bounds-checked, and validated before any kernel access. Unrestricted commands run in the current kernel address space; target-process queries carry an explicit PID.
- Invalid addresses never propagate to callers as responsibility: write-side typed commands use `KbIsUserVa()`, the read path splits canonical user/kernel halves, `KbValidateVa()` enforces effective RW/NX at every paging level and rejects non-canonical ranges, field reads use `KbSafeReadField()`, and `KbCoreDispatch()` rejects NULL data views with a written-back status. SEH covers only check-to-use races.
- A future operation must state its authorization model, bounds, failure behavior, and concurrency semantics before code is added.

Process, memory, and thread operations are part of the current product surface. They remain security-sensitive, bounded, typed operations governed by the protocol, driver ACL, target OS policy, and the deployment environment.
## Reuse as a static library

On Windows, CMake builds KernBridge::Client as a static library and KernBridge::Protocol as an interface target. Consumer applications include the public facade and link KernBridge::Client; Win32 handles and IOCTL details remain in the library implementation.

This is a good fit when consumers use a compatible MSVC toolchain and should ship one executable. A DLL becomes useful when consumers need to update the client implementation independently or need a stable C ABI across toolchains. Keep the driver binary separate in either case: user-mode applications link the client SDK, while the kernel driver is built and deployed as its own artifact.

The SDK surface includes typed process, memory, and thread primitives in addition to connect, version, ping, discovery, and lifecycle operations. The installed package exposes both transport backends and both loader facades; live loading still requires the deployment environment to provide an approved driver loading path and any required external image inputs.
