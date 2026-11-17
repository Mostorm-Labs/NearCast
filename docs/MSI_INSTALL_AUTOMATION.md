# NearCast MSI 安装自动化说明

`scripts\Install-NearCastMsi.ps1` 是面向 CI 和运维集成的 MSI 安装包装脚本。它封装了 `msiexec` 调用，负责解析绝对路径、处理可选提权、监控 MSI 安装过程、写入详细 MSI 日志、输出 JSON 结果文件，并在 MSI 退出后校验安装目录中的 `nearcast.exe` 版本。

RX 历史名称 `NearCast` 与当前名称 `NearHub Cast` 使用同一个 UpgradeCode
`C3BE0F2B-5C45-41D3-B8F0-6A5F9E2D8F6A`；显示名称变化不改变升级产品线。
Windows Installer 的版本只包含 X.Y.Z，RX EXE、安装文件名和启动回执保存完整
X.Y.Z.Build。工具按四段数字比较版本，历史三段版本按 Build 0 比较；显式选择旧版
时，安装脚本先卸载较新的 RX MSI 再安装目标版本。TX 是独立产品，不能按同名卸载项
判断为重复 RX 安装。

Tools Manager 1.5.3 在脚本子进程中优先使用 Windows PowerShell 5.1 自带模块目录，
避免继承 PowerShell 7 模块路径后无法解析 `Get-FileHash`。子进程也过滤不存在的
`LIB` 搜索目录，避免启动辅助代码编译失败；两项处理均不改用户／系统环境变量，
也不替换历史版本的配套启动脚本。

NearCast MSI 使用 WiX Firewall Extension 为安装目录中的 `nearcast.exe` 注册程序级入站 TCP 例外。规则分别作用于 Domain 和 Private 网络配置文件，以覆盖 UxPlay 动态分配的 AirPlay 服务端口；默认不开放 Public 网络。防火墙例外与 `nearcast.exe` 文件组件同生命周期，卸载 NearCast 时由 MSI 移除。

NearCast MSI 不创建 Bonjour 或 UDP 5353 防火墙规则。Bonjour service、`mDNSResponder.exe` 和对应的 mDNS 防火墙例外由随包提供的 `Bonjour64.msi` 负责，NearCast 只安装、检查并使用该依赖，避免两个安装器重复管理同一条第三方规则。

## 每台机器的 Endpoint 身份（OOBE / 部署）

MSI **不会**生成、删除或轮换 NearCast 的机器身份。这样从 golden image
克隆出的计算机不会意外共享同一个 Endpoint。安装后的普通最终机器必须在
OOBE 或部署流程中，以管理员身份显式运行一次 script-tools 包中的：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\Provision-NearCastInstallationIdentity.ps1 `
  -Action Provision
```

该命令在 `%ProgramData%\Mostorm Labs\NearCast\identity\installation-identity.json`
创建 UUID，并派生 `app:com.mostormlabs.nearcast:<UUID>`。它可安全地被并发
部署调用：只有一个 create-new/原子发布者获胜，其它调用会读取获胜者。
正常启动绝不会补建缺失文件。缺失身份时 NearCast 会继续使用 legacy endpoint
行为，因此现有机器只安装/启动即可继续工作；只有完成 Provision 后才启用稳定的
多设备安装实例 endpoint。损坏、截断、不一致或安全属性不合规的现有身份文件仍会
fail-closed，避免静默使用不可信身份。MSI 升级同样保留该文件。

只有专用 `identity` 子目录会被设置为受保护的产品 ACL：`SYSTEM` 和
`Administrators` 可维护它，而普通已认证桌面用户仅有读取/执行权限，因此正常
启动可以读取身份但不能创建、修改或删除它。现有 `%ProgramData%\Mostorm Labs`
及 `%ProgramData%\Mostorm Labs\NearCast` 中的其它产品数据不会被重新设置 ACL。

开发者可在一次性、已提权的 Windows 测试机上运行真实 ACL 集成检查（测试仅在
`%ProgramData%` 下创建随机临时子目录，不会触碰 NearCast 的生产身份）：

```powershell
$env:NEARCAST_IDENTITY_INTEGRATION = '1'
ctest --test-dir build -C Release -R '^InstallationIdentityTest$' --output-on-failure
```

未设置该环境变量或未提权时，该测试会输出明确的 `SKIP` 消息；常规 CTest 不会
写入 `%ProgramData%`。

构建 golden image 时，安装 NearCast 后不要运行 `Provision`。在封装前，如需
清理之前的测试身份，必须显式确认破坏性操作：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\Provision-NearCastInstallationIdentity.ps1 `
  -Action SealGoldenImage -Confirm
```

