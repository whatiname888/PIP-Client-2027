# RoboMaster 2027 自定义终端：协议与 MQTT 链路规格（MFC 重写基线）

- 文档定位：供不依赖 Qt 的 Windows MFC/Win32 重写实现直接照着写代码的协议与链路规格，不含 UI 视觉参数。
- 协议基线：《RoboMaster 2027 机甲大师高校系列赛通信协议 V1.0.0（20261029）》，整理见 [protocol_2027.md](../../protocol/protocol_2027.md)。
- 证据基准：当前工作树代码与文档，行号以本文件写作时为准。
- 结论分级：全篇区分“官方规定”“本仓库工程选择”“未定义”。标注“未定义”的内容不得自行补造单位、上限、默认值或枚举。

## 0. 证据索引与约定

| 简称 | 文件 | 用途 |
| --- | --- | --- |
| `MS` | src/app/match_session.cpp | 会话默认地址、身份校验、launch 组装 MqttSettings |
| `MSH` | src/app/match_session.h | SessionSettings 默认值 |
| `DP` | src/communication/data_pipeline.cpp | MQTT 连接、订阅、发布、重连、限频实际行为 |
| `DPH` | src/communication/data_pipeline.h | 配置项与发布契约 |
| `PC` | src/communication/protocol_catalog.cpp | topic 目录、QoS、最小发送间隔、校验规则 |
| `PCH` | src/communication/protocol_catalog.h | ProtocolRule 字段定义 |
| `CC` | src/communication/control_cadence.h | CustomControl 75 Hz 节拍器 |
| `IC` | src/input/input_cadence.h | 键鼠发送节拍 |
| `P27` | docs/protocol/protocol_2027.md | 官方协议整理与 ID 附录 |
| `MOD` | docs/modules/data_pipeline.md | MQTT 链路工程说明 |
| `KB` | docs/modules/keyboard_mouse_input.md | 键鼠编码与频率说明 |
| `DSN` | docs/design/custom_terminal/design.md | HUD 布局与字段用途 |
| `NDD` | docs/design/custom_terminal/no_data_design.md | 无数据、过期与字段质量语义 |

约定：

- 引用写作 `文件:行号`，例如 `DP:577` 指 `src/communication/data_pipeline.cpp` 第 577 行。
- “快照消息”= 每 topic 只保留最新一份；“流消息”= 逐条进入有界队列（`PC:17-18`、`DP:735-745`）。
- proto3 `optional` 的字段存在性独立于取值，缺省不等于 0/false（`P27:57`）。
- 本规格只覆盖 MQTT 业务链路；图传 UDP 视频、串口帧格式、控制权限与业务判定不在范围内。

## 1. MQTT 连接参数

### 1.1 默认端点与身份

| 项目 | 默认值 | 说明 | 出处 |
| --- | --- | --- | --- |
| Broker 主机 | `192.168.12.1` | 官方 MQTT 服务器，可在会话中修改 | `MSH:17`、`P27:49` |
| Broker 端口 | `3333` | TCP 端口 1–65535，协议规定 3333 | `MSH:18`、`P27:49` |
| 本机 IPv4 | `192.168.12.2` | 官方自定义终端地址，socket 显式 bind | `MSH:16`、`P27:50` |
| 传输 | 明文 TCP，无 TLS | 工程未启用 TLS | `MOD:80` |
| MQTT 版本 | 3.1.1 | `setProtocolVersion(MQTT_3_1_1)` | `DP:576` |
| client_id | 机器人 ID 的十进制文本 | 见 1.2 | `DP:575`、`MS:329` |
| clean session | `true` | 每轮重连重建客户端并重新订阅 | `DP:577`、`DP:551` |
| keepalive | `10` 秒 | 写入 CONNECT，由 Qt MQTT 维护心跳 | `DP:578`、`MOD:86` |
| username/password | 不使用 | 未调用 `setUsername`/`setPassword`，CONNECT 不带该字段 | `MOD:80` |
| Will | 不使用 | 未设置 will topic/payload | 代码无对应调用 |
| 连接/订阅总超时 | `5000` ms | 超时断开并重连 | `DP:132`、`DP:229`、`DP:612` |
| TCP 低延迟 | `LowDelayOption=1`（TCP_NODELAY） | 连接建立后设置，小控制包不等待 Nagle | `DP:565` |
| 代理 | 本 socket 直连（`NoProxy`） | 不继承系统或应用代理 | `DP:558` |
| 源地址绑定 | bind 到 `local_address`，端口 0 | 绑定失败即重连，不回退其他网卡 | `DP:613-615` |

### 1.2 client_id 生成规则

- 规则：`QString::number(robot_id)`，即机器人 ID 的十进制字符串，无前缀、后缀、补零（`MS:329`、`DP:575`；会话展示同值见 `MS:85`）。
- 示例：红方 3 号步兵 → `"3"`；蓝方 3 号步兵 → `"103"`；红方哨兵 → `"7"`，蓝方哨兵 → `"107"`。
- 唯一性：普通 Broker 不按 client_id 隔离同名 topic 的其他席位，同一 Broker 上不要用同一 ID 并发连接（`MOD:14`）。
- 官方只规定“所连接机器人对应的 ID 编号”，未规定字符串编码；十进制文本是本仓库工程选择，仍待实机确认（`P27:54`、`P27:251-252`、`MOD:13-14`）。
- 长度：MQTT 3.1.1 要求服务端至少接受 1–23 字节，上述取值满足。

### 1.3 CONNECT 关键字段

| 字段 | 值 | 说明 |
| --- | --- | --- |
| Protocol Name | `MQTT` | 3.1.1 固定 4 字节 |
| Protocol Level | `4` | 3.1.1 |
| Connect Flags | clean session=1；will=0；username=0；password=0 | 与 `DP:577` 一致 |
| Keep Alive | `10` | 秒 |
| Payload | client_id（UTF-8 字符串） | 无 will/username/password 项 |

### 1.4 连接与订阅握手

