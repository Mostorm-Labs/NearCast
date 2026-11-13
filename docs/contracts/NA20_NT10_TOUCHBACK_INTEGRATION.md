# NA20／NT10 反控固件对接说明

版本：2026-11-13；适用场景：NearCast RX → NA20 → NT10 → 投屏电脑。

本文是固件开发交接文档。**当前采用未发布的 AXTP Typed Input v1 开发合同，不是仅实现 AXTP 正式版 `spec/v0.18.0` 就能获得的能力。** 本次 NA20／NT10 为首次真机联调，尚未通过端到端反控验收。

配套机器可读样例：[na20-nt10-touchback-examples.json](na20-nt10-touchback-examples.json)。

## 1. 先明确当前问题和最小交付范围

RX 已识别 NA20 的 USB `VID=0x0581 / PID=0x2582`，能够接收视频。原生 Touch 开流时，链路返回：

```text
input_open_failed:not-supported:code=3
```

这证明 RX 收到了一条失败的开流响应，不能仅凭该结果判断是 NA20 本地返回，还是 NT10 返回后被中继。固件需要分别记录“收到开流／转发开流／NT10 返回／回复 RX”，才能确定责任端。它不证明触摸数据已经到达电脑。

建议固件首先完成下列最小集合：

1. 复用媒体所使用的当前 AXTP 逻辑会话；保持 CONTROL、RPC、STREAM 可用。
2. 支持或透明转发 `input.openStream`、`input.closeStream`、`stream.getState` 和 `stream.stateChanged`。
3. 第一阶段接受 `inputTypes:["touch"]`，正确传输完整 Touch 采样，落实按下、移动、抬起、取消及断线释放。
4. 成功开流后才返回 `accepted:true`；NT10／电脑实际输入终点未准备好时如实报错。
5. 原生 Touch 真机通过后，再增加 Mouse 能力与 Gesture Control 验收。

**仅实现视频、通用 AXTP 握手或识别 NA20 硬件，都不等于实现了反控。** RX 的 Gesture Control 会把本地触摸转换成 Mouse；Touch-only 固件不能直接使用这个模式。

## 2. 精确协议基线

| 项目 | 本次对接值 |
| --- | --- |
| AXTP 开发版本标识 | `0.18.0-dev.feac6fa2a4b9`，`published=false` |
| 规范基线提交 | `48144141775da6c35e579d2498d88c0b0449ed61` |
| 开发快照指纹 | `feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0` |
| 快照归档 | RX 仓库 `resources/protocol/axtp-feac6fa2a4b9.zip` |
| 归档 SHA-256 | `b7e5459d3cc94ebef2200591244b8050d2cfee40cc517b4484242e4473980a10` |
| 输入业务格式 | `input-sample-v1` |
| 输入 profile | `AXTP-TYPED-INPUT-V1` |
| 输入方向 | `receiver_to_source` |
| 可靠性要求 | `ordered_reliable` |
| cpp-runtime 锁定提交 | `22a21721f6ccb7d48eb980c1a94ff309325e446f` |
| Axent 基础提交 | `1be4eb527107eb2ddf122525f06448a67976c036` |

交接包内 `reference/` 保存这份快照中的规范、registry、协议 JSON 和测试向量，冲突时以该精确事实源为准。Hello 中的版本字符串仅用于诊断，不能用它代替实际方法、格式、能力及来源校验。本文也不要求固件把 Windows/C++ 代码原样移植到嵌入式平台。

需要分清三类内容：

| 类别 | 内容 | 固件应如何对待 |
| --- | --- | --- |
| 已采用的 AXTP 开发合同 | `input.*`、typed STREAM、通用流状态、完整采样和生命周期 | 按本开发基线实现；尚未进入正式发布规范 |
| NearCast 产品扩展 | WebCast 的 `nearcast-input-target/source`、授权弹窗、RX 总开关和手势设置 | 不冒充 AXTP 标准；WebRTC 客户端对接时才需要相应产品消息 |
| NA20 临时兼容策略 | RX 为当前呈现的 NA20 生成临时 `sourceBindingId`，提供 Touch 能力上限 | 只供当前联调；不是 NT10 已上报可信来源或能力的证据 |

## 3. 角色和转发边界

```text
音视频：电脑／NT10 ─────→ NA20 ─────→ RX
反  控：RX ───────────→ NA20 ─────→ NT10 ─────→ 电脑输入终点
                     通用中继       输入消费／本机或USB HID输出
```

