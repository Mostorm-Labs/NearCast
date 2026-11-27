# NearHub Cast 版本和发布规则

产品完整版本为 `X.Y.Z.Build`，例如 `1.0.11.234`。前三段 `X.Y.Z` 遵循 SemVer：不兼容变更增加 X，向后兼容的新增功能或弃用增加 Y，向后兼容的修复、性能或安全更新增加 Z。第四段 Build 是构建标识，不是 SemVer 标准组成部分；四段格式本身不是标准 SemVer 表达式。正式版本和测试版本不再通过 Z 的奇偶区分。

仓库根目录 `build-version.json` 记录 `logicalVersion` 和最后分配的 `build`，TX 与 RX 各自独立。每次 `cmake --build <目录> --config Release --target nearcast` 在应用编译前读取、加一、原子写回；仅配置、测试或工具目标不计数。失败的构建保留编号，修改逻辑版本也不归零。默认从已发布 `1.0.12.154` 之后继续计数。

CMake 先生成当前版本供测试／配置读取，应用目标通过 `nearcast_build_version` 有序更新版本头、RC 和构建目录 `generated/build-version.json`。重复构建即使源码没有变化，也分配新编号并刷新 EXE 版本。`-DNEARCAST_BUILD_VERSION=X.Y.Z.Build` 只用于同一批产物复用已经预留的编号，必须与计数文件完全一致，不再递增。打包以实际 EXE 文件版本为准，指定版本不匹配时拒绝打包。

文件缺失、损坏、计数越界或预留编号不匹配会中止，不能回退为 git describe／0。计数文件随源码保存；不同机器／工作树拥有不同本地副本，构建前应同步计数，合并时保留较大次数。同一批跨机器构建先分配一次文件并复制，再使用精确预留版本；独立本地计数不是全局分布式唯一编号。

同批 Windows Debugger 在编译时读取这个计数文件，将完整版本嵌入 EXE 并在页头显示。先构建 RX 分配编号，再在同一份源码中构建 Debugger。Debugger 构建只读取编号。发布打包前校验 Debugger EXE 的四段数字版本与已预留的 RX 版本一致。

`Windows Release` 正式发布从 main 手动启动，输入逻辑版本。开发发布从 `codex-develop` 启动，默认选取该工作流提交作为源码。协议绑定检查先于版本号分配。可信 CI 在独立 `build-counter` 元数据分支保存相同文件，并用普通快进 push 原子预留次数；冲突时重新读取并递增，不使用 GitHub run_number，不改源码分支。预留成功即消费编号。正式／开发发布复用该文件，已发布标签和资产保持不可变。普通 PR 构建只在临时 checkout 递增，不写计数分支。包的源码清洁检查仅允许与 EXE 匹配的计数元数据变化，产品源码和子模块仍必须精确匹配验证提交。

同一批构建的 EXE 版本、包文件名、版本声明、GitHub tag/release 和 Mosapi 版本一致，tag 为 `vX.Y.Z.Build`。发布流程先完成测试和打包，再将 tag 指向验证的 main 提交，发布 GitHub 正式 Release，上传 Mosapi alpha；Mosapi 的 beta/release 提升由人工处理。旧三段版本保留历史兼容。本规则修改本身不执行发布或创建远端计数分支。

`main` 的 GitHub Release 首次公开后，CI 使用 `WECOM_ROBOTS_KEY` 发送版本、Windows 安装包、便携包及 Debugger 工具包的下载地址。更新说明比较 GitHub 上上一正式 RX Release 和本次标签的提交。提交可用 `Release-Note: <面向用户的摘要>` 表达实际改动，CI 也会从普通提交标题提取说明并清理 PR 引用。企微返回 `errcode=0` 时记录发送成功，其他响应由通知步骤记录失败。续传仅在本次将草稿转为正式 Release 时触发通知。Mosapi 的 Release 渠道另有自己的通知。

`Windows Release` 默认在自托管 Windows 签名机编译、测试、签名和发布。显式设置 `self_hosted=false` 时，托管构建的 ZIP 和校验文件通过保留一天的 Actions artifact 交给签名机。`windows-sign-release.yml` 使用 `windows-build-signing` Runner group，签名和 MSI 工具来自 workflow 固定的 main 提交。它对主程序及工具 EXE 签名，再用已签名的程序生成并签名 MSI。签名必须匹配主机的 `cer.cer` 且具有有效时间戳。发布阶段拆分签名工具，独立发布 `NearCast-Tools-vX.Y.Z.Build-windows-x64.zip`，Launcher 继续使用原名的 script-tools ZIP。GitHub 发布核对四份 ZIP、MSI 及其五份 SHA-256 文件。Mosapi 继续使用 MSI 与 script-tools 的四个资产并核对下载字节。