1. 显式 bind 源 IPv4（`DP:613`），异步发起 TCP 连接（`DP:617`）。
2. TCP connected 后设置 `TCP_NODELAY`，再发送 MQTT CONNECT（`DP:563-567`）。
3. 收到 CONNACK 且返回码 0 后：`can_publish=true`、状态置 `subscribing`（`DP:586`、`DP:648-656`）。发布资格在 CONNACK 后即开放，不等待 SUBACK。
4. 逐个 topic 发 SUBSCRIBE，请求 QoS 1（`DP:668`）；共 22 个订阅，见第 2 节。
5. 每个 SUBACK 成功（返回码非 0x80）后移除该 topic；全部移除后状态 `ready`，重连退避重置为 1 秒（`DP:678-693`）。
6. 订阅集合为空时（纯发布用途）CONNACK 后直接 `ready`（`DP:657-664`）。
7. 任一订阅报 `Error` 或 SUBACK 拒绝 → 立即重连（`DP:669-671`、`DP:679-681`）。

本地状态机：`offline` → `connecting` → `subscribing` → `ready`，异常时 `reconnecting`（`DPH:87`、`DP:611`、`DP:633-643`、`DP:651`）。
`ready` 仅表示 Broker 已连接且全部订阅获确认，不表示视频在线或机器人可执行（`MOD:99-101`）。

### 1.5 重连策略与错误处理

| 项目 | 行为 | 出处 |
| --- | --- | --- |
| 重连方式 | 每轮调用 `createClient()` 新建客户端与 socket，避免 clean session 残留确认回调 | `DP:550-552` |
| 退避 | 首次 1000 ms，之后每次 ×2，上限 30000 ms；`ready` 后重置 1000 ms | `DP:133-134`、`DP:644-645`、`DP:659`、`DP:685` |
| 清理 | abort socket；失败所有待发与在途发布；清空快照与事件；`reconnectCount+1`；错误写入 lastError | `DP:631-643` |
| 离线缓存 | 无。断线后不重放命令，重连成功也不补发旧动作 | `DPH:44`、`MOD:52`、`DP:417-421` |
| QoS1 重传 | 不发 DUP 重传；确认超时按“结果未知”处理并重连 | `DP:217-222` |
| 重连后接收 | 重新 SUBSCRIBE 并清理旧快照，收到新值才恢复字段 | `DP:703-705`、`NDD:91-94` |

会触发重连的事件：

- TCP `disconnected` / `errorOccurred`（`DP:568-572`）
- MQTT `disconnected` / `errorChanged != NoError`（`DP:579-585`）
- 连接或订阅 5000 ms 超时（`DP:228-229`）
- SUBSCRIBE 请求失败、SUBACK 拒绝（`DP:669-671`、`DP:679-681`）
- PUBLISH 本地失败（返回 id < 0，`DP:482-483`）
- QoS1 确认等待超过该请求 TTL（`DP:217-222`）
- TCP 待写 > 64 KiB 或 QoS1 在途 ≥ 16 项（`DP:475-478`）
- 键鼠发送时 TCP 待写 > 4096 字节（`DP:283-284`）
- 源 IPv4 bind 失败（`DP:613-615`）
- CustomControl 高分辨率定时器创建失败（`DP:397-398`）

## 2. 订阅 topic 全清单

订阅集合由 `officialReceiveBindings()` 生成，等于 server→client proto 中除雷达两型外的全部消息（`PC:58-67`、`PC:23-25`、`DP:137-148`）。共 22 个 topic，全部只请求 QoS 1（`DP:668`），与官方“最高 QoS 1”一致（`P27:55`、`P27:66`）。topic 名 = protobuf 消息名，大小写精确，不加 package 前缀（`P27:52`、`PCH:10`）。

| # | Topic（= 消息名） | 官方频率 | 订阅 QoS | 保留方式 | 用途 |
| --- | --- | --- | --- | --- | --- |
| 1 | `GameStatus` | 5 Hz | 1 | 快照 | 局号、阶段、比分、阶段计时、暂停、结算原因 |
| 2 | `GlobalUnitStatus` | 1 Hz | 1 | 快照 | 双方基地/前哨血量与阵地、8 机血量、伤害、控制度 |
| 3 | `GlobalLogisticsStatus` | 1 Hz | 1 | 快照 | 己方经济、累计经济、重装装配等级、加密等级 |
| 4 | `GlobalSpecialMechanism` | 1 Hz | 1 | 快照 | 堡垒/前哨/基地阵地机制与计时 |
| 5 | `Event` | 触发式 | 1 | 流 | 官方事件 1–16 与参数 |
| 6 | `RobotInjuryStat` | 1 Hz | 1 | 快照 | 单次存活期受伤分类统计、击杀者 |
| 7 | `RobotRespawnStatus` | 1 Hz | 1 | 快照 | 待复活、读条、免费/付费复活 |
| 8 | `RobotStaticStatus` | 1 Hz | 1 | 快照 | 身份、存活、等级、各项上限 |
| 9 | `RobotDynamicStatus` | 10 Hz | 1 | 快照 | 当前血量、热量、弹量、经验、脱战、远程补给许可 |
| 10 | `RobotModuleStatus` | 1 Hz | 1 | 快照 | 11 个模块在线状态 |
| 11 | `RobotPosition` | 1 Hz | 1 | 快照 | 世界坐标与朝向（哨兵 7/107 仅指挥手生效） |
| 12 | `Buff` | 获得时触发，此后 1 Hz 至失去 | 1 | 流 | 增益类型、数值、剩余时间 |
| 13 | `PenaltyInfo` | 触发式 | 1 | 流 | 判罚类型、效果时长、判罚数量 |
| 14 | `RobotPathPlanInfo` | 触发式 | 1 | 快照 | 哨兵意图、起点、49 组增量 |
| 15 | `MapClickInfo` | 触发式 | 1 | 流 | 地图标记同步 |
| 16 | `CustomByteBlock` | 50 Hz | 1 | 流 | 机器人自定义字节流，≤300 字节 |
| 17 | `TechCoreMotionStateSync` | 1 Hz | 1 | 快照 | 科技核心装配状态与剩余时间 |
| 18 | `RobotPerformanceSelectionSync` | 1 Hz | 1 | 快照 | 性能体系与控制方式回显 |
| 19 | `RuneStatusSync` | 1 Hz | 1 | 快照 | 能量机关状态、灯臂数、平均环数 |
| 20 | `SentryStatusSync` | 1 Hz | 1 | 快照 | 哨兵姿态、弱化、强化 |
| 21 | `DartSelectTargetStatusSync` | 1 Hz | 1 | 快照 | 飞镖目标与闸门状态 |
| 22 | `SentryCtrlResult` | 触发式 | 1 | 流 | 哨兵控制指令结果码 |

