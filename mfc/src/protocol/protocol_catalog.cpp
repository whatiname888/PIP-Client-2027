#include "protocol/protocol_catalog.h"

#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "client_to_server.pb.h"
#include "server_to_client.pb.h"

namespace pip {
namespace {

/** 单条发送消息的工程上限；与 Qt 版 SerializeMessage 前的检查和发布队列预算一致。 */
constexpr std::uint64_t kMaximumSerializedBytes = 64U * 1024U;

/**
 * 事件/流消息集合；与 Qt 版 protocol_catalog.cpp 的 streams 完全一致。
 *
 * 该标记只影响上层是否把消息放入逐条事件队列，不改变订阅、QoS 或字段校验；
 * 快照类消息仍由 MatchSnapshot 只保留最新一份。
 */
bool IsStreamTopic(const std::string& topic) {
    return topic == "Event" || topic == "PenaltyInfo" || topic == "CustomByteBlock" ||
           topic == "Buff" || topic == "MapClickInfo" || topic == "SentryCtrlResult";
}

/**
 * 从生成描述符构建规则表。
 *
 * 只遍历 server_to_client.proto 与 client_to_server.proto 的顶层消息，topic 精确等于
 * protobuf 消息名；雷达外层和辅助结构没有唯一确定的独立 topic，因此整类跳过。
 * 表在进程生命周期内只读，首次调用由 C++ 静态局部变量初始化保证线程安全。
 */
const std::map<std::string, ProtocolRule>& Rules() {
    static const std::map<std::string, ProtocolRule> rules = [] {
        std::map<std::string, ProtocolRule> table;
        const auto add_file = [&table](const google::protobuf::FileDescriptor* file,
                                       bool outgoing) {
            if (file == nullptr) {
                return;
            }
            for (int index = 0; index < file->message_type_count(); ++index) {
                const google::protobuf::Descriptor* descriptor = file->message_type(index);
                const std::string topic = descriptor->name();
                if (topic == "RadarInfoToClient" || topic == "RadarSingleRobotInfo") {
                    continue;
                }
                ProtocolRule rule;
                rule.topic = topic;
                rule.outgoing = outgoing;
                // 官方允许的最高 QoS 为 1；实时键鼠与控制链路在发送侧降为 0。
                rule.qos = 1;
                rule.minimum_interval_us = 0;
                rule.is_stream = IsStreamTopic(topic);
                rule.prototype =
                    google::protobuf::MessageFactory::generated_factory()->GetPrototype(descriptor);
                if (outgoing) {
                    const bool is_realtime =
                        topic == "KeyboardMouseControl" || topic == "CustomControl";
                    rule.qos = is_realtime ? 0 : 1;
                    // ceil(1e6 / 75) = 13334 us；地图点击由协议规定至少 0.5 s；
                    // 其余触发式指令按 10 Hz 上限使用 100000 us。限频只延后发送，
                    // 不允许在延迟后突发补帧。
                    rule.minimum_interval_us =
                        is_realtime ? 13334 : (topic == "MapClickCmd" ? 500000 : 100000);
                }
                table.emplace(topic, std::move(rule));
            }
        };
        add_file(rm_server_to_client::GameStatus::descriptor()->file(), false);
        add_file(rm_client_to_server::KeyboardMouseControl::descriptor()->file(), true);
        return table;
    }();
    return rules;
}

std::string Number(std::uint64_t value) { return std::to_string(value); }

std::string SignedNumber(std::int64_t value) { return std::to_string(value); }

/**
 * 官方字段校验器。
 *
 * 所有检查都基于反射，字段名直接取自 .proto；缺省的可选字段不参与检查，不推定为零。
 * 一旦失败就把首个可读原因写入 error，调用方应整条丢弃消息，不能用部分字段覆盖快照。
 */
class Validator final {
   public:
    Validator(const google::protobuf::Message& message, std::string* error)
        : message_(message),
          descriptor_(message.GetDescriptor()),
          reflection_(message.GetReflection()),
          error_(error) {}

