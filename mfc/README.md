# PIP Client · MFC 实现

本目录是 PIP-Client 的 Windows 原生 MFC 实现，与仓库根目录的 Qt/QML 版本**并行存在**，
共用同一份协议定义（`proto/`）、资源（`resources/`）与设计文档（`docs/`）。MFC 版不依赖
Qt，只使用 Win32、MFC、Winsock、FFmpeg 7 与 Protobuf 3.20.3。

- 分支：`mfc-version`
- 目标平台：Windows 10/11 x64（VS 2022 工具链）
- 版本标识：`0.4.0-mfc.1`

## 功能范围

| 能力 | 状态 | 说明 |
| --- | --- | --- |
| 欢迎页（背景主视觉、赛事选择、全屏、工具入口） | 已实现 | 背景/海报/字体取自 `resources/` |
| 比赛页视频层（UDP 组帧 + FFmpeg HEVC 软解 + 等比居中） | 已实现 | 16:9 等比居中、留黑边；无画面显示占位与状态 |
| RMUL HUD（双方 7/3/1 卡片、计时、控制点、底栏、快捷键） | 简化实现 | 见“已知差异” |
| 客户端菜单（准备/会话/图传/串口/键鼠/显示/诊断/关于） | 已实现 | 会话页可编辑地址/端口并选择身份 |
| MQTT 3.1.1（订阅 22 个官方 topic、QoS0/1 发布、重连） | 已实现 | 自带协议栈，不依赖 Qt MQTT |
| 官方 Protobuf 编解码与字段校验 | 已实现 | 与 Qt 版同一套 `.proto` 与校验规则 |
| 自定义控制器串口（0x0311 帧、CRC8/CRC16、921600/8N1） | 已实现 | 收到帧转发为 `CustomControl` |
| 原生键鼠（RAW INPUT、75/200 Hz、灵敏度、Y 反转） | 已实现 | 每场默认关闭，需在菜单手动启用 |
| 会话日志与本地偏好 | 已实现 | `%LOCALAPPDATA%\PIP\PIPClientMfc\` |
| RMUC 比赛页 | 未实现 | 显示占位提示 |
| 曼哈顿小地图（`silver_*.svg`） | 未实现 | SVG 无系统解码器；HUD 中为占位框 |
| 软件更新 / 崩溃上报 | 未实现 | 未接入 WinHTTP 助手与 minidump |
| GPU 硬解与 D3D11 直接呈交 | 未实现 | 当前为 CPU 解码 + GDI/GDI+ 绘制 |

## 目录

```text
mfc/
├── CMakeLists.txt          # 独立工程；不参与根目录 Qt 构建
├── cmake/ffmpeg.cmake      # FFmpeg 7 检测（无 Qt 依赖）
├── res/                    # 图标、清单、版本资源
└── src/
    ├── main.cpp            # MFC 入口（全局 CWinApp）
    ├── app/                # 应用、协调器、偏好、比赛快照
    ├── common/             # 时钟、日志、路径、字符串、Win32 错误
    ├── net/                # MQTT 3.1.1 客户端
    ├── protocol/           # topic 目录、解析、校验
    ├── video/              # UDP 接收、组帧、HEVC 解码
    ├── serial/             # 0x0311 帧与串口线程
    ├── input/              # RAW INPUT 采集与输入状态
    └── ui/                 # 主框架、欢迎页、比赛页、HUD、菜单、主题
```

## 构建

### 依赖

1. **Visual Studio 2022**（17.8 或更新），安装工作负载：
   - “使用 C++ 的桌面开发”
   - 单个组件中的 **“适用于最新 v143 生成工具的 C++ MFC”**
2. **CMake 3.25+**（VS 自带或独立安装）
3. **Protobuf 3.20.3**：`protoc` 与 C++ 运行库必须同版本。可以是
   `vcpkg`、官方 CMake 包或本地安装前缀；CMake 通过 `Protobuf_DIR` / `CMAKE_PREFIX_PATH` 查找。
4. **FFmpeg 7.x 共享开发 SDK**：`libavcodec 61`、`libavutil 59`、`libswscale 8`。
   设置 `PIP_FFMPEG_ROOT` 指向包含 `include/`、`lib/`、`bin/` 的前缀；
   头文件与导入库分离时用 `PIP_FFMPEG_RUNTIME_DIR` 指定 DLL 目录。

### 命令

```powershell
cmake -S mfc -B build/mfc -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_PREFIX_PATH="C:/deps/protobuf-3.20.3" `
  -DPIP_FFMPEG_ROOT="C:/deps/ffmpeg-7.1-shared"

cmake --build build/mfc --config Release
```

