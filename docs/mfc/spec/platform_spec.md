# 图传 / 串口 / 原生键鼠：MFC/Win32 非 Qt 重写实现规格

## 0. 约定

- 基线：本仓库当前工作树的 C++ 实现（Qt 6.12 + FFmpeg 7 + Win32 原生输入）。
- 引用格式 `path:line`，指本仓库现有代码，供逐行核对；本文不复制 Qt 类型签名，只描述行为。
- 标注 **实现未明确** 表示代码与官方文档都没有给出该数值/行为，重写时必须自行决策并记录，不得当作既有契约。
- 官方协议事实与工程策略分开叙述：前者来自《RoboMaster 2027 通信协议 V1.0.0》，后者是本项目为实时链路自定的限制。

### 0.1 Qt 依赖面与替代

| 模块 | 现有实现依赖 | MFC/Win32 替代 |
| --- | --- | --- |
| UDP 收包 | `QUdpSocket`（`src/video/video_receiver.cpp:276`） | Winsock2 `socket`/`bind`/`recvfrom`，`SO_RCVBUF` |
| 组帧/邮箱/队列 | 自研 C++ 类，仅用 `QMutex`/`QByteArray` | 同结构，`std::mutex` + `std::vector<uint8_t>` |
| HEVC 解码 | libavcodec / libavutil / libswscale | 保留（FFmpeg 7 不可替换，见 §1.7） |
| 串口 | `QSerialPort`（`src/communication/serial_controller.cpp:82`） | `CreateFileW` + `SetCommState` + `SetCommTimeouts` |
| 键鼠采集 | `QWindow::winId()` + Win32 Raw Input | 直接 `HWND`，其余相同 |
| 呈现 | `QQuickWindow` + `QRhi`（`src/video/presentation_window.cpp`） | D3D11 swapchain 或 GDI `StretchDIBits`（见 §1.10） |
| 参数持久化 | `QSettings`/`QJsonDocument`+`QSaveFile` | `WritePrivateProfileString` 或自写 INI/JSON + `MoveFileEx` 原子替换 |

## 1. 图传

### 1.1 数据流与线程

```
UDP socket ──► 收包+组帧线程 ──(3 AU 有界队列)──► 解码线程 ──► 单槽帧邮箱 ──► 呈现线程
   (net)          VideoAssembler                  HevcDecoder      VideoFrameMailbox   swapchain
                     │                                │
                     └──── 250ms 值快照 ──────────────┴──► UI 线程（诊断/状态）
```

- 收包与解码分属两线程，解码是收包线程内启动的 `std::jthread`（`src/video/video_receiver.cpp:290`）。
- 解码器与硬件对象只属于解码线程；socket 与重组器只属于收包线程。
- 两线程只通过 `VideoDecodeQueue`（AU 队列）与 `VideoFrameMailbox`（单槽最新帧）交接，不共享 FFmpeg 对象。
- 现有实现是"收包线程 + 其子解码线程"，重写时建议提升为两条独立线程（见 §4.1），语义不变。

### 1.2 监听端点与端口

| 项 | 值 | 出处 |
| --- | --- | --- |
| 默认绑定地址 | `0.0.0.0`（所有 IPv4 接口） | `src/video/video_receiver.h:116` |
| 默认 UDP 端口 | `3334` | `src/video/video_receiver.h:117` |
| 端口范围 | 1–65535 整数 | `src/video/video_receiver.cpp:31` |
| 地址形式 | 仅数字 IP，不做 DNS、不 join 组播 | `src/video/video_receiver.h:21` |
| 绑定选项 | `DontShareAddress`（等价 `SO_EXCLUSIVEADDRUSE`） | `src/video/video_receiver.cpp:277` |
| 系统接收缓冲请求 | 8 MiB（`8 * 1024 * 1024`），实际由 OS 限制 | `src/video/video_receiver.cpp:285` |

**是否按索引基数递增：否。** 只有一个 socket、只监听一个端口。`indexBase` 配置项（`src/video/video_receiver.h:26`，取值 0/1，默认 0）只决定"每帧内首个分片序号是 0 还是 1"，不参与端口计算，也不递增。官方未规定分片起始编号（`docs/protocol/protocol_2027.md:201`），默认 0 是工程初始选择。

来源锁定规则（`src/video/video_receiver.cpp:506`、`:522`）：

1. 首个长度合法的数据报会先交给重组器；只要它能进入组帧（或已有在途分片），即锁定 `(sender IP, sender UDP port)`（`src/video/video_receiver.cpp:511`、`:513`）。锁定本身发生在包"可进入组帧"时，不代表已解码或已认证。
2. 锁定后其他来源的数据报在进入重组器之前直接丢弃，也不计数。
3. 锁定来源停包超过 1000 ms 解锁并清屏（§1.5），允许发送端重启后重新锁定。

### 1.3 数据报与 8 字节帧头

官方格式（`docs/protocol/protocol_2027.md:193`），代码解析见 `src/video/video_assembler.cpp:55`：

| 偏移 | 长度 | 类型/字节序 | 含义 |
| --- | --- | --- | --- |
| 0 | 2 | `uint16` 大端 | 帧编号（`frame_id`），每帧递增，16 位回绕 |
| 2 | 2 | `uint16` 大端 | 当前帧内分片序号（线上值含 `index_base` 偏置） |
| 4 | 4 | `uint32` 大端 | 当前帧总字节数（整帧 HEVC 负载长度） |
| 8 | ≤1392 | 原始字节 | HEVC 码流分片 |

| 常量 | 值 | 出处 |
| --- | --- | --- |
| 单包最大长度 | **1400 字节**（含 8 字节头，负载 ≤1392） | `src/video/video_assembler.cpp:51` |
| 最小有效长度 | 必须 `> 8`（空负载包被拒） | 同上 |
| 读包缓冲 | `receiveDatagram(1401)`，用 1 字节余量识别超长包 | `src/video/video_receiver.cpp:496` |
| 单帧最大字节 | 2 MiB（`2 * 1024 * 1024`） | `src/video/video_assembler.cpp:7` |
| 单帧最大分片数 | 4096（`index >= 4096` 拒绝） | `src/video/video_assembler.cpp:58` |
| 同时在组帧数 | 4 | `src/video/video_assembler.cpp:67` |
| 变长分片 | 支持；不要求每片等长 | `src/video/video_assembler.h:10` |

分片序号换算：`index = 线上分片号 - indexBase`；`index` 必须落于 `[0, 4096)` 且 `< 帧总字节数`（`src/video/video_assembler.cpp:56`、`:58`）。

### 1.4 组帧状态机与丢包判定

对每个数据报按序执行（`src/video/video_assembler.cpp:48`）：

1. 长度不在 `(8, 1400]` → `invalid++`，丢弃。
2. 解析 `frame_id`、`index`、`size`；`size == 0 || size > 2 MiB || index < 0 || index >= 4096 || index >= size || payload_len > size` → `invalid++`，丢弃。
3. `frame_id` 在"已拒绝集合"中，或已有输出且 `frame_id` 不比 `last_output` 更新（RFC1982 半区间比较，距离 <32768）→ 静默丢弃（不计数）。
4. 首次见到该 `frame_id` 且已有 4 帧在途 → 淘汰 `started_ms` 最早的一帧，`incomplete++`，再插入新帧。
5. 帧内 `size` 与首片不一致，或同 `index` 已存在但内容不同 → `invalid++`、`incomplete++`、整帧拒绝。
6. 同 `index` 且内容相同 → `duplicates++`，丢弃。
7. 累计字节数 `received_bytes > size` → `invalid++`、`incomplete++`，整帧拒绝。
8. 仅当 `received_bytes == size` **且** `parts.firstKey() == 0` 且 `parts.lastKey() == parts.size() - 1`（序号从 0 连续无缺）才拼接输出；否则整帧拒绝（`invalid++`、`incomplete++`）。
9. 输出后把该帧加入拒绝集合，并淘汰所有"不比它新"的在途帧（`incomplete++`）。

拒绝集合维护（`src/video/video_assembler.cpp:19`）：超过 256 项时清理距离 >128 的旧项；仍超限则整体清空只保留当前 id，避免长期运行膨胀并保证 16 位回绕可重新接受。

组帧输出直接作为完整 Annex B 访问单元交给解码器，不做 NAL 重写、不缓存历史 GOP；AU 边界由发送端保证（**官方未明确**分片与 AU 的对应关系，本实现按"一帧号 = 一 AU"处理）。

### 1.5 超时与时钟

