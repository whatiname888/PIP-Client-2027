#include "net/mqtt_client.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/logger.h"
#include "common/strings.h"
#include "common/win32_error.h"
#include "protocol/protocol_catalog.h"

namespace pip {
namespace {

/** MQTT 3.1.1 的 Remaining Length 最大为 4 字节变长整数。 */
constexpr std::size_t kMaximumRemainingLength = 268435455U;

/** 单条发送消息的工程上限；协议层 SerializeMessage 使用同一数值。 */
constexpr std::size_t kMaximumPublishPayloadBytes = 64U * 1024U;

/** 单条接收消息的工程上限，防止异常 Broker 用超大 Remaining Length 耗尽内存。 */
constexpr std::size_t kMaximumIncomingBytes = 1024U * 1024U;

/** CONNECT 与 SUBSCRIBE 共用同一个握手截止时间，与 Qt 版 5000 ms 一致。 */
constexpr int kHandshakeTimeoutMs = 5000;

/** 工作线程 select 轮询粒度；也是 Stop 不被网络 I/O 无限阻塞的保证。 */
constexpr int kPollIntervalMs = 50;

/** socket 写缓冲暂时不可用时的等待上限；超过后按发送失败处理并重连。 */
constexpr int kSendStallTimeoutMs = 1000;

/** 发布命令队列上限；满时丢弃最旧命令，保证高频输入不会无限占用内存。 */
constexpr std::size_t kMaximumQueuedCommands = 256;

/** 重连退避：1 s 起、每次翻倍、上限 30 s；进入 ready 后重置。 */
constexpr int kInitialReconnectDelayMs = 1000;
constexpr int kMaximumReconnectDelayMs = 30000;

/** SOCKS/HTTP 代理不参与该链路；Winsock connect 默认直连，不设置系统代理。 */
const char* StateName(MqttState state) {
    switch (state) {
        case MqttState::kOffline:
            return "offline";
        case MqttState::kConnecting:
            return "connecting";
        case MqttState::kReady:
            return "ready";
        case MqttState::kReconnecting:
            return "reconnecting";
        case MqttState::kError:
            return "error";
    }
    return "offline";
}

std::string SocketErrorText(const char* action, int error_code) {
    return std::string(action) + "失败：" +
           ToUtf8(FormatWin32Error(static_cast<unsigned long>(error_code)));
}

/** Winsock 进程级引用计数；每个工作线程各自 Startup/Cleanup，支持多个客户端并存。 */
class WinsockGuard final {
   public:
    WinsockGuard() {
        WSADATA data{};
        const int result = WSAStartup(MAKEWORD(2, 2), &data);
        if (result == 0) {
            is_initialized_ = true;
        } else {
            error_code_ = result;
        }
    }

    ~WinsockGuard() {
        if (is_initialized_) {
            WSACleanup();
        }
    }

    WinsockGuard(const WinsockGuard&) = delete;
    WinsockGuard& operator=(const WinsockGuard&) = delete;

    bool is_initialized() const { return is_initialized_; }
    int error_code() const { return error_code_; }

   private:
    bool is_initialized_ = false;
    int error_code_ = 0;
};

void AppendU16(std::string& output, std::uint16_t value) {
    output.push_back(static_cast<char>((value >> 8) & 0xFFU));
    output.push_back(static_cast<char>(value & 0xFFU));
}

bool ReadU16At(const std::string& input, std::size_t offset, std::uint16_t* value) {
    if (value == nullptr || offset + 2 > input.size()) {
        return false;
    }
    *value = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(static_cast<unsigned char>(input[offset])) << 8) |
        static_cast<unsigned char>(input[offset + 1]));
    return true;
}

void AppendRemainingLength(std::string& output, std::size_t length) {
    do {
        std::uint8_t digit = static_cast<std::uint8_t>(length % 128U);
        length /= 128U;
        if (length > 0) {
            digit = static_cast<std::uint8_t>(digit | 0x80U);
        }
        output.push_back(static_cast<char>(digit));
    } while (length > 0);
}

/**
 * 工作线程独占的 MQTT 会话状态。
 *
 * socket、接收缓冲和 packet id 只由工作线程在 Run/ConnectAndSubscribe/PublishNow/
 * DrainIncoming/FlushPending 中访问；Stop 不读取该结构，只设置 stopping_ 并 join，
 * 因此没有跨线程关闭 socket 的竞态。thread_local 指针让头文件中不带 socket 参数的
 * 私有方法共享同一会话，同时避免把网络句柄暴露为全局可变状态。
 */
struct Session {
    SOCKET socket = INVALID_SOCKET;
    std::string rx_buffer;
    std::uint16_t next_packet_id = 1;
    std::unordered_set<std::uint16_t> pending_publish_ids;
    bool ping_outstanding = false;
    std::int64_t ping_sent_ms = 0;
    std::int64_t last_tx_ms = 0;
    bool alive = false;   ///< TCP 已连接且 CONNACK/SUBACK 已放行，可发布。
    bool fatal = false;   ///< 协议/配置错误，重连无意义，进入 kError。
    std::string error;    ///< 最近一次会话错误，供 Run 决定重连或退出。
};

thread_local Session* g_session = nullptr;

enum class WaitStatus { kReady, kTimeout, kStopped, kError };
enum class PollResult { kReady, kIdle, kError };
enum class RecvStatus { kData, kWouldBlock, kClosed, kError };
enum class ParseResult { kIncomplete, kComplete, kError };

/** 带 50 ms 粒度的可读/可写等待；每片检查 stopping，保证 Stop 能在约 50 ms 内推进。 */
WaitStatus WaitSocket(SOCKET socket_handle, bool wait_readable, std::int64_t deadline_ms,
                      const std::function<bool()>& should_stop, std::string* error) {
    for (;;) {
        if (should_stop()) {
            return WaitStatus::kStopped;
        }
        const std::int64_t remaining = deadline_ms - MonotonicMillis();
        if (remaining <= 0) {
            return WaitStatus::kTimeout;
        }
        const std::int64_t slice = std::min<std::int64_t>(remaining, kPollIntervalMs);
        fd_set read_set;
        fd_set write_set;
        FD_ZERO(&read_set);
        FD_ZERO(&write_set);
        if (wait_readable) {
            FD_SET(socket_handle, &read_set);
        } else {
            FD_SET(socket_handle, &write_set);
        }
        timeval timeout{};
        timeout.tv_sec = static_cast<long>(slice / 1000);
        timeout.tv_usec = static_cast<long>((slice % 1000) * 1000);
        const int result =
            ::select(0, wait_readable ? &read_set : nullptr, wait_readable ? nullptr : &write_set,
                     nullptr, &timeout);
        if (result > 0) {
            return WaitStatus::kReady;
        }
        if (result == 0) {
            continue;
        }
        const int code = WSAGetLastError();
        if (code == WSAEINTR) {
            continue;
        }
        if (error != nullptr) {
            *error = SocketErrorText(wait_readable ? "等待 socket 可读" : "等待 socket 可写", code);
        }
        return WaitStatus::kError;
    }
}

