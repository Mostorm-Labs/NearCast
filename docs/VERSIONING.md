# NearHub Cast 版本和发布规则

产品完整版本为 `X.Y.Z.Build`，例如 `1.0.11.234`。前三段 `X.Y.Z` 遵循 SemVer：不兼容变更增加 X，向后兼容的新增功能或弃用增加 Y，向后兼容的修复、性能或安全更新增加 Z。第四段 Build 是构建标识，不是 SemVer 标准组成部分；四段格式本身不是标准 SemVer 表达式。正式版本和测试版本不再通过 Z 的奇偶区分。

仓库根目录 `build-version.json` 记录 `logicalVersion` 和最后分配的 `build`，TX 与 RX 各自独立。每次 `cmake --build <目录> --config Release --target nearcast` 在应用编译前读取、加一、原子写回；仅配置、测试或工具目标不计数。失败的构建保留编号，修改逻辑版本也不归零。默认从已发布 `1.0.12.154` 之后继续计数。

CMake 先生成当前版本供测试／配置读取，应用目标通过 `nearcast_build_version` 有序更新版本头、RC 和构建目录 `generated/build-version.json`。重复构建即使源码没有变化，也分配新编号并刷新 EXE 版本。`-DNEARCAST_BUILD_VERSION=X.Y.Z.Build` 只用于同一批产物复用已经预留的编号，必须与计数文件完全一致，不再递增。打包以实际 EXE 文件版本为准，指定版本不匹配时拒绝打包。

文件缺失、损坏、计数越界或预留编号不匹配会中止，不能回退为 git describe／0。计数文件随源码保存；不同机器／工作树拥有不同本地副本，构建前应同步计数，合并时保留较大次数。同一批跨机器构建先分配一次文件并复制，再使用精确预留版本；独立本地计数不是全局分布式唯一编号。

`Windows Release` 正式发布从 main 手动启动，输入逻辑版本。开发发布选择 `codex-develop` 的 workflow，开启 `development` 并填写分支和完整源码 SHA。可信 CI 在独立 `build-counter` 元数据分支保存相同文件，并用普通快进 push 原子预留次数；冲突时重新读取并递增，不使用 GitHub run_number，不改源码分支。预留成功即消费编号。正式／开发发布复用该文件，禁止同一次 run 重传既有资产。普通 PR 构建只在临时 checkout 递增，不写计数分支。包的源码清洁检查仅允许与 EXE 匹配的计数元数据变化，产品源码和子模块仍必须精确匹配验证提交。

同一批构建的 EXE 版本、包文件名、版本声明、GitHub tag/release 和 Mosapi 版本一致，tag 为 `vX.Y.Z.Build`。发布流程先完成测试和打包，再将 tag 指向验证的 main 提交，发布 GitHub 正式 Release，上传 Mosapi alpha；Mosapi 的 beta/release 提升由人工处理。旧三段版本保留历史兼容。本规则修改本身不执行发布或创建远端计数分支。

`Windows Release` 默认在 GitHub 托管 runner 编译和测试。启用 `self_hosted` 可在配置的 Windows 发布主机运行。ZIP 和校验文件暂存为保留一天的 Actions artifact。`windows-sign-release.yml` 使用 `nearcast-windows-signing` Runner group，签名和 MSI 工具来自 workflow 固定的 main 提交。它对主程序及工具 EXE 签名并重建三份 ZIP，再用已签名的程序生成并签名 MSI。签名必须匹配主机的 `cer.cer` 且具有有效时间戳。GitHub 发布前会核对八个资产的 SHA-256，Mosapi 上传后会下载四个公开资产，与 GitHub 上的文件比对。

Runner group 需要允许 `Mostorm-Labs/NearCast` 使用 `Mostorm-Labs/NearCast/.github/workflows/windows-sign-release.yml@refs/heads/main`。签名 runner 使用 `self-hosted`、`Windows`、`X64` 标签，运行账号需能访问签名令牌和时间戳服务。签名工具默认从 runner 安装目录下的 `signingtool` 读取，也可以通过 Actions Variable `WINDOWS_SIGNING_TOOL_DIR` 指定路径。`MOSAPI_TOKEN` 沿用仓库的 Actions Secret。

Windows 文件版本资源的每段受 16 位限制，Build 最大为 65535；到达上限前必须迁移构建身份方案，流程不会悄然回绕。Windows Installer 的 ProductVersion 只比较前三段，安装包文件名和 EXE 显示完整四段。相同 X.Y.Z 不同 Build 的替换不能依赖 MSI 第四段比较；通过相同产品版本的重大升级机制处理，必须验证升级和回滚路径。版本选择与脚本包校验始终精确比较完整四段，旧三段版本按 Build 0 排序。

## 分支测试版与 Mosapi 补传

显式授权的分支测试版保留 GitHub prerelease 标记，并上传 Mosapi alpha；
不要求合并 main。安装器、校验文件及相同版本的 script-tools 一起上传。

已经通过 Windows Release 全量验证并发布到 GitHub 的版本，可以通过同一工作流
的 existing_tag 输入补传 Mosapi alpha。补传不重新编译、不递增构建计数、不创建
或移动标签。上传前核对标签提交的成功发布记录、四个精确资产及其 SHA-256，
已经存在的相同版本会下载核验四个公开资产，完全一致时跳过重复上传；
缺少资产、渠道或内容不一致时停止。管理 token 仅供 Actions 使用。

## 从已验证的签名前产物恢复

自托管签名机按 GitHub Actions 的产物 ID 下载区间，并在解包前核对整包 SHA-256。GitHub API 沿用 runner 的代理设置，Azure Blob 的产物传输走 HTTPS 直连。自托管发布下载已签名产物时也使用相同的校验。

如果 codex-develop 的原构建、回归和产物上传都成功，但签名尚未完成，可在 main 的 Windows Release 工作流填写 resume_unsigned_run、原逻辑版本及 codex-develop 的完整源码 SHA。此入口核对原运行、分支头、未过期产物和版本标签。通过验证后沿用原构建号，签名发布仍使用原源码和同一批字节。原产物过期时，启动常规发布并预留新构建号。签名已完成而发布失败时，可在原工作流中续跑发布任务。
