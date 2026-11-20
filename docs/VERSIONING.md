# NearHub Cast 版本和发布规则

产品完整版本为 `X.Y.Z.Build`，例如 `1.0.11.234`。前三段 `X.Y.Z` 遵循 SemVer：不兼容变更增加 X，向后兼容的新增功能或弃用增加 Y，向后兼容的修复、性能或安全更新增加 Z。第四段 Build 是构建标识，不是 SemVer 标准组成部分；四段格式本身不是标准 SemVer 表达式。正式版本和测试版本不再通过 Z 的奇偶区分。

从 `main` 手动启动 `Windows Release`，输入逻辑版本 `X.Y.Z`。流水线从 `build-counter` 分支预留 Build。构建失败后重新启动 workflow，由新任务预留下一个 Build。EXE、包名、版本声明、GitHub Release 和 Mosapi 使用相同的四段版本，Git tag 为 `vX.Y.Z.Build`。旧三段版本保留历史兼容。

流水线完成测试、打包和签名后，将 tag 指向已验证的 `main` 提交，发布 GitHub 正式 Release，并上传 Mosapi alpha。Mosapi 的 beta 和 release 提升由人工处理。GitHub 托管计算不可用时，可以启用 `self_hosted`，在 Windows 发布主机上执行相同的验证和发布步骤。

Windows 文件版本资源的每段受 16 位限制，Build 最大为 65535；到达上限前必须迁移构建身份方案，流程不会悄然回绕。Windows Installer 的 ProductVersion 只比较前三段，安装包文件名和 EXE 显示完整四段。相同 X.Y.Z 不同 Build 的替换不能依赖 MSI 第四段比较；通过相同产品版本的重大升级机制处理，必须验证升级和回滚路径。版本选择与脚本包校验始终精确比较完整四段，旧三段版本按 Build 0 排序。
