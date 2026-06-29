# NearCast 快速测试方案

这份文档是 [TEST_CASES_DETAILED.md](D:/GitRepos/castreciever-demo/docs/TEST_CASES_DETAILED.md) 的压缩版，目标不是覆盖全部细节，而是让我们在不同节奏下快速判断“这版能不能继续往前走”。

建议把快速测试拆成三档：

- `S1`：开发者 5 分钟冒烟，适合日常改动后自测
- `S2`：合并前 15 到 20 分钟冒烟，适合提交前或主分支前
- `S3`：发布前 45 到 60 分钟冒烟，适合打 tag 前最后一轮

## 1. 通用规则

- 除非明确说明，全部测试使用 `build\Release\nearcast.exe`
- 建议统一带 `--log`
- AirPlay 冒烟优先在依赖齐全机器上执行
- 结果统一标记 `PASS / FAIL / BLOCKED / SKIP`

## 2. S1：开发者 5 分钟冒烟

### 目标

快速判断这次改动有没有把默认入口、日志、窗口或 ControlPlane 直接搞坏。

### 执行项

#### S1-01 构建和单测

```powershell
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

通过标准：

- Release 构建成功
- 现有测试通过

#### S1-02 默认启动

```powershell
.\build\Release\nearcast.exe --log
```

通过标准：

- 进程能启动
- 日志能写出
- 默认 `source=all` 行为符合当前构建能力

#### S1-03 ControlPlane 基础连通

- 连接 `ws://127.0.0.1:7020/`
- 调用 `cast.getStatus`

通过标准：

- 能连上
- 返回结构化状态

#### S1-04 UVC self-test

```powershell
.\build\Release\nearcast.exe --video-backend self-test --log
```

通过标准：

- 彩条正常
- 窗口能打开和关闭

### S1 阻断条件

- nearcast 启动即崩溃
- ControlPlane 无法监听
- 默认入口完全不可用
- self-test 不能出画面

## 3. S2：合并前 15 到 20 分钟冒烟

### 目标

快速验证当前 P0 主线：HID、AirPlay、日志控噪和基础控制面。

### 执行项

#### S2-01 HID 基础播放 2 分钟

```powershell
.\build\Release\nearcast.exe --source hid --log
```

通过标准：

- 能匹配目标 HID 设备
- 能出视频和音频
- 状态机能进入 rendering

#### S2-02 HID stop 和窗口退出

- 点击 stop
- 按 ESC
- sender 主动断开

通过标准：

- 三条路径都能干净退出
- 日志能看到 close / stop / transport close

#### S2-03 Product 日志控噪

```powershell
.\build\Release\nearcast.exe --log
```

观察 2 分钟投屏 + 1 分钟空闲。

通过标准：

- 不再持续刷普通 `video STREAM`
- idle read-timeout 不持续刷屏
- 关键状态和异常日志仍保留

#### S2-04 Debug 日志保留研发细节

```powershell
.\build\Release\nearcast.exe --log --debug
```

通过标准：

- `video STREAM` 和高频 stats 仍可见

#### S2-05 AirPlay 发现和 5 分钟镜像

```powershell
.\build\Release\nearcast.exe --source airplay --airplay-name nearcast --log
```

通过标准：

- iPhone/macOS 能发现 `nearcast`
- 能连接并镜像 5 分钟
- 断开后 nearcast 不崩溃

#### S2-06 AirPlay 固定密码路径

```powershell
.\build\Release\nearcast.exe --source airplay --airplay-password 1234 --log
.\build\Release\nearcast.exe --source airplay --airplay-pin 1234 --log
```

通过标准：

- 两条固定密码路径都可用

#### S2-07 ControlPlane 事件和 stopSession

- 订阅 `cast.subscribeEvents`
- 建立会话后调用 `cast.stopSession`

通过标准：

- 事件准确
- stopSession 能终止当前 source 会话

### S2 阻断条件

- HID 主路径不能稳定播放
- AirPlay 无法发现或连接
- product 日志明显回到刷屏状态
- ControlPlane 基础查询或 stopSession 失效

## 4. S3：发布前 45 到 60 分钟冒烟

### 目标

作为发布前最小矩阵，判断能否继续打 tag。它不是完整回归，但足够把当前 roadmap 的大风险拦下来。

### 执行项

#### S3-01 默认构建与 AirPlay 构建

- 跑一次默认 Release 构建
- 跑一次 AirPlay ON 或 AUTO 依赖齐全构建

通过标准：

- 默认构建不被 AirPlay 依赖拖垮
- AirPlay 构建能进入 embedded runtime

#### S3-02 HID 30 分钟稳定性

```powershell
.\build\Release\nearcast.exe --source hid --log
```

通过标准：

- 30 分钟无崩溃
- 内存、handle、线程无持续增长

#### S3-03 AirPlay 10 分钟镜像 + reconnect

```powershell
.\build\Release\nearcast.exe --source airplay --airplay-name nearcast --log
```

通过标准：

- 10 分钟镜像稳定
- 断开重连至少 1 到 2 次可恢复
- 默认音频或 `--airplay-no-audio` 路径符合预期

#### S3-04 ControlPlane 局域网调试

```powershell
.\build\Release\nearcast.exe --control-lan --log
```

通过标准：

- 日志打印真实 LAN URL
- 另一台机器可连通

#### S3-05 UVC self-test

```powershell
.\build\Release\nearcast.exe --video-backend self-test --log
```

通过标准：

- 彩条显示正常
- 不暴露共享渲染基础设施崩溃

#### S3-06 发布包检查

- 检查主包中 `OPT_IN_OPTIONS.md`
- 检查 AirPlay runtime 依赖和 Bonjour 相关材料

通过标准：

- 文档在包中
- 包结构与发布说明一致

### S3 阻断条件

- HID 30 分钟稳定性失败
- AirPlay 发现或播放失败
- 资源明显泄漏
- 发布包缺关键运行时或诊断文档

## 5. 建议的执行频率

| 场景 | 建议执行 |
| --- | --- |
| 改 UI、日志、ControlPlane、小型逻辑 | S1 |
| 改 HID 主链路、AirPlay host、source arbitration | S1 + S2 |
| 合并到主分支前 | S2 |
| 打 tag、发 ZIP/MSI 前 | S2 + S3 |

## 6. 一页式结果模板

```text
smoke_level: S1 | S2 | S3
result: PASS | FAIL | BLOCKED | SKIP
commit:
build: default | airplay
hid:
airplay:
controlplane:
uvc:
log:
package:
notes:
```

## 7. 当前最小建议

如果今天时间很紧，但又必须对外给一个“这版我敢不敢发”的判断，建议至少跑：

1. `S1-01` 到 `S1-04`
2. `S2-01`
3. `S2-03`
4. `S2-05`
5. `S2-07`
6. `S3-06`

这一套大概能在最短时间里挡住当前最危险的回归：起不来、HID 主链路断、AirPlay 发现断、ControlPlane 断、日志重新失控、发布包缺文档或依赖。