流消息集合固定为 6 个：`Event`、`PenaltyInfo`、`CustomByteBlock`、`Buff`、`MapClickInfo`、`SentryCtrlResult`（`PC:17-18`）。

订阅与解码规则：

- 不订阅 `RadarInfoToClient`（外层 wire 布局未唯一确定）与 `RadarSingleRobotInfo`（无独立 topic、频率、QoS）（`PC:23-25`、`P27:225-239`）。
- 正式路径拒绝 retained 业务消息：Broker 缓存的旧值不得当作当前状态（`DP:703-708`、`MOD:34`）。
- 单条负载上限 1 MiB（工程限制，`DP:131`、`DP:709-714`）。
- 解析失败、校验失败都保留上一份有效快照，只记录错误（`DP:715-729`）。
- 流队列在 worker 与 GUI 侧各上限 128 条，溢出丢弃新项并计数（`DP:736-740`、`DP:1067-1070`、`MOD:24-26`）。
- 接收时间戳为本机 `steady_clock` 毫秒，只表示本地收到时刻，不是机器人生成时间（`DP:741`、`DP:744`、`MOD:29`）。

## 3. 发布 topic 清单与限频

发布只接受目录中标记为 outgoing 的 9 个消息（`PC:30-39`、`DP:940-953`）。`minimum_interval_us` 为该 topic 相邻两次发布的本地最短间隔（`PCH:14`、`PC:35-37`）。

| # | Topic（= 消息名） | 官方频率上限 | 发布 QoS | minimum_interval_us | 说明 |
| --- | --- | --- | --- | --- | --- |
| 1 | `KeyboardMouseControl` | 75 Hz | 0 | 13334 | 键鼠；走原生输入路径，见下 |
| 2 | `CustomControl` | 75 Hz | 0 | 13334 | 自定义数据，≤60 字节 |
| 3 | `MapClickCmd` | 触发式（§1.3.1） | 1 | 500000 或 3000000 | 云台手 0.5 s，其他操作手 3 s |
| 4 | `AssemblyCommand` | 最高 10 Hz | 1 | 100000 | 重装装配 |
| 5 | `RobotPerformanceSelectionCommand` | 最高 10 Hz | 1 | 100000 | 性能体系/控制方式 |
| 6 | `RuneActivateCommand` | 最高 10 Hz | 1 | 100000 | 能量机关激活 |
| 7 | `DartCommand` | 最高 10 Hz | 1 | 100000 | 飞镖 |
| 8 | `SentryCtrlCommand` | 最高 10 Hz | 1 | 100000 | 哨兵控制 |
| 9 | `CommonCommand` | 最高 10 Hz | 1 | 100000 | 兑换、复活 |

限频与预算（工程实现，非官方规定）：

- 75 Hz 规则：`13334 = ceil(1_000_000 / 75)`，只允许实际发送时间向后偏移，不在延迟后突发补帧（`PC:33-36`）。
- `CustomControl` 串口通道使用独立节拍器：名义周期 13334 µs，实际相邻交付至少 10000 µs，连续输入最多保留 4 周期相位预算，超过 4 周期无交付才重定相，不补发历史帧（`CC:6-24`、`MOD:63-67`）。
- `MapClickCmd`：云台手 500000 µs，非云台手 3000000 µs；当前会话未设置 `is_commander`，默认 false，即实际使用 3 s（`DPH:24`、`DP:428-430`、`MS:325-333`）。
- 每个 topic 首次发送可立即进行；未达间隔返回 `rate_limited`，不排队延后（`DP:431-438`、`MOD:40-41`）。
- `KeyboardMouseControl` 有两条路径：原生输入源绑定期间，`publish()` 直接拒绝该 topic（`DP:952-953`）；实际由输入节拍器发送，75 Hz 名义 13334 µs、最短帧间隔 10000 µs（`IC:8`、`IC:24`、`IC:28`）。本地默认 200 Hz 属联调配置，官方标注为 75 Hz（`KB:31-32`、`KB:37`）。
- 发布 TTL：默认 100 ms，可传 1–1000 ms；到期丢弃，绝不重放（`DPH:112-114`、`DP:946-947`）。
- `CustomControl` 串口通道 TTL 固定 100 ms，自接收时刻起算，未来时刻或已过期直接拒绝（`DPH:42-45`、`DP:780-787`、`DP:798`）。
- 发布队列：GUI/串口共用最多 32 项、64 KiB；worker 另存最多 4 份新鲜 CustomControl 按序等待（`DP:811-820`、`DP:466-469`、`DP:960-962`）。
- 单条发布消息序列化后上限 65536 字节（`DP:947`）。
- `CustomControl.data` 上限 60 字节，超出在发布前校验失败（`PC:96-102`、`DP:780`）；`CustomByteBlock.data` 上限 300 字节（`PC:99-101`）。
- 发布固定 `retain=false`（`DP:481`、`DP:292`）；QoS1 在途最多 16 项（`DP:475`）。
- 发布结果语义：`sent`（交本地传输）、`acknowledged`（收到 PUBACK）、`expired`、`rate_limited`、`superseded`、`cancelled`、`failed`；均不等于机器人执行结果（`DPH:148-154`、`MOD:47-49`）。

## 4. HUD 关键消息字段字典

以下逐字段列出官方定义。单位与范围只写 proto 注释或 `P27` 明确给出的内容；未写的统一标注“未定义”。

### 4.1 GameStatus（5 Hz，快照）

| 字段 | 号 | 类型 | 单位 | 取值与语义 |
| --- | --- | --- | --- | --- |
| `current_round` | 1 | uint32 | 无 | 当前局号，从 1 开始；校验 ≥1，上限未定义 |
| `total_rounds` | 2 | uint32 | 无 | 总局数；范围未定义 |
| `red_score` | 3 | uint32 | 未定义 | 红方得分 |
| `blue_score` | 4 | uint32 | 未定义 | 蓝方得分 |
| `current_stage` | 5 | uint32 | 枚举 | 0 未开始，1 准备，2 十五秒自检，3 五秒倒计时，4 比赛中，5 结算中 |
| `stage_countdown_sec` | 6 | int32 | 秒 | 本阶段剩余时间；是否可为负未定义 |
| `stage_elapsed_sec` | 7 | int32 | 秒 | 本阶段已过时间 |
| `is_paused` | 8 | bool | 无 | 比赛是否暂停 |
| `game_result` | 9 | uint32 | 枚举 | 结算时 0 平、1 红胜、2 蓝胜；其他阶段发 255 |
| `end_reason` | 10 | uint32 | 枚举 | 结算时 1 基地被摧毁、2 控制度、3 总攻击伤害、4 全队总剩余血量、5 平局、6 异常终止、7 主裁手动判定；其他阶段 255 |

