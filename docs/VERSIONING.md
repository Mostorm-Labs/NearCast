# NearHub Cast 版本和发布规则

产品完整版本为 `X.Y.Z.Build`，例如 `1.0.11.234`。前三段 `X.Y.Z` 遵循 SemVer：不兼容变更增加 X，向后兼容的新增功能或弃用增加 Y，向后兼容的修复、性能或安全更新增加 Z。第四段 Build 是构建标识，不是 SemVer 标准组成部分；四段格式本身不是标准 SemVer 表达式。正式版本和测试版本不再通过 Z 的奇偶区分。

`Windows Release` workflow 从 main 手动启动，输入逻辑版本 `X.Y.Z`，流水线自动使用该 workflow 的 GitHub Actions `run_number` 生成 Build。不同 workflow 的 `run_number` 各自计数；失败或重建时必须发起新的 workflow run，不可重跑同一个 run（GitHub 重跑保留 run_number）。同一次构建的 EXE 版本、包文件名、版本声明、GitHub tag/release 和 Mosapi 版本一致，tag 为 `vX.Y.Z.Build`。发布流程先完成测试和打包，再将 tag 指向验证的 main 提交，发布 GitHub 正式 Release，上传 Mosapi alpha；Mosapi 的 beta/release 提升由人工处理。旧三段版本保留历史兼容。

Windows 文件版本资源的每段受 16 位限制，Build 最大为 65535；到达上限前必须迁移构建身份方案，流程不会悄然回绕。Windows Installer 的 ProductVersion 只比较前三段，安装包文件名和 EXE 显示完整四段。相同 X.Y.Z 不同 Build 的替换不能依赖 MSI 第四段比较；通过相同产品版本的重大升级机制处理，必须验证升级和回滚路径。版本选择与脚本包校验始终精确比较完整四段，旧三段版本按 Build 0 排序。