- **RX**：用户授权、选择当前画面、采集 Touch／Mouse、排除 RX 的按钮与黑边、归一化坐标、发送有序输入。
- **NA20**：将当前媒体路线与输入路线关联；转发控制、状态和完整 STREAM；不识别手势，不改坐标，不把 Touch 转成 Mouse。
- **NT10**：向最终电脑投递输入，或连接一个真实输入消费端；声明实际支持的类型、范围和权限，负责释放自己拥有的按压状态。
- **电脑输入终点**：若由软件注入系统，保存屏幕坐标映射及原生输入账本；若由 NT10 输出 USB HID，必须实现对应 HID descriptor、逻辑坐标范围和报告生命周期。

电脑没有运行输入消费软件时，不能假设“发送了网络触点”就等同于电脑收到 Touch。NT10 需要有可用的 USB HID 输出或其他已实现的原生输入通路。是否属于真正多点触摸，取决于终点能力；不能把普通鼠标输出声明为原生 Touch。

### 3.1 本合同采用的会话模型

本版采用 **RX 与输入消费端之间同一个端到端认证逻辑会话／不可变输入上下文**，NA20 做通用转发。逐跳 CONTROL 和物理连接可以各自存在，但不能因此偷偷创建两套独立的业务 RPC／输入流上下文。

NA20 必须持有足够的关联信息：认证逻辑会话、媒体路线、当前 NT10 连接代次、`sourceBindingId`、精确 target、streamId、状态和退役标记。STREAM 按当前会话／已开流的表项转发，不能根据“目前选中的 NT10”把旧输入导向新设备。

允许按通用承载规则重组、重新分片、重算逐跳 CRC 和修改逐跳 Frame 地址；必须保持业务 payload、输入序号、cursor、target 和端到端来源语义。

**若固件目前终止为 RX↔NA20、NA20↔NT10 两套独立 RPC session，则不能直接宣称符合本输入 profile。** 需要另外设计并审查通用会话／STREAM 映射、请求响应关联、状态转发及清理确认；不能简单令两边使用相同数字的 streamId，也不能在 Touch parser 内私自翻译。

## 4. 来源绑定：现在能确定什么

NA20＋NT10 按产品定义始终采集整个桌面显示器，包含扩展屏；RX 将这一路归为 `monitor`，不按窗口或标签页处理。
VID/PID 识别硬件，不能确定上游操作系统或正在采集哪块显示器。复制屏与扩展屏都可进入反控能力／开流检查；
输入终点必须映射到实际采集的那块显示器，不能固定使用主屏或整个虚拟桌面的矩形。
RX 发送画面内容区域内的 `0..65535` 坐标，NT10／电脑输入消费端负责对应 HID 逻辑范围或该屏的物理坐标，
必要时包括负原点、缩放和旋转；换屏／布局变化必须释放旧输入并更新绑定。

正式来源绑定应由当前认证媒体／设备集成提供：

- 不透明 `sourceBindingId`；
- 可用输入类型及限额；
- 与当前 NT10／媒体来源／物理连接代次的关系；
- 输入终点持有的真实采集区域／HID 坐标映射，以及当前可用状态。

`sourceBindingId` 只在控制面使用；RX 在 open 中原样带回，消费端核对。它不是 USB ID、屏幕名称或逐包字段。改变 NT10、分享来源、坐标拓扑、方向、授权或影响输入语义的区域时，必须停输入、清理旧上下文并退役旧绑定。

当前 NA20 兼容模式中，RX 会为已呈现视频生成类似 `na20-default-{UUID}` 的临时引用，绑定 RX target、video branch 和物理 AXTP generation。固件若选择兼容这个模式，需要把它当作本次已验证媒体路线的上下文 token 保存和校验；不得把它当成 NT10 自己生成的可信来源事实。没有真实输入通路时仍必须拒绝 open。

本开发合同尚未统一规定 NA20 向 RX 上报上游平台、主屏／扩展屏角色及具体显示器身份的方法和字段。
整屏采集类别可按上述产品定义确定；具体屏幕绑定仍由真实输入终点落实，不能自行增加数字 methodId 当作已有标准。
WebCast 的发送端来源声明另见 [WEBCAST_SOURCE_METADATA.md](WEBCAST_SOURCE_METADATA.md)，不能直接视为 NA20 已实现的 HID 来源上报协议。

