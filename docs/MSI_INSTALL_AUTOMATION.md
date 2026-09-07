# NearCast MSI 安装自动化说明

`scripts\Install-NearCastMsi.ps1` 是面向 CI 和运维集成的 MSI 安装包装脚本。它封装了 `msiexec` 调用，负责解析绝对路径、处理可选提权、监控 MSI 安装过程、写入详细 MSI 日志、输出 JSON 结果文件，并在 MSI 退出后校验安装目录中的 `nearcast.exe` 版本。

NearCast MSI 使用 WiX Firewall Extension 为安装目录中的 `nearcast.exe` 注册程序级入站 TCP 例外。规则分别作用于 Domain 和 Private 网络配置文件，以覆盖 UxPlay 动态分配的 AirPlay 服务端口；默认不开放 Public 网络。防火墙例外与 `nearcast.exe` 文件组件同生命周期，卸载 NearCast 时由 MSI 移除。

NearCast MSI 不创建 Bonjour 或 UDP 5353 防火墙规则。Bonjour service、`mDNSResponder.exe` 和对应的 mDNS 防火墙例外由随包提供的 `Bonjour64.msi` 负责，NearCast 只安装、检查并使用该依赖，避免两个安装器重复管理同一条第三方规则。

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