### 4.2 GlobalUnitStatus（1 Hz，快照）

| 字段 | 号 | 类型 | 单位 | 取值与语义 |
| --- | --- | --- | --- | --- |
| `base_health` | 1 | uint32 | 血量点 | 己方基地当前血量；0 表示已摧毁，上限未定义 |
| `base_status` | 2 | uint32 | 枚举 | 0 有 100% 防御增益；1/2 无此增益，护甲未展开/已展开 |
| `base_shield` | 3 | uint32 | 枚举 | 1 己方完全控制，2 对方临时控制 |
| `outpost_R_health` | 4 | uint32 | 血量点 | R 前哨站血量；0 表示已摧毁 |
| `outpost_R_status` | 5 | uint32 | 枚举 | 1 己方完全、2 己方临时、3 对方临时、4 对方完全控制 |
| `enemy_base_health` | 6 | uint32 | 血量点 | 对方基地当前血量；0 表示已摧毁 |
| `enemy_base_status` | 7 | uint32 | 枚举 | 对方基地状态，编码同 `base_status` |
| `enemy_base_shield` | 8 | uint32 | 枚举 | 1 对方完全控制，2 己方临时控制 |
| `outpost_B_health` | 9 | uint32 | 血量点 | B 前哨站血量；0 表示已摧毁 |
| `outpost_B_status` | 10 | uint32 | 枚举 | B 前哨阵地控制状态，编码同 `outpost_R_status` |
| `robot_health` | 11 | repeated uint32 | 血量点 | 8 项血量，索引顺序见下表；允许空数组或 8 项 |
| `robot_bullets` | 12 | repeated int32 | 未定义 | 己方机器人剩余累计发弹量；数组长度、机器人顺序与单位均未定义 |
| `total_damage_ally` | 13 | uint32 | 未定义 | 己方累计总伤害 |
| `total_damage_enemy` | 14 | uint32 | 未定义 | 对方累计总伤害 |
| `total_CP_ally` | 15 | uint32 | 控制度 | 己方累计控制度 |
| `total_CP_enemy` | 16 | uint32 | 控制度 | 对方累计控制度 |

`robot_health` 索引语义（proto 注释明确写出，`P27:119`）：

| 索引 | 阵营 | 身份 | 红方 robot_id | 蓝方 robot_id |
| --- | --- | --- | --- | --- |
| 0 | 己方 | 1 号（重装） | 1 | 101 |
| 1 | 己方 | 3 号（步兵） | 3 | 103 |
| 2 | 己方 | 4 号（步兵） | 4 | 104 |
| 3 | 己方 | 7 号（哨兵） | 7 | 107 |
| 4 | 对方 | 1 号（重装） | 对方为红方时 1 | 对方为蓝方时 101 |
| 5 | 对方 | 3 号（步兵） | 同上 | 同上 |
| 6 | 对方 | 4 号（步兵） | 同上 | 同上 |
| 7 | 对方 | 7 号（哨兵） | 同上 | 同上 |

- “己方/对方”相对终端所属队伍；R/B 是开局红/蓝一侧的前哨与阵地，不随后续控制方改变（`P27:115-118`）。
- HUD 顶部卡片：己方从左到右 7、4、3、1，敌方从左到右 1、3、4、7；数组保持原始索引，渲染时反转（`DSN:55-56`）。即己方卡序取索引 3、2、1、0，敌方卡序取索引 4、5、6、7。

### 4.3 RobotStaticStatus（1 Hz，快照）

唯一带身份校验的接收消息：`robot_id` 必须等于所选身份，否则整条丢弃（`PC:117-121`、`DP:724`）。

| 字段 | 号 | 类型 | 单位 | 取值与语义 |
| --- | --- | --- | --- | --- |
| `connection_state` | 1 | uint32 | 枚举 | 0 未连接，1 已连接 |
| `field_state` | 2 | uint32 | 枚举 | 0 已上场，1 未上场 |
| `alive_state` | 3 | uint32 | 枚举 | 0 未知，1 存活，2 战亡 |
| `robot_id` | 4 | uint32 | 无 | 机器人编号，见第 5 节 |
| `robot_type` | 5 | uint32 | 未定义 | 机器人类型；编号到类型的映射未定义 |
| `performance_system_shooter` | 6 | uint32 | 枚举 | 1 冷却优先，2 爆发优先 |
| `performance_system_chassis` | 7 | uint32 | 枚举 | 1 血量优先，2 功率优先 |
| `level` | 8 | uint32 | 级 | 当前等级；取值上限未定义 |
| `max_health` | 9 | uint32 | 血量点 | 最大血量 |
| `max_heat` | 10 | uint32 | 热量 | 最大热量；热量物理单位未定义 |
| `heat_cooldown_rate` | 11 | float | 热量/秒 | 每秒热量冷却速率；数值范围未定义 |
| `max_power` | 12 | uint32 | 未定义 | 最大功率（HUD 以 W 展示属界面约定，非协议单位） |
| `max_buffer_energy` | 13 | uint32 | 未定义 | 最大缓冲能量 |
| `max_chassis_energy` | 14 | uint32 | 未定义 | 最大底盘能量 |

### 4.4 RobotDynamicStatus（10 Hz，快照）

| 字段 | 号 | 类型 | 单位 | 取值与语义 |
| --- | --- | --- | --- | --- |
| `current_health` | 1 | uint32 | 血量点 | 当前血量 |
| `current_heat` | 2 | float | 热量 | 当前热量 |
| `last_projectile_fire_rate` | 3 | float | 未定义 | 上一次弹丸射速 |
| `reserved` | 4 | uint32 | 无 | 官方保留位；2027 不再表示当前底盘能量，不得用于展示 |
| `current_buffer_energy` | 5 | uint32 | 未定义 | 当前缓冲能量 |
| `current_experience` | 6 | uint32 | 经验 | 当前经验值 |
| `experience_for_upgrade` | 7 | uint32 | 经验 | 距离下次升级仍需获得的经验 |
| `total_projectiles_fired` | 8 | uint32 | 发 | 累计已发弹量 |
| `remaining_ammo` | 9 | uint32 | 发 | 剩余允许发弹量 |
| `is_out_of_combat` | 10 | bool | 无 | 是否处于脱战状态 |
| `out_of_combat_countdown` | 11 | uint32 | 未定义 | 脱战状态倒计时；单位未写出 |
| `can_remote_heal` | 12 | bool | 无 | 是否可以远程补血 |
| `can_remote_ammo` | 13 | bool | 无 | 是否可以远程补弹 |