PollResult PollReadable(SOCKET socket_handle, std::string* error) {
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(socket_handle, &read_set);
    timeval timeout{};
    const int result = ::select(0, &read_set, nullptr, nullptr, &timeout);
    if (result > 0) {
        return PollResult::kReady;
    }
    if (result == 0) {
        return PollResult::kIdle;
    }
    const int code = WSAGetLastError();
    if (code == WSAEINTR) {
        return PollResult::kIdle;
    }
    if (error != nullptr) {
        *error = SocketErrorText("轮询 MQTT socket", code);
    }
    return PollResult::kError;
}

RecvStatus ReceiveSome(Session& session, const std::function<bool()>& should_stop,
                       std::string* error) {
    if (should_stop()) {
        if (error != nullptr) {
            *error = "已请求停止";
        }
        return RecvStatus::kClosed;
    }
    char buffer[8192];
    const int received = ::recv(session.socket, buffer, static_cast<int>(sizeof(buffer)), 0);
    if (received > 0) {
        session.rx_buffer.append(buffer, static_cast<std::size_t>(received));
        return RecvStatus::kData;
    }
    if (received == 0) {
        if (error != nullptr) {
            *error = "Broker 关闭了 TCP 连接";
        }
        return RecvStatus::kClosed;
    }
    const int code = WSAGetLastError();
    if (code == WSAEWOULDBLOCK || code == WSAETIMEDOUT || code == WSAEINTR) {
        return RecvStatus::kWouldBlock;
    }
    if (error != nullptr) {
        *error = SocketErrorText("接收 MQTT 数据", code);
    }
    return RecvStatus::kError;
}

bool SendAll(Session& session, const std::string& bytes,
             const std::function<bool()>& should_stop, std::string* error) {
    if (session.socket == INVALID_SOCKET) {
        if (error != nullptr) {
            *error = "socket 未连接";
        }
        return false;
    }
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        if (should_stop()) {
            if (error != nullptr) {
                *error = "已请求停止";
            }
            return false;
        }
        const std::size_t remaining = bytes.size() - offset;
        const int chunk = static_cast<int>(std::min<std::size_t>(remaining, 16U * 1024U));
        const int sent = ::send(session.socket, bytes.data() + offset, chunk, 0);
        if (sent > 0) {
            offset += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent == 0) {
            if (error != nullptr) {
                *error = "socket 发送返回 0 字节";
            }
            return false;
        }
        const int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK || code == WSAETIMEDOUT) {
            const WaitStatus status =
                WaitSocket(session.socket, false, MonotonicMillis() + kSendStallTimeoutMs,
                           should_stop, error);
            if (status == WaitStatus::kReady) {
                continue;
            }
            if (status == WaitStatus::kStopped) {
                if (error != nullptr) {
                    *error = "已请求停止";
                }
            } else if (status == WaitStatus::kTimeout && error != nullptr) {
                *error = "发送超时：socket 写缓冲持续不可用";
            }
            return false;
        }
        if (code == WSAEINTR) {
            continue;
        }
        if (error != nullptr) {
            *error = SocketErrorText("发送 MQTT 数据", code);
        }
        return false;
    }
    // 任何完整报文的写出都算作链路活动；keepalive 只按最后一次发送时间判断是否需要 PINGREQ。
    session.last_tx_ms = MonotonicMillis();
    return true;
}

bool SendPacket(Session& session, std::uint8_t header, const std::string& body,
                const std::function<bool()>& should_stop, std::string* error) {
    if (body.size() > kMaximumRemainingLength) {
        if (error != nullptr) {
            *error = "MQTT 报文超过 Remaining Length 上限";
        }
        return false;
    }
    std::string packet;
    packet.reserve(body.size() + 5);
    packet.push_back(static_cast<char>(header));
    AppendRemainingLength(packet, body.size());
    packet.append(body);
    return SendAll(session, packet, should_stop, error);
}

bool SendPubAck(Session& session, std::uint16_t packet_id,
                const std::function<bool()>& should_stop, std::string* error) {
    std::string body;
    AppendU16(body, packet_id);
    return SendPacket(session, 0x40, body, should_stop, error);
}

void SendDisconnectBestEffort(Session& session) {
    if (session.socket == INVALID_SOCKET) {
        return;
    }
    const char packet[2] = {static_cast<char>(0xE0), 0};
    const int sent = ::send(session.socket, packet, 2, 0);
    if (sent == SOCKET_ERROR) {
        const int code = WSAGetLastError();
        if (code != WSAEWOULDBLOCK && code != WSAETIMEDOUT && code != WSAENOTCONN &&
            code != WSAECONNRESET) {
            Logger::Instance().Write(LogLevel::kWarning, "mqtt", "disconnect_send_failed",
                                     SocketErrorText("发送 DISCONNECT", code));
        }
    }
}

void CloseRawSocket(SOCKET socket_handle) {
    if (socket_handle == INVALID_SOCKET) {
        return;
    }
    if (::closesocket(socket_handle) == SOCKET_ERROR) {
        Logger::Instance().Write(LogLevel::kWarning, "mqtt", "candidate_close_failed",
                                 SocketErrorText("关闭候选 socket", WSAGetLastError()));
    }
}

/** 关闭当前会话；可重复调用。shutdown 在未连接时失败是正常情况，只有意外错误才记录。 */
void CloseSocket(Session& session) {
    if (session.socket != INVALID_SOCKET) {
        if (::shutdown(session.socket, SD_BOTH) == SOCKET_ERROR) {
            const int code = WSAGetLastError();
            if (code != WSAENOTCONN && code != WSAECONNRESET) {
                Logger::Instance().Write(LogLevel::kWarning, "mqtt", "shutdown_failed",
                                         SocketErrorText("关闭 MQTT socket", code));
            }
        }
        if (::closesocket(session.socket) == SOCKET_ERROR) {
            Logger::Instance().Write(LogLevel::kWarning, "mqtt", "closesocket_failed",
                                     SocketErrorText("关闭 MQTT socket", WSAGetLastError()));
        }
        session.socket = INVALID_SOCKET;
    }
    session.alive = false;
    session.rx_buffer.clear();
    session.pending_publish_ids.clear();
    session.ping_outstanding = false;
}