| 超时 | 值 | 语义 | 出处 |
| --- | --- | --- | --- |
| 组帧期限 | 150 ms | 从首片到达起算，超时帧丢弃（`incomplete++`），且同一编号不会再被接受 | `src/video/video_assembler.cpp:41`、`:63` |
| 来源停包 | 1000 ms | 锁定来源超过 1 s 无可用分片 → 清来源、清组帧、清解码队列、清屏 | `src/video/video_receiver.cpp:451` |
| 解码无输出 | 1000 ms | 最近一次成功解码距今 >1 s → 清屏（`last_decoded_us_`） | `src/video/video_receiver.cpp:478` |
| socket 等待 | 10 ms | `waitForReadyRead(10)`，阻塞等待上限 | `src/video/video_receiver.cpp:433` |
| 解码队列取帧 | 10 ms | `ready_.wait(&mutex_, 10)` | `src/video/video_decode_queue.cpp:41` |
| 诊断发布周期 | 250 ms | 两线程各自发布值快照 | `src/video/video_receiver.cpp:416`、`:448` |

时钟：组帧用单调毫秒（`QElapsedTimer`），跨线程时间戳用 `steady_clock` 微秒。**不使用媒体 PTS 做播放调度**，PTS 仅作本机耗时关联（`src/video/hevc_decoder.cpp:277`）。

### 1.6 统计口径

统计对象 `VideoStatistics`（`src/video/video_statistics.h`），按 10 ms 分桶，桶保留 1 s（`src/video/video_statistics.cpp:73`）：

| 字段 | 定义 | 边界 |
| --- | --- | --- |
| `receiveFps` | 最近 1 s 完整组帧数 | 启动后 <1 s 报 -1（`src/video/video_statistics.cpp:161`） |
| `decodeFps` | 最近 1 s 产生有效画面的解码调用数 | 同上 |
| `megabitsPerSecond` | 最近 1 s 数据报字节 ×8 / 1e6 | 含 8 字节协议头，不含 IP/UDP 头 |
| `packetsPerSecond` | 最近 1 s 数据报个数 | 仅锁定来源 |
| `frameLossPercent` | 前进帧号缺口 / 编号跨度 ×100 | 只处理半区间前向差；不推断倒退/重复 |
| `packetLossPercent` | 恒为 -1 | 精确 UDP 包损不可测（无分片总数） |
| `invalidPackets` / `duplicatePackets` / `incompleteFrames` | 组帧器累计计数的最近 1 s 增量 | 本地判定，不是网络丢包 |
| `low5Fps` / `low1Fps` | 最近 10 s 完整收帧间隔，取最慢 `ceil(N×5%)` / `ceil(N×1%)` 的平均间隔倒数 | 至少 20/100 个已完成间隔，否则 -1（`src/video/video_statistics.cpp:155`） |
| `decodeMs` / `decodeMaxMs` | 最近 1 s 解码调用均值/最大值（ms） | 单次 `decode()` 同步调用 |
| `decodeQueueMs` | 最近一次解码开始前的排队时间（ms） | 完整组帧 → 开始解码 |
| `decodeQueueDropped` | 本会话累计待解码 AU 丢弃数（重置/溢出/停止） | 不是网络丢帧 |

分阶段耗时 `VideoTimingStatistics`：每阶段最近 1 s 最多 512 个样本，输出 `samples/meanMs/maxMs/p95Ms/p99Ms`（`src/video/video_statistics.h:30`、`src/video/video_statistics.cpp:19`、`:49`）。阶段定义见 `src/video/video_statistics.h:8`，其中 `assembly`=首包读出→完整组帧，`queue`=组帧→开始解码，`codec`=send/receive 累计，`decodeTotal`=整次调用。**各阶段样本集合不同，不得相加当作端到端延迟。**

### 1.7 HEVC 解码参数

FFmpeg 7 C API，`AV_CODEC_ID_HEVC` + `avcodec_find_decoder`（`src/video/hevc_decoder.cpp:92`）。

| 参数 | 值 | 出处 |
| --- | --- | --- |
| `thread_count` | **1** | `src/video/hevc_decoder.cpp:101` |
| `thread_type` | **0**（禁用 slice/WPP 内部并行） | `src/video/hevc_decoder.cpp:102` |
| `pkt_timebase` | `{1, 1000000}` | `src/video/hevc_decoder.cpp:103` |
| `flags` | `\|= AV_CODEC_FLAG_COPY_OPAQUE` | `src/video/hevc_decoder.cpp:104` |
| `max_pixels` | `1920 * 1080` | `src/video/hevc_decoder.cpp:105` |
| `err_recognition` | `AV_EF_CAREFUL` | `src/video/hevc_decoder.cpp:106` |
| `log_level_offset` | 0 | `src/video/hevc_decoder.cpp:108` |
| 硬件设备 | `hw_device_ctx = av_buffer_ref(hardware)` + 自定义 `get_format` | `src/video/hevc_decoder.cpp:109` |
| 输出像素格式 | D3D11VA：`NV12`/`P010`；VAAPI：`NV12`；CPU：`YUV420P`/`NV12`/10 bit | `src/video/video_native_texture.cpp:129`、`src/video/video_texture_node.cpp:280` |

`get_format` 回调**只接受所选硬件格式**；不匹配即置 `format_failed` 并返回 `AV_PIX_FMT_NONE`，避免 FFmpeg 静默回退软解导致诊断把 CPU 误报成 GPU（`src/video/hevc_decoder.cpp:72`）。

解码调用序列（`src/video/hevc_decoder.cpp:261`）：

1. `av_packet_unref` → `av_new_packet(packet, size)`（提供 FFmpeg 要求的尾部 padding）→ `memcpy`。
2. `packet->pts = assembled_us`（未知为 `AV_NOPTS_VALUE`）。
3. `packet->opaque_ref = av_buffer_alloc(sizeof(FrameOrigin))`，写入 `{first_packet_us, assembled_us, frame_id}`，使重排/延迟输出的帧携带自己的 AU 起点。
4. `avcodec_send_packet`；失败且处于硬件模式（且非 `AVERROR_INVALIDDATA` 或格式协商失败）→ 前进到下一候选设备，**用同一 AU 重试一次**（`src/video/hevc_decoder.cpp:291`）。
5. 循环 `avcodec_receive_frame` 直到 `EAGAIN`/`EOF`；每帧校验：`width/height > 0`、`≤1920×1080`、无 `AV_FRAME_FLAG_CORRUPT`，违规丢弃并记错误（`src/video/hevc_decoder.cpp:304`）。
6. 硬件模式额外要求 `frame->format == hardware_format`，否则前进候选。
7. 正常通路只 `av_frame_clone` 增加引用，**不下载、不转色**；仅 `PIP_VIDEO_PRESENTATION=rgba` 时执行 `av_hwframe_transfer_data` + swscale（`src/video/hevc_decoder.cpp:320`）。
8. 一次调用可能输出多帧，只保留最后一帧非空结果。

`reset()`（`src/video/hevc_decoder.cpp:246`）：unref 帧 → 标记未确认 → 重开 codec（`avcodec_free_context` + `open()`），**保留硬件设备引用**，下一帧必须靠参数集/关键帧恢复。失败才继续前进候选。

视频分辨率上限：1920×1080（`max_pixels` 与显式校验双重限制，`src/video/video_color_converter.cpp:27` 同样限制）。**官方未给出其他 profile/位深限制**，10 bit 路径在本仓库已支持 P010/YUV420P10LE。

### 1.8 帧邮箱与丢帧策略

单槽邮箱 `VideoFrameMailbox`（`src/video/video_frame_mailbox.h:11`）：

- `publish(frame)` 在锁内 `swap` 最新槽并 `++revision`，**旧 surface 在锁外释放**（`src/video/video_frame_mailbox.h:19`）。
- `snapshot()` 只复制 `VideoFrame`（引用计数）与 `revision`，可在任意线程读，返回副本在原对象清屏/析构后仍有效。
- 空帧也发布 revision，用于可靠清屏。
- 消费者（呈交线程）按 revision 跳过旧帧，**不做逐帧排队**。

丢帧发生在 5 个层级，重写时必须在文档与诊断里区分：

| 层级 | 触发 | 后果 |
| --- | --- | --- |
| 网络 | 数据报丢失/乱序 | 该帧 150 ms 后 `incomplete`，不进入解码 |
| 组帧 | 缺片、长度冲突、超时、编号跳变 | 整帧丢弃，绝不把部分帧送解码器 |
| 待解码队列 | 已有 3 个待处理 AU | 清空旧队列并保留当前 AU，`epoch++`，等关键帧（`src/video/video_decode_queue.cpp:31`） |
| 邮箱 | 解码快于呈交 | 覆盖，只显示最新帧 |
| 呈交 | 窗口不可见/设备丢失 | 不显示，保留通信 |

