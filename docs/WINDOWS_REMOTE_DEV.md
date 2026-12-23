# Windows 大屏远程开发

公共环境、工作区、锁、部署和清理由 [axfoundation](https://github.com/Mostorm-Labs/axfoundation/issues/3) 提供。NearCast 使用本检出的 [axfoundation.lock.json](../scripts/remote-dev/axfoundation.lock.json)，并提供收发端 CMake 构建入口、运行包清单和投屏守卫。接入任务见 [NearCast #211](https://github.com/Mostorm-Labs/NearCast/issues/211)。

当前固定的是 [axfoundation PR #4](https://github.com/Mostorm-Labs/axfoundation/pull/4) 的 `0.1.0` 候选包。发起端用锁中的提交和上游打包工具复现 ZIP，并核对锁定的 SHA-256。正式发布由上游跟踪。

## 首次连接

从发起端的 NearCast 检出运行以下命令。Windows 可用 PowerShell，macOS 使用 `pwsh`。发起端需要 Git、已授权读取 axfoundation 私有仓库的 `gh`、Python 3.9 以上和 OpenSSH。提前通过可信渠道核对 SSH 主机密钥，并在 SSH 配置中登记本例的 `screen-dev` 主机别名、端口和目标账号。可用 `-SshConfig` 指定该配置文件。

```powershell
./scripts/remote-dev/Initialize-NearCastDevHost.ps1 -SshHost screen-dev `
    -ExpectedComputerName SCREEN-DEV -ExpectedAccount 'SCREEN-DEV\developer'
```

此命令核对主机、账号、可用空间和现有进程，在发起端获取锁定的 Git 提交，经 SFTP 发送工具，并在 Windows 上校验传输的 SHA-256 后运行上游 bootstrap。设备优先沿用已登记根目录，首次默认 `C:\Dev`。首次使用其他盘符可传 `-Root 'D:\ScreenDev'`。用同一条命令重试初始配置。出现版本、路径或权限冲突时，保留现有环境并记录上游报告，升级、安装、提权或迁移须由设备所有者授权。

通过同一别名登录设备。后续 SSH、SCP 和 SFTP 操作都沿用已核对的主机密钥和账号。

```powershell
ssh -t -o StrictHostKeyChecking=yes screen-dev powershell.exe -NoProfile -ExecutionPolicy Bypass
```

在 Windows SSH 会话中读取已登记的设备规则，再检查主机、工具链、可用空间和占用。`$version` 填首次引导确认的工具版本，须与 NearCast 锁文件一致。

```powershell
$version = Read-Host 'axfoundation version from the NearCast pin'
$registration = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'axfoundation/windows-remote-dev/device.json'
$pointer = Get-Content -LiteralPath $registration -Raw | ConvertFrom-Json
$tools = Join-Path $pointer.root "tools/axfoundation/$version"
$device = & "$tools/status.ps1" -Discover -Json | ConvertFrom-Json
if ($device.toolVersion -cne $version) { throw 'Unexpected axfoundation version' }
$root = $device.root
Get-Content -LiteralPath (Join-Path $root 'AGENTS.md') -Encoding UTF8
& "$tools/doctor.ps1" -Root $root
& "$tools/status.ps1" -Root $root -Project nearcast
```

bootstrap 使用发起端的 GitHub 访问权限。设备第一次拉取私有源码时，使用设备账号既有的授权 Git 凭据。以下示例使用设备账号已配置的 GitHub SSH 密钥或 agent。主源码入口为 `repos\nearcast`，任务检出在 `worktrees\nearcast\<task>`。每个任务选择一次稳定标识和分支。

```powershell
$task = 'issue-211-rx-tx'
$branch = 'nearcast-issue-211-rx-tx'
$repository = 'git@github.com:Mostorm-Labs/NearCast.git'
git ls-remote $repository refs/heads/main
if ($LASTEXITCODE) { throw 'Check the device account Git access' }
$main = @{ Root = $root; Project = 'nearcast'; Task = 'main'; Repository = $repository }
$mainPath = Join-Path $root 'repos/nearcast'
if (Test-Path -LiteralPath $mainPath) {
    # Enable this for a device owner's verified compatibility junction.
    $main.AllowCompatibilityLink = [bool]((Get-Item -LiteralPath $mainPath).Attributes -band [IO.FileAttributes]::ReparsePoint)
} else { $main.Branch = 'main' }
& "$tools/workspace.ps1" @main -Action Ensure
if ($LASTEXITCODE) { throw 'Main repository registration failed' }
$scope = @{ Root = $root; Project = 'nearcast'; Task = $task }
$lease = & "$tools/lock.ps1" @scope -Action Acquire -Scope Workspace -Json | ConvertFrom-Json
if (!$lease.id) { throw 'Workspace lease is required' }
try {
    $taskInfo = & "$tools/workspace.ps1" @scope -Action Ensure -Repository $repository `
        -Branch $branch -LeaseId $lease.id -Json | ConvertFrom-Json
    $checkout = $taskInfo.workspace.path
    if (!$checkout) { throw 'Workspace registration failed' }
    git -C $checkout submodule update --init --recursive
    if ($LASTEXITCODE) { throw 'Recursive checkout failed' }
    & "$checkout/scripts/Set-UnifiedBuildInputs.ps1"
    & "$checkout/scripts/Restore-AirPlayDependencies.ps1" -RequireSha256 `
        -ArchiveCacheRoot (Join-Path $root 'cache/nearcast/airplay')
} finally {
    & "$tools/lock.ps1" @scope -Action Release -Scope Workspace -LeaseId $lease.id
}
Set-Location -LiteralPath $checkout
```

依赖恢复使用 [NearCast Windows 依赖锁](../resources/dependencies/windows-unified.lock.json)。已有校验过的 AXTP spec 可通过 `AXTP_SPEC_PATH` 复用。依赖 ZIP 使用共享下载缓存，解包目录属于工作区。设备没有私有资产读取权限时，在发起端使用 `gh release download` 获取同一锁定资产，传输归档，再以 `-ArchivePath` 和锁文件中的 SHA-256 恢复。

## 重连和构建

登录同一设备账号后，重用已登记的开发根和任务标识。`Reconnect` 检查工作区、分支、提交、修改和设备状态。需要核对一个固定提交时，加 `-ExpectedCommit <完整提交>`。锁冲突时核对占用任务、持有进程及启动时间。回收工作区锁之前，确认该任务的 CMake 和 MSBuild 子进程也已退出，再按 axfoundation 的诊断恢复流程操作。

```powershell
$registration = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'axfoundation/windows-remote-dev/device.json'
$root = (Get-Content -LiteralPath $registration -Raw | ConvertFrom-Json).root
$task = 'issue-211-rx-tx'
Set-Location -LiteralPath (Join-Path $root "worktrees/nearcast/$task")
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Reconnect -Task $task
Get-Content -LiteralPath (Join-Path $root 'AGENTS.md') -Encoding UTF8
```

构建目录由 axfoundation 按任务、角色、平台、架构和配置登记，例如 `build\nearcast\<task>\rx\windows\x64\release`。`rx` 构建 `nearcast` 和 Axent CLI，`-TestOnly` 构建并运行接收端控制面测试。`tx` 构建 `WebCastSignalingProbe` 并运行浏览器发送页和探针测试。切换任务、角色、架构或配置会选择独立目录。构建入口根据 `doctor` 的 MSVC、Windows SDK 和 CMake 实测清单登记工具链。指定已安装的 Visual Studio 生成器。当前仓库的统一运行时依赖锁对应 x64。

```powershell
$specRoot = $env:AXTP_SPEC_PATH
if (!$specRoot) {
    $spec = (Get-Content -LiteralPath 'third_party/axent/third_party/axtp-cpp-runtime/generated/axtp_generated_manifest.json' -Raw | ConvertFrom-Json).axtpSpec
    $specRoot = Join-Path $PWD.Path ('build-inputs/axtp-release-' + $spec.commit.Substring(0, 12))
}
$definitions = @{
    AXENT_AXTP_SPEC_ROOT = $specRoot
    NEARCAST_ENABLE_AIRPLAY_UXPLAY = 'ON'
    NEARCAST_ENABLE_HID_GSTREAMER = 'ON'
}
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Build -Task $task `
    -Role rx -Architecture x64 -Configuration Release -Definitions $definitions -PackageReady
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Build -Task $task `
    -Role tx -Architecture x64 -Configuration Debug -Definitions $definitions -AllowDirty
```

重连后使用同一个已校验的 spec 和 CMake 参数。复用前检查 CMake 源路径、生成器、工具链和 NearCast 配置。发现不匹配时，从状态报告定位原目录，选择独立的构建目录。应用目标按[版本规则](VERSIONING.md)写回本任务的 `build-version.json`。重新构建前检查该变更及其他本地修改，确认继续使用时传 `-AllowDirty`。每次构建的日志位于 `logs\nearcast\<task>`。

## 暂存、切换和回退

在任务的 `temp` 下准备独立便携包。`$build` 使用 RX 构建命令返回的目录。该目录必须含 `-PackageReady` 构建的目标。打包与本任务的增量构建应顺序执行。

```powershell
$build = Read-Host 'RX build directory reported by Invoke-NearCastDev.ps1'
$temp = Join-Path $root "temp/nearcast/$task"
$packaging = Join-Path $temp ('runtime-' + [guid]::NewGuid().ToString('N'))
./scripts/Package-NearCast-Windows.ps1 -BuildRoot $build -Configuration Release `
    -OutputRoot $packaging -PackageName 'portable-rx' -SkipZip `
    -RequireAirPlayRuntime -RequireHidGStreamerRuntime -IncludeDocs -IncludeNotices
$cli = @(Get-ChildItem -LiteralPath $build -Recurse -File -Filter axtpctl.exe)
if ($cli.Count -ne 1) { throw 'Expected one Axent CLI from this RX build lane' }
$package = ./scripts/remote-dev/New-NearCastDevPackage.ps1 `
    -PortablePackagePath (Join-Path $packaging 'portable-rx') -AxtpctlPath $cli[0].FullName `
    -OutputPath (Join-Path $packaging 'ready')
$release = @{ Task = $task; PackagePath = $package.path; ManifestSha256 = $package.manifestSha256 }
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Deploy @release
```

暂存将完整包校验后写入 `runtime\nearcast\releases\<version>`。真实切换或回退前，运行 `-Action Check` 核对设备范围的锁、运行版本、现有演示和交互会话 ID。取得占用前台的授权后，执行对应命令。axfoundation 持有项目部署锁和跨项目设备前台锁，并检查其他项目仍在运行的已登记前台版本。NearCast 在锁内检查原进程归属和 `cast.getStatus`。正在投屏、等待接入、控制状态不可读或未登记的 NearCast 进程都会阻止切换。先让原会话自然结束并请进程所有者处理未登记实例。

```powershell
$sessionId = [int](Read-Host 'Verified interactive Windows session ID')
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Deploy @release `
    -Activate -AuthorizeSwitch -SessionId $sessionId
```

需要恢复上一健康版本时，核对目标交互会话后执行回退。

```powershell
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Rollback -Task $task `
    -AuthorizeSwitch -SessionId $sessionId
```

axfoundation 在目标 Windows 桌面启动受管理的 EXE，由 NearCast 健康检查核对进程、回环控制端口、窗口和接收器状态。切换失败时，axfoundation 恢复上一可用包并重跑该版本的健康检查。部署报告显示当前和回退版本。

## 状态、取回日志和清理

```powershell
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Status -Task $task
./scripts/remote-dev/Invoke-NearCastDev.ps1 -Action Cleanup -Task $task
```

使用状态中的确切日志路径。发起端可以用 SCP 取回单个文件，也可在 SFTP 中执行 `get`。以下路径对应首次采用默认根目录的示例设备。

```powershell
scp -o StrictHostKeyChecking=yes 'screen-dev:C:/Dev/logs/nearcast/issue-211-rx-tx/build-rx-x64-Release-EXAMPLE.log' ./
sftp -o StrictHostKeyChecking=yes screen-dev
```

预览后，仅对已确认可再生、闲置且由本任务创建的指定路径执行 `-Action Cleanup -CleanupPath $path -ApplyCleanup`。保留未提交修改、目录联接、其他任务文件和当前及回退运行包。任务报告包含工作区、提交、产物、日志、运行版本、剩余空间，以及真机和模拟的验证范围。

## 隔离复验

以下测试用独立的 MSVC 小程序检查增量复用、构建缓存、包清单和投屏守卫。测试保留实际桌面进程。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\remote-dev\Test-NearCastRemoteDev.ps1 `
    -TestParent 'C:\Dev\temp\nearcast' -Generator 'Visual Studio 17 2022'
```

复验共享流程时，使用锁定提交中的 `windows-remote-dev/tests/integration.py` 和 `windows-remote-dev/tests/ssh_loopback.py`。将 `AXFOUNDATION_TEST_SCRATCH` 指向测试专用目录。使用测试程序和隔离登记验证后台切换、回退和跨项目锁冲突。