struct Packet {
    std::uint8_t header = 0;
    std::string body;

    std::uint8_t type() const { return static_cast<std::uint8_t>((header >> 4) & 0x0FU); }
    std::uint8_t flags() const { return static_cast<std::uint8_t>(header & 0x0FU); }
};

/** 从接收缓冲解析一个完整报文；不完整时保留数据等待下一次 recv，不移动 socket。 */
ParseResult TryParsePacket(std::string& buffer, Packet* packet, std::string* error) {
    if (packet == nullptr) {
        if (error != nullptr) {
            *error = "内部错误：报文输出为空";
        }
        return ParseResult::kError;
    }
    if (buffer.size() < 2) {
        return ParseResult::kIncomplete;
    }
    std::size_t multiplier = 1;
    std::size_t length = 0;
    std::size_t index = 1;
    int digit_count = 0;
    for (;;) {
        if (index >= buffer.size()) {
            return ParseResult::kIncomplete;
        }
        const std::uint8_t digit = static_cast<std::uint8_t>(buffer[index++]);
        length += static_cast<std::size_t>(digit & 0x7FU) * multiplier;
        ++digit_count;
        if ((digit & 0x80U) == 0) {
            break;
        }
        if (digit_count >= 4) {
            if (error != nullptr) {
                *error = "MQTT Remaining Length 超过 4 字节";
            }
            return ParseResult::kError;
        }
        multiplier *= 128U;
    }
    if (length > kMaximumIncomingBytes) {
        if (error != nullptr) {
            *error = "MQTT 报文长度 " + std::to_string(length) + " 超过接收上限 " +
                     std::to_string(kMaximumIncomingBytes);
        }
        return ParseResult::kError;
    }
    const std::size_t total = index + length;
    if (buffer.size() < total) {
        return ParseResult::kIncomplete;
    }
    packet->header = static_cast<std::uint8_t>(buffer[0]);
    packet->body.assign(buffer, index, length);
    buffer.erase(0, total);
    return ParseResult::kComplete;
}

const char* ConnAckText(std::uint8_t code) {
    switch (code) {
        case 0:
            return "连接已接受";
        case 1:
            return "协议版本不被接受";
        case 2:
            return "client_id 被拒绝";
        case 3:
            return "服务器不可用";
        case 4:
            return "用户名或密码错误";
        case 5:
            return "未授权";
        default:
            return "未知返回码";
    }
}

using PublishHandler = std::function<void(const std::string& topic, const std::string& payload)>;

bool ProtocolFailure(Session& session, const std::string& detail, std::string* error) {
    session.fatal = true;
    if (error != nullptr) {
        *error = detail;
    }
    return false;
}

/**
 * 处理握手完成后收到的一个报文。
 *
 * 所有入站 QoS1 PUBLISH 必须先回 PUBACK；retained 业务消息来自 Broker 缓存，可能是
 * 上一次会话的旧状态，按官方正式路径直接丢弃且不计数。QoS2 未实现，收到即视为协议错误。
 */
bool ConsumePacket(Session& session, const Packet& packet, const PublishHandler& on_publish,
                   const std::function<bool()>& should_stop, std::string* error) {
    const std::uint8_t type = packet.type();
    if (type == 3) {
        const std::uint8_t flags = packet.flags();
        const int qos = (flags >> 1) & 0x03;
        if (qos == 3 || qos == 2) {
            return ProtocolFailure(session, "收到不支持的 PUBLISH QoS=" + std::to_string(qos), error);
        }
        if (packet.body.size() < 2) {
            return ProtocolFailure(session, "PUBLISH 缺少 topic 长度", error);
        }
        std::uint16_t topic_length = 0;
        if (!ReadU16At(packet.body, 0, &topic_length)) {
            return ProtocolFailure(session, "PUBLISH topic 长度字段不完整", error);
        }
        const std::size_t topic_end = 2U + static_cast<std::size_t>(topic_length);
        if (topic_length == 0 || topic_end > packet.body.size()) {
            return ProtocolFailure(session, "PUBLISH topic 为空或长度越界", error);
        }
        const std::string topic = packet.body.substr(2, topic_length);
        if (topic.find('\0') != std::string::npos) {
            return ProtocolFailure(session, "PUBLISH topic 包含 NUL", error);
        }
        std::size_t offset = topic_end;
        std::uint16_t packet_id = 0;
        if (qos == 1) {
            if (!ReadU16At(packet.body, offset, &packet_id) || packet_id == 0) {
                return ProtocolFailure(session, "PUBLISH QoS1 的 packet id 非法", error);
            }
            offset += 2U;
        }
        const std::string payload = packet.body.substr(offset);
        if (qos == 1 && !SendPubAck(session, packet_id, should_stop, error)) {
            return false;
        }
        if ((flags & 0x01U) != 0) {
            // retained 不能在正式路径冒充当前状态；记录 topic 便于现场判断 Broker 配置。
            Logger::Instance().Write(LogLevel::kWarning, "mqtt", "retained_message_dropped",
                                     "topic=" + topic);
            return true;
        }
        if (on_publish) {
            on_publish(topic, payload);
        }
        return true;
    }
    if (type == 4) {
        if (packet.body.size() != 2) {
            return ProtocolFailure(session, "PUBACK 长度必须为 2", error);
        }
        std::uint16_t packet_id = 0;
        if (!ReadU16At(packet.body, 0, &packet_id)) {
            return ProtocolFailure(session, "PUBACK packet id 不完整", error);
        }
        // 只记录确认；不阻塞发送队列、不重发、不做 QoS1 事务超时（与 Qt 版一致）。
        session.pending_publish_ids.erase(packet_id);
        return true;
    }
    if (type == 13) {
        if (!packet.body.empty()) {
            return ProtocolFailure(session, "PINGRESP 剩余长度必须为 0", error);
        }
        session.ping_outstanding = false;
        return true;
    }
    if (type == 14) {
        return ProtocolFailure(session, "Broker 发送了 DISCONNECT", error);
    }
    if (type == 2 || type == 9) {
        return ProtocolFailure(session, "收到非预期的 CONNACK/SUBACK", error);
    }
    if (type == 1 || type == 5 || type == 6 || type == 7 || type == 8 || type == 10 ||
        type == 11 || type == 12) {
        return ProtocolFailure(session,
                               "收到未实现的 MQTT 报文类型 " + std::to_string(type), error);
    }
    return ProtocolFailure(session, "收到保留的 MQTT 报文类型 " + std::to_string(type), error);
}

