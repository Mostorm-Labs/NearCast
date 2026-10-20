# 三协议多路控制能力清单

日期：2026-10-20。状态：**设计提案，可评审；接口尚未实现或发布**。

本次交付对应用户批准的“多路控制能力清单＋协议契约＋正式 App 接入方案”。
范围是把已经接入 Unified 的 HID、AirPlay、WebCast 提供给正式 App 和控制端。
不修改媒体时钟、编解码、协议重试、准入/FIFO、音频策略，不启动或恢复真机观察。

## 1. 依据与有效范围

| 来源 | 分类与用途 |
| --- | --- |
| [层级边界](LAYER_BOUNDARIES.md) | 当前约束：NearCast 产品宿主 → Axent → cpp-runtime |
| [音频策略](PRESENTATION_AUDIO_POLICIES.md)、[布局策略](PRESENTATION_LAYOUT_MODES.md)、[逐路控制](PRESENTATION_CONTROLS.md) | 已有产品语义；本提案仅将它们投影到控制面 |
| [既有控制协议](../CONTROL_PLANE_PROTOCOL.md) | Legacy 兼容基线，不代表多路接口已经实现 |
| [AXTP 扩展请求 r1](../contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md) | 当前登记提案；已按锁定 0.15.0 及上游源核对，替代 r0 的候选 wire 表面 |
| [第二批配置计划](../implementation/UNIFIED_PRESENTATION_SETTINGS_PLAN.md) | P1 六字段、状态/保存/同步语义、分步实施和 PS-01～PS-12；尚未实现 |
| [混合交接](../verification/MIXED_UNIFIED_LONGRUN_HANDOFF.md) | 明确普通 App／ControlPlane 的三协议多路迁移尚未完成 |
| [多路架构](MULTI_SESSION_PRESENTATION_ARCHITECTURE.md)、[路线图](../ROADMAP.MD) | 设计背景；原文标为 proposed 的部分不升级为已批准事实 |
| 下列源码 | 实现现实，不以类名或已有代码替代产品契约 |
| 当前聊天的人工反馈与本机测试证据 | DPI 显示问题已获用户验收；动态画音在确认时正常；8 小时长稳未完成，自动检查按用户要求停止 |

源码基点为 `d80986d437730d77e07570341bb644ceadaee17a` 加本机尚未提交的
PerMonitorV2 修复。本轮仅增加设计文档，保留已有修改。已停止观察的时长不能继续累计。

## 2. 实现现实与缺口

- [正式 App](../../src/App.cpp) 的 `ControlPlaneServices` 仍按 HID/AirPlay
  的 selected/fallback source 聚合单会话结果，没有接入 WebCast 多路投影。
- [显式混合入口](../../tools/airplay_protocol_probe.cpp) 已组合一个共享 runtime、
  三协议 provider、WebView 和统一 retention 分发，但组合逻辑仍在工具入口。
- [共享 runtime](../../src/media/gstreamer/presentation/HidUnifiedPresentationSession.h)
  已有布局、两种音频模式、逐路开声及 `ApplyPresentationControl`。
  `Snapshot()` 和逐个 `SessionSnapshot()` 是独立调用，不能拼接冒充原子全量快照。
- [逐路目标](../../src/presentation/PresentationControl.h) 已包含
  session ID＋generation、slot ID＋binding generation、lifecycle generation。
- [ControlPlane](../../src/control/ControlPlane.h) 已有 20 个正式 `cast.*` 方法、
  3 个私有兼容方法和 12 个正式事件；新接口必须区分现有能力和提案能力。

## 3. 分期能力矩阵

“P0”指首个最小多路控制闭环；“P1”指后续配置接入，不是已有功能完成标记。

| ID | 能力 | 现有可复用部分 | 缺口与建议 | 批次 |
| --- | --- | --- | --- | --- |
| UC-01 | 能力发现 | route 表、平台容量计算 | 报告控制契约版本、profile、可用方法/事件和操作边界 | P0 |
| UC-02 | 三协议统一快照 | runtime/provider snapshots、cast.getStatus | 一次捕获 sessions、slots、音频意图/有效集及 receiver 状态；增加 unifiedControl 分组 | P0 |
| UC-03 | 初次加载与断线恢复 | AXTP identify/eventMasks、snapshot-only 原则 | 订阅功能事件后读快照，按 epoch/序号及完整提交组同步；缺口后重新校准 | P0 |
| UC-04 | 精确逐路下屏 | ApplyPresentationControl、三协议 retention | 全目标 fencing、异步回执、只路由对应 owner | P0 |
| UC-05 | 精确逐路开/关声 | 同一 runtime 控制入口 | 显式 enabled 值；重试不反转状态，不绕过现有 automatic/exclusive 策略 | P0 |
| UC-06 | 操作结果查询 | Axent 异步控制操作 | 断线后查同一 commandId；区分 queued、applied、rejected、failed | P0 |
| UC-07 | 正式 App 共享宿主 | 混合工具入口 | 提取产品组合所有者；App 与工具注入同一宿主；按 profile 单选 | P0 |
| UC-08 | 布局与音频模式 | 三个 runtime setter | 单字段命令、声明即时生效与失败含义；保持既有策略 | P1 |
| UC-09 | 容量/profile/启用协议 | 启动参数、PresentationCapability | configured/applied/pendingRestart 分开；首版仅重启生效，不运行中重建图 | P1 |
| UC-10 | 窗口、名称与认证配置 | 已有相关 cast.* 方法、native UI | 映射到真实共享窗口/对应协议 owner，提供精确能力声明 | P1 |
| UC-11 | 本地设置保存 | 既有设备选择/身份保存可参考，文件独立 | 字段级保存、单写者、原子落盘、配置/应用/保存部分结果；不保存会话选择及临时密码 | P1 |
| UC-12 | LAN/远程新接口 | 旧调试监听选项 | 本提案首版仅回环；远程新接口需另行定义鉴权和权限契约 | 后续 |
| UC-13 | 新协议、任意布局、DSP | 不属于控制迁移 | 无本轮实施项 | 不包含 |

