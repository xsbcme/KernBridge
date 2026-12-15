# Third-party notices / 第三方声明

The MIT license in `LICENSE` applies to original KernBridge source contributed to this repository.

`LICENSE` 中的 MIT 协议适用于本仓库贡献的 KernBridge 原创源码。

The optional embedded image pipeline can consume external inputs such as a driver image or a loader executable. Those inputs may contain code, resources, or vulnerable-driver components owned by other parties. They are not automatically covered by this repository's MIT license and must be reviewed, attributed, and distributed according to their own terms.

可选的嵌入镜像流程可能读取外部驱动镜像或加载器可执行文件。这些输入可能包含其他主体拥有的代码、资源或易受攻击驱动组件，不会自动获得本仓库 MIT 协议授权，必须按照其自身条款进行审查、署名和分发。

Generated files under `build/` are ignored by Git. Before publishing a build that embeds external binaries, record the exact source, version, digest, and license of every input in the release notes.

`build/` 下的生成文件被 Git 忽略。发布包含外部二进制的构建时，请在 release notes 中记录每个输入的准确来源、版本、摘要和许可证。