队列参数：最多 3 个待处理 AU、每 AU ≤2 MiB（`src/video/video_decode_queue.h:11`、`src/video/video_decode_queue.cpp:17`）。

代数（`epoch`）机制：重置（溢出、帧号缺口、来源超时、停止）递增 `epoch` 并清空队列；解码线程发现 `epoch` 变化必须重开参考链，且**拒绝写回旧代输出**（`src/video/video_receiver.cpp:316`、`:368`）。GUI 侧另有 `generation` 区分接收会话，防止 stop 前的唤醒污染新会话。

### 1.9 现有呈交方式

- `PresentationWindow` 把 Qt 场景图放到独立呈交线程（`src/video/presentation_window.cpp:324` 线程名 `video-presentation`），GUI 只在 polish/expose 时同步一次场景图，呈交线程用最后同步的场景图重绘，**从不反向等待 GUI**。
- 后端：Windows `QRhi::D3D11`，Linux `QRhi::OpenGLES2`（`src/video/presentation_window.cpp:87`、`:96`）。
- 交换链：`UsedAsTransferSource`；`window->format().swapInterval() == 0` 时追加 `NoVSync`（`src/video/presentation_window.cpp:107`）。
- 合成：全屏三角形（`draw(3)`）+ 采样离屏 RGBA8 纹理；用 uniform 修正 NDC 与 framebuffer 的 Y 方向差异（`src/video/presentation_window.cpp:204`、`:212`）。
- 视频纹理：`VideoNativeTexture` 优先把硬件帧导入 RHI；D3D11 用 **keyed mutex + 共享纹理 GPU 内复制**，生产者 key 0、消费者 key 1，`AcquireSync(..., 5)` 即等待上限 5 ms（`src/video/video_native_texture.cpp:143`、`:175`、`:184`）。失败回退：下载 YUV 上传平面 shader，再回退 RGBA 上传（`src/video/video_texture_node.cpp:261`、`:318`）。
- 故障恢复：错误经 `report_error` 回 GUI，1 s 后重建，连续 3 次失败停止呈交但保留通信（`src/video/presentation_window.cpp:381`、`:384`）。

### 1.10 MFC 下的呈交建议

两条路径都可行，取舍如下；**推荐 D3D11 swapchain 为主路径，GDI 为兜底**。

| 维度 | D3D11 swapchain | GDI `StretchDIBits` |
| --- | --- | --- |
| 1080p60 CPU 占用 | 低（NV12 直接上 GPU） | 高（每帧 NV12→BGRA + GDI 复制/缩放） |
| 颜色转换 | 像素着色器，BT.601/709/2020 任意 | 必须先在 CPU 转 BGRA |
| 撕裂/同步 | `Present(1,0)` 或 `DXGI_PRESENT_DO_NOT_WAIT` | 受 WM_PAINT 节拍限制，易丢帧 |
| 实现复杂度 | 中（设备、交换链、设备丢失重建） | 低 |
| 与解码设备零拷贝 | 同设备可完全零拷贝 | 不支持 |

D3D11 主路径要点：

1. 解码用 `d3d11va` 时 FFmpeg 输出的 `AVFrame::data[0]` 是 `ID3D11Texture2D*`，`data[1]` 是数组 slice 索引（`src/video/video_native_texture.cpp:126`、`:180`）。
2. 解码设备与呈现设备**尽量同一 `ID3D11Device`**，可省去 keyed mutex 与 `CopySubresourceRegion`；跨设备才需要 `D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX` + `OpenSharedResource`（注意：DXGI legacy 共享句柄**不可 `CloseHandle`**，`src/video/video_native_texture.cpp:154`）。
3. 交换链：`DXGI_SWAP_EFFECT_FLIP_DISCARD`、`BufferCount=2`、`DXGI_FORMAT_B8G8R8A8_UNORM`、无 MSAA；`CreateSwapChainForHwnd` 绑定视频子窗口 `HWND`。
4. 每帧：`AcquireSync`(跨设备时) → `CopySubresourceRegion`/`CopyResource` 到本地纹理 → 全屏三角形 + YUV→RGB 着色器 → `Present`。同步等待上限建议沿用 5 ms 并把它当作可诊断故障而不是无限阻塞。
5. 呈交线程独占设备/交换链/着色器资源；`WM_SIZE` 只投递"需要 resize"标志，由呈交线程 `ResizeBuffers`。
6. 设备丢失（`DXGI_ERROR_DEVICE_REMOVED`/`RESET`）→ 销毁并重建呈现侧全部资源；解码侧设备重建代价高，按 §1.12 走候选回退，重建上限建议沿用"1 s 间隔、3 次"。
7. 视频与 HUD：视频画进交换链；HUD 若要简单，可用同窗口 GDI 叠加（会与 swapchain 争用窗口，需 `WS_EX_TRANSPARENT` 分层子窗口），或直接用 D2D/DWrite 画进同一交换链。**原实现用 Qt 场景图统一合成，MFC 无等价物，需自行选型。**

GDI 兜底路径要点：

1. NV12 → BGRA 用 swscale，`SWS_BILINEAR`，`sws_setColorspaceDetails` 传入与 §1.11 相同的矩阵/范围。
2. `BITMAPINFOHEADER`：`biBitCount=32`、`biCompression=BI_RGB`（Windows 32 位 DIB 字节序为 BGRA）、`biHeight` 取负值得到 top-down。
3. 双缓冲：`CreateCompatibleDC` + `CreateDIBSection`，画完 `BitBlt` 到窗口 DC；`SetStretchBltMode(HALFTONE)` + `SetBrushOrgEx` 改善缩放质量。
4. `StretchDIBits` 直接拉伸会丢比例；按原实现的"等比居中 + 黑边"规则先算目标矩形（`src/video/video_view.cpp:244`）：`ratio = width * SAR / height`，`fitted_width = min(bounds.w, bounds.h * ratio)`。
5. GDI 路径不要在 `WM_PAINT` 里做转色；应由解码线程或独立转换线程生成位图，`WM_PAINT` 只 `BitBlt`。

### 1.11 颜色转换

CPU 路径 `VideoColorConverter`（`src/video/video_color_converter.cpp`）：

1. NV12 先无损拆平面：`sws_getCachedContext(..., NV12 → YUV420P, SWS_POINT, ...)`，同尺寸、不改采样位置（`src/video/video_color_converter.cpp:53`）。原因：FFmpeg 7 在等尺寸 NV12→RGBA 时不走平面 YUV 快速路径。
2. 再转到 `AV_PIX_FMT_RGBA`（输出 `QImage::Format_RGBA8888`），`SWS_BILINEAR`，同尺寸不缩放（`src/video/video_color_converter.cpp:63`、`:80`）。
3. 矩阵选择（`src/video/video_color_converter.cpp:69`）：

| `AVFrame::colorspace` | 矩阵 | 备注 |
| --- | --- | --- |
| `AVCOL_SPC_BT470BG`、`AVCOL_SPC_SMPTE170M` | `SWS_CS_ITU601` | SD/标清标记 |
| `AVCOL_SPC_BT2020_NCL` | `SWS_CS_BT2020` | |
| 其他（含未标注） | `SWS_CS_ITU709` | **未标注一律按 BT.709**，HD 默认 |

4. 范围：`frame->color_range == AVCOL_RANGE_JPEG` 为全范围，否则有限范围（16–235 / 16–240），经 `sws_setColorspaceDetails` 传入（`src/video/video_color_converter.cpp:75`）。
5. 矩阵系数取自**原帧**而非拆平面后的中间帧，避免丢元数据。

GPU shader 路径的等效系数（`src/video/video_texture_node.cpp:127`）：BT.709 `kr=0.2126,kb=0.0722`；BT.601 `kr=0.299,kb=0.114`；BT.2020 `kr=0.2627,kb=0.0593`。有限范围：8 bit `Y:[16,219] C:[16,240] mid=128`，10 bit `Y:[64,876] C:[64,896] mid=512`；P010 为高位对齐，需 `65535/(1023*64)` 的存储缩放（`src/video/video_texture_node.cpp:119`）。重写若用 D3D11 着色器，直接照抄这组系数即可。

**SDR 限制**：BT.2020 只做矩阵转换，不做 HDR 色调映射（`docs/modules/video_receiver.md:224`）。

