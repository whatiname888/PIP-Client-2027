#include "app/match_state.h"

#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "common/clock.h"
#include "protocol/protocol_catalog.h"

namespace pip {
namespace {

using google::protobuf::FieldDescriptor;
using google::protobuf::Message;
using google::protobuf::Reflection;

/** MatchSnapshot 当前接入的五类官方快照消息；其余 topic 在业务层没有字段映射。 */
bool IsSupportedTopic(const std::string& topic) {
    return topic == "GameStatus" || topic == "GlobalUnitStatus" ||
           topic == "RobotStaticStatus" || topic == "RobotDynamicStatus" ||
           topic == "PenaltyInfo";
}

const FieldDescriptor* FindField(const Message& message, const char* name) {
    const google::protobuf::Descriptor* descriptor = message.GetDescriptor();
    return descriptor == nullptr ? nullptr : descriptor->FindFieldByName(name);
}

/*
 * 下列读取函数只用于已通过 ValidateMessage 的官方生成消息：字段存在性和类型已经由
 * 协议目录保证。缺省的可选字段按 proto3 默认值读成 0/false，与官方服务器发送完整
 * 快照的约定一致；快照的 has_* 只表示“收到过该 topic”，不逐个字段记录存在性。
 */
std::uint32_t ReadU32(const Message& message, const char* name) {
    const FieldDescriptor* field = FindField(message, name);
    if (field == nullptr || field->is_repeated()) {
        return 0;
    }
    return message.GetReflection()->GetUInt32(message, field);
}

std::int32_t ReadI32(const Message& message, const char* name) {
    const FieldDescriptor* field = FindField(message, name);
    if (field == nullptr || field->is_repeated()) {
        return 0;
    }
    return message.GetReflection()->GetInt32(message, field);
}

float ReadFloat(const Message& message, const char* name) {
    const FieldDescriptor* field = FindField(message, name);
    if (field == nullptr || field->is_repeated()) {
        return 0.0F;
    }
    return message.GetReflection()->GetFloat(message, field);
}

bool ReadBool(const Message& message, const char* name) {
    const FieldDescriptor* field = FindField(message, name);
    if (field == nullptr || field->is_repeated()) {
        return false;
    }
    return message.GetReflection()->GetBool(message, field);
}

std::uint32_t ReadRepeatedU32(const Message& message, const char* name, int index) {
    const FieldDescriptor* field = FindField(message, name);
    if (field == nullptr || !field->is_repeated()) {
        return 0;
    }
    return message.GetReflection()->GetRepeatedUInt32(message, field, index);
}

/**
 * 当前身份是否落在 robot_health 的己方 1/3/4/7 槽位中。
 *
 * 血量数组只包含双方的 1/3/4/7 号；5/6/8/9 号身份没有对应卡片。返回的索引是
 * 己方槽位 0–3，对方槽位固定为 4–7，不随后续排序改变。
 */
bool OwnCardIndex(std::uint32_t robot_id, std::size_t* index) {
    if (index == nullptr) {
        return false;
    }
    const std::uint32_t number = robot_id > 100 ? robot_id - 100 : robot_id;
    switch (number) {
        case 1:
            *index = 0;
            return true;
        case 3:
            *index = 1;
            return true;
        case 4:
            *index = 2;
            return true;
        case 7:
            *index = 3;
            return true;
        default:
            return false;
    }
}

/**
 * RobotStaticStatus 的身份校验。
 *
 * robot_id 是当前会话的本地选择；官方消息未携带 robot_id 时无法判定不一致，保留消息，
 * 由上层决定是否展示。身份非零且字段存在时必须完全相等，否则整条丢弃。
 */
bool MatchesSelectedIdentity(const Message& message, std::uint32_t robot_id) {
    if (robot_id == 0) {
        return true;
    }
    const FieldDescriptor* field = FindField(message, "robot_id");
    if (field == nullptr) {
        return true;
    }
    const Reflection* reflection = message.GetReflection();
    if (!reflection->HasField(message, field)) {
        return true;
    }
    return reflection->GetUInt32(message, field) == robot_id;
}

}  // namespace

RobotCard MatchSnapshot::Card(std::size_t index) const {
    RobotCard card;
    if (index >= robot_health.size()) {
        return card;
    }

    // 最大血量只可能来自当前身份对应的 RobotStaticStatus；即使尚未收到 GlobalUnitStatus，
    // 该字段也属于当前机器人，但 known 仍只表示血量数组是否已到达。
    std::size_t own_index = 0;
    if (has_static_status && OwnCardIndex(robot_id, &own_index) && own_index == index) {
        card.max_health = max_health;
    }

    if (!has_global_units) {
        return card;
    }
    card.known = true;
    card.health = robot_health[index];
    return card;
}

bool ApplyOfficialMessage(const std::string& topic, const google::protobuf::Message& message,
                          std::uint32_t robot_id, MatchSnapshot* snapshot) {
    if (snapshot == nullptr) {
        return false;
    }
    const google::protobuf::Descriptor* descriptor = message.GetDescriptor();
    if (descriptor == nullptr || descriptor->name() != topic) {
        // topic 与消息类型不一致时不能猜测映射；未知 topic 静默拒绝，不视为链路错误。
        return false;
    }
    if (!IsSupportedTopic(topic)) {
        return false;
    }

    // 传输边界校验与协议目录保持一致；失败不覆盖上一份有效快照。
    std::string validation_error;
    if (!ValidateMessage(message, robot_id, &validation_error)) {
        return false;
    }

    // 官方规定 robot_health 要么缺省，要么恰好 8 项；快照层要求 8 项才写入血量卡，
    // 否则整条 GlobalUnitStatus 丢弃，避免用不完整数组错位映射敌我机器人。
    if (topic == "GlobalUnitStatus") {
        const FieldDescriptor* health = FindField(message, "robot_health");
        if (health == nullptr || !health->is_repeated()) {
            return false;
        }
        if (message.GetReflection()->FieldSize(message, health) != 8) {
            return false;
        }
    }

    const std::int64_t now = MonotonicMillis();
    // robot_id 是本地选择而不是 wire 字段；校验通过后同步进快照，供 Card 定位己方槽位。
    snapshot->robot_id = robot_id;

    if (topic == "GameStatus") {
        snapshot->has_game_status = true;
        snapshot->current_round = ReadU32(message, "current_round");
        snapshot->total_rounds = ReadU32(message, "total_rounds");
        snapshot->red_score = ReadU32(message, "red_score");
        snapshot->blue_score = ReadU32(message, "blue_score");
        snapshot->current_stage = ReadU32(message, "current_stage");
        snapshot->stage_countdown_sec = ReadI32(message, "stage_countdown_sec");
        snapshot->stage_elapsed_sec = ReadI32(message, "stage_elapsed_sec");
        snapshot->is_paused = ReadBool(message, "is_paused");
        snapshot->game_status_ms = now;
    } else if (topic == "GlobalUnitStatus") {
        // 上面的长度检查已保证 8 项；索引 0–3 为己方 1/3/4/7，4–7 为对方同序。
        snapshot->has_global_units = true;
        snapshot->base_health = ReadU32(message, "base_health");
        snapshot->base_status = ReadU32(message, "base_status");
        snapshot->base_shield = ReadU32(message, "base_shield");
        snapshot->enemy_base_health = ReadU32(message, "enemy_base_health");
        snapshot->outpost_r_health = ReadU32(message, "outpost_R_health");
        snapshot->outpost_b_health = ReadU32(message, "outpost_B_health");
        for (std::size_t index = 0; index < snapshot->robot_health.size(); ++index) {
            snapshot->robot_health[index] =
                ReadRepeatedU32(message, "robot_health", static_cast<int>(index));
        }
        snapshot->total_damage_ally = ReadU32(message, "total_damage_ally");
        snapshot->total_damage_enemy = ReadU32(message, "total_damage_enemy");
        snapshot->total_cp_ally = ReadU32(message, "total_CP_ally");
        snapshot->total_cp_enemy = ReadU32(message, "total_CP_enemy");
        snapshot->global_units_ms = now;
    } else if (topic == "RobotStaticStatus") {
        // 身份不一致的整条消息在上面的 ValidateMessage 或这里被拒绝；不能把其他机器人的
        // 上限写进当前身份的快照。
        if (!MatchesSelectedIdentity(message, robot_id)) {
            return false;
        }
        snapshot->has_static_status = true;
        snapshot->alive_state = ReadU32(message, "alive_state");
        snapshot->level = ReadU32(message, "level");
        snapshot->max_health = ReadU32(message, "max_health");
        snapshot->max_heat = ReadU32(message, "max_heat");
        snapshot->heat_cooldown_rate = ReadFloat(message, "heat_cooldown_rate");
        snapshot->max_power = ReadU32(message, "max_power");
        snapshot->static_status_ms = now;
    } else if (topic == "RobotDynamicStatus") {
        snapshot->has_dynamic_status = true;
        snapshot->current_health = ReadU32(message, "current_health");
        snapshot->current_heat = ReadFloat(message, "current_heat");
        snapshot->remaining_ammo = ReadU32(message, "remaining_ammo");
        snapshot->total_projectiles_fired = ReadU32(message, "total_projectiles_fired");
        snapshot->is_out_of_combat = ReadBool(message, "is_out_of_combat");
        snapshot->dynamic_status_ms = now;
    } else if (topic == "PenaltyInfo") {
        snapshot->penalty.known = true;
        snapshot->penalty.type = ReadU32(message, "penalty_type");
        snapshot->penalty.effect_sec = ReadU32(message, "penalty_effect_sec");
        snapshot->penalty.total = ReadU32(message, "total_penalty_num");
        snapshot->penalty_ms = now;
    }

    snapshot->now_ms = now;
    return true;
}

void ResetSnapshot(MatchSnapshot* snapshot) {
    if (snapshot == nullptr) {
        return;
    }

    // 业务快照与连接状态必须分离：断线时清空的是比赛字段，界面仍需显示当前连接/图传/
    // 串口状态和本地身份选择，否则用户看不到断线原因和重连目标。
    const bool mqtt_connected = snapshot->mqtt_connected;
    const std::string connection_state = snapshot->connection_state;
    const std::string connection_error = snapshot->connection_error;
    const std::string video_state = snapshot->video_state;
    const std::string serial_state = snapshot->serial_state;
    const bool input_enabled = snapshot->input_enabled;
    const std::uint32_t robot_id = snapshot->robot_id;

    MatchSnapshot fresh;
    fresh.mqtt_connected = mqtt_connected;
    fresh.connection_state = connection_state;
    fresh.connection_error = connection_error;
    fresh.video_state = video_state;
    fresh.serial_state = serial_state;
    fresh.input_enabled = input_enabled;
    fresh.robot_id = robot_id;
    *snapshot = std::move(fresh);
}

}  // namespace pip