    bool Run(std::uint32_t expected_robot_id) {
        const std::string& name = descriptor_->name();
        if (name == "CustomControl" || name == "CustomByteBlock") {
            if (!CheckStringLength("data", name == "CustomControl" ? 60U : 300U)) {
                return false;
            }
        } else if (name == "KeyboardMouseControl") {
            if (!CheckU32("keyboard_value", 0, 65535)) {
                return false;
            }
        } else if (name == "GameStatus") {
            if (!CheckU32("current_round", 1, std::numeric_limits<std::uint32_t>::max()) ||
                !CheckU32("current_stage", 0, 5)) {
                return false;
            }
            const google::protobuf::FieldDescriptor* stage =
                descriptor_->FindFieldByName("current_stage");
            if (stage == nullptr) {
                return InternalField("current_stage");
            }
            if (reflection_->HasField(message_, stage)) {
                const bool is_settlement = reflection_->GetUInt32(message_, stage) == 5;
                if (!CheckU32("game_result", is_settlement ? 0U : 255U,
                              is_settlement ? 2U : 255U) ||
                    !CheckU32("end_reason", is_settlement ? 1U : 255U,
                              is_settlement ? 7U : 255U)) {
                    return false;
                }
            }
        } else if (name == "RobotStaticStatus") {
            if (!CheckU32("connection_state", 0, 1) || !CheckU32("field_state", 0, 1) ||
                !CheckU32("alive_state", 0, 2) ||
                !CheckU32("performance_system_shooter", 1, 2) ||
                !CheckU32("performance_system_chassis", 1, 2)) {
                return false;
            }
            const google::protobuf::FieldDescriptor* field =
                descriptor_->FindFieldByName("robot_id");
            if (field == nullptr) {
                return InternalField("robot_id");
            }
            if (expected_robot_id != 0 && reflection_->HasField(message_, field)) {
                const std::uint32_t actual = reflection_->GetUInt32(message_, field);
                if (actual != expected_robot_id) {
                    return Fail("robot_id=" + Number(actual) + " 与当前选择的身份 " +
                                Number(expected_robot_id) + " 不一致，整条消息丢弃");
                }
            }
        } else if (name == "Event") {
            if (!CheckI32("event_id", 1, 16)) {
                return false;
            }
        } else if (name == "RobotModuleStatus") {
            // 字段 1–10 的值域为 0–2；字段 11 modular_42mm 只有 0/1。
            for (int index = 0; index < descriptor_->field_count(); ++index) {
                const google::protobuf::FieldDescriptor* field = descriptor_->field(index);
                if (field->is_repeated() ||
                    field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_UINT32) {
                    continue;
                }
                const std::uint32_t high = field->number() == 11 ? 1U : 2U;
                if (!CheckU32(field->name().c_str(), 0, high)) {
                    return false;
                }
            }
        } else if (name == "GlobalSpecialMechanism") {
            if (!CheckSameRepeatedSize("mechanism_id", "mechanism_time_sec") ||
                !CheckRepeatedU32Range("mechanism_id", 1, 6)) {
                return false;
            }
        } else if (name == "GlobalUnitStatus") {
            const google::protobuf::FieldDescriptor* health =
                descriptor_->FindFieldByName("robot_health");
            if (health == nullptr || !health->is_repeated()) {
                return InternalField("robot_health");
            }
            const int count = reflection_->FieldSize(message_, health);
            if (count != 0 && count != 8) {
                return Fail("robot_health 长度必须为 0 或 8（实际 " +
                            Number(static_cast<std::uint64_t>(count)) + "）");
            }
            if (!CheckU32("base_status", 0, 2) || !CheckU32("enemy_base_status", 0, 2) ||
                !CheckU32("base_shield", 1, 2) || !CheckU32("enemy_base_shield", 1, 2) ||
                !CheckU32("outpost_R_status", 1, 4) || !CheckU32("outpost_B_status", 1, 4)) {
                return false;
            }
        } else if (name == "RobotPathPlanInfo") {
            if (!CheckRepeatedSize("offset_x", 49) ||
                !CheckRepeatedI32Range("offset_x", -128, 127) ||
                !CheckRepeatedSize("offset_y", 49) ||
                !CheckRepeatedI32Range("offset_y", -128, 127) ||
                !CheckU32("intention", 1, 3)) {
                return false;
            }
        } else if (name == "MapClickCmd" || name == "MapClickInfo") {
            const google::protobuf::FieldDescriptor* robot_id =
                descriptor_->FindFieldByName("robot_id");
            if (robot_id == nullptr) {
                return InternalField("robot_id");
            }
            if (reflection_->HasField(message_, robot_id) &&
                reflection_->GetString(message_, robot_id).size() != 7) {
                return Fail("robot_id 长度必须恰为 7 字节（实际 " +
                            Number(reflection_->GetString(message_, robot_id).size()) + "）");
            }
            if (!CheckU32("is_send_all", 0, 2) || !CheckU32("mode", 1, 4) ||
                !CheckU32("type", 1, 2)) {
                return false;
            }
            const google::protobuf::FieldDescriptor* mode = descriptor_->FindFieldByName("mode");
            const google::protobuf::FieldDescriptor* ascii = descriptor_->FindFieldByName("ascii");
            if (mode == nullptr || ascii == nullptr) {
                return InternalField(mode == nullptr ? "mode" : "ascii");
            }
            if (reflection_->HasField(message_, mode) &&
                reflection_->GetUInt32(message_, mode) == 4 &&
                reflection_->HasField(message_, ascii)) {
                const std::uint32_t value = reflection_->GetUInt32(message_, ascii);
                const bool is_allowed = (value >= 'C' && value <= 'L') ||
                                        (value >= 'N' && value <= 'O') ||
                                        (value >= 'Q' && value <= 'Z');
                if (!is_allowed) {
                    return Fail("ascii=" + Number(value) +
                                " 不合法；mode=4 时只允许 C–L、N–O、Q–Z");
                }
            }
        } else if (name == "AssemblyCommand") {
            if (!CheckU32("operation", 0, 2)) {
                return false;
            }
        } else if (name == "RobotPerformanceSelectionCommand") {
            if (!CheckU32("shooter", 1, 2) || !CheckU32("chassis", 1, 2) ||
                !CheckU32("sentry_control", 0, 1)) {
                return false;
            }
        } else if (name == "RuneActivateCommand") {
            if (!CheckU32("activate", 1, 1)) {
                return false;
            }
        } else if (name == "DartCommand") {
            if (!CheckU32("target_id", 1, 5)) {
                return false;
            }
        } else if (name == "DartSelectTargetStatusSync") {
            if (!CheckU32("target_id", 1, 5) || !CheckU32("open", 0, 2)) {
                return false;
            }
        } else if (name == "CommonCommand") {
            if (!CheckU32("cmd_type", 1, 6)) {
                return false;
            }
            const google::protobuf::FieldDescriptor* command =
                descriptor_->FindFieldByName("cmd_type");
            const google::protobuf::FieldDescriptor* param = descriptor_->FindFieldByName("param");
            if (command == nullptr || param == nullptr) {
                return InternalField(command == nullptr ? "cmd_type" : "param");
            }
            if (reflection_->HasField(message_, command) &&
                reflection_->GetUInt32(message_, command) == 1 &&
                reflection_->HasField(message_, param) &&
                reflection_->GetUInt32(message_, param) % 10 != 0) {
                return Fail("param 在 cmd_type=1 时必须是 10 的倍数（实际 " +
                            Number(reflection_->GetUInt32(message_, param)) + "）");
            }
        } else if (name == "SentryCtrlCommand") {
            if (!CheckU32("command_id", 0, 12)) {
                return false;
            }
            const google::protobuf::FieldDescriptor* command =
                descriptor_->FindFieldByName("command_id");
            if (command == nullptr) {
                return InternalField("command_id");
            }
            if (reflection_->HasField(message_, command) &&
                reflection_->GetUInt32(message_, command) == 2) {
                return Fail("command_id=2 不是官方有效指令");
            }
        } else if (name == "PenaltyInfo") {
            if (!CheckU32("penalty_type", 1, 6)) {
                return false;
            }
        } else if (name == "Buff") {
            if (!CheckU32("buff_type", 1, 7)) {
                return false;
            }
        } else if (name == "RuneStatusSync") {
            if (!CheckU32("rune_status", 1, 3)) {
                return false;
            }
        } else if (name == "SentryStatusSync") {
            if (!CheckU32("posture_id", 1, 3)) {
                return false;
            }
        }
        // 浮点 NaN/Inf 不能进入坐标、热量等业务数值；官方未给出的有限值上限不自行补造。
        return CheckFiniteFloats();
    }

