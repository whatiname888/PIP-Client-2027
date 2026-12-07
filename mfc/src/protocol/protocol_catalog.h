#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <google/protobuf/message.h>

namespace pip {

/** 官方 topic 的传输规则；由 proto 生成描述符建立，字段号不在传输层重复定义。 */
struct ProtocolRule {
    std::string topic;                  ///< topic 名 = 顶层 protobuf 消息名。
    bool outgoing = false;              ///< true 表示终端发送。
    int qos = 1;                        ///< 官方最高 QoS；0 仅用于实时键鼠与控制。
    std::int64_t minimum_interval_us = 0;  ///< 本地最小发送间隔；0 表示不限频。
    bool is_stream = false;             ///< 流式消息不进入快照缓存。
    const google::protobuf::Message* prototype = nullptr;  ///< 生成的消息原型，进程内常驻。
};

/** 按 topic 查询规则；未知 topic 返回 nullptr。 */
const ProtocolRule* FindRule(const std::string& topic);

/** 全部官方接收 topic，按名称排序；订阅时逐条使用。 */
std::vector<std::string> ReceiveTopics();

/** 全部官方发送 topic，按名称排序。 */
std::vector<std::string> SendTopics();

/**
 * 用生成的消息原型解析 payload。
 *
 * @param error 失败时的原因（可为空）；解析失败不保留部分字段。
 * @return 不可变消息；未知 topic 或字节非法时返回空。
 */
std::shared_ptr<google::protobuf::Message> ParseMessage(const std::string& topic,
                                                        const std::string& payload,
                                                        std::string* error);

/**
 * 官方字段校验，规则与 Qt 版 apply 一致：范围、数组长度、有限浮点与身份匹配。
 *
 * @param expected_robot_id 非零时校验 RobotStaticStatus.robot_id。
 * @return 合法返回 true；false 时 error 说明违反的约束。
 */
bool ValidateMessage(const google::protobuf::Message& message, std::uint32_t expected_robot_id,
                     std::string* error);

/**
 * 序列化一条发送消息。
 *
 * @return 成功返回 true；消息未初始化或超出 64 KiB 时返回 false。
 */
bool SerializeMessage(const google::protobuf::Message& message, std::string* payload,
                      std::string* error);

}  // namespace pip