### 1.12 解码设备选择与回退

- 选择值：`auto`（按平台候选依次尝试）、`cpu`（强制软解）、`<backend>:<identity>`（精确设备）。校验正则见 `src/video/video_receiver.cpp:25`。
- Windows 候选来自 DXGI `EnumAdapters1`，跳过 `DXGI_ADAPTER_FLAG_SOFTWARE`，身份 key 用 **AdapterLuid**（`d3d11va:<hex>`）（`src/video/video_decode_devices.cpp:62`）。驱动/重启后 LUID 可能失效。
- 候选只前进不后退：一次会话内失败的设备不会在每个 AU 上重试（`src/video/hevc_decoder.cpp:61`）。
- 手动指定设备失败 → 直接回退 CPU；`auto` → 依次尝试下一候选，最终 CPU（`src/video/hevc_decoder.cpp:128`、`:163`）。
- `hardwareActive()` 仅在**真实硬件帧输出**后为 true；`backend()` 在设备已建但未确认时带 `?` 后缀（`src/video/hevc_decoder.cpp:216`）。设备创建成功 ≠ 解码成功 ≠ 实流验证通过。
- 环境变量 `PIP_VIDEO_DECODER` / `PIP_VIDEO_DEVICE` 可覆盖界面选择，仅本地部署用途，不进入网络协议（`src/video/video_receiver.cpp:293`）。

## 2. 串口

### 2.1 连接参数

| 参数 | 默认值 | 允许范围 | 出处 |
| --- | --- | --- | --- |
| `portName` | 空（未选择） | 非空、≤1024 字符、无 NUL、无首尾空白 | `src/communication/serial_controller.cpp:34`、`:28` |
| `baudRate` | **921600** bit/s | 1–4000000 整数 | `src/communication/serial_controller.cpp:28`、`:40` |
| `dataBits` | **8** | 5/6/7/8 | `src/communication/serial_controller.cpp:28`、`:40` |
| `parity` | **none** | none/even/odd/space/mark | `src/communication/serial_controller.cpp:29`、`:43` |
| `stopBits` | **1** | 1/1.5/2；1.5 只配 5 数据位，5 数据位不可配 2 | `src/communication/serial_controller.cpp:29`、`:50` |
| `flowControl` | **none** | none/hardware(RTS/CTS)/software(XON/XOFF) | `src/communication/serial_controller.cpp:29`、`:46` |

即默认 **921600 / 8N1 / 无流控**（`src/communication/serial_controller.h:22`）。工程承认该速率来自官方"图传发送端↔机器人"表，不能据此认定所有 USB 控制器都支持（`docs/modules/serial_controller.md:29`）。

每个参数都必须检查 `set*` 返回值，**不静默回退到驱动默认值**；任一失败即关闭端口并报告原始错误（`src/communication/serial_controller.cpp:97`、`:111`）。

### 2.2 串口名称格式