   private:
    bool Fail(const std::string& detail) {
        if (error_ != nullptr) {
            *error_ = descriptor_->name() + ": " + detail;
        }
        return false;
    }

    bool InternalField(const char* field) {
        return Fail(std::string("缺少字段 ") + field + " 的描述符");
    }

    bool CheckU32(const char* field_name, std::uint32_t low, std::uint32_t high) {
        const google::protobuf::FieldDescriptor* field =
            descriptor_->FindFieldByName(field_name);
        if (field == nullptr ||
            field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_UINT32 ||
            field->is_repeated()) {
            return InternalField(field_name);
        }
        if (!reflection_->HasField(message_, field)) {
            return true;
        }
        const std::uint32_t value = reflection_->GetUInt32(message_, field);
        if (value < low || value > high) {
            return Fail(std::string(field_name) + "=" + Number(value) +
                        " 超出允许范围 [" + Number(low) + ", " + Number(high) + "]");
        }
        return true;
    }

    bool CheckI32(const char* field_name, std::int32_t low, std::int32_t high) {
        const google::protobuf::FieldDescriptor* field =
            descriptor_->FindFieldByName(field_name);
        if (field == nullptr ||
            field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_INT32 ||
            field->is_repeated()) {
            return InternalField(field_name);
        }
        if (!reflection_->HasField(message_, field)) {
            return true;
        }
        const std::int32_t value = reflection_->GetInt32(message_, field);
        if (value < low || value > high) {
            return Fail(std::string(field_name) + "=" + SignedNumber(value) +
                        " 超出允许范围 [" + SignedNumber(low) + ", " + SignedNumber(high) + "]");
        }
        return true;
    }