### 4.5 RobotModuleStatus（1 Hz，快照）

字段 1–10 取值：0 离线、1 在线、2 因安装不规范被视为离线（`P27:172-173`）。全部字段参与校验（`PC:128-132`）。

| HUD 顺序 | 中文名 | 字段 | 号 |
| --- | --- | --- | --- |
| 1 | 主控 | `main_controller` | 10 |
| 2 | 电源管理 | `power_manager` | 1 |
| 3 | 图传 | `video_transmission` | 8 |
| 4 | RFID | `rfid` | 2 |
| 5 | UWB | `uwb` | 6 |
| 6 | 装甲板 | `armor` | 7 |
| 7 | 小弹丸（17 mm） | `small_shooter` | 4 |
| 8 | 大弹丸（42 mm） | `big_shooter` | 5 |
| 9 | 超级电容 | `capacitor` | 9 |
| 10 | 灯条 | `light_strip` | 3 |

HUD 模块行顺序取自 `DSN:197`。剩余字段：`modular_42mm`（号 11）仅重装有效，0 无权限、1 有权限，取值 0/1，当前 HUD 未安排展示（`P27:173`、`PC:131`）。

### 4.6 Event（触发式，流）

| 字段 | 号 | 类型 | 语义 |
| --- | --- | --- | --- |
| `event_id` | 1 | int32 | 官方事件编号 1–16；越界整条丢弃 |
| `param` | 2 | string | 格式随事件而变，多参数示例为逗号分隔的 `"1,101"` |

| event_id | 事件 | param |
| --- | --- | --- |
| 1 | 击杀 | 被击杀者 ID、击杀者 ID，逗号分隔 |
| 2 | 前哨被摧毁 | 11 为 R 前哨，111 为 B 前哨 |
| 3 | 大能量机关激活结果 | 激活灯臂数、平均环数，例如 `10,9.6` |
| 4 | 能量机关进入已激活状态 | 1 小能量机关，2 大能量机关 |
| 5 | R 前哨阵地改变控制状态 | 1 红临时、2 红完全、3 蓝临时、4 蓝完全 |
| 6 | B 前哨阵地改变控制状态 | 编码同事件 5 |
| 7 | R 基地阵地改变控制方 | 1 红完全、2 蓝临时 |
| 8 | B 基地阵地改变控制方 | 1 蓝完全、2 红临时 |
| 9 | 飞镖命中 | 命中方 1 红/2 蓝，目标 1 前哨/2 基地固定/3 随机固定/4 随机移动/5 末端移动 |
| 10 | 对方飞镖闸门开启 | 无参数 |
| 11 | 基地遭到攻击 | 无参数，5 秒内置冷却 |
| 12 | 对方前哨停转 | 无参数 |
| 13 | 对方基地护甲展开 | 无参数 |
| 14 | 重装战亡临时激活 | 参数格式未定义 |
| 15 | 装配结果 | 0 成功、1 拔出、2 超时、3 离开过久、4 重装战亡、5 四级协作超时、6 主动退出、7 未检测能量单元、8 缓冲期到期强制结束 |
| 16 | 重装成功安装模块化 42 mm 发射机构 | 参数格式未定义 |

事件 5–8 使用固定红蓝编码，不同于 GlobalUnitStatus 的己方/对方编码（`P27:147`）。事件文本的显示时长、优先级与自动消失规则未定义（`DSN:128-130`）。

### 4.7 PenaltyInfo（触发式，流）

| 字段 | 号 | 类型 | 单位 | 取值与语义 |
| --- | --- | --- | --- | --- |
| `penalty_type` | 1 | uint32 | 枚举 | 1 黄牌，2 双方黄牌，3 红牌，4 超功率，5 超热量，6 超射速 |
| `penalty_effect_sec` | 2 | uint32 | 秒 | 当前受罚效果时长 |
| `total_penalty_num` | 3 | uint32 | 次 | 当前判罚数量；统计口径（本队/本人）未定义 |

### 4.8 Buff（获得时触发，此后 1 Hz 至失去，流）

| 字段 | 号 | 类型 | 单位 | 取值与语义 |
| --- | --- | --- | --- | --- |
| `robot_id` | 1 | uint32 | 无 | 机器人 ID |
| `buff_type` | 2 | uint32 | 枚举 | 1 攻击，2 防御/易伤，3 热量冷却，4 底盘功率，5 回血，6 可兑换发弹量，7 地形跨越预备 |
| `buff_level` | 3 | int32 | 视类型 | 类型 1、2、4、5 为百分比；类型 3 为每秒冷却增量；非整数四舍五入 |
| `buff_max_time` | 4 | uint32 | 未定义 | 最大剩余时间 |
| `buff_left_time` | 5 | uint32 | 未定义 | 剩余时间 |

### 4.9 GlobalSpecialMechanism（1 Hz，快照）

| 字段 | 号 | 类型 | 语义 |
| --- | --- | --- | --- |
| `mechanism_id` | 1 | repeated uint32 | 生效机制编号，取值 1–6，按索引与时间数组一一对应 |
| `mechanism_time_sec` | 2 | repeated int32 | 各机制计时，单位秒 |

| mechanism_id | 含义 | 时间符号 |
| --- | --- | --- |
| 1 | 己方堡垒被对方激活 | 未定义 |
| 2 | 对方堡垒被己方激活 | 未定义 |
| 3 | R 前哨阵地 | 负 对方推进，正 己方推进，0 无变化 |
| 4 | B 前哨阵地 | 同上 |
| 5 | R 基地阵地 | 同上 |
| 6 | B 基地阵地 | 同上 |

两数组长度必须相等，`mechanism_id` 必须在 1–6，否则整条丢弃（`PC:133-140`、`P27:122-124`）。

