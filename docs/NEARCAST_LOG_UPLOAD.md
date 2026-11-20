# NearCast 日志上传方案

NearCast 日志上传分为三个层次：

```text
Upload-NearCastLogs.bat
  -> Upload-NearCastLogs.ps1
      -> POST /v1/upload
      -> POST /v1/feedbacks (attachment id)
```

## 收集范围

默认安装目录是 `C:\Program Files\NearCast`。脚本收集该目录及其 `logs`
子目录中的 `nearcast-*.log`，并同时收集 NearCast 的 Windows fallback 目录
`%LOCALAPPDATA%\nearcast\logs`。两个来源按绝对路径去重，原始日志不会被修改。

脚本生成临时 ZIP，包含日志、`manifest.json` 和可读取的已保存接收端配置。配置
默认取自 `%PROGRAMDATA%\NearCast\Settings\receiver-settings.json`，包括保存的
容量、接收协议、呈现选项、AirPlay 名称及随机密码开关。采集范围限于已知配置
字段。主文件缺失、损坏或不可读时尝试读取有效的 `.bak`。较新版本的主文件会在
清单中记录为 `unsupportedSchema`。`manifest.receiverSettings` 记录主文件和
备份的检查状态、实际来源、ZIP 内的文件名及字节数。

日志与配置数据的默认总大小上限为 50 MB。压缩包优先保留完整配置，超出的
日志按文件顺序截断并记入清单。只找到有效配置时也能生成诊断包。成功上传后
临时 ZIP 自动删除，使用 `-OutputZip`、`-KeepArchive` 或 `-DryRun` 可以保留它。

## Mosapi 请求

第一步上传附件：

```http
POST https://mosapi.auditoryworks.co/v1/upload
Content-Type: multipart/form-data
```

字段为 `files=<diagnostic ZIP>` 和：

```json
{"name":"nearcast-diagnostic-<timestamp>.zip","folder":"diagnostic"}
```

为保持 NearHub Launcher wire compatibility，`files` 按 Blob 发送，multipart
文件名固定为 `blob`、类型为 `application/octet-stream`；`fileInfo` 是 UTF-8
普通文本字段，不携带 `Content-Type` part header。

脚本从返回 JSON 中递归读取文件 `id`。第二步提交：

```http
POST https://mosapi.auditoryworks.co/v1/feedbacks
Content-Type: application/json
```

请求体使用 `data.client.email`、`data.content.message`、`data.content.attachments[0].id`
和 `data.application.connect[0].id=2`，并完整携带 Launcher 契约要求的 equipment、
hardware、graphics 和 displays 字段。安装包的多行 `VERSION.txt` 只读取 `version=`
字段，避免把整个清单作为 `appVersion` 发送。
`MOSAPI_TOKEN` 存在时才发送 Bearer header；未设置时保持匿名请求行为。
网络请求优先读取 `HTTPS_PROXY`，其次读取 `HTTP_PROXY`；未设置时使用 Windows
系统代理。代理请求发生连接/超时异常时会自动尝试一次直连。若 GUI 从资源管理器
启动，请先在系统环境变量中配置代理，或从设置了这些变量的终端启动工具。

## 使用方式

脚本和 BAT 都不暂停，返回 PowerShell 的退出码：

```bat
Upload-NearCastLogs.bat
Upload-NearCastLogs.bat -Email developer@auditoryworks.tech -Message "HID stopped after hotplug."
Upload-NearCastLogs.bat -DryRun -OutputZip .\nearcast-diagnostic.zip
Upload-NearCastLogs.bat -NoProxy
```

默认邮箱是 `developer@auditoryworks.tech`。独立的
`tools/windows/NearCastFeedbackUploader.exe` 和 NearCast Tools Manager 的
“上传日志和配置”按钮均调用同一 PowerShell 实现。独立上传工具的确认窗口
会提示诊断包可能包含设备名称及运行信息。