    bool CheckStringLength(const char* field_name, std::size_t maximum) {
        const google::protobuf::FieldDescriptor* field =
            descriptor_->FindFieldByName(field_name);
        if (field == nullptr ||
            field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_STRING ||
            field->is_repeated()) {
            return InternalField(field_name);
        }
        const std::size_t size = reflection_->GetString(message_, field).size();
        if (size > maximum) {
            return Fail(std::string(field_name) + " 长度 " + Number(size) + " 超过上限 " +
                        Number(maximum) + " 字节");
        }
        return true;
    }

    bool CheckRepeatedSize(const char* field_name, int expected) {
        const google::protobuf::FieldDescriptor* field =
            descriptor_->FindFieldByName(field_name);
        if (field == nullptr || !field->is_repeated()) {
            return InternalField(field_name);
        }
        const int size = reflection_->FieldSize(message_, field);
        if (size != expected) {
            return Fail(std::string(field_name) + " 长度必须为 " + Number(expected) + "（实际 " +
                        Number(static_cast<std::uint64_t>(size)) + "）");
        }
        return true;
    }

    bool CheckSameRepeatedSize(const char* first_name, const char* second_name) {
        const google::protobuf::FieldDescriptor* first =
            descriptor_->FindFieldByName(first_name);
        const google::protobuf::FieldDescriptor* second =
            descriptor_->FindFieldByName(second_name);
        if (first == nullptr || second == nullptr || !first->is_repeated() ||
            !second->is_repeated()) {
            return InternalField(first == nullptr ? first_name : second_name);
        }
        const int first_size = reflection_->FieldSize(message_, first);
        const int second_size = reflection_->FieldSize(message_, second);
        if (first_size != second_size) {
            return Fail(std::string(first_name) + " 与 " + second_name + " 长度不一致（" +
                        Number(static_cast<std::uint64_t>(first_size)) + " vs " +
                        Number(static_cast<std::uint64_t>(second_size)) + "）");
        }
        return true;
    }

    bool CheckRepeatedU32Range(const char* field_name, std::uint32_t low, std::uint32_t high) {
        const google::protobuf::FieldDescriptor* field =
            descriptor_->FindFieldByName(field_name);
        if (field == nullptr || !field->is_repeated() ||
            field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_UINT32) {
            return InternalField(field_name);
        }
        const int size = reflection_->FieldSize(message_, field);
        for (int index = 0; index < size; ++index) {
            const std::uint32_t value = reflection_->GetRepeatedUInt32(message_, field, index);
            if (value < low || value > high) {
                return Fail(std::string(field_name) + "[" + Number(index) + "]=" + Number(value) +
                            " 超出允许范围 [" + Number(low) + ", " + Number(high) + "]");
            }
        }
        return true;
    }

    bool CheckRepeatedI32Range(const char* field_name, std::int32_t low, std::int32_t high) {
        const google::protobuf::FieldDescriptor* field =
            descriptor_->FindFieldByName(field_name);
        if (field == nullptr || !field->is_repeated() ||
            field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_INT32) {
            return InternalField(field_name);
        }
        const int size = reflection_->FieldSize(message_, field);
        for (int index = 0; index < size; ++index) {
            const std::int32_t value = reflection_->GetRepeatedInt32(message_, field, index);
            if (value < low || value > high) {
                return Fail(std::string(field_name) + "[" + Number(index) + "]=" +
                            SignedNumber(value) + " 超出允许范围 [" + SignedNumber(low) + ", " +
                            SignedNumber(high) + "]");
            }
        }
        return true;
    }

