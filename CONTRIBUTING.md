# Contributing / 贡献指南

## Before opening a change / 提交修改前

- Read [docs/WORK-SCOPE.md](docs/WORK-SCOPE.md) and [docs/TEST-COVERAGE.md](docs/TEST-COVERAGE.md).
- Keep the two load paths aligned: Service/IOCTL and kdmapper/Section must use the same protocol semantics.
- Prefer typed APIs and bounded wire fields. Do not add a generic kernel-call escape hatch.
- Do not commit generated `.sys`, `.pdb`, `km.exe`, or embedded byte arrays.

- 先阅读范围和测试覆盖文档。
- 保持两条加载链路语义一致：Service/IOCTL 与 kdmapper/Section 共用同一协议。
- 优先使用类型化 API 和有界 wire 字段，不要增加通用 kernel-call 逃生口。
- 不要提交生成的 `.sys`、`.pdb`、`km.exe` 或嵌入字节数组。

## Validation / 验证

```powershell
cmake -S . -B build\contrib -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DBUILD_TESTING=ON -DKB_BUILD_TESTS=ON -DKB_BUILD_TOOLS=ON `
  -DKB_REQUIRE_EMBEDDED_IMAGES=OFF -DCMAKE_CXX_COMPILER=cl.exe
cmake --build build\contrib
ctest --test-dir build\contrib --output-on-failure
```

For changes to the real driver or loader, record the live E2E command, Windows build, WDK version, and whether the run used Service/IOCTL or kdmapper/Section.

修改真实驱动或加载器时，请记录实机 E2E 命令、Windows 版本、WDK 版本，以及本次运行使用的是 Service/IOCTL 还是 kdmapper/Section。

## Pull requests / Pull Request

Describe the behavior change, the affected layer, the validation result, and any live-only limitation. Keep commits focused and avoid mixing generated artifacts with source changes.

请说明行为变化、影响层级、验证结果和只能实机验证的限制。保持提交聚焦，不要把生成产物混入源码改动。