产物：`build/mfc/Release/PIPClientMfc.exe`，构建后自动把 `assets/` 复制到可执行文件旁。

也可以直接用 Visual Studio 打开 `mfc/CMakeLists.txt`（“打开文件夹”后选择 CMake 环境）。

## 运行与配置

- 偏好文件：`%LOCALAPPDATA%\PIP\PIPClientMfc\settings.ini`（UTF-8，可手工编辑）
- 日志：`%LOCALAPPDATA%\PIP\PIPClientMfc\logs\session-<时间戳>.log`
- 使用流程：
  1. 欢迎页选择 RMUL → 进入赛场；
  2. `Esc` 打开菜单 → “接入 MQTT”：选择阵营/兵种（自动映射官方 ID），填写本地 IPv4 与
     Broker，点击“保存并连接”；
  3. “图传接收” → “启动图传”（默认监听 `0.0.0.0:3334`）；
  4. “自定义控制器” → 选择串口后“打开串口”；
  5. “键盘鼠标” → “启用输出”，用 `WASD + 鼠标` 自检，`Esc` 退出菜单。

## 架构与线程

| 线程 | 职责 | 与其他线程的边界 |
| --- | --- | --- |
| UI 线程 | MFC 消息循环、全部窗口与快照读取 | 只通过 `PostMessage` 接收后台事件 |
| MQTT 线程 | TCP/MQTT 编解码、订阅、发布队列、重连 | 命令队列线程安全；回调一律 `PostMessage` |
| 图传接收线程 | UDP `recvfrom`、分片重组、统计 | 有界解码队列（3 帧） |
| 解码线程 | FFmpeg HEVC 软解 + sws 转 BGRA | 单槽最新帧邮箱 |
| 串口线程 | `ReadFile` + 0x0311 解析、写帧 | 回调 `PostMessage` 到 UI |
| 键鼠节拍线程 | 按 75/200 Hz 采样 `InputState` 并发布 | 只调用 `MqttClient::Publish` |

设计原则与 Qt 版一致：实时路径不阻塞 UI；未知数据不显示 0；协议解析先校验再入快照；
所有关闭路径幂等并可重复调用。

## 已知差异与验证边界

- **已在本机完成首次真实构建与启动验证**（2026-12-09）：VS Build Tools 2022 17.14
  （MSVC 14.44 + MFC + Windows SDK 10.0.26100）、Protobuf 3.20.3（`/MD` 静态库）、
  FFmpeg 7.1 共享 SDK；Ninja Release 全量编译与链接通过，欢迎页/比赛页/菜单可正常
  交互，日志与偏好写盘正常。构建中修正的 10 处问题见
  [`docs/mfc/README.md`](../docs/mfc/README.md#6-构建与运行验证2026-12-09)。
- 真实 Broker 联调（22 topic 订阅与发布）、UDP 图传实流、串口回环与比赛页键鼠输出
  仍需在机器人网络环境验证。
- HUD 为简化版：保留双方 7/3/1 卡片、计时、控制点、自身血条、模块灯与快捷键提示；
  未实现原版的双弧热量、目标详情、经济块与 20 段弹量条。
- 小地图使用 SVG 素材，MFC 无内置 SVG 解码，暂以占位框替代。
- 视频为 CPU 解码 + GDI+ 呈交，未实现 D3D11 硬解与独立呈交线程。
- RMUC、软件更新、崩溃转储、按键可视化键盘图未实现。

更细的移植说明与逐项对照见 [`docs/mfc/README.md`](../docs/mfc/README.md)。

## 界面预览

![欢迎页](../docs/mfc/screenshots/welcome.jpg)

![RMUL 比赛页](../docs/mfc/screenshots/arena.jpg)

![客户端菜单](../docs/mfc/screenshots/client-menu.jpg)