    bool CheckFiniteFloats() {
        for (int index = 0; index < descriptor_->field_count(); ++index) {
            const google::protobuf::FieldDescriptor* field = descriptor_->field(index);
            if (field->is_repeated() ||
                field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_FLOAT ||
                !reflection_->HasField(message_, field)) {
                continue;
            }
            if (!std::isfinite(reflection_->GetFloat(message_, field))) {
                return Fail(field->name() + " 不是有限浮点数（NaN/Inf）");
            }
        }
        return true;
    }

    const google::protobuf::Message& message_;
    const google::protobuf::Descriptor* descriptor_;
    const google::protobuf::Reflection* reflection_;
    std::string* error_;
};

}  // namespace

const ProtocolRule* FindRule(const std::string& topic) {
    const auto& rules = Rules();
    const auto iterator = rules.find(topic);
    return iterator == rules.end() ? nullptr : &iterator->second;
}

std::vector<std::string> ReceiveTopics() {
    std::vector<std::string> topics;
    topics.reserve(Rules().size());
    // std::map 按 key 字典序迭代，返回顺序天然满足“按名称排序”的契约。
    for (const auto& [topic, rule] : Rules()) {
        if (!rule.outgoing) {
            topics.push_back(topic);
        }
    }
    return topics;
}

std::vector<std::string> SendTopics() {
    std::vector<std::string> topics;
    topics.reserve(Rules().size());
    for (const auto& [topic, rule] : Rules()) {
        if (rule.outgoing) {
            topics.push_back(topic);
        }
    }
    return topics;
}

std::shared_ptr<google::protobuf::Message> ParseMessage(const std::string& topic,
                                                        const std::string& payload,
                                                        std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    const ProtocolRule* rule = FindRule(topic);
    if (rule == nullptr || rule->prototype == nullptr) {
        if (error != nullptr) {
            *error = "未知或未接入的官方 topic：" + topic;
        }
        return {};
    }
    if (payload.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        if (error != nullptr) {
            *error = topic + " 的负载超过 ParseFromArray 可接受的长度";
        }
        return {};
    }
    std::unique_ptr<google::protobuf::Message> message(rule->prototype->New());
    if (!message) {
        if (error != nullptr) {
            *error = topic + " 的消息原型无法创建实例";
        }
        return {};
    }
    // 先完整解析到新对象，失败时不保留任何部分字段；调用方必须继续使用上一份有效快照。
    if (!message->ParseFromArray(payload.data(), static_cast<int>(payload.size()))) {
        if (error != nullptr) {
            *error = topic + " 的 protobuf 负载无法解析（" +
                     Number(static_cast<std::uint64_t>(payload.size())) + " 字节）";
        }
        return {};
    }
    return std::shared_ptr<google::protobuf::Message>(std::move(message));
}

bool ValidateMessage(const google::protobuf::Message& message, std::uint32_t expected_robot_id,
                     std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    const std::string topic = message.GetDescriptor()->name();
    const ProtocolRule* rule = FindRule(topic);
    if (rule == nullptr || rule->prototype == nullptr ||
        rule->prototype->GetDescriptor() != message.GetDescriptor()) {
        if (error != nullptr) {
            *error = "不支持或类型不匹配的官方消息：" + topic;
        }
        return false;
    }
    Validator validator(message, error);
    return validator.Run(expected_robot_id);
}

bool SerializeMessage(const google::protobuf::Message& message, std::string* payload,
                      std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (payload == nullptr) {
        if (error != nullptr) {
            *error = "序列化输出缓冲区为空";
        }
        return false;
    }
    if (!message.IsInitialized()) {
        if (error != nullptr) {
            *error = "消息未初始化，不能序列化";
        }
        return false;
    }
    const std::uint64_t size = message.ByteSizeLong();
    if (size > kMaximumSerializedBytes) {
        if (error != nullptr) {
            *error = message.GetDescriptor()->name() + " 序列化后为 " + Number(size) +
                     " 字节，超过 64 KiB 上限";
        }
        return false;
    }
    std::string encoded;
    if (!message.SerializeToString(&encoded)) {
        if (error != nullptr) {
            *error = message.GetDescriptor()->name() + " 序列化失败";
        }
        return false;
    }
    if (encoded.size() > kMaximumSerializedBytes) {
        if (error != nullptr) {
            *error = message.GetDescriptor()->name() + " 序列化结果超过 64 KiB 上限";
        }
        return false;
    }
    *payload = std::move(encoded);
    return true;
}

}  // namespace pip