/**
 * 在握手截止时间内等待指定报文；期间允许处理 PUBLISH/PUBACK/PINGRESP。
 *
 * accept_publish 为 false 时（CONNACK 之前）任何 PUBLISH 都视为协议错误；SUBACK 之前
 * 允许 Broker 推送 retained 或正常消息。超时和网络错误保留 fatal=false，按重连处理。
 */
bool WaitForPacket(Session& session, std::uint8_t expected_type, const char* expected_name,
                   std::int64_t deadline_ms, bool accept_publish, const PublishHandler& on_publish,
                   const std::function<bool()>& should_stop, Packet* result, std::string* error) {
    if (result == nullptr) {
        if (error != nullptr) {
            *error = "内部错误：等待报文输出为空";
        }
        return false;
    }
    for (;;) {
        if (should_stop()) {
            if (error != nullptr) {
                *error = "已请求停止";
            }
            return false;
        }
        Packet packet;
        const ParseResult parsed = TryParsePacket(session.rx_buffer, &packet, error);
        if (parsed == ParseResult::kError) {
            session.fatal = true;
            return false;
        }
        if (parsed == ParseResult::kComplete) {
            if (packet.type() == expected_type) {
                *result = std::move(packet);
                return true;
            }
            if (packet.type() == 3 && !accept_publish) {
                return ProtocolFailure(session, "CONNACK 前收到 PUBLISH", error);
            }
            if (!ConsumePacket(session, packet, on_publish, should_stop, error)) {
                return false;
            }
            continue;
        }
        const WaitStatus status =
            WaitSocket(session.socket, true, deadline_ms, should_stop, error);
        if (status == WaitStatus::kStopped) {
            if (error != nullptr) {
                *error = "已请求停止";
            }
            return false;
        }
        if (status == WaitStatus::kTimeout) {
            if (error != nullptr) {
                *error = std::string("等待 ") + expected_name +
                         " 超时（CONNECT/SUBSCRIBE 共用 5000 ms 截止时间）";
            }
            return false;
        }
        if (status == WaitStatus::kError) {
            return false;
        }
        const RecvStatus received = ReceiveSome(session, should_stop, error);
        if (received == RecvStatus::kClosed || received == RecvStatus::kError) {
            return false;
        }
    }
}

std::uint16_t AllocatePacketId(Session& session) {
    for (int attempt = 0; attempt < 65535; ++attempt) {
        const std::uint16_t value = session.next_packet_id;
        ++session.next_packet_id;
        if (session.next_packet_id == 0) {
            session.next_packet_id = 1;
        }
        if (value != 0 && session.pending_publish_ids.find(value) ==
                              session.pending_publish_ids.end()) {
            return value;
        }
    }
    return 0;
}

void DeliverMessage(const std::string& topic, const std::string& payload,
                    const MqttClient::MessageHandler& handler,
                    std::atomic<std::uint64_t>& received) {
    received.fetch_add(1, std::memory_order_relaxed);
    if (!handler) {
        return;
    }
    MqttMessage message;
    message.topic = topic;
    message.payload = payload;
    message.received_ms = MonotonicMillis();
    handler(message);
}

bool ParseIpv4Literal(const std::string& text, in_addr* address) {
    if (address == nullptr || text.empty()) {
        return false;
    }
    unsigned int parts[4] = {0, 0, 0, 0};
    int part = 0;
    int value = -1;
    int digits = 0;
    for (const char character : text) {
        if (character == '.') {
            if (digits == 0 || part >= 3) {
                return false;
            }
            parts[part++] = static_cast<unsigned int>(value);
            value = -1;
            digits = 0;
            continue;
        }
        if (character < '0' || character > '9') {
            return false;
        }
        if (value < 0) {
            value = 0;
        }
        value = value * 10 + (character - '0');
        ++digits;
        if (value > 255 || digits > 3) {
            return false;
        }
    }
    if (part != 3 || digits == 0) {
        return false;
    }
    parts[3] = static_cast<unsigned int>(value);
    // 直接按网络字节序写四个字节，避免在 Start（WSAStartup 之前）依赖 htonl。
    unsigned char* octets = reinterpret_cast<unsigned char*>(&address->s_addr);
    octets[0] = static_cast<unsigned char>(parts[0]);
    octets[1] = static_cast<unsigned char>(parts[1]);
    octets[2] = static_cast<unsigned char>(parts[2]);
    octets[3] = static_cast<unsigned char>(parts[3]);
    return true;
}

bool ValidateSettings(const MqttSettings& settings, std::string* error) {
    const auto fail = [error](const std::string& detail) {
        if (error != nullptr) {
            *error = detail;
        }
        return false;
    };
    if (settings.host.empty() || settings.host.size() > 253) {
        return fail("MQTT host 不能为空，且长度不能超过 253 字节");
    }
    bool looks_numeric = true;
    for (const char character : settings.host) {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value <= 0x20U || value == 0x7FU || character == ':' || character == '/' ||
            character == '\\') {
            return fail("MQTT host 包含空白、控制字符或非 IPv4 分隔符");
        }
        const bool is_alpha_numeric =
            (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9');
        if (!is_alpha_numeric && character != '-' && character != '.' && character != '_') {
            return fail("MQTT host 含非法字符");
        }
        if (character != '.' && (character < '0' || character > '9')) {
            looks_numeric = false;
        }
    }
    if (looks_numeric) {
        in_addr literal{};
        if (!ParseIpv4Literal(settings.host, &literal) || literal.s_addr == 0) {
            return fail("MQTT host 看起来是 IPv4 字面量，但不是可连接的地址");
        }
    }
    if (settings.port == 0) {
        return fail("MQTT 端口必须为 1–65535");
    }
    if (settings.client_id.empty()) {
        return fail("MQTT client_id 不能为空");
    }
    if (settings.client_id.find('\0') != std::string::npos ||
        settings.client_id.size() > 65535) {
        return fail("MQTT client_id 不能包含 NUL，且不能超过 65535 字节");
    }
    if (!settings.local_address.empty()) {
        in_addr address{};
        if (!ParseIpv4Literal(settings.local_address, &address) || address.s_addr == 0) {
            return fail("MQTT local_address 必须是具体的 IPv4 地址，不能使用 0.0.0.0");
        }
    }
    return true;
}

}  // namespace

MqttClient::MqttClient() = default;

MqttClient::~MqttClient() { Stop(); }

