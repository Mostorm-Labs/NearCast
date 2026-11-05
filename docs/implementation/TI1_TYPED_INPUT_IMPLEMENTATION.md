# TI-1 R2 实施与交接记录

日期：2026-11-05。范围：AXTP 合同、生成/验收、Runtime codec、Axent 适配与 RX 依赖。
状态：TI-1 完成；实现、本地验证与干净递归 checkout/build 验收均通过。

## 精确来源

| 仓库 | 分支 | 提交 |
|---|---|---|
| AXTP | codex/typed-input-ti1 | `48144141775da6c35e579d2498d88c0b0449ed61` |
| AXTP Runtime | codex/typed-input-ti1 | `22a21721f6ccb7d48eb980c1a94ff309325e446f` |
| Axent | codex/typed-input-ti1 | `21ba313b79cba13e9eb189860fed27a8493f35c4` |
| RX | codex/touchback-rx-joint-debug | 由本文件所在提交固定 Axent 指针与资源包 |

开发合同 `0.18.0-dev.feac6fa2a4b9`，published=false；SHA-256：
`feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0`。
Runtime `AXTP_SPEC.local.json`、Axent 唯一 vendored input 和 RX development-input
资源包绑定相同 source/snapshot。正式 spec release lock 未改，不是发布版本。
RX 只保留当前一个开发输入包；旧包从 Git 历史追溯。

## RX 控制面过渡行为

升级生成合同后，RX 状态投影仅输出新字段，移除公开的
`cast.setTouchbackMode` 方法。只有明确准备好的 `input-sample-v1`、非零
streamId、有效 acceptedInputTypes 和双 gate 才能投影为 active。幂等重试也
重新检查当前就绪状态，不能重放先前 active 状态绕过协议检查。

本轮尚未将 RX 的采样、UI 和 WebRTC 承载迁入新 codec，因此当前产品能力的
formats 为空，旧路径启用请求明确返回不可用；不能用此提交做新链路真机反控。
TI-2 必须实际接入完整 Frame/7×N 后才能恢复启用能力。本轮保留旧内部实现用于
后续替换和回归，未把旧数据格式注册为新合同的兼容协议。

## AXTP 文档与事实源覆盖

| TI-1 项 | 结果和入口 |
|---|---|
| A1 业务与端到端 flow | [business](../../third_party/axent/third_party/axtp/workspace/business/nearcast-touchback.md)、[WebCast/HID flow](../../third_party/axent/third_party/axtp/workspace/flows/nearcast-touchback-na20-nt10.md) 已全文同步 |
| A2 input 协议 | [input.stream](../../third_party/axent/third_party/axtp/workspace/protocol/input/input.stream.md) 包含开流、字段、7×N、Mouse、状态、故障与控制/字节示例 |
| A3 产品控制 | [cast.touchback](../../third_party/axent/third_party/axtp/workspace/protocol/cast/cast.touchback.md) 改统一 gate，分开 intent/pending/effective/cleanup |
| A4 正式规范 | [48-input-stream](../../third_party/axent/third_party/axtp/specs/48-input-stream.md) 及 Core/registry/codec/索引同步 |
| A5/A6 机器源 | input/cast registry 重写，退役槽不复用；具名 profile 明确状态子集和完整 DC 承载 |
| A7 正式验收 | 新 typed-input cases、fixture/profile、JS oracle、由源事实生成的正式向量 |
| A8 生成 | IR、JSON、Markdown、MCP、向量和 Runtime 头文件均经工具生成，无手改生成物 |
| A9 清退与入口 | 当前正文和可用生成声明不保留旧模式/旧布局；状态索引、链接、生成 drift 检查通过 |

AXTP 活动 protocol/specs/business/flow/registry/generated/MCP/IR 中的旧模式字段/
方法/format 扫描无有效声明；历史审计、退役元数据和必须拒绝的负例不等于保留旧协议。
Axent vendored snapshot 原样保留上游字节；CRLF 和历史证据原始空格不被重写，
当前协议源仍按正常 whitespace 规则验证，snapshot manifest 逐文件校验。

## 已运行验证

| 验证 | 结果 |
|---|---|
| AXTP Generator | 105 项通过；sources/protocol、状态/链接/health、生成 drift 通过 |
| JS Input oracle | 9 项通过；正式 corpus 25 个有效帧、13 个拒绝轨迹；typed-input 68 项观察 |
| AXTP 全部 conformance | 60 cases 通过；既有 cast-control 218 scenarios / 505 observations 保持通过 |
| Runtime Generator | 50 项通过，已审阅并更新合同变化对应的生成快照 |
| Runtime Windows CTest | 13/13 通过，含相同 25/13 跨语言轨迹、分片/CRC、20B 小帧与分片数溢出 |
| Runtime 通用 conformance | 16 passed / 24 unsupported / 0 failed；不虚报产品 gate/native-owner profile 支持 |
| Runtime 本地输入与版本 | exact snapshot、generated-version、开发输入拒绝被当作 release 的测试通过 |
| Axent Windows | input_stream/control_contract/protocol_codecs/version_smoke 4/4 通过；依赖边界检查通过 |
| RX Windows | nearcast 主程序完整编译/链接通过；TouchbackControl、UnifiedControlService、WebCast codec/router/capability 5/5 通过；依赖边界与 diff 检查通过 |
| 干净递归 checkout/build | RX `c757ce0` 和 6 个子模块清洁检出；从已提交 ZIP 恢复并验证 fingerprint；Runtime 12/12、Axent 4 项测试及边界检查通过；构建后各仓库仍干净 |

上面 native owner 均为模型替身。API submitted、媒体继续和系统应用真正收到
Touch 是不同证据；本轮没有宣称完成真机触摸注入。

RX 主程序在独立输出目录链接，避免覆盖运行中的旧 nearcast.exe。统一控制测试
原有 fixture 没有投影现有的五项画布配置，导致 PS10/PS11 的精确 unappliedFields
断言失败；已补齐 fixture，保留严格断言和原有生产设置逻辑。

干净验证固定 RX `c757ce041e96d70af68ce5d2791614e9b5ae7840`，逐层按固定
Git 指针初始化全部六个子模块，使用新构建目录。其 Runtime 配置未启用可选
JSON-RPC，故该次为 12 项；上表原工作树 13 项还包含 JSON-RPC session 测试。
Axent 干净构建启用具体 transport 依赖及其 JSON-RPC helpers，四项测试加依赖
边界共 5/5 通过。RX 根边界脚本、所有子仓库 diff/clean 检查均通过。
本记录后续收尾提交仅更新验收文档，未改变已验收的代码、协议包和子模块指针。

## 后续入口与 TX 协调

TX 会话已只读核对 AXTP 提交和 R2 布局，并接收本记录的源指纹；该会话尚未
独立重导出 SDK/重算 snapshot。其生产源码仍为 `a8ba517`，
未合并 macOS、未改其文件或进程。TX 目前是独立 JS codec，不直接消费这些 C++
子模块；精确合同/正式向量已交接，实际消费者迁移在 TI-3，并与 RX TI-2 一起
以同一 fingerprint 进入 TI-4。

TI-2 将 RX 旧模式 UI/控制替换为统一开关，按真实 OS 采样聚合 7×N，通过
`axent::input_contract` 使用完整 framing，仅声明真实 Touch 采集。TI-3 接入共同
引擎、来源/坐标/权限和平台 native provider；强制转换与 Mouse 采集仍后续单独验收。
