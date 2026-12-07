#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <google/protobuf/message.h>

namespace pip {

/** 页面标识；MFC 主框架据此切换子窗口。 */
enum class Page { kWelcome, kArena };

/** 单个机器人血量卡的数据来源与有效性。 */
struct RobotCard {
    bool known = false;        ///< 是否收到过该机器人的血量字段。
    std::uint32_t health = 0;  ///< 当前血量，单位 HP。
    std::uint32_t max_health = 0;  ///< 最大血量；仅 RobotStaticStatus 所属机器人可得。
};

/** 判罚信息；只在收到 PenaltyInfo 时有效。 */
struct PenaltyView {
    bool known = false;
    std::uint32_t type = 0;         ///< 1 黄牌、2 双方黄牌、3 红牌、4 超功率、5 超热量、6 超射速。
    std::uint32_t effect_sec = 0;   ///< 当前受罚剩余时长，秒。
    std::uint32_t total = 0;        ///< 当前判罚数量。
};

/**
 * 比赛状态快照。
 *
 * 只保存已校验的官方字段与本地接收时刻；未接入或未收到的字段保持 known=false，
 * 界面不得用 0 值冒充真实数据。快照只在 UI 线程读写。
 */
struct MatchSnapshot {
    // 连接与元信息
    bool mqtt_connected = false;
    std::string connection_state;  ///< offline/connecting/ready/reconnecting/error。
    std::string connection_error;
    std::string video_state;       ///< 图传占位文字（未开始/等待首帧/接收中）。
    std::string serial_state;      ///< 串口状态文字。
    bool input_enabled = false;    ///< 键鼠输出开关（本场）。
    std::uint32_t robot_id = 0;    ///< 当前选择的机器人身份。

    // GameStatus（5 Hz）
    bool has_game_status = false;
    std::uint32_t current_round = 0;
    std::uint32_t total_rounds = 0;
    std::uint32_t red_score = 0;
    std::uint32_t blue_score = 0;
    std::uint32_t current_stage = 0;  ///< 0 未开始 … 5 结算中。
    int stage_countdown_sec = 0;
    int stage_elapsed_sec = 0;
    bool is_paused = false;
    std::int64_t game_status_ms = 0;

    // GlobalUnitStatus（1 Hz）
    bool has_global_units = false;
    std::uint32_t base_health = 0;
    std::uint32_t base_status = 0;
    std::uint32_t base_shield = 0;
    std::uint32_t enemy_base_health = 0;
    std::uint32_t outpost_r_health = 0;
    std::uint32_t outpost_b_health = 0;
    std::array<std::uint32_t, 8> robot_health{};  ///< 己方 1/3/4/7，再对方 1/3/4/7。
    std::uint32_t total_damage_ally = 0;
    std::uint32_t total_damage_enemy = 0;
    std::uint32_t total_cp_ally = 0;
    std::uint32_t total_cp_enemy = 0;
    std::int64_t global_units_ms = 0;

    // RobotStaticStatus（1 Hz）
    bool has_static_status = false;
    std::uint32_t alive_state = 0;   ///< 0 未知、1 存活、2 战亡。
    std::uint32_t level = 0;
    std::uint32_t max_health = 0;
    std::uint32_t max_heat = 0;
    float heat_cooldown_rate = 0.0F;
    std::uint32_t max_power = 0;
    std::int64_t static_status_ms = 0;

    // RobotDynamicStatus（10 Hz）
    bool has_dynamic_status = false;
    std::uint32_t current_health = 0;
    float current_heat = 0.0F;
    std::uint32_t remaining_ammo = 0;
    std::uint32_t total_projectiles_fired = 0;
    bool is_out_of_combat = false;
    std::int64_t dynamic_status_ms = 0;

    // PenaltyInfo / Buff
    PenaltyView penalty;
    std::int64_t penalty_ms = 0;

    /** 己方 1/3/4/7 号血量卡；对方顺序相同，索引 4–7。 */
    RobotCard Card(std::size_t index) const;

    /** 本机单调毫秒，用于界面显示数据新鲜度；0 表示从未收到。 */
    std::int64_t now_ms = 0;
};

/**
 * 把一条已解析的官方消息合并进快照。
 *
 * @param robot_id 当前选择的机器人身份，用于 RobotStaticStatus 身份校验后的展示。
 * @return 消息被接受并改变了快照返回 true；未知 topic 或字段非法返回 false。
 */
bool ApplyOfficialMessage(const std::string& topic, const google::protobuf::Message& message,
                          std::uint32_t robot_id, MatchSnapshot* snapshot);

/** 清空全部业务快照（断线或停止会话），保留连接状态与本地配置。 */
void ResetSnapshot(MatchSnapshot* snapshot);

}  // namespace pip
