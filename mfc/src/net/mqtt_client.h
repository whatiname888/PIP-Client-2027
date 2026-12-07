#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace pip {

/** MQTT 会话连接状态；kError 表示配置或握手失败，需要用户重新发起。 */
enum class MqttState { kOffline, kConnecting, kReady, kReconnecting, kError };

/** 单次会话的连接参数；client_id 由机器人编号生成，不含机器信息。 */
struct MqttSettings {
    std::string host;              ///< broker 主机名或 IP，为空时直接拒绝启动。
    std::uint16_t port = 3333;     ///< TCP 端口 1–65535。
    std::string client_id;         ///< 显式连接身份，官方约定为机器人编号字符串。
    std::string local_address;     ///< 非空时绑定该本地 IPv4，禁止回退到其他接口。
    std::uint16_t keep_alive_sec = 30;  ///< MQTT keep-alive，秒。
    std::uint32_t robot_id = 0;    ///< 非零时校验 RobotStaticStatus 中的身份。
};

/** 收到的一条 PUBLISH；payload 为 protobuf 原始字节，topic 即消息名。 */
struct MqttMessage {
    std::string topic;
    std::string payload;
    std::int64_t received_ms = 0;  ///< 本机单调毫秒，只用于计算新鲜度。
};

/**
 * 官方 MQTT 3.1.1 客户端。
 *
 * 自有工作线程独占一条 TCP 连接，负责 CONNECT/CONNACK、SUBSCRIBE/SUBACK、QoS0/1 PUBLISH、
 * PINGREQ/PINGRESP 与断线重连；调用方线程只通过线程安全队列投递命令。所有回调都在
 * 工作线程执行，界面层必须自行切回 UI 线程（本项目的做法是 PostMessage）。
 *
 * 生命周期：Start 之后再 Stop；Stop 会关闭 socket、join 工作线程并丢弃未发送队列。
 * 析构隐含 Stop，禁止在回调内销毁本对象。
 */
class MqttClient final {
   public:
    using StateHandler = std::function<void(MqttState state, const std::string& detail)>;
    using MessageHandler = std::function<void(const MqttMessage& message)>;
    using ResultHandler = std::function<void(std::uint64_t request_id, bool sent,
                                             const std::string& detail)>;

    MqttClient();
    ~MqttClient();

    MqttClient(const MqttClient&) = delete;
    MqttClient& operator=(const MqttClient&) = delete;

    /**
     * 校验参数并异步建立连接；重复调用会先停止旧会话。
     *
     * 返回 true 只表示工作线程已启动，不代表 TCP 或 MQTT 握手成功；连接结果通过
     * StateHandler 报告。host 为空、端口越界或本地地址非法时返回 false。
     */
    bool Start(const MqttSettings& settings, StateHandler on_state, MessageHandler on_message,
               ResultHandler on_result);

    /** 同步停止：关闭 socket、清空队列并等待工作线程退出；可重复调用。 */
    void Stop();

    /**
     * 把一条 PUBLISH 放入发送队列，任意线程可调用。
     *
     * @param qos 0 或 1；官方实时控制为 0，状态类为 1。
     * @param ttl_ms 1–1000；入队后超过 TTL 仍未写出则丢弃并回调失败。
     * @return 本地请求号；0 表示被拒绝（未启动、队列已满或参数非法）。
     */
    std::uint64_t Publish(const std::string& topic, std::string payload, int qos, int ttl_ms);

    /** 当前状态快照，任意线程可读。 */
    MqttState state() const { return state_.load(std::memory_order_relaxed); }

    /** 最近一次错误快照，任意线程可读；不在日志中记录连接凭证。 */
    std::string last_error() const;

    /** 是否已完成 CONNACK 与订阅；只表示本地链路，不表示服务器已转发。 */
    bool IsConnected() const { return state_.load(std::memory_order_relaxed) == MqttState::kReady; }

    /** 累计收发计数，用于诊断页；不逐条记录负载。 */
    struct Statistics {
        std::uint64_t published = 0;
        std::uint64_t received = 0;
        std::uint64_t publish_dropped = 0;
        std::uint64_t reconnects = 0;
    };
    Statistics statistics() const;

   private:
    struct Command {
        enum class Type { kPublish, kStop } type = Type::kPublish;
        std::string topic;
        std::string payload;
        int qos = 0;
        std::uint64_t request_id = 0;
        std::int64_t deadline_ms = 0;
    };

    void Run(MqttSettings settings);
    bool ConnectAndSubscribe(const MqttSettings& settings, std::string* error);
    bool PublishNow(const Command& command, std::string* error);
    void DrainIncoming(std::string* error);
    void FlushPending();
    void SetState(MqttState state, const std::string& detail);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Command> queue_;
    bool stopping_ = false;

    std::thread worker_;
    std::atomic<MqttState> state_{MqttState::kOffline};
    mutable std::mutex error_mutex_;
    std::string last_error_;
    std::atomic<std::uint64_t> published_{0};
    std::atomic<std::uint64_t> received_{0};
    std::atomic<std::uint64_t> dropped_{0};
    std::atomic<std::uint64_t> reconnects_{0};
    std::atomic<std::uint64_t> next_request_{0};

    StateHandler on_state_;
    MessageHandler on_message_;
    ResultHandler on_result_;
};

}  // namespace pip