## 5. USB/HID、标准 Frame 与握手

### 5.1 当前 RX 的物理连接配置

| 参数 | 当前默认值 |
| --- | --- |
| VID／PID | `0x0581 / 0x2582` |
| HID usage page | `0x0081` |
| HID usage | `0`，选择器通配，按实际枚举匹配 |
| Report ID | `0x05` |
| 输入／输出报告长度 | 查询实际 HID descriptor 后确定 |
| 输入数据路径 | 复用当前媒体的 AXTP/HID 会话 |

Report ID 属于 USB HID 报告封装，不属于 AXTP 12B Header。USB report 边界、填充和分包不能代替 AXTP 长度、分片与 CRC 校验；也不要给每个输入包另加私有协议头。

### 5.2 Standard Frame

所有多字节整数为 Big-Endian，字段紧凑排列，无 C/C++ ABI padding。

| Frame 偏移 | 字段 | 长度 | 说明 |
| ---: | --- | ---: | --- |
| 0 | Magic | 2B | `41 58`，即 `AX` |
| 2 | Version | 1B | `01` |
| 3 | PayloadType | 1B | CONTROL=`01`；RPC=`02`；STREAM=`03` |
| 4 | PayloadLength | 2B | 只计算本片 payload |
| 6 | SourceId | 1B | 逐跳 node 地址 |
| 7 | DestinationId | 1B | 逐跳 node 地址 |
| 8 | MessageId | 2B | 分片关联，不是 RPC id／输入 seqId |
| 10 | FrameIndex | 1B | 从 0 开始 |
| 11 | FrameCount | 1B | 未分片为 1 |
| 12 | Payload | N | 按 PayloadType 解释 |
| 12+N | CRC16 | 2B | 覆盖 Header＋Payload；CCITT-FALSE |

CRC：poly=`0x1021`、init=`0xFFFF`、refin/refout=false、xorout=`0`，结果 BE。总长度为 `14+PayloadLength`。

超过承载预算时，分片对象是**完整 RPC／STREAM payload**；每片有独立 Standard Header／CRC。先完整重组，再解析 STREAM16 或 RPC，不给每片重复添加 STREAM header。HID 预算为 64B 时，未分片的 5 指 Touch 总长 66B，必须分片，不能截掉最后一个触点。

### 5.3 会话启动

```text
物理链路就绪 → CONTROL OPEN/ACCEPT → RPC Hello/Identify/Identified
→ APP_READY → 来源及能力绑定 → input.openStream 成功 → 新的有效输入
```

CONTROL payload 为 `opcode:u8 | controlId:u16 | statusCode:u16 | TLV body`。OPEN=`01`、ACCEPT=`02`、HEARTBEAT=`04`、HEARTBEAT_ACK=`05`、CLOSE=`0A`、CLOSE_ACK=`0B`；响应回显 controlId。OPEN 拒绝使用非零 status 的 ACCEPT，不另造 REJECT。

OPEN／ACCEPT 协商完整 frame 预算、支持 CONTROL/RPC/STREAM（bitmap `0x07`）、RPC encoding、heartbeat 和 `ackMode=NONE`。JSON 是最低互操作要求；不强制第三步 READY，不启用逐输入包应用 ACK。当前 RX 建议心跳 5000ms，固件应按实际 ACCEPT 值执行，不能把“用户暂时没动手指”当作断连。

RPC Hello=`op0`、Identify=`op2`、Identified=`op3`；后续使用服务器分配的准确 sid。不得把版本字符串、CONTROL sessionId、Frame node 地址或 `runtimeInstanceId` 当作 RPC sid。

### 5.4 当前最稳妥的 RPC 编码

当前 RX 与桌面 TX 的互操作基线使用 Standard Framed JSON：

```text
PayloadType=RPC 的 payload = 01 | UTF-8({sid,op,d})
```

这不是 WebSocket 裸 JSON，也不是 JSON-RPC 2.0 的 `jsonrpc/method/id` 顶层格式。`op7` 请求、`op8` 响应、`op6` 事件。需要对象级 Endpoint Relay 时使用既有 `m.src/m.dst`，不要在 `params` 中套私有 `{target,d:{method,params}}`。

