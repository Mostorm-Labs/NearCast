# Typed Input 迁移实施方案

更新：2026-11-06。TI-1 已按 R2 完成。TI-2 RX 与 TI-3 TX 的生产接入已实现，
验证结果、实际文件/接口与恢复流程见 [TI-2/TI-3 实施记录](TI2_TI3_TYPED_INPUT_IMPLEMENTATION.md)。
TI-4 真实触屏到目标应用、macOS 构建/真机验收，以及 TI-5/TI-6 仍未完成。

范围依据：[路线图](TYPED_INPUT_ROADMAP.md)。设计见
[现状与统一适配层](../architecture/TYPED_INPUT_AND_PLATFORM_ADAPTER.md)，协议工作见
[协议重写记录](TYPED_INPUT_PROTOCOL_REVISION.md)，精确合同见
[R2 整体设计稿](../architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md)。

R2 已按用户确认采纳，A1～A9 的正文、registry、IR、生成参考和正式 corpus 已同步。
AXTP 状态索引与原有四项计数偏差已经修正，状态/链接/生成 drift 检查通过。
Runtime 新 codec 和 Axent JSON-free 适配已实现，绑定相同开发快照；精确提交和
验收证据见 [TI-1 实施记录](TI1_TYPED_INPUT_IMPLEMENTATION.md)。旧 40B 实验不作为本轮证据。

## 1. 修改顺序与可复用成果

先定正式合同，再升级依赖，最后成套迁移 RX/TX；不能先在某端私造 typed 字节。
架构接口、共用失败模型与测试素材可以先准备，生产切换须依赖精确合同。
RX 与 TX 在合同确定后可分别实施，但使用同一 fingerprint 才进入联合验收。

可复用：RX 原生捕获/触点目标锁定/取消及本地 generation 隔离；Windows native
Touch、Mouse 和清理；TX 平台 factory；macOS 最新分支 Mouse/Scroll 实现、
本地策略切换屏障及真机反馈。需要重写的是旧模式语义及其耦合，不能把全部
平台代码判作废弃，也不能仅加一个 inputType 字段就宣称迁移完成。

## 2. TI-0：审计与架构基线

- 本次文档记录 RX、Windows 集成和 macOS 开发分支的独立固定提交。
- 旧单模式协议/登记/生命周期文档清除旧正文，只保留替代入口；旧版本从 Git
  历史追溯。可复用安全要求已进入新设计，不把旧协议全文并列留在活动文档中。
- 不修改 TX 工作树、运行进程、AXTP registry、生成文件或子模块指针。

完成依据：范围、差异、模块、平台能力、生命周期和以下迁移验收项可供两端执行。
这不代表新协议已采纳或新 Touch 链路已实测。

## 3. TI-1：AXTP 主规范重写、旧协议清退与依赖升级

这是 RX/TX 生产迁移的必需前置工作，不能用 RX 文档或本地私有 codec 替代。
拥有者是 AXTP 主仓库；Runtime/Axent 随后消费同一精确合同。以下 AXTP 路径
均相对 AXTP 仓库根目录，不是让 RX 直接修改嵌套副本。

### 3.1 修订性质与清退范围

审计基线为 AXTP `e986dcfd80ddd3361b922541ba01357d2c457735`。
`input.openStream`/`input.closeStream` 及 `cast.setTouchbackMode` 等相关方法
在 registry 中为 `draft`，但已进入生成产物和旧实现。本次是已生成草案的正式
破坏性修订，按仓库 Stage 40 amendment 流程执行，不能当作只新增一个可选字段。

当前产品方向已确认：重写旧单模式合同。新协议正文、示例、能力声明、schema
和生成参考必须同步替换；不能只加“已废弃”横幅后继续保留旧协议全文。
旧文本只从固定 Git commit/tag 追溯，不在当前协议目录复制 archive/legacy
完整版本。必要的修订记录只保留日期、旧提交、替代原因与新入口。

不变语义的 ID 保持；移除的 ID/fieldId 不复用于别的含义。若扫描发现另有
stable/MVP 消费者，需明确版本边界及最小退役记录，不能静默修改其语义；
这不意味着要在新当前协议文档中保留旧使用说明或双栈示例。

### 3.2 AXTP 文件级任务清单