## 4. 状态语义与约束

| 概念 | 控制端应如何理解 |
| --- | --- |
| receiver 已启用/Ready | 协议接收能力状态；不表示存在媒体或呈现成功 |
| session 连接/认证成功 | 一个协议会话；不自动占用上屏槽位或抢占音频 |
| MediaReady / Presented | 使用现有准入提交状态；不以源帧计数或连接数推断 |
| audio enabled | 用户/策略选择意图；与实际 ready、有效混音参与分开 |
| effectiveAudioSessions | 图上已应用的有效参与集合；仍不是人的听感证明 |
| presentationCapacity | 总上屏容量；不是三协议分别各拥有相同数量的槽位 |
| slotId | 呈现位置标识，不是设备或会话身份 |
| SessionKey / binding / lifecycle | 必须完整校验；移除、替换、重入后旧目标失效 |
| 静态、暂停、无声 | 不能自行推导为断线或触发清退 |
| 配置已接受/已应用/已保存 | 分别观察；等待重启不等于已生效，政策已采用也不证明人的听感 |

产品容量选项维持 1/2/4/9/16；内部硬上限 16 不等于本机已验证容量。
报告 configured、validated（未知时缺省）、effective、运行中 applied 容量和限制原因。
validated 来自既有平台能力依据，不等于人工长稳验收；不得把“未知验证”显示成没有实际上屏。

P1 追踪：UC-08 → 配置计划 PS-01/PS-02/PS-03/PS-10/PS-11；
UC-09 → PS-04/PS-05/PS-08；UC-11 → PS-06/PS-07/PS-09/PS-12。
UC-10 继续复用窗口/名称/认证专属合同，不纳入 setPresentationSettings 的六字段 patch。
这些是待执行的验收计划，不能视为新能力已通过测试。

## 5. 兼容与归属

- 新客户端通过版本和能力发现使用多路接口，不从旧单会话 `activeProtocol` 猜多路状态。
- Legacy profile 的既有方法/事件保持兼容；Unified 首版为显式选择，
  不在这次迁移中擅自改变软件默认 profile。
- Unified 下旧接口只能提供真实且符合旧 schema 的结果；无法无歧义映射的
  单源写操作返回明确不支持，不选择任意一路作为目标。
- 新方法/事件名称见[AXTP 扩展请求 r1](../contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md)。
  当前 Axent 注册器要求正式生成项或已分配私有 ID；不得直接硬编新 ID 绕过它。
- 产品 JSON、会话聚合和权限属于 NearCast。Axent 保持通用路由/异步操作能力，
  cpp-runtime 保持 wire/schema 机制；本轮不改子模块。

## 6. 完成标准与交付边界

本次设计交付：能力有批次、状态有来源、接口有精确目标和失败含义、
App 有单一运行时所有者，三个主要验收场景有可执行的后续验证计划。

后续实现验收：
1. 控制端断线期间发生加入/移除/重入，重连后准确恢复当前状态。
2. 旧会话、旧槽位绑定或旧生命周期命令被拒绝，不能作用到新目标。
3. 下屏/静音 A 不误停 B；音频策略允许的联动必须与误伤区分。

音频短暂加速/畸变、WebCast 断线/STUN、码栏和租约归属间歇失败继续独立跟踪。
新控制面测试通过不关闭这些既有问题，不恢复长稳自动任务。

下一步材料：[AXTP 扩展请求 r1](../contracts/AXTP_UNIFIED_CONTROL_EXTENSION_REQUEST.md)、
[正式 App 接入方案](../implementation/UNIFIED_APP_CONTROL_PLANE_PLAN.md)、
[第二批配置计划](../implementation/UNIFIED_PRESENTATION_SETTINGS_PLAN.md)。