bool MqttClient::Start(const MqttSettings& settings, StateHandler on_state,
                       MessageHandler on_message, ResultHandler on_result) {
    std::string validation_error;
    if (!ValidateSettings(settings, &validation_error)) {
        {
            std::lock_guard<std::mutex> lock(error_mutex_);
            last_error_ = validation_error;
        }
        Logger::Instance().Write(LogLevel::kError, "mqtt", "invalid_settings", validation_error);
        // 校验失败保留旧会话：与 Qt 版一致，避免一次错误配置断开正在进行的比赛连接。
        return false;
    }

    // 回调内再次启动会让 Stop 自 join；记录并拒绝，调用方必须回到拥有者线程操作。
    if (worker_.joinable() && worker_.get_id() == std::this_thread::get_id()) {
        {
            std::lock_guard<std::mutex> lock(error_mutex_);
            last_error_ = "禁止在 MQTT 回调内重启客户端";
        }
        Logger::Instance().Write(LogLevel::kError, "mqtt", "restart_from_callback_rejected");
        return false;
    }

    Stop();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = false;
        queue_.clear();
    }
    on_state_ = std::move(on_state);
    on_message_ = std::move(on_message);
    on_result_ = std::move(on_result);
    {
        std::lock_guard<std::mutex> lock(error_mutex_);
        last_error_.clear();
    }
    state_.store(MqttState::kConnecting, std::memory_order_relaxed);

    std::string log_detail = "host=" + settings.host + " port=" + std::to_string(settings.port);
    if (!settings.local_address.empty()) {
        log_detail += " local=" + settings.local_address;
    }
    Logger::Instance().Write(LogLevel::kInfo, "mqtt", "session_start", log_detail);

    try {
        worker_ = std::thread(&MqttClient::Run, this, settings);
    } catch (const std::system_error& error) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        state_.store(MqttState::kOffline, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(error_mutex_);
        last_error_ = std::string("无法启动 MQTT 工作线程：") + error.what();
        Logger::Instance().Write(LogLevel::kError, "mqtt", "worker_start_failed", last_error_);
        return false;
    }
    return true;
}

void MqttClient::Stop() {
    // 回调线程调用 Stop 会 std::thread::join 自身并终止进程；明确拒绝，由拥有者稍后收尾。
    if (worker_.joinable() && worker_.get_id() == std::this_thread::get_id()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        Logger::Instance().Write(LogLevel::kError, "mqtt", "stop_from_callback_rejected");
        return;
    }

    const bool was_joinable = worker_.joinable();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        // 工作线程最多在 select/recv 的 50 ms 超时或 backoff 条件变量处醒来；getaddrinfo
        // 的系统解析不可取消，主机名异常时 join 可能等到解析返回，这是已知边界。
        worker_.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }
    state_.store(MqttState::kOffline, std::memory_order_relaxed);
    if (was_joinable) {
        Logger::Instance().Write(LogLevel::kInfo, "mqtt", "session_stop");
    }
}

std::uint64_t MqttClient::Publish(const std::string& topic, std::string payload, int qos,
                                  int ttl_ms) {
    if (topic.empty() || topic.size() > 65535 || topic.find('\0') != std::string::npos ||
        (qos != 0 && qos != 1) || ttl_ms < 1 || ttl_ms > 1000 ||
        payload.size() > kMaximumPublishPayloadBytes) {
        // 这是高频入口，非法调用不逐条写盘；调用方可从返回 0 与本地诊断发现。
        return 0;
    }

    std::uint64_t request_id = 0;
    do {
        request_id = next_request_.fetch_add(1, std::memory_order_relaxed) + 1;
    } while (request_id == 0);

    Command command;
    command.type = Command::Type::kPublish;
    command.topic = topic;
    command.payload = std::move(payload);
    command.qos = qos;
    command.request_id = request_id;
    // TTL 从入队时刻起算，使用本机单调毫秒；只在工作线程出队时判断，不延长也不重放。
    command.deadline_ms = MonotonicMillis() + static_cast<std::int64_t>(ttl_ms);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const MqttState current = state_.load(std::memory_order_relaxed);
        if (stopping_ || current == MqttState::kOffline || current == MqttState::kError) {
            return 0;
        }
        // 满队列丢弃最旧命令，保证发布入口始终能接纳最新输入；被丢弃命令不再回调，
        // 只计入 publish_dropped，避免从任意线程调用 on_result 破坏回调线程约定。
        while (queue_.size() >= kMaximumQueuedCommands) {
            queue_.pop_front();
            dropped_.fetch_add(1, std::memory_order_relaxed);
        }
        queue_.push_back(std::move(command));
    }
    // notify 只用于让 backoff 中的工作线程尽早看到新命令；已连接时由 50 ms select
    // 轮询清空队列。队列溢出属于高频路径，只累计统计，不逐条写日志。
    wake_.notify_one();
    return request_id;
}

