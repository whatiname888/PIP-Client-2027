# MFC 移植说明

本目录记录 PIP-Client 从 Qt/QML 迁移到 Windows MFC 的实现边界、模块对照与已知差异。
代码与构建说明见 [`mfc/README.md`](../../mfc/README.md)。

## 1. 为什么保留两套实现

Qt 版是跨平台交付基线（Windows + Ubuntu，QML 界面、QRhi 独立呈交）。MFC 版用于
Windows 原生交付与教学/维护场景：单进程、无 Qt 运行时依赖、可直接用 Visual Studio
调试 Win32 消息与线程。两者共用：

- `proto/`：官方消息定义（同一份 `.proto`，protoc 3.20.3）
- `resources/`：欢迎页图片、字体、HUD 图标
- `docs/protocol/protocol_2027.md`：协议基线
- `docs/design/`：界面与 HUD 设计档案

因此两套实现的 wire 行为与视觉语言不会漂移。根目录 CMake 工程不受 MFC 目录影响，
`mfc/CMakeLists.txt` 是独立工程。

## 2. 模块对照

| Qt 版 | MFC 版 | 说明 |
| --- | --- | --- |
| `src/main.cpp` + `AppController` | `mfc/src/app/client_app.cpp`、`client_controller.cpp` | 应用生命周期与导航 |
| `DataPipeline`（Qt MQTT + QThread） | `net/mqtt_client.cpp` | 自带 MQTT 3.1.1 栈，命令队列 + 回调经 PostMessage |
| `protocol_catalog` | `protocol/protocol_catalog.cpp` | 复用同一套描述符与校验规则 |
| `VideoReceiver`（UDP + 解码线程 + 邮箱） | `video/video_receiver.cpp`、`hevc_decoder.cpp` | 结构相同；呈交改为 GDI+ |
| `SerialController` | `serial/serial_controller.cpp`、`serial_frame.cpp` | 0x0311 帧与 CRC 与原版逐字节一致 |
| `InputController` + `native_input_windows` | `input/input_controller.cpp`、`input_state.cpp` | RAW INPUT 采集，节拍在协调器线程 |
| `Main.qml` / 各页面 | `ui/main_frame.cpp`、`welcome_view.cpp`、`arena_view.cpp` | 自绘 + 双缓冲 |
| `RmulHud.qml` | `ui/hud_view.cpp` | 2560×1440 设计坐标缩放 |
| `ClientMenu.qml` + 设置页 | `ui/client_menu.cpp` | 自绘按钮 + 原生 `CEdit` |
| `AppController` 偏好 | `app/preferences.cpp` | INI 文本、原子替换 |

## 3. 线程与消息

- 后台 → UI 唯一通道：`PostMessage(kBackend*)`，`lParam` 为堆对象，UI 处理后释放。
- 事件类型：连接状态、协议消息、视频新帧、图传统计、错误、串口负载。
- 关闭顺序：键鼠节拍线程 → 串口 → 图传（接收 + 解码）→ MQTT；全部 `join` 后再释放对象，
  防止回调访问已销毁窗口。
- 视频帧以 `shared_ptr<const VideoFrame>` 跨线程共享，发布后不可变；UI 只取最新一帧。

## 4. 与 Qt 版一致的关键约束

- MQTT：3.1.1、clean session、keepalive 10 s、22 个官方 topic 全部 QoS 1 订阅、
  键鼠/`CustomControl` QoS 0、其余发布 QoS 1、重连 1→2→4→8→16→30 s。
- 协议：topic 名 = protobuf 消息名；解析前先做字段范围/长度/身份校验，非法消息丢弃并
  不覆盖旧快照。
- 身份：红方 1/3/4/5/6/7/8/9，蓝方 101–109，2/102 保留；client_id 为 ID 十进制字符串。
- 串口：0x0311，`A5 | len(LE16) | seq | CRC8 | 0311 | payload | CRC16`，负载 ≤60 字节，
  921600/8N1/无流控。
- 键鼠：官方 16 位键位顺序 W S A D Shift Ctrl Q E R F G Z X C V B；鼠标为未加速相对量，
  Y 默认翻转，滚轮 120/格不乘灵敏度；每场默认关闭。
- 未知数据：显示 `—`/`未知`，不使用 0、示例数据或推断的灰卡。

## 5. 已知差异