JSON_BINARY 是另一个编码，不能通过方法正文或包长猜测。规范中的 fixed header 为 15B；当前冻结 cpp-runtime 的二进制 encoder 路径与该描述存在需单独核对的差异，**本文不给出可直接投产的 JSON_BINARY 字节样例**。第一阶段协商 JSON=`0x01`，按本包中的标准 Frame＋JSON 样例实现，不从旧 binary 实验推导新 wire layout。

## 6. 必须接通的方法与事件

| 名称 | 种类 | ID | RX/NA20/NT10 的责任 |
| --- | --- | --- | --- |
| `input.openStream` | RPC method | `0x0A01` | RX 请求；NA20 转发；消费端准备输入并返回实际约束 |
| `input.closeStream` | RPC method | `0x0A02` | 停止输入并确认终点释放；不能只确认中继收到 |
| `stream.getState` | RPC method | `0x0502` | 返回当前输入 stream 的真实状态 |
| `stream.stateChanged` | RPC event | `0x0501` | 终点状态改变后反向通知 RX |

Method 与 Event 使用不同 registry，数字相同不代表冲突。状态订阅 `eventMasks="050101"` 表示 stream domain `0x05`、mask 长度 1、bit0。现有媒体会话若有其它订阅，应保留已有位，不因添加输入状态订阅而清掉媒体事件。

`cast.getTouchbackState`／`cast.setTouchbackEnabled` 是 RX 产品控制，不是发给 NA20 的输入注入命令；`nearcast.getInputMode`、总开关、8 秒授权弹窗也是产品接口。NA20 不能因为实现这些 UI 开关接口就省略 `input.openStream`。

### 6.1 原生 Touch 开流请求

以下为完整 RPC 对象，外层仍需 `01` 和 Standard Frame：

```json
{
  "sid": "12345678",
  "op": 7,
  "d": {
    "id": 1001,
    "method": "input.openStream",
    "params": {
      "controlVersion": 1,
      "runtimeInstanceId": "11111111-1111-4111-8111-111111111111",
      "target": {
        "sessionId": "devsess-1",
        "sessionGeneration": "1",
        "slotId": "0",
        "bindingGeneration": "1",
        "lifecycleGeneration": "2"
      },
      "sourceBindingId": "na20-default-example",
      "streamKind": "touchback",
      "format": "input-sample-v1",
      "inputTypes": ["touch"],
      "maxDataBytes": 4096,
      "touch": {"maxContacts": 10},
      "commandId": "nearcast-input-open-example-1"
    }
  }
}
```

`target` 的五个字段都是 string，generation 是十进制字符串；`slotId` 在当前 RX 为 `"0"` 等字符串。`d.id`、streamId、seqId 是独立的数字；不能混用。实际字段值由当前 RX／媒体上下文提供，不能固件写死样例。

当前 RX 原生模式内部可提供 Touch＋Mouse 请求，再由已绑定来源能力取交集；NA20 默认兼容来源只有 Touch，因此对这条实际 HID 路线会发 Touch-only open。固件若以后声明双类型，应接受非空共同子集并返回真实结果，不能要求所有 offer 类型都由终点实现。

### 6.2 成功响应

```json
{
  "sid": "12345678",
  "op": 8,
  "d": {
    "id": 1001,
    "status": {"ok": true, "code": 0},
    "result": {
      "streamId": 7,
      "format": "input-sample-v1",
      "acceptedInputTypes": ["touch"],
      "maxDataBytes": 128,
      "touch": {"maxContacts": 10},
      "revision": "1",
      "accepted": true
    }
  }
}
```

成功要求终点已允许输入、来源／几何有效、独占 owner 已取得、本次准备未过期。NA20 仅建立了中继表项不能提前成功。streamId 非零，在同一逻辑认证 session 中不复用；关闭再开分配新 ID。

约束取 request、终点、承载的交集：data≤4096B；Touch contacts≤`min(终点上限, floor((maxDataBytes-1)/7))`。`maxDataBytes` 不含 STREAM16／Frame，`maxFrameSize` 则包含 Header／CRC，两者不要混为一谈。128B data 足以容纳 10 指，但实际 Frame 可能仍需分片。

### 6.3 失败响应和当前错误

```json
{
  "sid": "12345678",
  "op": 8,
  "d": {
    "id": 1001,
    "status": {
      "ok": false,
      "code": 3,
      "msg": "NOT_SUPPORTED",
      "details": {"diagnosticReason": "native_touch_unavailable"}
    }
  }
}
```