- Windows：`QSerialPortInfo::systemLocation()`，即 `COM1`、`COM10` 这类系统路径（`src/communication/serial_controller.cpp:297`）；保存的是系统路径，不是列表索引（`src/communication/serial_controller.h:24`）。
- 枚举与连接分离：枚举只产生值快照，不自动选择、不自动打开（`src/communication/serial_controller.cpp:290`）。
- 重写建议：Win32 用 `CreateFileW(L"\\\\.\\COM10", GENERIC_READ|GENERIC_WRITE, 0, ...)`，`COM1..COM9` 可用 `L"COM3"`，但为避免与文件名冲突，统一用 `\\.\` 前缀更稳妥（**这是重写建议，原实现只保存 `COMx` 字符串**）。
- 端口不存在/被占用/无权限 → 明确错误，**不自动改用其他端口**（`docs/modules/serial_controller.md:6`）。

### 2.3 0x0311 帧结构

依据官方附录一的帧封装，本项目固定接收 `cmd_id = 0x0311`（`docs/modules/serial_controller.md:46`）：

| 偏移 | 长度 | 内容 | 说明 |
| --- | --- | --- | --- |
| 0 | 1 | `SOF = 0xA5` | 帧头 |
| 1 | 2 | `data_length`，**小端 uint16** | 只算数据段，范围 0..60 |
| 3 | 1 | `seq` | 逐帧递增，255 回绕到 0 |
| 4 | 1 | `CRC8` | 覆盖字节 0..3 |
| 5 | 2 | `cmd_id`，**小端 uint16 = 0x0311** | 线上字节为 `11 03` |
| 7 | n | 原始负载 | 不解释内部字段，直接转发 |
| 7+n | 2 | `CRC16`，**小端 uint16** | 覆盖字节 0 .. 6+n（即 `frame_size-2` 字节） |

- 整帧长度 `frame_size = n + 9`，**最大 69 字节**（n ≤ 60）。缓冲上限 69 字节（`src/communication/serial_frame_parser.h:9`、`src/communication/serial_frame_parser.cpp:50`）。
- CRC8：`init=0xff`、反射多项式 `0x8c`、无最终异或（`src/communication/serial_frame_parser.cpp:8`）。
- CRC16：`init=0xffff`、反射多项式 `0x8408`、无最终异或（`src/communication/serial_frame_parser.cpp:17`）。等价于官方附录查表算法。
- 校验顺序（`src/communication/serial_frame_parser.cpp:39`）：先 SOF → 长度字段（`>60` 直接判错）→ CRC8（前 4 字节）→ 等整帧到齐 → CRC16 → `cmd_id == 0x0311` → 序号窗口。任一步失败**只前进 1 字节**重新同步，负载里的 `0xA5` 不当帧尾。
- 校验正确但 `cmd_id` 不是 `0x0311` → **整帧跳过**（不能把其负载当嵌套控制帧），并计入错误。
- 固定测试向量：负载 `00 A5 FF`、`seq=255` 的整帧为 `A5 03 00 FF 12 11 03 00 A5 FF CD 58`（`docs/modules/serial_controller.md:58`）。

### 2.4 序号窗口与残帧超时

- 残帧缓存非空且 `now_ms - partial_since_ms >= 100` → 丢弃残帧、`errors++`，等待新输入重新同步（`src/communication/serial_frame_parser.cpp:29`）。
- 与上一有效帧间隔 **< 100 ms** 时，只接受模 256 前向步长 1..127（`delta = uint8(seq - last_seq)`，`delta==0 || delta>127` 丢弃）；间隔 ≥100 ms 则重建序号窗口（`src/communication/serial_frame_parser.cpp:66`）。
- 该规则是客户端过时数据处理策略，不是官方重传机制。

### 2.5 线程、缓冲与超时

| 项 | 值 | 出处 |
| --- | --- | --- |
| 串口线程 | 专用 `QThread`，`QSerialPort`/解析器/定时器只在该线程访问与销毁 | `src/communication/serial_controller.cpp:73` |
| 读缓存上限 | 4096 字节 | `src/communication/serial_controller.cpp:92` |
| 单次读取上限 | 4096 字节 | `src/communication/serial_controller.cpp:160` |
| 空闲轮询定时器 | 25 ms（驱动残帧超时检查） | `src/communication/serial_controller.cpp:84` |
| 数据就绪 | `readyRead` 信号同样触发读取 | `src/communication/serial_controller.cpp:86` |
| 打开模式 | `ReadOnly` | `src/communication/serial_controller.cpp:111` |
| 打开后清积压 | `clear(Input)`，只接受本代新数据 | `src/communication/serial_controller.cpp:116` |
| GUI 状态轮询 | 14 ms `PreciseTimer`（只同步状态/计数，不参与数据交付） | `src/communication/serial_controller.cpp:200` |
| 诊断发布 | 250 ms | `src/communication/serial_controller.cpp:458` |
| 接收态判定 | 最近有效帧距今 <100 ms 为 `receiving`，否则 `waiting` | `src/communication/serial_controller.cpp:439` |
| 配置文件上限 | 64 KiB，JSON `version==1` | `src/communication/serial_controller.cpp:227`、`:236` |

重写建议：Win32 用 `SetCommTimeouts`（读间隔超时可设 25 ms 量级）+ 独立读线程的阻塞 `ReadFile`，或 `OVERLAPPED` + `WaitCommEvent`。**原实现没有 `OVERLAPPED` 语义，属重写选型。** 帧解析器本身与 I/O 无关，可原样移植。

### 2.6 重连行为

- **不自动重连、不自动切换设备。** 驱动错误（拔出、占用、参数被拒）→ 立即停止读定时器、断开信号、关闭端口、写入 `error`，状态转 `error`；必须由用户手动重新连接（`src/communication/serial_controller.cpp:151`、`docs/modules/serial_controller.md:6`）。
- 停止（`stop()`）是同步的：`BlockingQueuedConnection` 调 worker 的 `stop()` → `quit()` → `wait()`，保证析构前线程退出；同时撤回待转发请求并清空待转发帧（`src/communication/serial_controller.cpp:371`）。
- 断开 MQTT / 视频不影响串口本地解析；串口断开也不影响 MQTT/视频（`docs/modules/serial_controller.md:5`）。
- 通道换代：MQTT 重连或身份切换时，先 `channel->cancel()` 使旧通道永久失效，再递增 `reset_generation`，worker 在 `discardInput` 里清驱动积压与残帧，并确认同一代次前不交付数据（`src/communication/serial_controller.cpp:341`、`:140`）。

### 2.7 转发链路与时效（重写时通常替换为自家上行链路）

- 有效帧剥掉串口封装后，原始字节逐字节填入 `CustomControl.data`（≤60 字节），**不把串口帧头/seq/CRC 包进上层消息**（`src/communication/data_pipeline.cpp:793`）。
- 提交队列：32 项 / 64 KiB，预算耗尽时只替换**同源最后一项**（保留最新值、不改变批内顺序），无同源项则拒绝并计数（`src/communication/data_pipeline.cpp:811`、`:816`）。
- 限频：名义 75 Hz（`13334 µs`），实际最小间隔 `10000 µs`，最多 4 份按序等待，超过丢最旧（`src/communication/control_cadence.h:20`、`src/communication/data_pipeline.cpp:466`）。
- TTL：完整帧被本机读出后 100 ms；排队等待仍扣同一 TTL，过期即丢弃，不重放（`src/communication/data_pipeline.cpp:784`、`:798`）。
- 离线上限：TCP 待写 >4 KiB 视为过载并断开重建，不继续堆积控制指令（`src/communication/data_pipeline.cpp:283`）。

## 3. 键鼠

### 3.1 RAW INPUT 采集

- 采集线程自建**消息专用窗口**（`HWND_MESSAGE` 父窗口，`DefWindowProcW`），类名固定 `PIP.NativeInput`（`src/platform/native_input_windows.cpp:126`、`:133`）。
- 注册两类设备：键盘 `{usUsagePage=1, usUsage=6}`、鼠标 `{1, 2}`，标志 `RIDEV_INPUTSINK | RIDEV_DEVNOTIFY`，`hwndTarget` 为该消息窗口（`src/platform/native_input_windows.cpp:134`）。
- **不使用 `RIDEV_NOLEGACY`**：保留 Qt（重写后为 MFC）菜单的正常键盘鼠标输入，原生线程只旁路采集（`src/platform/native_input_windows.cpp:124`）。
- 事件读取：`GetRawInputData(handle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER))` 先取长度，**上限 65536 字节**，再完整取出一次（`src/platform/native_input_windows.cpp:27`、`:32`）。
- 消息循环：每批最多处理 **512** 条消息，随后 `MsgWaitForMultipleObjectsEx(..., 2ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE)` 等待，保证持续输入时仍能检查退出/焦点（`src/platform/native_input_windows.cpp:178`、`:186`）。
- 设备热插拔：`WM_INPUT_DEVICE_CHANGE` + `GIDC_REMOVAL` → 删除该设备的全部键贡献（`src/platform/native_input_windows.cpp:182`）。
- 焦点/锁定：`active = mode != Off && GetForegroundWindow() == target && IsWindowVisible && !IsIconic`；需要锁定时 `ClipCursor(客户区屏幕矩形)`，**锁定失败（`ClipCursor` 返回 false）即视为未锁定**，并由上层判为采集无效（`src/platform/native_input_windows.cpp:145`、`:153`）。
- 重新获得焦点时：`resetDevices()` 清空设备表，再用 `MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX)` + `GetAsyncKeyState` 扫 scan 1..127 播种"已按住"集合，鼠标左右中键同样播种；这些键在物理释放前被抑制，防止焦点切换造成"伪按下"（`src/platform/native_input_windows.cpp:161`、`src/input/input_state.cpp:270`）。
- 退出：恢复 `ClipCursor(nullptr)`、以 `RIDEV_REMOVE` 反注册两台设备、销毁窗口，最后 `capture(false,false)`（`src/platform/native_input_windows.cpp:188`）。
- 绝对坐标设备（`MOUSE_MOVE_ABSOLUTE`）只取按钮与滚轮，**不把绝对坐标当相对增量**（`src/platform/native_input_windows.cpp:117`）。

### 3.2 键码空间与映射

内部统一使用 **Linux input-event-codes 编号**（`src/input/input_state.h:11`），Windows 侧直接用 PS/2 Set 1 `MakeCode`，两者对标准键区一致，仅 E0 前缀键需要重映射：

| 条件 | 处理 |
| --- | --- |
| `VKey == VK_PAUSE (0x13)` | code = 119 |
| `VKey == VK_SNAPSHOT (0x2C)` | code = 99 |
| `MakeCode == 0` 或 `255` | 丢弃 |
| 其余 | `code = MakeCode` |

带 `RI_KEY_E0` 时的重映射（`src/platform/native_input_windows.cpp:44`）：53→98、93→127、29→97、56→100、28→96、71→102、72→103、73→104、75→105、77→106、79→107、80→108、81→109、82→110、83→111、91→125、92→126。

鼠标键固定占用 272..276：左/右/中/侧键1/侧键2（`src/platform/native_input_windows.cpp:113`、`src/input/input_state.cpp:306`）。有效键码范围 0..767（`src/input/input_state.cpp:94`）。

**注意**：`RI_KEY_E1`（Pause 的 E1 序列）未处理，靠 `VKey` 兜底；`RI_MOUSE_HWHEEL`（横向滚轮）未处理——这两点属 **实现未明确/未实现**，重写时可按需补齐。

### 3.3 鼠标增量到协议值

量纲链条（`src/input/input_packet.h:27`）：

```
protocol_x = trunc((accum_x - last_accum_x) * sensitivity + residual_x)   // int32
protocol_y = trunc((accum_y - last_accum_y) * sensitivity * (invert_y ? +1 : -1) + residual_y)
protocol_z = trunc((accum_wheel - last_accum_wheel) + residual_wheel)
```

- 原始量：`RAWMOUSE::lLastX/lLastY`，即**未加速的相对计数（mickey）**，单位由设备 DPI 决定，代码不解释为像素或角度（`src/platform/native_input_windows.cpp:118`）。
- 灵敏度：`0.05..10` 倍，默认 1（`src/input/input_controller.cpp:27`）。
- Y 轴：平台"右/下为正"，协议"负值向下"，因此默认乘 `-1`；`invertY=true` 抵消该翻转（`src/input/input_packet.h:29`、`proto/client_to_server.proto:11`）。
- 小数余量：每次发送后保存 `next - trunc(next)`，跨周期保留，**低灵敏度下不丢位移**（`src/input/input_packet.h:48`）。
- 饱和：只有 `int32` 上下限截断（`src/input/input_packet.h:58`）；**单周期/单轴的最大协议值未定义（实现未明确）**，不要假设存在更小的上限。
- 累计量保护：`|x|`、`|y|`、`|wheel|` 任一超过 `1e12` → 立即判本代捕获无效（`src/input/input_state.cpp:150`）。
- 滚轮：内部统一 **120 单位/格**（`WHEEL_DELTA`），`mouse_z` 直接发累计差值，不乘灵敏度（`src/input/input_state.cpp:158`、`src/input/input_packet.h:32`、`src/input/input_state.h:36`）。
- 量纲语义：协议称该字段为"移动速度"但未规定物理单位；本实现按"每发布周期的相对增量"发送，**不得对外承诺角速度或像素**（`docs/modules/keyboard_mouse_input.md:47`）。

### 3.4 keyboard_value 位域

16 位，`bit 0..15` 依次为 `W S A D Shift Ctrl Q E R F G Z X C V B`，1 为按下（`proto/client_to_server.proto:15`）：

| bit | 键 | 内部键码 | 合并规则 |
| --- | --- | --- | --- |
| 0 | W | 17 | |
| 1 | S | 31 | |
| 2 | A | 30 | |
| 3 | D | 32 | |
| 4 | Shift | 42 | `\|= 54`（右 Shift） |
| 5 | Ctrl | 29 | `\|= 97`（右 Ctrl） |
| 6 | Q | 16 | |
| 7 | E | 18 | |
| 8 | R | 19 | |
| 9 | F | 33 | |
| 10 | G | 34 | |
| 11 | Z | 44 | |
| 12 | X | 45 | |
| 13 | C | 46 | |
| 14 | V | 47 | |
| 15 | B | 48 | |

来源：`src/input/input_state.cpp:10`（`kProtocolKeys`）、`:188`（置位与合并）。左右 Shift/Ctrl **内部独立保存**，只在 `sample()` 合并输出。

多设备聚合：所有设备的键做并集，再减去 `suppressed_`（重新聚焦时播种的"已按住"）集合；同一物理键被任意设备按下即为 1（`src/input/input_state.cpp:180`）。设备数上限 16，每设备最多 768 键（`src/input/input_state.h:92`）。

鼠标按钮：`buttons` bit0/1/2 = 左/右/中，映射到 `left_button_down`/`right_button_down`/`mid_button_down`（`src/input/input_state.cpp:194`、`src/input/input_packet.h:37`）。侧键 4/5 只用于本地测试显示，**不进入协议**。

### 3.5 发送节拍

| 项 | 75 Hz | 200 Hz | 出处 |
| --- | --- | --- | --- |
| 名义周期 | 13334 µs | 5000 µs | `src/input/input_cadence.h:8` |
| 最小帧间隔 | 10000 µs | 3000 µs | `src/input/input_cadence.h:8` |
| 相位预算 | 最多 4 个周期 | 最多 4 个周期 | `src/input/input_cadence.h:9` |
| 定时器检查粒度 | 1 ms | 1 ms | `src/communication/data_pipeline.cpp:257` |
| 空闲等待 | 2000 µs | 2000 µs | `src/communication/data_pipeline.cpp:313` |
| 活跃最小等待 | 100 µs | 100 µs | `src/communication/data_pipeline.cpp:312` |

节拍算法（每次发送后，`src/input/input_cadence.h:27`）：

```
if (无相位 || now - last > 4 * 名义周期)
    phase = now + 名义周期;                 // 长空闲重新定相，不补发历史帧