void MqttClient::Run(MqttSettings settings) {
    const auto should_stop = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopping_;
    };
    if (should_stop()) {
        return;
    }

    WinsockGuard winsock;
    if (!winsock.is_initialized()) {
        SetState(MqttState::kError,
                 SocketErrorText("Winsock 初始化", winsock.error_code()));
        return;
    }

    Session session;
    g_session = &session;
    const std::int64_t keep_alive_ms =
        static_cast<std::int64_t>(settings.keep_alive_sec) * 1000;
    int backoff_ms = kInitialReconnectDelayMs;
    bool is_first_attempt = true;
    bool fatal_exit = false;

    while (!should_stop()) {
        fatal_exit = false;
        if (is_first_attempt) {
            SetState(MqttState::kConnecting,
                     "正在连接 " + settings.host + ":" + std::to_string(settings.port));
        }
        session.fatal = false;
        session.error.clear();

        std::string error;
        if (!ConnectAndSubscribe(settings, &error)) {
            session.error = error;
            fatal_exit = session.fatal;
        } else {
            SetState(MqttState::kReady, std::string());
            backoff_ms = kInitialReconnectDelayMs;
            is_first_attempt = false;
            session.last_tx_ms = MonotonicMillis();
            session.ping_outstanding = false;

            // 已就绪会话的主循环：先清空发布队列，再接收数据，最后维持 keepalive。
            while (!should_stop() && session.alive) {
                FlushPending();
                if (!session.alive) {
                    break;
                }
                std::string drain_error;
                DrainIncoming(&drain_error);
                if (!drain_error.empty()) {
                    session.error = drain_error;
                    session.alive = false;
                    break;
                }
                if (!session.alive) {
                    break;
                }

                const std::int64_t now = MonotonicMillis();
                if (keep_alive_ms > 0) {
                    if (session.ping_outstanding &&
                        now - session.ping_sent_ms >= (keep_alive_ms * 3) / 2) {
                        session.error = "PINGRESP 超时，MQTT keepalive 判定链路失效";
                        session.alive = false;
                        break;
                    }
                    if (!session.ping_outstanding &&
                        now - session.last_tx_ms >= keep_alive_ms) {
                        std::string ping_error;
                        if (!SendPacket(session, 0xC0, std::string(), should_stop, &ping_error)) {
                            session.error = ping_error.empty() ? "发送 PINGREQ 失败" : ping_error;
                            session.alive = false;
                            break;
                        }
                        session.ping_outstanding = true;
                        session.ping_sent_ms = MonotonicMillis();
                    }
                }

                std::string wait_error;
                const WaitStatus status = WaitSocket(session.socket, true,
                                                     MonotonicMillis() + kPollIntervalMs,
                                                     should_stop, &wait_error);
                if (status == WaitStatus::kStopped) {
                    break;
                }
                if (status == WaitStatus::kError) {
                    session.error = wait_error.empty() ? "等待 socket 可读失败" : wait_error;
                    session.alive = false;
                    break;
                }
                // kTimeout 或 kReady 都回到循环顶部：前者响应命令队列/keepalive，
                // 后者由 DrainIncoming 读取数据。
            }

            if (should_stop() && session.alive) {
                SendDisconnectBestEffort(session);
            }
            // 读循环可能因协议错误设置 fatal；必须在关闭后决定是 kError 还是重连。
            fatal_exit = session.fatal;
            CloseSocket(session);
            if (should_stop()) {
                break;
            }
            if (fatal_exit) {
                SetState(MqttState::kError,
                         session.error.empty() ? "MQTT 会话发生不可恢复错误" : session.error);
                break;
            }
        }

        CloseSocket(session);
        if (should_stop()) {
            break;
        }
        if (fatal_exit) {
            SetState(MqttState::kError,
                     session.error.empty() ? "MQTT 会话发生不可恢复错误" : session.error);
            break;
        }

        ++reconnects_;
        SetState(MqttState::kReconnecting,
                 session.error.empty() ? "MQTT 连接已断开" : session.error);
        is_first_attempt = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (wake_.wait_for(lock, std::chrono::milliseconds(backoff_ms),
                               [this] { return stopping_; })) {
                break;
            }
        }
        backoff_ms = std::min(backoff_ms * 2, kMaximumReconnectDelayMs);
    }

    CloseSocket(session);
    g_session = nullptr;
    Logger::Instance().Write(LogLevel::kInfo, "mqtt", "worker_stopped");
}