| 任务 | AXTP 文件/目录 | 修改及完成依据 |
|---|---|---|
| A1 需求与端到端流程 | `workspace/business/nearcast-touchback.md`；`workspace/flows/nearcast-touchback-na20-nt10.md` | 整理事件类型与输出策略分离的产品方向；重写发现/能力、控制面来源绑定、统一 gate、open、Touch 完整采样/Mouse 事件、关闭/异常流程；清除默认 Mouse 回退及按类型 reset-close-open |
| A2 输入流草案全文替换 | `workspace/protocol/input/input.stream.md` | 用开流上下文、类型集合、Touch 7×N 同采样、Mouse 各事件、坐标与失败规则替换旧正文；data 不保留独立 input header、重复长度/CRC 或绑定字段；旧 open/result 表、固定 record 解释、旧二进制示例与模式选择段全部移除，不以追加新章节代替重写 |
| A3 产品控制面草案全文替换 | `workspace/protocol/cast/cast.touchback.md` | 统一开关与真实 pending/effective/type 状态；删除 setMode、requestedMode/negotiatedMode 及模式选择流程；保留授权、目标、几何与独立质量偏好 |
| A4 正式人读规范对齐 | `specs/30-registry.md`、`specs/40-codec.md`；必要时 `specs/10-contract.md` / `specs/20-core.md` | 反向核对 feature/ID/字段及 typed payload 的规范入口，明确版本、长度/CRC、未知类型、扩展与拒绝规则；补足当前正式规范对 input payload 的说明或正式引用，不只留在 workspace 草案；标准 STREAM16 不变；补齐 WebCast 完整 Frame/会话 profile 与通用流状态子集声明 |
| A5 输入 registry 修订 | `contract/registry/domains/input/domain.yaml` | 改写 InputOpenStreamParams、InputOpenStreamResult、InputStreamCapability；移除 preferredMode/supportedModes/modeRequirement/acceptedMode/inputModes；登记新类型集合、类型限额、format、Stream Context、Touch 7×N 和 Mouse 变体记录事实；删除旧格式的有效声明；现有 IR 无法表达的 wire 事实由 A7 扩展工具支持，不能在单端硬编码 |
| A6 Cast registry 修订 | `contract/registry/domains/cast/domain.yaml` | 移除 cast.setTouchbackMode 与 CastTouchbackModeRequest；改写 CastTouchbackState/Capability/ChangedEvent，清除旧 mode 字段、supportedModes、事件 trigger、描述及被引用的旧 schema；同步 getStatus/getControlCapabilities 的嵌套类型 |
| A7 生成器与正式验收 | `tooling/generators/src/**`、`conformance/manifest.yaml`、`conformance/cases/**`、`conformance/profiles/**`、`conformance/fixtures/**`、`conformance/reference/**` 及验证脚本 | 按新数据模型补齐 IR/校验/emitter 与完整 Frame、Touch 多指采样/Mouse vector 生成及正负测试；新增 input/cast touchback cases、profile/fixture 和可执行 reference/validator；旧 golden、断言和示例不再描述模式协商；不能只新增静态 case 或重录 snapshot 当作输入流 conformance |
| A8 完整重新生成 | `contract/protocol/axtp.protocol.yaml`、`contract/generated/**`、`contract/mcp/**`、`contract/test-vectors/**`、generator snapshots | 仅从修订后的事实源/生成器产生；同步 JSON、Markdown、method/capability/schema 与绑定所需产物；旧字段、方法和格式不得继续作为可用协议出现 |
| A9 仓库入口和全量扫尾 | `docs/**`、`workspace/protocol/README.md` 及相关索引、flow 引用、release artifact 输入 | 更新当前入口与引用；扫描遗漏的旧术语和规则并逐项归类/清理。未受影响的 cast.presentation、媒体和其它 domain 不能被顺带删除 |

A2/A3 的执行顺序是先评审新正文，再按 A4～A8 修订/生成；本轮已经按 R2 完成。
[协议重写记录](TYPED_INPUT_PROTOCOL_REVISION.md) 对应已采纳的字段、布局、
类型/身份、坐标、错误与清理。旧基线没有独立 input/touchback conformance
cases 和正式 typed vectors，A7 已新增这些验收，并非给已有覆盖改名。

NA20/NT10 的 flow 也在 A1 范围内：NA20 只透明中继，不能猜输入类型；NT10
作为终点须声明实际可输出类型/策略。仅能输出 Mouse 的 HID 终点不能自动
接受 native Touch。初版仍以 WebCast/Windows 验收，设备固件实现不纳入本轮。

### 3.3 验证与“旧协议无残留”完成条件

在 AXTP 根目录按当前工具链执行（这里列的是实施任务，不是本次已运行结果）：