失败没有 `result`，不要使用 `{"status":3}` 简写，也不要给 `code=0` 配 `accepted:false` 冒充成功。诊断字符串可说明“本端不支持输入／NT10 不可达／无共同类型／来源不匹配”等原因；这些字符串是诊断值，不是新增 ErrorCode。

| code | 名称 | 典型场景 |
| ---: | --- | --- |
| 3 | NOT_SUPPORTED | 此实现不支持该方法／格式／类型／可选功能 |
| 4 | INVALID_STATE | 来源／目标／上下文过期 |
| 5 | BUSY | 输入域正被另一 owner 使用 |
| 6 | TIMEOUT | 通用超时 |
| 9 | PERMISSION_DENIED | 终点未授权 |
| 10 | INVALID_ARGUMENT | 字段或约束非法 |
| 15 | UNAVAILABLE | 当前终点不可用或释放未确认 |
| 54／`0x0036` | RPC_METHOD_NOT_FOUND | 方法完全未知 |
| 62／`0x003E` | RPC_RESPONSE_TIMEOUT | RPC 等待无匹配响应 |

当前观察到的是 **code=3，而非超时**。固件需保留实际原始状态和错误来源，不把所有失败一律改成 code=3。当前 RX 对开流结果不确定采取保守清理阻断，不能反复点击或换来源来绕过未释放 owner。

## 7. STREAM 与 Touch 数据

重组后的 STREAM payload：

| Payload 偏移 | 字段 | 类型 | 语义 |
| ---: | --- | --- | --- |
| 0 | streamId | u32 | 当前已成功打开的输入流 |
| 4 | seqId | u32 | 新流从 1 开始，逐样本严格加 1 |
| 8 | cursor | u64 | RX 单调微秒采样时间，非递减 |
| 16 | inputType | u8 | Touch=1，Mouse=2 |
| 17… | records/body | packed | 按已协商类型解释 |

cursor 不要求 RX／NT10／电脑时钟同步，不是播放时间戳；Touch 和 Mouse 共用一个 seqId 域。旧／未知 stream 不得注入到当前来源。当前流跳序、重复、非法记录应停止该上下文并释放，不通过补造 Up 或自动重放恢复。

Touch data 为 `01 | TouchRecord(7B)×N`，没有 count、额外长度、magic、版本、CRC32 或 sourceId。

| TouchRecord 内偏移 | 字段 | 长度 | 值 |
| ---: | --- | ---: | --- |
| 0 | contactId | u16 | stream 内逻辑接触 ID，允许 0 |
| 2 | phase | u8 | Down=0，Move=1，Up=2，Cancel=3 |
| 3 | x | u16 | 0…65535，含两端 |
| 5 | y | u16 | 0…65535，含两端 |

`N=(dataLength-1)/7`，必须整除、N≥1 且不超过协商限额。每包是**一次完整采样**：上一成功采样中仍活动的手指都必须显式出现；本次抬起／取消的手指包含一次终态，下包才移除。

```text
t1：7 Down，8 Down          → 活动 {7,8}
t2：7 Move，8 Move          → 活动 {7,8}
t3：7 Up，  8 Move（可静止）→ 活动 {8}
t4：8 Up                    → 活动 {}
```

先完整验证整个候选采样，再提交。重复 contactId、缺失活动 ID、orphan Move/Up、重复 Down、未知 phase 或超限都不能只处理合法前缀。NA20 不需要解析这些记录；上述验证属于实际输入终点。

坐标是内容区域绝对归一值，不是 RX 桌面像素或 NT10 屏幕像素。RX 排除 letterbox 后归一化；消费端使用开流保存的区域恢复：

```text
physicalX = left + round(x × (width − 1) / 65535)
physicalY = top  + round(y × (height − 1) / 65535)
```

USB HID 输出须映射到实际 descriptor 的 logical range，不能原样假设 Windows 像素。contactId 也须映射到终点可用 ID 池。

未分片单指 Frame 为 38B、双指 45B、5 指 66B、10 指 101B（不含 USB report 开销）。配套 JSON 提供完整 BE／CRC 样例，包含序列与期望解码；权威 vectors 还覆盖 64B 预算分片和非法 trace。

配套样例中 `streamId=7`、contactId=7、seqId=1/2/3 的单指完整帧如下。Frame 地址 1→16 仅为样例：