这会移除身份 JSON 并留下 unprovisioned marker。`Reprovision` 也会轮换
Endpoint，且同样要求 `-Confirm`；它仅适用于有意恢复机器身份的管理员维护，
不是损坏身份的自动恢复路径。

这份脚本只放在源码仓库中，当前不随 NearCast 发布主包一起分发。

## CI 调用

CI 环境建议在已经提权的 PowerShell 会话中执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\Install-NearCastMsi.ps1 `
  -MsiPath .\dist\remote-v0.1.43\NearCast-0.1.43-windows-x64.msi `
  -LogPath .\dist\remote-v0.1.43\nearcast-upgrade.log `
  -ResultPath .\dist\remote-v0.1.43\nearcast-upgrade.result.json `
  -ExpectedVersion v0.1.43 `
  -JsonOnly
```

CI 不应只根据 `msiexec` 返回 `0` 判断安装成功。业务成功条件应以 JSON 结果中的 `success: true` 为准，因为脚本还会额外检查安装后的 `nearcast.exe` 版本是否符合预期。

如果要安装本地已经下载好的 MSI，可以直接传 `-MsiPath`：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\Install-NearCastMsi.ps1 `
  -MsiPath .\NearCast-0.1.51-windows-x64.msi
```

如果 MSI 文件名符合 `NearCast-<version>-windows-x64.msi`，脚本会自动从文件名推断目标版本；也可以显式传 `-ExpectedVersion v0.1.51`。

发布页会额外提供 `NearCast-<version>-script-tools.zip`。它是独立脚本工具包，不会被放进 NearCast 主程序安装目录。使用时把它解压到下载目录、运维工具目录或其它工作目录，不要解压到 `C:\Program Files\NearCast`。工具包采用平铺结构，根目录直接包含安装、启动、停止 bat，PowerShell helper、使用说明，以及 `NearCast ControlPlane WS Debugger.exe`。

工具包里的 `Install-NearCast.bat` 封装了常用安装操作：

```bat
Install-NearCast.bat -local .\NearCast-0.1.51-windows-x64.msi
Install-NearCast.bat -list
Install-NearCast.bat -latest
Install-NearCast.bat -version 0.1.51
```

其中 `-local` 安装指定的本地 MSI 文件，`-list` 查询线上版本列表，`-latest` 下载并安装线上最新版本，`-version` 下载并安装线上指定版本。`-list` 默认查询 10 条，可追加 `-ListLimit 20` 调整数量。

`-latest` 和 `-version` 会把下载的 MSI、安装日志和 result JSON 写到当前工作目录；`-local` 会安装传入路径对应的 MSI，并默认把 `nearcast-upgrade.log` 和 `nearcast-upgrade.result.json` 写到当前工作目录。因此建议先进入一个普通工作目录再运行 bat，例如：

```bat
cd /d C:\NearCastUpgrade
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi
Install-NearCast.bat -list
Install-NearCast.bat -version 0.1.52
```

如果当前已安装的 NearCast 版本高于目标版本，脚本会先通过 MSI ProductCode 静默卸载当前版本，再安装目标 MSI。这个逻辑同时适用于 `-local`、`-latest` 和 `-version`，可用于把高版本回退到指定旧版本。

同一个 script-tools 包也包含现场运行和调试入口：

```bat
Run-NearCast.bat -r
Run-NearCast.bat -d
Stop-NearCast.bat
"NearCast ControlPlane WS Debugger.exe"
```

`Run-NearCast.bat` 默认启动 `C:\Program Files\NearCast\nearcast.exe`，也可以通过 `-path <目录|nearcast.exe>` 指向 release/debug 目录；`Stop-NearCast.bat` 用于强制结束所有 `nearcast.exe` 进程；ControlPlane debugger 默认连接 `ws://127.0.0.1:7020/`。

## 运维交互提权

如果是在有桌面的交互式运维环境中执行，可以添加 `-Elevate` 让脚本通过 UAC 请求管理员权限：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\Install-NearCastMsi.ps1 `
  -MsiPath .\NearCast-0.1.43-windows-x64.msi `
  -ExpectedVersion v0.1.43 `
  -Elevate
```

如果用户取消 UAC 授权，脚本会以退出码 `740` 结束，并在 JSON 中返回 `UserCancelledOrElevationFailed`。

## 提权和窗口行为

`-Elevate` 适合人工运维场景，不适合无人值守的 CI 或上位机自动化集成。

当脚本在非管理员 PowerShell 中使用 `-Elevate` 时，Windows 会通过 UAC 启动一个新的 elevated PowerShell 进程。这个过程中可能出现 UAC 授权窗口，也可能短暂出现新的 PowerShell 窗口。这是 Windows 提权模型的正常行为，脚本不能在普通权限进程内静默绕过。