### 4.10 SentryStatusSync（1 Hz，快照）

| 字段 | 号 | 类型 | 取值与语义 |
| --- | --- | --- | --- |
| `posture_id` | 1 | uint32 | 1 进攻，2 防御，3 移动 |
| `is_weakened` | 2 | bool | 是否弱化 |
| `is_powered` | 3 | bool | 是否强化 |

### 4.11 其他订阅消息速查

| Topic | 关键字段（单位/语义） |
| --- | --- |
| `GlobalLogisticsStatus` | `remaining_economy` 己方当前经济；`total_economy_obtained`（uint64）己方累计总经济；`tech_level` 重装已成功装配的最高难度；`encryption_level` 雷达解析信息波机制的加密等级；经济单位未定义 |
| `RobotRespawnStatus` | `is_pending_respawn` 是否待复活；`total_respawn_progress` 所需总读条；`current_respawn_progress` 当前读条；`can_free_respawn` 能否免费复活；`gold_cost_for_respawn` 付费复活金币；`can_pay_for_respawn` 是否允许付费复活；读条单位未定义 |
| `RobotPosition` | `x`/`y`/`z` 世界坐标（单位未定义）；`yaw` 度，正北为 0；`robot_id` 7/107 为哨兵，仅指挥手客户端生效 |
| `RobotInjuryStat` | `total_damage` 本次存活累计总伤害，及 `collision_damage`、`small_projectile_damage`（17 mm）、`large_projectile_damage`（42 mm）、`dart_splash_damage`、`module_offline_damage`、`offline_damage`、`penalty_damage`、`server_kill_damage`；`killer_id` 击杀者 ID，未检测到为 0；伤害单位未定义 |
| `RuneStatusSync` | `rune_status` 1 未激活、2 正在激活、3 已激活；`activated_arms` 已激活灯臂数；`average_rings` 平均环数（其他状态为 0） |
| `DartSelectTargetStatusSync` | `target_id` 目标 ID，校验 1–5；目标枚举未在本消息重复定义；`open` 闸门状态 0 关闭、1 开启中、2 已开启 |
| `SentryCtrlResult` | `command_id` 对应控制指令；`result_code` 0 成功，其他值为失败 |
| `RobotPerformanceSelectionSync` | `shooter` 发射机构性能体系；`chassis` 底盘性能体系；`sentry_control` 哨兵控制方式；取值编码未在本消息重复定义 |
| `TechCoreMotionStateSync` | `maximum_difficulty_level` 当前可选最高装配难度；`basic_state` 1 初始、2 运动中、3 到达位姿；`putin_state`/`move_state`/`rotate_state` 0/1；`enemy_core_status` 0 未装配、1 非四级、2 四级；`remain_time_all`/`remain_time_step` 剩余时长（单位未定义） |
| `RobotPathPlanInfo` | `intention` 1 攻击、2 防守、3 移动；`start_pos_x`/`start_pos_y` 分米；`offset_x`/`offset_y` 各 49 项、值域 −128–127；`sender_id` 发送者 ID；增量基准存在原文冲突（`P27:244-247`） |
| `MapClickInfo` | 与 `MapClickCmd` 同构：`is_send_all`、7 字节 `robot_id`、`mode`、`enemy_id`、`ascii`、`type`、`map_x`、`map_y`；坐标单位未定义 |
| `CustomByteBlock` | `data` ≤300 字节；图传 0x0310，无重传 |

## 5. 机器人身份映射

本仓库只用数值 `robot_id` 表达身份，不发送阵营字段；阵营由 `robot_id < 100`（红）/ `> 100`（蓝）体现。合法集来自 `isRobotValid`：`number = id > 100 ? id - 100 : id`，要求 `1 ≤ number ≤ 9` 且 `number != 2`（`MS:15-18`）。

| 兵种 | 红方 robot_id | 蓝方 robot_id | 可选 | 说明 |
| --- | --- | --- | --- | --- |
| 重装 | 1 | 101 | 是 | `robotOptions` 首项（`MS:101-103`） |
| 保留位 | 2 | 102 | 否 | 官方保留，`isRobotValid` 显式排除 2（`P27:40`、`P27:211`） |
| 步兵 3 号 | 3 | 103 | 是 | 三个步兵编号独立列出 |
| 步兵 4 号 | 4 | 104 | 是 | 同上 |
| 步兵 5 号 | 5 | 105 | 是 | 同上 |
| 空中系统 | 6 | 106 | 是 | 官方 ID 存在，不代表旧 AirSupport 消息仍可用（`P27:223`） |
| 哨兵 | 7 | 107 | 是 | `RobotPosition` 仅指挥手客户端生效 |
| 飞镖 | 8 | 108 | 是 | |
| 雷达 | 9 | 109 | 是 | |
| 基地 | 10 | 110 | 否 | 映射后 number 为 10，越界 |
| R/B 前哨 | 11（R） | 111（B） | 否 | 映射后 number 为 11，越界 |

- 映射来源：`MS:96-108`（`robotOptions`，蓝方 offset=100，标签与编号数组逐项对应）与 `MS:15-18`（合法性）；官方 ID 表见 `P27:206-223`。
- `robotOptions(team)` 只接受字符串 `"red"`、`"blue"`，其他值返回空列表（`MS:97`）。
- 该编号同时用于：MQTT client_id（`MS:329`）、`RobotStaticStatus.robot_id` 身份校验（`DP:724`、`PC:117-121`）、`mqtt.robot_id`（`MS:330`）。数值不会作为私有 wire 字段发送（`DPH:22`）。
- 阵营与本人兵种是本地配置事实，不来自遥测；未配置时不得猜默认身份（`DSN:57`、`NDD:55-57`）。

## 6. 校验规则摘要

`validateProtocolMessage` 在接收（正式路径）与发布前都会执行（`DP:723-729`、`DP:951`）。所有违规一律丢弃该消息并记录错误；接收不覆盖上一份有效快照，发布返回请求号 0（`PC:69-75`、`DP:715-729`、`DP:975-978`）。缺省的可选字段不参与检查，不推定为零（`PCH:22-26`）。