```text
Down  415801030018011000010001000000070000000100000000000003e80100070027104e2085fb
Move  415801030018011000020001000000070000000200000000000007d0010007012af85208828c
Up    41580103001801100003000100000007000000030000000000000bb8010007022af852085f7e
```

## 8. Mouse／Gesture Control 扩展

最小 Touch 验收不要求 Mouse。若要允许 RX 的 Gesture Control，必须明确支持 Mouse、左右键、滚轮，并让真实 capability 到达 RX；NA20 不负责把触点改成鼠标。

Mouse data 为 `02 | MouseRecord`。下列偏移相对 MouseRecord，**不含前面的 inputType**：

| eventKind | 值 | record／data 长度 |
| --- | ---: | --- |
| Move | 0 | 11B／12B |
| Buttons | 1 | 11B／12B |
| Wheel | 2 | 21B／22B |
| Cancel | 3 | 1B／2B |
| Modifiers | 4 | 3B／4B |

Move／Buttons／Wheel 的共同字段：`eventKind:u8@0, modifiers:u16@1, buttons:u32@3, x:u16@7, y:u16@9`。Wheel 再追加 `wheelUnit:u8@11, wheelPhase:u8@12, wheelX:i32@13, wheelY:i32@17`。Modifiers 仅为 `04 | modifiers:u16`；Cancel 仅为 `03`。

- buttons：Left=1、Right=2、Middle=4、Back=8、Forward=16；是完整后状态位图。
- modifiers：Shift=1、Ctrl=2、Alt=4、Meta=8；当前 RX 路径将 modifierMask 收窄为 0，不发送普通键盘文字。
- Move／Wheel 不得隐式改变 buttons；Buttons 必须包含真实转移；最后释放时 buttons=0。
- `wheelUnit=0` 为 detent120，120 表示一格，允许高分辨率余数，phase 必须为 0，至少一轴非零。
- `wheelUnit=1` 为 regionQ16_16，65536 表示绑定区域一个完整宽／高；只有双方声明连续滚动时使用。
- 连续 phase：None=0、Began=1、Changed=2、Ended=3、Cancelled=4；终态增量为 0；同一段保持起始 anchor。
- wire 方向：wheelX 正为视口向右，wheelY 正为视口向下；终点负责映射宿主／HID API 方向，不能由 NA20 偷改正负。
- Mouse Cancel 释放本 Mouse owner 的按钮／修饰键／滚动，不取消 Touch；整流 close 清理两种类型。

当前 RX 的手势模式请求 Mouse-only，要求左右键和 detent120；不支持就返回 NOT_SUPPORTED 并保持 Touch 原生模式可独立使用。不能默认假报 Mouse，也不能将 `inputType=1` 的原生 Touch 交给 Mouse decoder。

## 9. 状态、关闭和断连清理

`stream.getState` 请求：`{sid,op:7,d:{id:1002,method:"stream.getState",params:{streamId:7}}}`。

成功响应的 `result` 至少为 `{"streamId":7,"state":"streaming"}`；可带 `lastSeqId`、`lastCursor` 和规范枚举 reason。不要创造未登记的 state/reason 枚举。

状态事件示例：

```json
{
  "sid":"12345678","op":6,
  "d":{
    "event":"stream.stateChanged",
    "data":{"streamId":7,"state":{"streamId":7,"state":"closing","lastSeqId":3,"reason":"unknown"}}
  }
}
```

Profile 状态要求：准备为 opening，可用为 streaming，正在释放／阻塞为 closing；只有本 owner 的终点释放已确认才 closed。媒体流是否仍播放与反控状态分别管理。

关闭请求：

```json
{
  "sid":"12345678","op":7,
  "d":{
    "id":1003,"method":"input.closeStream",
    "params":{
      "controlVersion":1,
      "runtimeInstanceId":"11111111-1111-4111-8111-111111111111",
      "target":{"sessionId":"devsess-1","sessionGeneration":"1","slotId":"0","bindingGeneration":"1","lifecycleGeneration":"2"},
      "streamKind":"touchback","streamId":7,"reason":"requested","finalSeqId":3,
      "commandId":"nearcast-input-close-example-1"
    }
  }
}
```

`finalSeqId` 可省略；reason 可省略或为 `requested/route_changed/disconnect/timeout/shutdown/profile_failure`。成功 `result={"streamId":7,"closed":true,"alreadyClosed":false,"revision":"2"}`。