```text
pnpm --dir tooling/generators build
pnpm --dir tooling/generators test
pnpm --dir tooling/generators validate:sources
pnpm --dir tooling/generators generate
pnpm --dir tooling/generators validate:protocol
node tooling/scripts/validate-conformance.mjs
node tooling/scripts/check-links.mjs
node tooling/scripts/check-protocol-status.mjs
bash tooling/scripts/check-generated-drift.sh
git diff --check
```

逐项记录搜索结果，不能仅以构建成功退出：

- 活动协议正文/示例中不再出现单模式选择、隐式回退、按类型重开及旧 payload
  布局；修订记录只允许提到旧名称和固定提交，不保留完整旧合同。
- registry/IR/generated/MCP 中旧格式和上述删除字段/方法无可用声明；必要的
  ID 退役元数据单独核对，禁止偷偷复用。清理依据对象/引用关系，不全库盲删 mode。
- 以 `touch-batch-v1`、`preferredMode`、`supportedModes`、`modeRequirement`、
  `acceptedMode`、`inputModes`、`requestedMode`、`negotiatedMode`、
  `cast.setTouchbackMode`、`CastTouchbackModeRequest` 和旧 header/record 结构
  扫描上表全部目录；每个命中须有结论。其它 domain 的合法 mode 不受影响。
- 新生成产物能再次生成且无 drift；新 Touch/Mouse vectors 与控制 cases 通过；旧格式
  只作为必须拒绝的测试输入时可出现，不得留作有效 golden、fixture 或默认 profile。
- RX 的旧协议/登记/生命周期入口只指向新文档，当前实现差异表可以明确标注旧
  事实用于迁移审计，不能被作为新协议实现依据。

### 3.4 Runtime、Axent 与两端绑定

1. Runtime 绑定评审采纳后同一精确 source/generated snapshot 与 manifest，更新
   headers/schema/codec、typed payload、新 open/result 和 framing 验证。开发快照
   使用既有 local-development binding；仅当已发布 spec 时更新 `AXTP_SPEC.lock.yaml`，
   不把未发布草案伪装成正式 release lock。
   清除当前锁定快照中的旧有效合同；不在多个 snapshot 目录留下不同默认版本。
2. Axent 更新公开类型、控制面合同、schema 适配和 provider；移除旧模式公开面，
   保持 NearCast 不直接包含 Runtime ID/headers。同步 Axent 所携协议资料副本，
   不能只更新 Runtime 而保留旧 `third_party/axtp` 文档供下游继续照抄。
3. 先提交/验证 AXTP 和 Runtime/Axent，再固定 RX 父仓库指针；向 TX 交接同一
   source/generated fingerprint 和正式 vectors。TX 当前是独立 JS codec、没有 C++
   子模块消费点，已由其会话只读确认基线；实际 codec/运行时消费在 TI-3 完成。
   TI-2/TI-3 切换后，两端指纹必须一致才进入 TI-4。发布 artifact 如纳入本次分发，
   必须从同一精确合同构建，不混装旧资料。

退出依据：A1～A9、清退扫描、正式验证、Runtime/Axent 绑定均有具体结果。
**AXTP 当前正文与生成合同仍存在旧有效协议时，TI-1 不得完成，RX/TX 不得以
新 typed-input 已就绪进入联合验收。**

## 4. TI-2：RX Touch-only 与统一开关

| 修改点 | 文件/模块 | 目标行为 |
|---|---|---|
| 原生来源分类 | `src/ui/PresentationControlsHost.cpp`、`PresentationControls.h/.cpp` | 初版只发送真实 PT_TOUCH；Pen 不再隐式宣称为 Touch 支持；保留 promoted Mouse 去重、初始目标锁定、取消与有界队列 |
| 原生采样聚合 | 同上及采样 DTO/发送队列 | 依据 OS 采样帧聚合各 target 的多指；按正式合同构建 7×N，含本次终态；不得把任意 queue drain 或逐 pointer 回调当同一采样 |
| 产品状态/操作 | `src/casting/UnifiedCastHost.cpp`、`src/control/TouchbackControl.h/.cpp` | 删除 touchbackModes/setMode 和 requested/negotiatedMode；统一 enabled 意图；状态如实展示 pending/effective、accepted types、原因 |
| 规范合同/控制公开面 | Axent 对应 contract/adapter 与生成消费 | 正式移除旧模式字段/操作；旧调用明确不支持，不悄悄映射成 enable；初版不交付旧协议双栈 |
| 流管理 | `src/webcast/WebCastUnifiedHost.cpp`、`WebCastTouchbackRouter.h/.cpp` | open 请求 typed Touch、按实际结果激活；close/fault/超时均有状态出口；晚结果不能激活旧 context/generation；同 session 不复用 streamId |
| 数据编码/能力 | `src/webcast/TouchbackCodec.h/.cpp`、`TouchbackCapabilities.*` | 通过 Axent 消费正式 codec/合同；完整 Frame + STREAM16 + type/7×N；仅声明已实现/允许的采集类型和限额 |
| WebRTC AXTP 承载 | WebCast control adapter 与 Axent transport/session provider | 补齐正式完整 Frame profile、标准 CONTROL/RPC/APP_READY 与认证媒体关联；保留产品 text 分流，不影响 RTP 媒体 |
| 调试与产品 UI | `control-plane-ws-debugger/src/control-console.ts`、`unified-control.ts`，相关 schema/模板/测试及 overlay 状态 | 去掉 Touch/Mouse、preferred/required 控件；显示统一开关、等待/原因；几何/画质偏好仍独立保留 |