Runner group 需要允许 `Mostorm-Labs/NearCast` 使用 `Mostorm-Labs/NearCast/.github/workflows/windows-sign-release.yml@refs/heads/main`。签名 Runner 使用 `self-hosted`、`Windows`、`X64`、`build` 标签，运行账号需能访问签名令牌和时间戳服务。独立签名工作流使用本机 `C:\DevTools\AutoSigning`。`MOSAPI_TOKEN` 沿用仓库的 Actions Secret。

签名任务优先使用签名账号可见的 x64 .NET 8 SDK、WiX 4.0.5 和对应版本的 Util、Firewall 扩展。工作流在系统安装目录、签名账号的工具路径及 `%LOCALAPPDATA%\NearCastReleaseCI\SigningTools` 中查找。缺少 SDK 或 WiX 时安装到此持久目录，缺少的 WiX 扩展由 WiX 安装到签名账号的扩展缓存。签名步骤单独指定 .NET SDK 根目录，PowerShell 7 使用运行器配置的 Runtime。

Windows 文件版本资源的每段受 16 位限制，Build 最大为 65535；到达上限前必须迁移构建身份方案，流程不会悄然回绕。Windows Installer 的 ProductVersion 只比较前三段，安装包文件名和 EXE 显示完整四段。相同 X.Y.Z 不同 Build 的替换不能依赖 MSI 第四段比较；通过相同产品版本的重大升级机制处理，必须验证升级和回滚路径。版本选择与脚本包校验始终精确比较完整四段，旧三段版本按 Build 0 排序。

从 codex-develop 的当前提交启动自托管开发发布时，构建、验证、签名、生成 MSI 和发布都在签名机的同一个任务中完成。构建包在本机交给固定版本的签名工具，GitHub Release 和 Mosapi 使用同一份已签名的本地文件。GitHub 按发布标签记录的 SHA-256 核对上传结果，Mosapi 发布后核对四个公开文件。此路径也适用于从 main 启动的自托管正式发布。

## 签名后续传

同机任务在签名后将完整包和哈希清单归档到签名机的
`%LOCALAPPDATA%\NearCastReleaseCI\signed-releases\<tag>`。如果发布中断，
从原分支提交 `resume_signed_tag` 可复用该批文件和版本号。续传使用原签名任务的
GitHub 清单摘要核对本地包，跳过草稿中摘要相同的文件，再发布和验证两个平台。
两处发布都通过后清理本地归档。

## 分支测试版与 Mosapi 补传

显式授权的分支测试版保留 GitHub prerelease 标记，并上传 Mosapi alpha；
不要求合并 main。安装器、校验文件及相同版本的 script-tools 一起上传。

已经通过 Windows Release 全量验证并发布到 GitHub 的版本，可以通过同一工作流
的 existing_tag 输入补传 Mosapi alpha。补传不重新编译、不递增构建计数、不创建
或移动标签。上传前核对标签提交的成功发布记录、四个精确资产及其 SHA-256，
已经存在的相同版本会下载核验四个公开资产，完全一致时跳过重复上传；
缺少资产、渠道或内容不一致时停止。管理 token 仅供 Actions 使用。

## 本机 Runner 构建与签名

`main` 和 `codex-develop` 的常规 Windows 发布使用 `windows-build-signing`。
独立签名工作流 `windows-sign-release.yml` 同样使用该组。
RX 使用 `windows-ci-01`，具备 `self-hosted`、`Windows`、`X64` 和 `build` 标签。
该 Runner 按 Windows 服务运行，使用 `C:\DevTools\AutoSigning` 签名。
主机使用专用普通用户 `NearCastRxUi` 的 Windows 登录会话运行 CTest。Runner 按实际源码提交、
Actions 运行编号和可执行文件 SHA-256 核对这批测试结果，通过后继续打包和签名。
执行测试期间需保持该用户的桌面会话可用。

在 `main` 或 `codex-develop` 当前分支头手动运行 `Windows Release`，选择
`runner_target=windows-ci-01`，并设 `publish=false` 可生成并保留
已签名的安装包、ZIP、SHA-256 和发布说明。此模式使用常规 `build-counter` 预留编号。
仓库变量 `WINDOWS_RELEASE_RUNNER_TARGET` 将默认目标定向到 `windows-ci-01`。
旧签名机流程使用 `legacy`，指定开发侧分支的发版也走该流程。

新主机的正式发布需要续传时，输入 `resume_signed_tag` 和原始 `resume_run_id`。
工作流按原签名任务分配 Runner，随后校验签名归档的来源和摘要。