释放未确认时返回失败 status：`code=15, details={cleanupPending:true,diagnosticReason:"native_cleanup_unconfirmed"}`，不带 result。不能因 NA20 发送成功、连接已经关闭、流查不到或 NT10 不在线就假称 HID／native 已释放。

断线、切换 NT10／媒体来源、权限变化、队列超限、终点部分提交失败时，先本地 fence，再清理本 owner。NT10 必须独立检测链路失效并释放，不能依赖 RX 一定能送到最后一个 Up。清理不明时禁止新 owner；旧的异步成功不能重新激活。

控制命令支持有界幂等：同 commandId 同内容不重复分配，同键不同内容拒绝；旧 open 成功已关闭后不能重放恢复。输入 STREAM 不做应用级重试；不能丢 Up/Cancel 后继续旧手势。

## 10. 当前 RX 的实际参数与故障边界

| 项目 | 当前实现／注意事项 |
| --- | --- |
| NA20 识别 | VID/PID 与准确媒体 session 关联；不看产品名 |
| 默认能力 | Touch、最多 10 contacts、4096B data 上限 |
| 本地开关 | RX 总开关、逐路 intent、本机输入可用性均满足才采集 |
| 允许集合 | 真实开流非空交集；当前 NA20 默认来源不能使用 Gesture Control |
| 输入 RPC 超时 | 当前适配器 open／close 等待约 1000ms；不是协议规定的统一硬值 |
| 超时处理 | 不重复分配或重放输入；保留清理阻断。固件异步结果要有确定的清理路径 |
| 数据执行 | 不接受新流启用前已按住的触点被补造 Down |
| 输出证据 | received／relayForwarded／endpointSubmitted／应用效果分别记录 |

固件应明确哪些阶段可能超过当前 RX 等待预算。如需调整，统一双方预算和迟到结果处理；不要把“延长超时”当作解决明确 NOT_SUPPORTED 的方法。

当前 RX 没有凭一个 NA20 名称就完成 NT10 capability／几何验证；临时默认来源只是 bring-up 例外。正式产品仍须完成第 4 节的真实来源集成。

## 11. 与桌面 TX／WebCast 对齐的部分

桌面 TX 与 NT10 输入消费端应共享：`input-sample-v1`、上述 open/close/state、类型协商、完整采样、序号、坐标、owner 释放与失败隔离规则。桌面 TX 的原生 provider 当前可用 Windows Touch／Mouse API；这不代表 NT10 固件已经实现对应 USB HID 输出。

WebCast 另外使用已配对媒体 peer 的 ordered/reliable DataChannel 承载 Standard Frames；产品 text 与 AXTP binary 分开处理。RX 发布 `nearcast-input-target`，TX 发布 `nearcast-input-source`，其中包含 `version=1`、contractFingerprint、来源是否 available、geometryRevision、inputCapability 和来源引用；当前 TX 还上报 `displaySurface`。

`displaySurface=monitor/window/browser` 说明采集表面，不说明操作系统；这些 JSON action 是 NearCast 产品消息，不是已登记 AXTP HID 方法。NA20／NT10 不需要把 `roomId/senderUserId/receiverUserId` 等 WebCast 字段硬塞进 USB 业务协议。

WebCast 来源消息形状示例（仅供与 TX 团队对照；不是新增 NA20 wire 指令）：

```json
{
  "action":"nearcast-input-source",
  "data":{
    "version":1,
    "contractFingerprint":"feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0",
    "roomId":"room-example","senderUserId":"sender-example","receiverUserId":"receiver-example",
    "sourceBindingId":"share-binding-example","geometryRevision":"geometry-example",
    "available":true,"disabledReason":null,"displaySurface":"monitor",
    "inputCapability":{
      "capability":"input.stream","direction":"receiver_to_source","reliability":"ordered_reliable",
      "profiles":["AXTP-TYPED-INPUT-V1"],"formats":["input-sample-v1"],
      "inputTypes":["touch"],"maxDataBytes":128,"touch":{"maxContacts":10}
    }
  }
}
```

TX 的 8 秒授权弹窗、RX 总开关、TX 主动请求启用反控，都属于产品授权流程。消费端仍须在 open 时检查授权，不能因为媒体能播放或 RX 显示绿色开关就跳过终点验证。

## 12. 固件实现与联调验收清单

### A. 静态实现检查