| 消息 | 完整校验规则（越界即丢弃） |
| --- | --- |
| 任意 | 类型必须在目录中且描述符一致；任何存在且非 repeated 的 float 字段必须有限（非 NaN/Inf） |
| `CustomControl` | `data` 长度 ≤ 60 字节 |
| `CustomByteBlock` | `data` 长度 ≤ 300 字节 |
| `KeyboardMouseControl` | `keyboard_value` ∈ [0, 65535] |
| `GameStatus` | `current_round` ≥ 1；`current_stage` ∈ [0, 5]；`current_stage` 存在时：等于 5 则 `game_result` ∈ [0, 2]、`end_reason` ∈ [1, 7]，否则 `game_result==255`、`end_reason==255` |
| `RobotStaticStatus` | `connection_state`、`field_state` ∈ [0, 1]；`alive_state` ∈ [0, 2]；`performance_system_shooter`、`performance_system_chassis` ∈ [1, 2]；`robot_id` 必须等于所选身份（所选身份非零时） |
| `Event` | `event_id` ∈ [1, 16] |
| `RobotModuleStatus` | 字段 1–10 ∈ [0, 2]；字段 11（`modular_42mm`）∈ [0, 1] |
| `GlobalSpecialMechanism` | `mechanism_id` 与 `mechanism_time_sec` 长度相等；每个 `mechanism_id` ∈ [1, 6] |
| `GlobalUnitStatus` | `robot_health` 长度为 0 或 8；`base_status`、`enemy_base_status` ∈ [0, 2]；`base_shield`、`enemy_base_shield` ∈ [1, 2]；`outpost_R_status`、`outpost_B_status` ∈ [1, 4] |
| `RobotPathPlanInfo` | `offset_x`、`offset_y` 长度各为 49；每个增量 ∈ [−128, 127]；`intention` ∈ [1, 3] |
| `MapClickCmd` / `MapClickInfo` | `robot_id` 缺省或长度恰为 7；`is_send_all` ∈ [0, 2]；`mode` ∈ [1, 4]；`type` ∈ [1, 2]；`mode==4` 且 `ascii` 存在时，`ascii` 必须落在 `C`–`L`、`N`–`O`、`Q`–`Z` |
| `AssemblyCommand` | `operation` ∈ [0, 2] |
| `RobotPerformanceSelectionCommand` | `shooter`、`chassis` ∈ [1, 2]；`sentry_control` ∈ [0, 1] |
| `RuneActivateCommand` | `activate` 必须等于 1 |
| `DartCommand` / `DartSelectTargetStatusSync` | `target_id` ∈ [1, 5]；后者另需 `open` ∈ [0, 2] |
| `CommonCommand` | `cmd_type` ∈ [1, 6]；`cmd_type==1` 且 `param` 存在时 `param % 10 == 0` |
| `SentryCtrlCommand` | `command_id` ∈ [0, 12] 且不得等于 2 |
| `PenaltyInfo` | `penalty_type` ∈ [1, 6] |
| `Buff` | `buff_type` ∈ [1, 7] |
| `RuneStatusSync` | `rune_status` ∈ [1, 3] |
| `SentryStatusSync` | `posture_id` ∈ [1, 3] |

补充：这条校验只是传输边界，不替代比赛阶段、金币、复活资格等业务判定（`PCH:22-26`、`MOD:31-33`）。

## 7. 对 MFC/Win32 实现的建议

### 7.1 需要实现的 MQTT 3.1.1 报文

| 报文 | 类型值 | 方向 | 必要性 | 实现要点 |
| --- | --- | --- | --- | --- |
| CONNECT | 1 | 终端→Broker | 必须 | 见 1.3；每次重连新建 TCP 会话 |
| CONNACK | 2 | Broker→终端 | 必须 | 返回码 0 才继续；clean session 下 session present 应为 0 |
| SUBSCRIBE | 8 | 终端→Broker | 必须 | 22 个精确 topic，请求 QoS 1，packet id 非零递增 |
| SUBACK | 9 | Broker→终端 | 必须 | 每个 filter 一个返回码；出现 0x80 视为订阅失败并重连 |
| PUBLISH | 3 | 双向 | 必须 | QoS0 无 packet id；QoS1 带 packet id；`retain=0` |
| PUBACK | 4 | 双向 | 必须 | QoS1 发布确认；收到仅代表 Broker 收到，不是机器人执行 |
| PINGREQ | 12 | 终端→Broker | 必须 | 空闲 10 秒发送；对应 PINGRESP 超时判链路失效 |
| PINGRESP | 13 | Broker→终端 | 必须 | 收到即链路存活；建议 1.5×keepalive 无响应即重连（工程选择，官方未规定） |
| DISCONNECT | 14 | 终端→Broker | 建议 | 正常停止时尽力发送，不等待、不阻塞 UI |

不需要实现：AUTH、UNSUBSCRIBE/UNSUBACK、PUBREC/PUBREL/PUBCOMP（不使用 QoS 2）、Will。

编码细节：

- 固定头首字节 = 报文类型 << 4 | 标志位；PUBLISH 标志位用于 DUP/QoS/RETAIN，其余报文标志位按 3.1.1 固定。
- Remaining Length 为 1–4 字节变长整数；topic 为 UTF-8 字符串（2 字节长度前缀）。
- SUBSCRIBE 的 payload 可携带 1 个或多个 filter；参考实现为每个 topic 单独发一次 SUBSCRIBE（`DP:666-668`），两种方式等价，按 packet id 匹配 SUBACK。
- PUBLISH 的 QoS 由本次请求决定：`KeyboardMouseControl`、`CustomControl` 用 QoS 0；其余 7 个用 QoS 1（`PC:38`、`DP:481`）。
- QoS1 packet id 取值 1–65535，非零，未被在途请求占用；PUBACK 返回后即可复用。
- 不做跨重连重传：clean session 下无会话状态，重发会重复执行（`DP:550-552`、`DP:217-222`）。
- 订阅同样只请求 QoS 1，实际下行 QoS 取发布 QoS 与订阅 QoS 的较小值。

### 7.2 并发模型建议