bool MqttClient::ConnectAndSubscribe(const MqttSettings& settings, std::string* error) {
    if (error == nullptr) {
        return false;
    }
    error->clear();
    Session* session = g_session;
    if (session == nullptr) {
        *error = "内部错误：工作线程会话未初始化";
        return false;
    }
    CloseSocket(*session);
    session->fatal = false;
    session->error.clear();
    const auto should_stop = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopping_;
    };
    const auto fail = [session, error](const std::string& detail, bool fatal) {
        session->fatal = fatal;
        *error = detail;
        CloseSocket(*session);
        return false;
    };

    const std::int64_t deadline_ms = MonotonicMillis() + kHandshakeTimeoutMs;

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* addresses = nullptr;
    const std::string port_text = std::to_string(settings.port);
    const int resolve_result =
        getaddrinfo(settings.host.c_str(), port_text.c_str(), &hints, &addresses);
    if (resolve_result != 0) {
        *error = "无法解析 Broker 主机 " + settings.host + "（getaddrinfo 错误码 " +
                 std::to_string(resolve_result) + "）";
        return false;
    }
    struct AddrInfoDeleter {
        void operator()(addrinfo* value) const {
            if (value != nullptr) {
                freeaddrinfo(value);
            }
        }
    };
    std::unique_ptr<addrinfo, AddrInfoDeleter> address_guard(addresses);

    std::string last_connect_error;
    bool is_connected = false;
    for (addrinfo* candidate = addresses; candidate != nullptr; candidate = candidate->ai_next) {
        if (should_stop()) {
            *error = "已请求停止，未完成 TCP 连接";
            return false;
        }
        const SOCKET socket_handle =
            ::socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (socket_handle == INVALID_SOCKET) {
            last_connect_error = SocketErrorText("创建 TCP socket", WSAGetLastError());
            continue;
        }

        // connect 阶段使用非阻塞模式 + select，使 Stop 能在 50 ms 粒度打断握手；连接成功后
        // 恢复阻塞模式，并为 send/recv 设置 50 ms 超时，避免任何调用无限阻塞工作线程。
        u_long nonblocking = 1;
        if (ioctlsocket(socket_handle, FIONBIO, &nonblocking) == SOCKET_ERROR) {
            last_connect_error = SocketErrorText("设置 socket 非阻塞", WSAGetLastError());
            CloseRawSocket(socket_handle);
            continue;
        }

        if (!settings.local_address.empty()) {
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_port = 0;
            // InetPtonA 是 Winsock 对 inet_pton 的等价入口；只接受 IPv4，禁止回退到
            // 未绑定 socket，保证比赛流量从 settings.local_address 指定的网卡发出。
            if (InetPtonA(AF_INET, settings.local_address.c_str(), &local.sin_addr) != 1) {
                CloseRawSocket(socket_handle);
                return fail("MQTT local_address 不是合法 IPv4：" + settings.local_address, true);
            }
            if (::bind(socket_handle, reinterpret_cast<const sockaddr*>(&local),
                       static_cast<int>(sizeof(local))) == SOCKET_ERROR) {
                last_connect_error =
                    SocketErrorText("绑定本地 IPv4", WSAGetLastError()) +
                    " (" + settings.local_address + ")";
                CloseRawSocket(socket_handle);
                continue;
            }
        }

        if (::connect(socket_handle, candidate->ai_addr,
                      static_cast<int>(candidate->ai_addrlen)) == SOCKET_ERROR) {
            const int code = WSAGetLastError();
            if (code != WSAEWOULDBLOCK) {
                last_connect_error = SocketErrorText("连接 Broker", code);
                CloseRawSocket(socket_handle);
                continue;
            }
            std::string wait_error;
            const WaitStatus status =
                WaitSocket(socket_handle, false, deadline_ms, should_stop, &wait_error);
            if (status == WaitStatus::kStopped) {
                CloseRawSocket(socket_handle);
                *error = "已请求停止，TCP 连接未完成";
                return false;
            }
            if (status == WaitStatus::kTimeout) {
                CloseRawSocket(socket_handle);
                *error = "TCP 连接超时（CONNECT/SUBSCRIBE 共用 5000 ms 截止时间）";
                return false;
            }
            if (status == WaitStatus::kError) {
                CloseRawSocket(socket_handle);
                *error = wait_error;
                return false;
            }
            int socket_error = 0;
            int option_length = static_cast<int>(sizeof(socket_error));
            if (getsockopt(socket_handle, SOL_SOCKET, SO_ERROR,
                           reinterpret_cast<char*>(&socket_error), &option_length) ==
                SOCKET_ERROR) {
                last_connect_error = SocketErrorText("读取 TCP 连接结果", WSAGetLastError());
                CloseRawSocket(socket_handle);
                continue;
            }
            if (socket_error != 0) {
                last_connect_error = SocketErrorText("连接 Broker", socket_error);
                CloseRawSocket(socket_handle);
                continue;
            }
        }

        u_long blocking = 0;
        if (ioctlsocket(socket_handle, FIONBIO, &blocking) == SOCKET_ERROR) {
            last_connect_error = SocketErrorText("恢复 socket 阻塞模式", WSAGetLastError());
            CloseRawSocket(socket_handle);
            continue;
        }
        DWORD receive_timeout_ms = 50;
        if (setsockopt(socket_handle, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&receive_timeout_ms),
                       static_cast<int>(sizeof(receive_timeout_ms))) == SOCKET_ERROR) {
            last_connect_error = SocketErrorText("设置接收超时", WSAGetLastError());
            CloseRawSocket(socket_handle);
            continue;
        }
        DWORD send_timeout_ms = 50;
        if (setsockopt(socket_handle, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&send_timeout_ms),
                       static_cast<int>(sizeof(send_timeout_ms))) == SOCKET_ERROR) {
            last_connect_error = SocketErrorText("设置发送超时", WSAGetLastError());
            CloseRawSocket(socket_handle);
            continue;
        }
        BOOL no_delay = TRUE;
        if (setsockopt(socket_handle, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&no_delay),
                       static_cast<int>(sizeof(no_delay))) == SOCKET_ERROR) {
            // TCP_NODELAY 只影响小控制包延迟，失败不阻断连接；记录后继续。
            Logger::Instance().Write(LogLevel::kWarning, "mqtt", "tcp_nodelay_failed",
                                     SocketErrorText("设置 TCP_NODELAY", WSAGetLastError()));
        }
        session->socket = socket_handle;
        session->last_tx_ms = MonotonicMillis();
        is_connected = true;
        break;
    }

    if (!is_connected) {
        *error = last_connect_error.empty()
                     ? "无法连接 Broker " + settings.host + ":" + port_text
                     : last_connect_error;
        return false;
    }

    // CONNECT：clean session=1，无 Will/用户名/密码；keepalive 使用 MqttSettings 参数。
    std::string connect_body;
    connect_body.reserve(10U + 2U + settings.client_id.size());
    AppendU16(connect_body, 4);
    connect_body.append("MQTT", 4);
    connect_body.push_back(4);     // MQTT 3.1.1 protocol level
    connect_body.push_back(0x02);  // clean session
    AppendU16(connect_body, settings.keep_alive_sec);
    if (settings.client_id.empty() || settings.client_id.size() > 65535) {
        return fail("MQTT client_id 长度非法", true);
    }
    AppendU16(connect_body, static_cast<std::uint16_t>(settings.client_id.size()));
    connect_body.append(settings.client_id);
    std::string send_error;
    if (!SendPacket(*session, 0x10, connect_body, should_stop, &send_error)) {
        return fail(send_error, false);
    }

    const PublishHandler on_publish = [this](const std::string& topic,
                                             const std::string& payload) {
        DeliverMessage(topic, payload, on_message_, received_);
    };

    Packet connack;
    if (!WaitForPacket(*session, 2, "CONNACK", deadline_ms, false, on_publish, should_stop,
                       &connack, error)) {
        return fail(*error, session->fatal);
    }
    if (connack.body.size() != 2) {
        return fail("CONNACK 剩余长度必须为 2", true);
    }
    const unsigned char* connack_bytes =
        reinterpret_cast<const unsigned char*>(connack.body.data());
    if ((connack_bytes[0] & 0xFEU) != 0) {
        return fail("CONNACK 标志位包含保留位", true);
    }
    if ((connack_bytes[0] & 0x01U) != 0) {
        return fail("CONNACK session present=1 与 clean session=1 冲突", true);
    }
    const std::uint8_t connack_code = connack_bytes[1];
    if (connack_code != 0) {
        const bool fatal = connack_code != 3;  // 3=服务器不可用，可稍后重试。
        return fail("Broker 拒绝 MQTT 连接（CONNACK 返回码 " +
                        std::to_string(static_cast<unsigned int>(connack_code)) + "：" +
                        ConnAckText(connack_code) + "）",
                    fatal);
    }

    // 订阅官方全部接收 topic，QoS 1；一个 SUBSCRIBE 携带全部 filter，按同一 packet id
    // 等待 SUBACK，返回码数量必须与 filter 数一致。
    const std::vector<std::string> topics = ReceiveTopics();
    if (!topics.empty()) {
        const std::uint16_t packet_id = AllocatePacketId(*session);
        if (packet_id == 0) {
            return fail("没有可用的 MQTT packet id 用于 SUBSCRIBE", true);
        }
        std::string subscribe_body;
        AppendU16(subscribe_body, packet_id);
        for (const std::string& topic : topics) {
            if (topic.empty() || topic.size() > 65535) {
                return fail("接收 topic 名长度非法：" + topic, true);
            }
            AppendU16(subscribe_body, static_cast<std::uint16_t>(topic.size()));
            subscribe_body.append(topic);
            subscribe_body.push_back(1);  // 请求 QoS 1
        }
        if (!SendPacket(*session, 0x82, subscribe_body, should_stop, &send_error)) {
            return fail(send_error, false);
        }
        Packet suback;
        if (!WaitForPacket(*session, 9, "SUBACK", deadline_ms, true, on_publish, should_stop,
                           &suback, error)) {
            return fail(*error, session->fatal);
        }
        if (suback.body.size() < 2) {
            return fail("SUBACK 剩余长度不足", true);
        }
        std::uint16_t suback_id = 0;
        if (!ReadU16At(suback.body, 0, &suback_id) || suback_id != packet_id) {
            return fail("SUBACK packet id 与 SUBSCRIBE 不匹配", true);
        }
        const std::size_t code_count = suback.body.size() - 2;
        if (code_count != topics.size()) {
            return fail("SUBACK 返回码数量与订阅数不一致", true);
        }
        for (std::size_t index = 0; index < code_count; ++index) {
            const std::uint8_t code = static_cast<std::uint8_t>(suback.body[2 + index]);
            if (code == 0x80) {
                // 按工程约定：订阅拒绝上报为可重连错误，而不是永久 kError。
                return fail("订阅被拒绝：" + topics[index] + "（SUBACK 0x80）", false);
            }
            if (code > 2) {
                return fail("SUBACK 返回码 " + std::to_string(static_cast<unsigned int>(code)) +
                                " 非法",
                            true);
            }
        }
    }

    session->alive = true;
    session->last_tx_ms = MonotonicMillis();
    session->ping_outstanding = false;
    return true;
}