统一开关指“请求启用/关闭该 target 的反控”，不是绕过本地现场 opt-in、TX
授权或 native readiness。保留现有本地安全退出方式；避免把两处 UI 各自当
成是否 Active 的事实源。开关开启但协商失败，必须显示失败/不可用状态。

验证重点：采集类型真实、坐标归一正确、旧 mode 控件/调用不能改变新流、
首次 Down 仅在有效 open 后发送、关闭/隐藏/焦点/几何变化均取消、超时可恢复。
更新现有 `TouchbackControlTest`、`WebCastTouchbackCodecTest`、
`WebCastTouchbackRouterTest`、`WebCastTouchbackCapabilityTest`、
`PresentationTouchbackModeTest` 及相关 UI 测试；保留媒体回归与边界检查。

## 5. TI-3：TX 共用引擎与平台接入

拥有者：TX 项目。以下路径相对 TX 仓库，不在 RX 修改平台生产代码。

### 集成 macOS 开发分支

用户已允许按需将 `codex/macos-input-control` 合入 TX 当前调试分支。对固定的
Windows `a8ba517` 与 macOS `5eea952` 做 `git merge-tree --write-tree` 预检后，
共有 6 个冲突文件：`dist/index.html`、`src/platform-capabilities.mjs`、
`dist/platform-capabilities.mjs`、`src/touchback/platform-input.mjs`、
`dist/touchback/platform-input.mjs`、`src-tauri/src/lib.rs`。
该预检仅描述迁移前状态。TI-3 已完成实际合入（`2d939a0`），并在
`142550f` 中提交新共用引擎、平台桥接与 dist；没有使用整文件 ours/theirs
放弃另一平台。下列项目为原任务分解，最终路径与能力以实施记录为准。

实现前先在 TX 集成这两条分支：factory 同时保留 Windows 双 native provider
与 macOS interactionMode 参数；Rust commands 同时注册 Windows Mouse 与
macOS permission/Scroll；UI 按平台呈现能力和本地策略；src/dist 对应一致。
不能整体取 ours/theirs 丢失任一平台成果。集成后运行两平台模型/配置测试，
Windows 构建与 macOS 构建/签名和本机验证分别记录，再做新合同迁移。

### 共用引擎迁移

1. **合同适配：** 修改 `src/touchback/codec.mjs`、`session.mjs` 与
   `src/webcast/launcher-compatible-sender.mjs`，消费新格式与类型集合；剥离
   acceptedMode 对记录解释的控制，清退旧协议 decoder/激活路径；旧数据仅可
   作为必须拒绝的负例，不保留默认兼容分支。
2. **共用执行引擎：** 从 `src/webcast/touchback-sender.mjs`、
   `windows-input.mjs`、`macos-input.mjs` 提取共用验证、所有权、队列、
   generation、超时/取消与清理结果。transport wrapper 不再自行完成注入状态机。
3. **原生 adapter 合同：** 演进 `platform-input.mjs`、
   `tauri-native-bridge.mjs`、`macos-native-bridge.mjs` 及 Rust commands。
   接口/结果按架构文档统一，Rust 保留参数验证和原生状态账本。native 域只
   允许一个活动 owner；禁止多个 engine 共享全局状态却声称隔离。
4. **Windows：** 复用 `pointer-injection.mjs`、`src-tauri/src/lib.rs` 的 Touch
   及 `windows_mouse.rs`/model 的 native 成果；初版只开放 typed Touch→Touch，
   实际 contact 上限不超过已探测值。保留部分成功/清理失败行为，按共同结果输出。