- [ ] 采用同一个开发合同／registry，不混用历史 touchback-v1、单模式实验或裸 STREAM。
- [ ] 方法 ID 和 JSON schema 正确，成功／错误 envelope 正确。
- [ ] CRC16、BE、分片和重组通过权威正负向量。
- [ ] NA20 中继表绑定准确的媒体／NT10／认证 session，不在输入 decoder 内做私有路由。
- [ ] NT10 确实有 Touch 输出实现；如仅有 Mouse，明确收窄能力。
- [ ] close、断线及 source replacement 有可验证的 owner 释放。

### B. 第一阶段：原生 Touch

1. 握手完成后，不启用反控，确认不会收到或提交输入。
2. RX Native Input 请求 Touch-only open；记录原始 request、各节点结果和非零 streamId。
3. 单指 Down→Move→Up，验证桌面左上、中心、右下位置。
4. 双指同时 Down／Move／一指 Up＋另一指 Move，确认完整采样和接触 ID。
5. 5／10 指与小 frame 预算分片，确认不截断、不重复提交。
6. 同一媒体上停反控再开，新 streamId；旧流记录拒绝。
7. 拔 NA20、断 NT10、终点关闭，确认电脑无残留接触或按键。
8. 换投屏来源、分辨率、方向和多路画面，旧 target／source 不得控制新画面。
9. 模拟开流失败、close 未确认和迟到成功，确认不会进入假 Active。

### C. 第二阶段：Mouse／手势

1. 真实能力到 RX 后，Mouse-only open 和对应 constraints 正确。
2. 左／右按钮、绝对移动、保持按住拖动、释放、Cancel。
3. detent120 双轴、非整格增量、方向反转；无静默丢 delta。
4. 只有声明连续滚动才测 regionQ16_16 的 Began/Changed/Ended/Cancelled。
5. 不支持的修饰键、chord 或类型必须拒绝，不能偷偷降级成另一个输入类型。

### D. 每端至少输出的脱敏诊断

记录本端角色、连接代次、请求关联 ID、method、请求类型集合、status.code、diagnosticReason、streamId、输入帧接收／转发／拒绝计数、最后 seqId、清理尝试／确认次数、终点提交计数。禁止记录配对码、密码或认证密钥。

定位 code=3 时需要四条关联记录：RX 发 open → NA20 收到并转发 → NT10 收到并返回 → NA20 回复 RX。若 NA20 本地直接拒绝，注明本端方法／route 不支持；若 NT10 拒绝，保留其状态并明确来源。没有这组证据不能认定某一端有或没有实现。

## 13. 当前暂停点与待固件侧确认

本次已暂停进一步真机操作，未刷机，未修改固件。已确认原生 Touch 的 `input.openStream` 收到 NOT_SUPPORTED（3），尚未证明拒绝发生在哪一跳，也未验证电脑实际输入。

需要固件开发提供：NA20／NT10 版本、输入方法实现位置、当前端到端会话与中继机制、NT10 真实 Touch／Mouse 输出方式、来源绑定/能力上报接口，以及上述四条关联日志。若现有固件没有实现输入方法，先按第 1、6、7、9 节打通最小 Touch 路径；UI 开关和 VID/PID 识别不能替代这部分实现。

## 14. 参考事实源

- `resources/protocol/development-input.json`：开发合同身份与归档哈希。
- 开发快照 `specs/20-core.md`：Frame、CONTROL、RPC、STREAM。
- 开发快照 `specs/40-codec.md`：BE、schema、对象编码与 JSON_BINARY 边界。
- 开发快照 `specs/48-input-stream.md`：完整 typed input 规则。
- `contract/registry/domains/input/domain.yaml`、`stream/domain.yaml`、`cast/domain.yaml`：ID、字段与 schema。
- `contract/test-vectors/input_stream.json`：权威字节与非法 trace。
- RX：`src/sources/UnifiedHidReceiverHost.cpp`、`UnifiedInputStreamOwner.cpp`、`AxentInputProducer.cpp`。
- Axent：`src/adapters/axtp_adapter.cpp`、`src/input/input_route.cpp`。
- TX：`src/webcast/input-control-adapter.mjs`、`src/touchback/typed-codec.mjs`、`input-state.mjs`。

本文是对当前采用合同的实施说明，不新增数字 method/event ID，不把未发布扩展标记为正式 AXTP。后续标准化时应先更新 AXTP 事实源，再发布并让 Runtime／Axent／RX／TX 同步绑定。