如果上位机或服务代码中调用该脚本，推荐调用方进程本身已经以管理员权限运行，然后不要传 `-Elevate`。这种模式下脚本会在当前进程链路中执行，内部启动的 `msiexec` 使用隐藏窗口，调用方可以通过 stdout、`-ResultPath` 和退出码接收结果。

安装前脚本会直接强制结束所有 `nearcast.exe` 进程，并等待进程稳定消失后再启动 `msiexec`。这是为了避免 HID 投屏中窗口关闭后又被会话状态拉起，导致 MSI 无法替换文件。需要保留旧行为时可传 `-SkipCloseNearCast`。`scripts\Install-LatestNearCast.ps1` 拉取 mosapi/GitHub 包后也使用同一套安装前关闭逻辑。

安装前如果检测到已安装版本高于目标版本，脚本会把降级预卸载结果写入 JSON 的 `preInstallDowngrade` 字段。预卸载失败时不会继续安装，`reason` 为 `DowngradeUninstallFailed`。

推荐的自动化模型：

```text
上位机/服务进程已具备管理员权限
  -> powershell.exe -NoProfile -ExecutionPolicy Bypass -File Install-NearCastMsi.ps1 ... -JsonOnly
  -> 读取 stdout JSON / result.json / exit code
```

不推荐的自动化模型：

```text
普通权限进程
  -> Install-NearCastMsi.ps1 -Elevate
  -> 依赖交互式 UAC
```

如果从 C#、C++、Node.js 等代码中调用，请使用隐藏窗口和输出重定向，例如等价于 `CreateNoWindow=true`、`UseShellExecute=false`、重定向 stdout/stderr。不要在服务进程中依赖 `-Elevate`，因为 Windows 服务通常运行在 Session 0，无法可靠完成交互式 UAC。

## 退出码

- `0`：安装成功，并且安装后的 `nearcast.exe` 通过版本校验。
- `2`：MSI 返回成功或需要重启，但安装后版本校验失败。
- `3`：参数错误，例如 MSI 路径不存在。
- `5`：安装前无法结束正在运行的 `nearcast.exe`。
- `6`：降级安装前静默卸载已安装高版本失败。
- `740`：需要提权、权限不足、UAC 被取消或提权失败。
- 其它非零值：优先保留原始 `msiexec` 退出码。
- `3010`：MSI 表示需要重启；只有版本校验也通过时才按成功处理，JSON 中会设置 `rebootRequired: true`。

## JSON 结果字段

上位机或 CI 重点读取这些字段：

- `success`：最终业务成功标记。
- `reason`：归一化原因，例如 `Success`、`ElevationRequired`、`NearCastExeWasNotReplaced`、`InstallCompletedButValidationFailed`、`MsiExecFailed`。
- `msiexecExitCode`：原始 Windows Installer 进程退出码。
- `preInstallDowngrade`：降级安装前是否检测到高版本、是否执行预卸载、卸载日志路径和卸载退出码。
- `logSummary.nearcastFileDecision`：MSI 对主程序文件的处理决策，例如 `To be installed; Won't patch; No existing file`。
- `installedExe.productVersion` / `installedExe.fileVersion`：安装后 `nearcast.exe` 的 Windows 版本资源。
- `validation.versionMatched`：安装后的 `nearcast.exe` 是否匹配 `-ExpectedVersion`，或者是否匹配安装日志中解析出的 MSI 产品版本。

## 常见失败原因

- `ElevationRequired`：当前 PowerShell 不是管理员，且没有传入 `-Elevate`。
- `UserCancelledOrElevationFailed`：请求 UAC 提权时被用户取消，或系统拒绝提权。
- `NearCastExeWasNotReplaced`：MSI 日志显示主程序没有被覆盖，需要查看 `logSummary.nearcastFileDecision`。
- `DowngradeUninstallFailed`：目标版本低于当前已安装版本，但安装前静默卸载当前版本失败，需要查看 `preInstallDowngrade.uninstallAttempts` 中的退出码和卸载日志。
- `InstallCompletedButValidationFailed`：MSI 流程成功，但安装目录中的 `nearcast.exe` 版本不符合预期。
- `AnotherInstallInProgress`：系统中已有其它 Windows Installer 安装任务正在运行。

## 推荐判断逻辑

上位机推荐按以下顺序判断：

1. 读取脚本退出码；非 `0` 时进入失败处理。
2. 解析 `-ResultPath` 指向的 JSON 文件，或者直接解析脚本 stdout。
3. 只有 `success` 为 `true` 才认为安装业务成功。
4. 失败时展示 `reason`、`error`、`msiexecExitCode` 和 `logSummary.failureLines`。