bool MqttClient::PublishNow(const Command& command, std::string* error) {
    if (error == nullptr) {
        return false;
    }
    error->clear();
    Session* session = g_session;
    if (session == nullptr || session->socket == INVALID_SOCKET || !session->alive) {
        *error = "MQTT 连接未就绪";
        return false;
    }
    const auto should_stop = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopping_;
    };

    std::string body;
    body.reserve(2U + command.topic.size() + 2U + command.payload.size());
    AppendU16(body, static_cast<std::uint16_t>(command.topic.size()));
    body.append(command.topic);
    std::uint16_t packet_id = 0;
    if (command.qos == 1) {
        packet_id = AllocatePacketId(*session);
        if (packet_id == 0) {
            *error = "没有可用的 MQTT packet id";
            return false;
        }
        AppendU16(body, packet_id);
    }
    body.append(command.payload);

    const std::uint8_t header =
        static_cast<std::uint8_t>(0x30U | (static_cast<unsigned int>(command.qos) << 1));
    if (!SendPacket(*session, header, body, should_stop, error)) {
        return false;
    }
    if (command.qos == 1) {
        // 只记录在途 packet id；PUBACK 到达由读循环移除，不阻塞后续命令，也不做重发。
        session->pending_publish_ids.insert(packet_id);
    }
    return true;
}

void MqttClient::DrainIncoming(std::string* error) {
    if (error == nullptr) {
        return;
    }
    error->clear();
    Session* session = g_session;
    if (session == nullptr || session->socket == INVALID_SOCKET) {
        *error = "MQTT 连接未就绪";
        return;
    }
    const auto should_stop = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopping_;
    };

    // 先排空 socket 当前可读数据；使用零超时 select，避免把工作线程阻塞在 recv。
    for (;;) {
        if (should_stop()) {
            *error = "已请求停止";
            return;
        }
        const PollResult polled = PollReadable(session->socket, error);
        if (polled == PollResult::kError) {
            session->alive = false;
            return;
        }
        if (polled == PollResult::kIdle) {
            break;
        }
        const RecvStatus received = ReceiveSome(*session, should_stop, error);
        if (received == RecvStatus::kClosed || received == RecvStatus::kError) {
            session->alive = false;
            return;
        }
        if (received == RecvStatus::kWouldBlock) {
            break;
        }
        if (session->rx_buffer.size() > kMaximumIncomingBytes + 5U) {
            *error = "MQTT 接收缓冲超过单条消息上限";
            session->alive = false;
            session->fatal = true;
            return;
        }
    }

    const PublishHandler on_publish = [this](const std::string& topic,
                                             const std::string& payload) {
        DeliverMessage(topic, payload, on_message_, received_);
    };
    Packet packet;
    for (;;) {
        if (should_stop()) {
            *error = "已请求停止";
            return;
        }
        const ParseResult parsed = TryParsePacket(session->rx_buffer, &packet, error);
        if (parsed == ParseResult::kIncomplete) {
            return;
        }
        if (parsed == ParseResult::kError) {
            session->alive = false;
            session->fatal = true;
            return;
        }
        if (!ConsumePacket(*session, packet, on_publish, should_stop, error)) {
            session->alive = false;
            return;
        }
        if (!error->empty()) {
            session->alive = false;
            return;
        }
    }
}

void MqttClient::FlushPending() {
    Session* session = g_session;
    if (session == nullptr || !session->alive) {
        return;
    }
    const auto should_stop = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopping_;
    };

    for (;;) {
        if (should_stop()) {
            return;
        }
        Command command;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || queue_.empty()) {
                return;
            }
            command = std::move(queue_.front());
            queue_.pop_front();
        }
        const std::int64_t now = MonotonicMillis();
        if (command.deadline_ms <= now) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            if (on_result_) {
                on_result_(command.request_id, false, "已过期：TTL 内未能发送");
            }
            continue;
        }
        std::string error;
        if (!PublishNow(command, &error)) {
            session->alive = false;
            session->error = error.empty() ? "发布失败" : error;
            if (on_result_) {
                on_result_(command.request_id, false, session->error);
            }
            return;
        }
        published_.fetch_add(1, std::memory_order_relaxed);
        if (on_result_) {
            // "sent" 只表示已交给本地 TCP，不表示 Broker 或机器人已执行；QoS1 的 PUBACK
            // 只记录在 pending_publish_ids 中，不额外回调。
            on_result_(command.request_id, true, "sent");
        }
    }
}

void MqttClient::SetState(MqttState state, const std::string& detail) {
    state_.store(state, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(error_mutex_);
        if (state == MqttState::kReconnecting || state == MqttState::kError) {
            last_error_ = detail;
        } else if (state == MqttState::kConnecting || state == MqttState::kReady) {
            last_error_.clear();
        }
    }
    const LogLevel level = state == MqttState::kError
                               ? LogLevel::kError
                               : (state == MqttState::kReconnecting ? LogLevel::kWarning
                                                                    : LogLevel::kInfo);
    std::string log_detail = std::string("state=") + StateName(state);
    if (!detail.empty()) {
        log_detail += " detail=" + detail;
    }
    Logger::Instance().Write(level, "mqtt", "state_changed", log_detail);
    if (on_state_) {
        on_state_(state, detail);
    }
}

std::string MqttClient::last_error() const {
    std::lock_guard<std::mutex> lock(error_mutex_);
    return last_error_;
}

MqttClient::Statistics MqttClient::statistics() const {
    Statistics result;
    result.published = published_.load(std::memory_order_relaxed);
    result.received = received_.load(std::memory_order_relaxed);
    result.publish_dropped = dropped_.load(std::memory_order_relaxed);
    result.reconnects = reconnects_.load(std::memory_order_relaxed);
    return result;
}

}  // namespace pip