else
    phase = max(phase + 名义周期, now - 3 * 名义周期);   // 保留有限补偿预算
last  = now;
readyAt = max(last + 最小间隔, phase);
```

要点：

- **相位与最小间隔分离**：晚唤醒只延后间隔，不把误差反复写回相位（否则持续降频）。
- 权限不足（未 ready / 无效 / 非 Control 模式）时 `phase = 0`，但保留 `last`，恢复时仍受最小间隔约束（`src/input/input_cadence.h:20`）。
- 切换频率清 `phase`、保留 `last`，防止切档绕过最小间隔（`src/input/input_cadence.h:15`）。
- 每次到期都**重新采样最新状态**，不重发历史按键或位移；失败交付不得调用 `sent()`（否则相位虚增）。
- 释放帧（neutral）：控制失效时若上一帧在发送，生成一帧全零（`keyboard_value=0`、按钮 0、位移 0），只发一次（`src/input/input_packet.h:20`、`:42`）。
- 默认频率为 **200 Hz**（用户要求），75 Hz 是官方标注上限（`src/input/input_controller.h:75`、`docs/modules/keyboard_mouse_input.md:31`）。

### 3.6 启用输出的前置条件

必须**全部满足**才产生控制消息：

1. `enabled`（本场输出开关，不持久化，启动/离开比赛/重进比赛均置 false）（`src/input/input_controller.h:74`、`src/input/input_controller.cpp:33`）。
2. 主图传页可见且未被菜单/交互子页遮挡（`main_view && !blocked`）（`src/input/input_controller.cpp:88`）。
3. 窗口为前台：`isActive() && isVisible() && visibility() != Minimized`（`src/input/input_controller.cpp:84`）。
4. 不在测试页（测试页恒为 `Mode::Test`，永不发送）（`src/input/input_controller.cpp:87`）。
5. 原生侧 `active` 成立（前台窗口 == 目标 HWND、可见、非最小化）且 `capture(focused, locked)` 判定有效；需要锁定时 `ClipCursor` 必须成功（`src/input/input_state.cpp:85`、`src/platform/native_input_windows.cpp:153`）。
6. 输入端健康：心跳距今 ≤ **25 ms**（`src/input/input_state.cpp:178`、`:203`）。
7. 上行链路就绪：`transport(true)` 且提交时 `state == "ready" && can_publish`（`src/communication/data_pipeline.cpp:267`、`:273`）。
8. 代次一致：`sample.generation == state_.generation` 且模式未变；撤销/换代后旧样本一律拒绝（`src/input/input_state.cpp:201`）。

第 7 项失败只暂停发送：清运动水位、继续采集并保留当前按键，恢复后不要求重按（§3.8）；第 1–6 项任一失败都会使本代捕获失效，已按住的键被抑制到物理释放。

### 3.7 设置项

| 设置 | 类型/默认 | 范围 | 持久化 | 出处 |
| --- | --- | --- | --- | --- |
| `sensitivity` | double / 1.0 | 0.05–10 | 是（`input.json`） | `src/input/input_controller.h:71`、`src/input/input_controller.cpp:27` |
| `invertY` | bool / false | — | 是 | `src/input/input_controller.h:72` |
| `frequency` | int / 200 | 75 或 200 | 是 | `src/input/input_controller.h:75` |
| `enabled` | bool / false | — | **否**（旧版保存值也不恢复） | `src/input/input_controller.cpp:33` |
| 测试锁定 | bool / false | 仅测试页有效 | 否 | `src/input/input_controller.cpp:136` |

配置文件读取上限 4096 字节；解析失败/越界 → 使用默认值并记录错误（`src/input/input_controller.cpp:23`、`:35`）。

### 3.8 失效与安全路径

| 事件 | 行为 | 出处 |
| --- | --- | --- |
| 窗口失焦/Hide | `interrupt()`：`generation++`、状态作废、抑制所有已按住键 | `src/input/input_controller.cpp:227`、`src/input/input_state.cpp:170` |
| Esc（键码 1）按下且有效 | 立即 `interrupted_=true` 并清捕获；不依赖 GUI 派发 | `src/input/input_state.cpp:138` |
| 心跳超时 >25 ms | `clearCapture()`，计 `healthTimeouts` | `src/input/input_state.cpp:81` |
| 设备移除 | 删除该设备键贡献 | `src/input/input_state.cpp:165` |
| 链路断线 | 只 `transport(false)`：清运动水位、保留按键与采集，不要求重按 | `src/input/input_state.cpp:282` |
| 原生 surface 销毁 | 同步停止采集线程并恢复光标，之后才允许窗口销毁 | `src/input/input_controller.cpp:221` |
| 设备数 >16 | 拒绝并计 `rejectedDevices` | `src/input/input_state.cpp:96` |

## 4. 对 MFC/Win32 实现的建议

### 4.1 线程模型：每模块一线程 + 有界队列

| # | 线程 | 职责 | 生命周期 |
| --- | --- | --- | --- |
| 1 | 收包/组帧 | `recvfrom` 循环、组帧、统计、来源锁定 | 绑定/停止时创建/join |
| 2 | 解码 | 独占 FFmpeg 上下文与硬件设备 | 与 #1 同生命周期 |
| 3 | 呈现 | 独占 D3D11 设备/交换链，读帧邮箱，`Present` | 窗口创建后常驻，销毁前 join |
| 4 | 串口 | 独占 `HANDLE`、解析器、读超时 | 连接/断开 |
| 5 | 原生输入 | 消息专用窗口 + `GetMessage`/`PeekMessage` 循环 | 绑定窗口时创建，窗口销毁前 join |
| 6 | 上行发送 | 独占网络客户端、节拍、限频队列 | 与会话同生命周期 |
| 7 | UI（MFC 主线程） | 只读值快照、绘制 HUD、把意图写入共享状态 | 进程 |

队列与边界：

| 边界 | 容量 | 溢出策略 | 依据 |
| --- | --- | --- | --- |
| 收包 → 解码 | 3 个 AU，每 AU ≤2 MiB | 清空旧队列、保留当前 AU、`epoch++`、等关键帧 | `src/video/video_decode_queue.cpp:17`、`:31` |
| 解码 → 呈现 | 1 帧（单槽） | 覆盖最新，消费者按 revision 跳过 | `src/video/video_frame_mailbox.h:19` |
| 串口 → 上行 | 32 项 / 64 KiB + 4 项限频 | 同源替换最新 / 丢最旧 | `src/communication/data_pipeline.cpp:811`、`:466` |
| 输入 → 上行 | 无队列（每周期采样最新） | 不补发、不排队历史 | `src/input/input_cadence.h:7` |
| 统计 | 每阶段 512 样本 / 1 s | 丢最旧 | `src/video/video_statistics.cpp:19` |
| 恢复事件 | 32 条 | 覆盖最旧并计 `omitted` | `src/video/video_receiver.cpp:101` |

原则：**所有队列必须有界**；网络/驱动线程绝不等待 UI；UI 绝不直接调用 FFmpeg 或驱动。

### 4.2 锁与生命周期

| 规则 | 说明 |
| --- | --- |
| 锁顺序固定 | 邮箱锁 → 解码队列锁（`src/video/video_receiver.h:135`）；反向获取即死锁 |
| 驱动调用不持锁 | `avcodec_*`、`av_hwframe_transfer_data`、`CopyResource` 均在锁外执行 |
| 最后一帧引用在锁外释放 | 旧 `VideoFrame`/surface 先 `std::move` 到局部变量，解锁后再析构，避免驱动析构阻塞收包 |
| 二次校验代数 | 发布解码结果前在锁内核对 `epoch`，旧代输出一律丢弃 |
| 停止顺序 | 中断 socket → 请求解码停止 → 清空并唤醒队列 → join 解码 → join 收包 → 发布空帧 → 释放资源 |
| 窗口销毁顺序 | 先同步停止呈交线程（撤回交换链借用、`rhi->finish()`）再销毁原生窗口（`src/video/presentation_window.cpp:407`） |
| GPU 资源归属 | 纹理/交换链/着色器只在呈交线程创建与销毁，跨线程只传值或共享引用 |
| 输入撤销 | 撤销与本地写入在同一把锁内串行，保证"撤销返回后没有本代尚未写出的控制"（`src/input/input_state.cpp:199`） |

重写建议：用 `std::mutex` + `std::condition_variable` 替代 `QMutex`/`QWaitCondition`，用 `std::atomic<uint64_t>` 传 revision/epoch；不要用 `CRITICAL_SECTION` 跨越 `Present` 或 `avcodec_*`。

### 4.3 FFmpeg 资源 RAII

按现有所有权逐项包成 `unique_ptr` + 自定义删除器：

| 资源 | 创建 | 释放 | 注意 |
| --- | --- | --- | --- |
| `AVCodecContext` | `avcodec_alloc_context3` | `avcodec_free_context(&p)` | 必须先释放 codec 再 `av_buffer_unref(&hw_device)` |
| `AVFrame` | `av_frame_alloc` | `av_frame_free(&p)` | 每次用完 `av_frame_unref` |
| `AVPacket` | `av_packet_alloc` | `av_packet_free(&p)` | 每帧 `av_packet_unref`；负载必须 `av_new_packet` 且留尾部 padding，不能直接借用 `std::vector` |
| `AVBufferRef`（设备） | `av_buffer_ref` | `av_buffer_unref(&p)` | codec 另持一份引用 |
| `SwsContext` | `sws_getCachedContext` | `sws_freeContext` | 缓存复用，规格变化自动重建；每线程一份，不跨线程共享 |
| 保留帧 | `av_frame_clone` | `av_frame_free` | 用 `shared_ptr<const AVFrame>` + 自定义删除器，最后一个消费者释放硬件 surface |

禁止：把 `AVFrame*` 裸指针跨线程传；在邮箱锁内释放最后一个 surface 引用；在 GUI 线程调用 `av_hwframe_transfer_data`（有驱动同步等待）。

### 4.4 错误与降级路径

| 故障 | 检测点 | 处理 | 依据 |
| --- | --- | --- | --- |
| UDP 绑定失败 | `bind` 失败 | 进入 error 状态并停止会话，不崩、不自动改端口 | `src/video/video_receiver.cpp:277` |
| 配置非法 | 启动/保存时校验 | 整体拒绝、禁止监听、保留错误 | `src/video/video_receiver.cpp:54` |
| 硬件解码初始化失败 | `avcodec_open2`/设备创建 | 前进下一候选，最终 CPU，记录原因 | `src/video/hevc_decoder.cpp:118`、`:163` |
| 硬件解码单帧失败 | `send_packet`/`receive_frame` | 前进候选并用同一 AU 重试一次，不缓存历史 GOP | `src/video/hevc_decoder.cpp:291` |
| 硬件格式不符 | `get_format` 回调 | 视为该设备失败，不静默软解 | `src/video/hevc_decoder.cpp:72` |
| 帧尺寸/损坏 | 逐帧校验 | 丢弃该帧并记错误，保持会话 | `src/video/hevc_decoder.cpp:304` |
| 来源停包 1 s | 收包循环 | 清屏、清队列、解锁来源，等待重新锁定 | `src/video/video_receiver.cpp:451` |
| 1 s 无解码输出 | 收包循环 | 清屏（不用旧画面冒充实时） | `src/video/video_receiver.cpp:478` |
| 帧号跳变 | 完整帧编号 | 清队列、`epoch++`、等关键帧 | `src/video/video_receiver.cpp:531` |
| 待解码队列溢出 | 入队时 | 清旧队列、保留当前 AU、等关键帧 | `src/video/video_decode_queue.cpp:31` |
| 显示互操作失败 | 纹理导入 | 回退"下载 YUV + 上传"或 RGBA；同 surface 池不逐帧重试 | `src/video/video_texture_node.cpp:247` |
| GPU 设备丢失 | `beginFrame`/`isDeviceLost` | 1 s 后重建，连续 3 次失败停止呈交但保留通信 | `src/video/presentation_window.cpp:381` |
| 串口驱动错误 | `errorOccurred`/`set*` 失败 | 停止、记录原始错误、等待手动重连 | `src/communication/serial_controller.cpp:151` |
| 上行过载 | 待写 >4 KiB | 断开重建，不追加控制指令 | `src/communication/data_pipeline.cpp:283` |

日志：高频路径不得逐帧写盘；现有实现按秒聚合、按 250 ms 发布值快照，并只在状态转换时发信号，重写应沿用这一节流结构。

## 5. 关键常量表

### 5.1 图传

| 常量 | 值 | 单位 | 出处 |
| --- | --- | --- | --- |
| 默认 UDP 端口 | 3334 | — | `src/video/video_receiver.h:117` |
| 端口范围 | 1–65535 | — | `src/video/video_receiver.cpp:31` |
| 默认分片基数 | 0（可 0/1） | 序号 | `src/video/video_receiver.h:118`、`src/video/video_receiver.cpp:32` |
| 单包最大 | 1400 | 字节 | `src/video/video_assembler.cpp:51` |
| 读包缓冲 | 1401 | 字节 | `src/video/video_receiver.cpp:496` |
| 单帧最大 | 2097152（2 MiB） | 字节 | `src/video/video_assembler.cpp:7` |
| 单帧最大分片 | 4096 | 片 | `src/video/video_assembler.cpp:58` |
| 同时在组帧 | 4 | 帧 | `src/video/video_assembler.cpp:67` |
| 组帧期限 | 150 | ms | `src/video/video_assembler.cpp:41` |
| 拒绝记录上限 | 256（清理距离 >128） | 项 | `src/video/video_assembler.cpp:23`、`:25` |
| 帧号半区间 | 32768 | 序号 | `src/video/video_assembler.cpp:11` |
| socket 接收缓冲 | 8388608（8 MiB） | 字节 | `src/video/video_receiver.cpp:285` |
| 单轮读包上限 | 128 | 包 | `src/video/video_receiver.cpp:493` |
| socket 等待 | 10 | ms | `src/video/video_receiver.cpp:433` |
| 来源停包超时 | 1000 | ms | `src/video/video_receiver.cpp:451` |
| 解码无输出超时 | 1000000 | µs | `src/video/video_receiver.cpp:478` |
| 诊断发布周期 | 250000 | µs | `src/video/video_receiver.cpp:416` |
| 待解码队列深度 | 3 | AU | `src/video/video_decode_queue.cpp:31` |
| 单 AU 最大 | 2097152（2 MiB） | 字节 | `src/video/video_decode_queue.cpp:17` |
| 队列取帧等待 | 10 | ms | `src/video/video_decode_queue.cpp:41` |
| 入队历史 | 8 | 项 | `src/video/video_decode_queue.cpp:29` |
| 恢复事件上限 | 32 | 条 | `src/video/video_receiver.cpp:101` |
| 解码线程数 | 1 | 线程 | `src/video/hevc_decoder.cpp:101` |
| 解码 pkt_timebase | 1/1000000 | 秒 | `src/video/hevc_decoder.cpp:103` |
| 最大像素 | 1920×1080 | px | `src/video/hevc_decoder.cpp:105` |
| 解码帧尺寸上限 | 1920×1080 | px | `src/video/hevc_decoder.cpp:304` |
| 统计窗口 | 1 | s | `src/video/video_statistics.cpp:18` |
| 统计分桶 | 10 | ms | `src/video/video_statistics.cpp:73` |
| low 窗口 | 10 | s | `src/video/video_statistics.cpp:129` |
| low 间隔样本上限 | 4096 | 条 | `src/video/video_statistics.cpp:101` |
| low 样本门槛 | 20（5%）/100（1%） | 条 | `src/video/video_statistics.cpp:155` |
| 阶段样本上限 | 512 | 条/阶段 | `src/video/video_statistics.cpp:19` |
| GUI 心跳目标 | 20 | ms | `src/video/video_statistics.h:34` |
| D3D11 keyed mutex 等待 | 5 | ms | `src/video/video_native_texture.cpp:175`、`:184` |
| 呈交重建间隔 | 1000 | ms | `src/video/presentation_window.cpp:384` |
| 呈交重建上限 | 3 | 次 | `src/video/presentation_window.cpp:381` |
| 呈交统计周期 | 250 | ms | `src/video/video_view.cpp:150` |

### 5.2 串口

| 常量 | 值 | 单位 | 出处 |
| --- | --- | --- | --- |
| 默认波特率 | 921600 | bit/s | `src/communication/serial_controller.cpp:28` |
| 波特率范围 | 1–4000000 | bit/s | `src/communication/serial_controller.cpp:40` |
| 默认数据位 | 8 | 位 | `src/communication/serial_controller.cpp:28` |
| 数据位范围 | 5–8 | 位 | `src/communication/serial_controller.cpp:40` |
| 默认校验 | none | — | `src/communication/serial_controller.cpp:29` |
| 默认停止位 | 1 | — | `src/communication/serial_controller.cpp:29` |
| 默认流控 | none | — | `src/communication/serial_controller.cpp:29` |
| 端口名最大长度 | 1024 | 字符 | `src/communication/serial_controller.cpp:34` |
| 命令字 | 0x0311 | — | `src/communication/serial_frame_parser.cpp:58` |
| 帧头 | 0xA5 | — | `src/communication/serial_frame_parser.cpp:39` |
| 负载上限 | 60 | 字节 | `src/communication/serial_frame_parser.cpp:45` |
| 整帧上限 | 69 | 字节 | `src/communication/serial_frame_parser.h:9` |
| CRC8 参数 | init 0xFF / poly 0x8C | — | `src/communication/serial_frame_parser.cpp:8` |
| CRC16 参数 | init 0xFFFF / poly 0x8408 | — | `src/communication/serial_frame_parser.cpp:17` |
| 残帧寿命 | 100 | ms | `src/communication/serial_frame_parser.cpp:29` |
| 序号窗口 | 100 ms / 步长 1..127 | — | `src/communication/serial_frame_parser.cpp:66` |
| 读缓存 | 4096 | 字节 | `src/communication/serial_controller.cpp:92` |
| 单次读取 | 4096 | 字节 | `src/communication/serial_controller.cpp:160` |
| 空闲检查定时器 | 25 | ms | `src/communication/serial_controller.cpp:84` |
| GUI 状态轮询 | 14 | ms | `src/communication/serial_controller.cpp:200` |
| 接收态阈值 | 100 | ms | `src/communication/serial_controller.cpp:439` |
| 诊断周期 | 250000 | µs | `src/communication/serial_controller.cpp:458` |
| 配置文件上限 | 65536 | 字节 | `src/communication/serial_controller.cpp:227` |
| 提交队列 | 32 项 / 64 KiB | — | `src/communication/data_pipeline.cpp:811` |
| 限频队列 | 4 | 项 | `src/communication/data_pipeline.cpp:466` |
| 自定义控制 TTL | 100000 | µs | `src/communication/data_pipeline.cpp:784` |
| 名义发送周期 | 13334 | µs | `src/communication/control_cadence.h:21` |
| 最小发送间隔 | 10000 | µs | `src/communication/control_cadence.h:24` |
| TCP 待写上限 | 4096 | 字节 | `src/communication/data_pipeline.cpp:283` |

### 5.3 键鼠

| 常量 | 值 | 单位 | 出处 |
| --- | --- | --- | --- |
| 默认频率 | 200 | Hz | `src/input/input_controller.h:75` |
| 可选频率 | 75 / 200 | Hz | `src/input/input_controller.cpp:28` |
| 200 Hz 名义周期 | 5000 | µs | `src/input/input_cadence.h:8` |
| 75 Hz 名义周期 | 13334 | µs | `src/input/input_cadence.h:8` |
| 200 Hz 最小间隔 | 3000 | µs | `src/input/input_cadence.h:8` |
| 75 Hz 最小间隔 | 10000 | µs | `src/input/input_cadence.h:8` |
| 相位预算 | 4 | 周期 | `src/input/input_cadence.h:9` |
| 相位回退 | 3 | 周期 | `src/input/input_cadence.h:33` |
| 发送定时器 | 1000 | µs | `src/communication/data_pipeline.cpp:257` |
| 活跃最小等待 | 100 | µs | `src/communication/data_pipeline.cpp:312` |
| 空闲等待 | 2000 | µs | `src/communication/data_pipeline.cpp:313` |
| 灵敏度范围 | 0.05–10 | 倍 | `src/input/input_controller.cpp:27` |
| 默认灵敏度 | 1.0 | 倍 | `src/input/input_controller.h:71` |
| 健康心跳上限 | 25000 | µs | `src/input/input_state.cpp:81`、`:178` |
| GUI 诊断周期 | 33 | ms | `src/input/input_controller.cpp:40` |
| 配置文件上限 | 4096 | 字节 | `src/input/input_controller.cpp:23` |
| 键码范围 | 0–767 | — | `src/input/input_state.cpp:94` |
| 设备上限 | 16 | 个 | `src/input/input_state.cpp:96` |
| 累计位移保护 | 1e12 | 计数 | `src/input/input_state.cpp:150` |
| RAW INPUT 报文上限 | 65536 | 字节 | `src/platform/native_input_windows.cpp:28` |
| 每批消息上限 | 512 | 条 | `src/platform/native_input_windows.cpp:178` |
| 消息等待 | 2 | ms | `src/platform/native_input_windows.cpp:186` |
| 键盘扫描播种范围 | 1–127 | scan | `src/platform/native_input_windows.cpp:164` |
| 滚轮单位 | 120 | 单位/格 | `src/input/input_state.h:36` |

## 6. "实现未明确"清单

以下内容在代码或官方文档中没有确定值，重写时必须显式决策并写入自己的规格，不能当作已有契约：

1. **分片序号起始值**：官方未规定；本实现默认 0，可配 0/1。必须与发送端实测一致。
2. **UDP 源 IP/源端口**：官方只规定终端监听 3334，未规定发送源；本实现靠"首个合法包锁定来源"推断。
3. **重组超时、在途帧数、单帧上限、分片上限**：全为工程策略，非官方值（官方只说每包 ≤1400 字节、无重传）。
4. **分片与 AU 的边界关系**：官方未说明"一帧号 = 一 AU"，本实现按此假设直接送解码。
5. **UDP 包损率**：协议无分片总数字段，精确包损不可测；现有实现恒报 -1。
6. **鼠标"速度"的物理单位**：协议未定义；本实现按"每周期相对增量"，不得换算成角速度/像素。
7. **单周期最大位移/滚轮值**：无协议上限，只有 int32 截断；设备单次最大增量也未定义。
8. **键盘长按重复的语义**：由操作系统产生重复事件，协议未规定去重；本实现只对重复 make 计数、不改状态。
9. **`RI_KEY_E1`（Pause 的 E1 序列）与 `RI_MOUSE_HWHEEL`**：现有实现未处理，靠 `VKey` 兜底 / 直接忽略。
10. **串口自动重连**：现有实现明确不重连，必须人工操作；官方未定义重连行为。
11. **`seq` 的具体递增责任**：本实现假定固件逐帧递增；官方只描述帧封装，未规定客户端丢弃策略（100 ms 窗口是工程规则）。
12. **控制指令的端到端时效**：本实现只保证本地排队 ≤100 ms，网络、转发链路与机器人执行耗时均无保证，机器人端必须自带超时保护。
13. **YUV 矩阵缺省**：官方码流未标注时按 BT.709 处理，这是本实现的选择，不是协议规定。
