# NA20 AP 信息写入 NT10 Tail

本目录提供两种使用方式：

- 图形界面：直接运行 `NA20-NT10-Tail-Tool.exe`。这是单文件版本，内部已嵌入所有工具。
- 命令行：运行 `run-write-na20-ap-to-nt10-tail.bat`，由 BAT 调用 PowerShell 脚本和 `tools` 子目录中的工具。

GUI 中会显示并允许手动修改全部调用参数，默认值如下：

- NA20 VID：`0x0581`
- NA20 PID：`0x2582`
- NA20 读取方法：`network.getApConfig`
- NT10 VID：`0x0627`
- NT10 PID：`0xA6A0`
- NT10 写入方法：`settailwifiinfo`
- NT10 MAC：空，调用时使用 `" "` 占位
- IP 地址：`192.168.11.10`
- 配对类型：`5`

界面中的“实际命令预览”会随参数修改实时更新。SSID 和 WiFi 密码仍由 NA20 自动读取，不需要手动输入。

流程：

1. 从 NA20（VID `0x0581`、PID `0x2582`）读取 AP 配置。
2. 提取 `d.result.ssid` 和 `d.result.credential.value`。
3. 将信息写入 NT10（VID `0x0627`、PID `0xA6A0`）Tail。

固定参数：

- IP：`192.168.11.10`
- 配对类型：`5`
- NT10 MAC 未配置时传入单个空格占位符 `" "`

## BAT 使用方式

直接双击 `run-write-na20-ap-to-nt10-tail.bat`。执行结束后窗口直接退出，不会暂停。

指定 NT10 MAC：

```bat
run-write-na20-ap-to-nt10-tail.bat -Nt10MacAddress "70:68:71:C0:92:A1"
```