- 线程划分：UI 线程（MFC 主线程，只读快照与渲染）+ 网络线程（socket、MQTT 状态机、protobuf 解析、校验、发布队列、计时器）+ 可选的输入/串口线程（采集与节拍）。
- 网络线程独占 socket 与全部 MQTT 状态；UI 线程不得直接读写 socket 或 protobuf 对象。
- 数据交接：互斥量保护“每 topic 最新快照 + 接收时刻”，配合一次 `PostMessage` 合并通知（对齐 `has_notification` 机制，`DP:591-603`）；流消息放有界队列（128 条），由 UI 线程批量取走（`DP:936-938`、`DP:1066-1072`）。
- 发布：UI 侧只编码 protobuf 并入有界队列（32 项/64 KiB，`DP:960-962`），网络线程负责限频、QoS、TTL 与确认；结果用自定义消息回传请求号，禁止 UI 等待网络。
- 定时：75 Hz 与 TTL 用高分辨率 waitable timer，例如 `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, ...)`（对齐 `src/platform/deadline_timer.cpp:23`）；不要用 `WM_TIMER`/`SetTimer`（约 15.6 ms 粒度）。若目标系统不支持高分辨率计时器，再退回 `timeBeginPeriod(1)`。
- 停机顺序：停止采集与节拍 → 关闭发布入口 → 尽力发 DISCONNECT → `shutdown`/`closesocket` → join 网络线程 → 释放 protobuf 与句柄；顺序反了会重现 Qt 适配器规避的“DISCONNECT 同步等 30 秒”问题（`DP:28-30`、`DP:532-548`）。
- 阻塞策略：connect 与 SUBSCRIBE 用 5000 ms 截止时间；socket 用非阻塞 + `select`/`WSAEventSelect` 或 overlapped I/O；任何路径都不得阻塞 UI。
- 重连退避 1 s → 2 s → … → 30 s，`ready` 后重置（`DP:644-645`）；重连必须同时清空快照，避免 UI 继续显示旧状态（`DP:633-643`）。
- 计数与诊断：记录收发条数、重连次数、限频/过期/失败计数，便于现场排查（`DP:640-642`、`DP:492-495`）。

### 7.3 protobuf 生成方式

- 继续使用 `proto/client_to_server.proto`、`proto/server_to_client.proto`，不要手写或改写字段号、类型、`packed`（`docs/CODE_STYLE.md §7.2`）。
- 生成工具固定 `protoc 3.20.3`，运行库固定同版本；二者版本必须一致（`P27:257`）。`proto3 optional` 需要 protoc ≥ 3.15，3.20.3 满足（`P27:53`）。
- 生成命令示例：`protoc --cpp_out=<生成目录> --proto_path=proto proto/client_to_server.proto proto/server_to_client.proto`；生成文件只进构建目录（`docs/CODE_STYLE.md §7.1`）。
- package 只决定 C++ 命名空间（`rm_client_to_server`、`rm_server_to_client`），不参与 topic 名称（`docs/CODE_STYLE.md §7.1`、`P27:52`）。
- 必须使用完整运行库（非 lite）：本仓库的 topic 目录与校验依赖 descriptor/reflection（`PC:3`、`PC:15-31`、`PC:69-77`）；若 MFC 侧改为逐字段手写校验，可退化为 lite，但要自行维护 22 个 topic 的规则表。
- MSVC 工程中，protobuf 运行库与生成代码必须使用同一 C++ 运行库设置（`/MD` 或 `/MT` 一致）；用 DLL 形式时定义 `PROTOBUF_USE_DLLS`。
- 接收时用 `ParseFromArray`/`ParseFromString` 并检查返回值；不得用“解析成功”推断协议版本兼容（`P27:23-24`）。
- proto3 语义：用 `has_xxx()` 区分“未发送”和“发送了 0/false”（`P27:57`）；未知字段由 protobuf 保留，不要清空后重发。
- 序列化体积：发布前检查 `ByteSizeLong() <= 65536`；接收负载上限 1 MiB（`DP:947`、`DP:131`）。

### 7.4 重写验收清单

- 连接：默认 `192.168.12.1:3333`、源 IPv4 绑定、CONNECT 参数、10 s keepalive、clean session。
- 订阅：22 个 topic 全部 QoS 1，全部 SUBACK 后进入 ready；不订阅雷达两型。
- 发布：9 个 topic 的 QoS 与最小间隔正确；`CustomControl` ≤60 字节且名义 75 Hz；`MapClickCmd` 3 s。
- 接收：retained 拒绝、1 MiB 上限、解析失败保留旧快照、身份校验生效。
- 异常：5 s 超时、退避重连、断线清空快照、无离线缓存与无重放。
- 时间：TTL 100 ms 默认、过期即丢；接收时刻用单调时钟。

## 8. 未定义与待确认清单

| 项目 | 现状 | 处理 |
| --- | --- | --- |
| client_id 字符串形式 | 官方只要求“机器人对应 ID 编号”，未规定编码；十进制文本是本仓库选择 | 实机确认前保持不变，不要加前缀（`P27:251-252`、`MOD:13-14`） |
| `robot_bullets` 长度与顺序 | 官方未明确，不能从 `robot_health` 推导 | 不用于 HUD 计算（`P27:120`） |
| 血量、伤害、经济数值单位与上限 | proto 只给 uint32，未给单位与上限 | 只按比例展示，不展示物理单位换算 |
| `Buff.buff_max_time` / `buff_left_time` 单位 | 未写出 | 标注未知，不按秒走秒（`NDD:80`） |
| `out_of_combat_countdown` 单位 | 未写出 | 同上 |
| `last_projectile_fire_rate`、`heat_cooldown_rate`、`max_power`、`max_buffer_energy`、`max_chassis_energy` 单位 | 未写出 | 界面单位不当作协议事实（`DSN:192`） |
| `RobotPosition` 坐标单位 | 未写出 | 仅原样显示，不做单位换算 |
| `RobotInjuryStat` 伤害单位 | 未写出 | 仅作分类比较 |
| `Event` 14/16 的 `param` 格式 | 文档未定义 | 保留原始字符串，不解析 |
| `Event` 显示时长与优先级 | 未定义 | 不得把演示文字当协议事实（`DSN:128-130`） |
| `RadarInfoToClient` 外层布局 | 原文冲突，未接入 | 维持不订阅（`P27:225-239`） |
| `RobotPathPlanInfo` 增量基准 | 相对起始点 / 相对上一点冲突 | 只用原始字段，不做坐标还原（`P27:244-247`） |
| 数据新鲜度阈值 | 本仓库未定义毫秒级超时 | 由业务层配置，不写死（`NDD:97`） |
| QoS 2 | 官方允许最高 QoS 1，附录示例 QoS 2 不适用于比赛 | 不实现 QoS 2（`P27:60-62`） |