| 项 | Qt 版 | MFC 版 | 影响 |
| --- | --- | --- | --- |
| 视频呈交 | QRhi/D3D11 独立线程 | GDI+ `DrawImage`（CPU 转 BGRA） | CPU 占用更高，无硬解 |
| HUD | 双弧热量、目标详情、经济、20 段弹量、小地图 | 双方卡片、计时、控制点、自身血条、模块灯、快捷键 | 信息更少，布局同源 |
| 小地图 | SVG 底图 | 占位框 | 无地形 |
| 菜单 | QML 完整设置页（含键盘图、检查卡） | 会话/图传/串口/键鼠/显示/诊断/关于 | 无逐项自检流程 |
| 更新与崩溃 | 独立更新助手 + minidump | 未实现 | 需手工更新 |
| 平台 | Windows + Ubuntu | 仅 Windows | 符合 MFC 定位 |

## 6. 验证状态

- **静态核对**：协议字段、校验规则、串口帧、键鼠编码均按 Qt 源码逐行对照移植。
- **未执行**：本交付环境没有 MSVC/MFC、Protobuf 3.20.3、FFmpeg 7 SDK，无法编译与运行；
  首次在开发机构建时需按编译错误做小幅修正，并按 `mfc/README.md` 的流程做实机联调。
- 建议的最小验证顺序：
  1. 编译通过，欢迎页可切换赛事并进入赛场；
  2. `Esc` 菜单可切换 8 个分区、编辑并保存会话参数；
  3. 本机或联调环境启动 MQTT，确认 22 个 topic 订阅成功、`GameStatus` 能刷新 HUD 计时；
  4. 播放 HEVC 图传流，确认首帧、丢包恢复与退出清屏；
  5. 串口回环验证 0x0311 收发；键鼠启用后确认 75/200 Hz 发布与关闭时的中立帧。

## 6. 构建与运行验证（2026-12-09）

本机用 **Visual Studio Build Tools 2022 17.14**（MSVC 14.44 + MFC 组件 + Windows SDK 10.0.26100）、
**Protobuf 3.20.3**（静态库，`/MD`）与 **FFmpeg 7.1** 共享 SDK 完成了首次真实构建：

| 步骤 | 结果 |
| --- | --- |
| CMake 配置（Ninja + Release） | 通过；`protoc 3.20.3` 版本校验通过 |
| 全量编译（28 个源文件） | 通过，0 错误；仅有 MFC/系统头的常规 4 级警告 |
| 链接 `PIPClientMfc.exe` | 通过（1.3 MB），MFC/Protobuf/FFmpeg 依赖闭包正确 |
| 启动 | 通过：欢迎页 → RMUL → 比赛页 → Esc 菜单切换，日志与偏好正常写入 |

首轮构建修复的问题（均已提交）：

1. `include(ffmpeg.cmake)` 在 CMake 中按“文件名”解析，不会搜索 `CMAKE_MODULE_PATH`；改为 `include(ffmpeg)`。
2. Ninja 生成器不会像 VS 工程那样自动补 MFC：显式加入 `_AFXDLL`、`atlmfc/include`、`mfc140u.lib`、`mfcs140u.lib`。
3. Unicode MFC 需要 `/ENTRY:wWinMainCRTStartup`，否则 CRT 找 ANSI `WinMain`。
4. `res/app.rc` 已嵌入清单，链接器再加一份会触发 `CVT1100`；改为 `/MANIFEST:NO`。
5. `WIN32_LEAN_AND_MEAN` 会让 `gdiplus.h` 缺少 COM 头（`IStream`/`PROPID`），从工程宏中移除。
6. 初始窗口大小需按系统 DPI 换算（1280×720 逻辑 → 1920×1080 @150%），否则自绘布局溢出。
7. HUD 字体改为按设计画布缩放 `s` 取精确像素字号，不能再乘一次 DPI。
8. FFmpeg 运行库要复制**整个 bin 目录**：`avcodec` 还依赖 `swresample`。
9. 菜单浮层需显式 `SetWindowPos(HWND_TOP)` 才能盖住后创建的 arena 视图。
10. 会话页内容较高，按钮改为跟随内容流式排布；纯文字页面贴底排布。

运行截图见 [`screenshots/`](screenshots/)：欢迎页、RMUL 比赛页、客户端菜单。

**未在本次验证覆盖**：真实 Broker 联调（22 topic 订阅/发布）、真实 UDP 图传码流、
自定义控制器串口回环、原生键鼠在比赛页的输出（需要机器人网络或回环设备）。

## 7. 设计规格来源

- [`spec/ui_spec.md`](spec/ui_spec.md)：欢迎页、菜单、HUD 的坐标/颜色/字号与无数据规则
- [`spec/protocol_spec.md`](spec/protocol_spec.md)：MQTT 连接、订阅/发布、字段字典、校验表
- [`spec/platform_spec.md`](spec/platform_spec.md)：图传分片、HEVC 参数、串口帧、键鼠节拍

三份规格均由 Qt 源码逐行核对生成，含 `文件:行号` 出处，可直接用于后续对齐。