5. **macOS：** 将 `codex/macos-input-control` 的 `macos-input.mjs`、
   `macos_input.rs`/model、Scroll bridge、策略 UI 与对应测试纳入迁移基线。
   保留 Mouse/Scroll provider，接入同一引擎；当前 native Touch 不支持则明确
   拒绝 Touch open。mouse/touch-scroll 属于显式转换策略素材，初版不静默启用。
6. **几何：** 引入 native 采集目标/显示器描述和统一 GeometryMapper，替换
   app 传入的 CSS screen 尺寸假设。不能证明 capture→desktop 对应则禁用反控。
7. **能力与界面：** 让 platformInfo/`platform-capabilities.mjs`、`dist/app.mjs`
   显示真实类型/readiness/策略/限制；按项目方式同步发布用 dist，核对 src/dist。

退出依据：Windows/macOS 使用相同 engine 测试，provider 仅承载系统差异；
Windows 有 native Touch 正向路径，macOS 无 native Touch 时有明确拒绝路径；
清理失败不能被重新初始化或 UI 开关绕过。现有 macOS 真机成果单列保留，
不能把历史 Mouse/Scroll 实测当作新 typed Touch 验收。

## 6. TI-4：初版联合与真机验收

| 层次 | 必须证明的行为 | 不能替代它的证据 |
|---|---|---|
| 正式合同 | C++/JS 对同一有效/无效 Touch/Mouse vectors 给出一致结果；多指采样、边界/CRC/格式/类型/context 拒绝 | 两端都编译成功 |
| 控制流程 | 来源绑定后未 open 不注入；双方授权/类型/几何/native 就绪才 Active；超时、晚结果、旧 context/generation、幂等缓存不越权 | 控制通道 ready 或 enabled=true |
| 引擎/状态 | Down/Move/Up/Cancel、多 contact、orphan、ID 重用、批次内重复接触、队列超限、断线及关闭无残留 | 只测单次 tap；只验证解析成功 |
| 原生失败 | prepare 失败、权限撤销、部分提交、异步迟到、cleanup 失败阻止继续；不重放已经执行的前缀 | fake sink 永远成功 |
| 几何 | 归一四角/中心、letterbox、原生单位/舍入；有效主屏绑定；错误显示器、旧 revision、拓扑变更拒绝 | CSS screen 大小相同或移动看起来接近 |
| Windows 真机 | 接收应用观察到真正的 Touch（单指 tap/拖拽、多指独立生命周期、Cancel）；关闭/重开/断开/几何变更无卡住 | injectionCount 增加；看到 Mouse 点击 |
| macOS 初版 | 新 native Touch-only 合同如实拒绝，媒体继续，UI 显示原因；现有 Mouse/Scroll 分支证据保留 | 触摸式滚动被称为原生多点 Touch |
| 媒体/目标隔离 | 反控错误不停止分享音视频、不控制错误 target；第二 native owner 被明确拒绝 | 仅输入单元测试 |

验收记录必须包含 RX/TX/Axent/Runtime/协议固定提交、fingerprint、设备/采集目标、
系统/DPI/权限、允许类型/输出策略、native 结果与目标应用观察。保存 release /
reopen during held gesture 的单独结果；macOS 现有 verification 对此仍未完成。
当 Windows 新链路及上述拒绝/隔离通过后，才能称“初版 Touch/native 完成”。

## 7. 后续 TI-5 / TI-6

Mouse wire 与按钮/修饰键/滚轮规则已在 TI-1 按 R2 正式采纳。TI-5
增加真实 Mouse 采集、逻辑归一化和去重；不再以推迟 Mouse 定义代替合同设计。
测试 Touch 未结束时 Mouse 事件交错，不互相 reset/release；未来
设备移除取消只作用于其拥有状态。引擎可提前用类型化内部 fixture 验证隔离，
fixture 必须遵守 TI-1 已采纳的 Mouse wire，不能私自新增协议字段。

TI-6 给 force-touch/force-mouse 明确支持矩阵、损失、阈值/手势、拒绝行为。
macOS mouse/touch-scroll 可复用为 Touch→Mouse 的不同交互 profile，不能简单
当作三种顶层策略中的 native。鼠标 hover/右中键/滚轮到 Touch、多指到 Mouse
均需独立规则；键盘/文本不强行转换。策略切换必须经过清理和队列屏障。

## 8. 每个实现提交的检查

执行受影响 Windows target/CTest、TX Node/Rust 对应测试、新正式 conformance、
src/dist 一致性、`scripts/Test-AxtpDependencyBoundary.ps1`、`git diff --check`
及干净递归 checkout 验证。跨子模块提交先验证子仓库，再固定父仓库指针。
构建/模型通过与真机输入接受分开记录，不将协议联通写成触摸注入已验证。
