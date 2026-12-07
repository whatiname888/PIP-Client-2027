#include "video/video_receiver.h"

#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/logger.h"
#include "common/strings.h"
#include "video/hevc_decoder.h"

namespace pip {
namespace {

/**
 * 官方 RMUL 图传 UDP 分片格式（逐字节对照 src/video/video_assembler.cpp:55-60，
 * 并与 docs/mfc/spec/platform_spec.md §1.3 一致）：
 *
 *   偏移  长度  字节序  字段含义
 *   0     2     大端    frame_id：16 位帧编号；每帧递增，回绕按 RFC1982 半区间比较
 *   2     2     大端    fragment_index：当前帧内分片序号；线上值 = 逻辑序号 + index_base
 *   4     4     大端    frame_total_bytes：整帧 HEVC 负载字节数（不含 8 字节头）
 *   8     n     -       分片负载；单包 n <= 1392，帧内允许变长分片
 *
 * 协议没有独立的“分片标志位”“分片总数”或“校验和”字段：是否为最后一片只能由
 * “累计负载字节 == frame_total_bytes”判断；首片逻辑序号是否为 0 由 settings.index_base
 * （0/1）换算。只有累计字节相等且逻辑序号 0..n-1 连续时才输出整帧，绝不把缺片数据
 * 交给解码器。
 *
 * 工程限制（不是官方默认值）：单包 (8,1400]、单帧 <=2 MiB、单帧 <=4096 片、
 * 最多 4 帧在途、单帧 150 ms 组帧期限。
 */
constexpr std::size_t kDatagramHeaderBytes = 8;
constexpr int kMaxDatagramBytes = 1400;
constexpr int kReceiveTimeoutMs = 5;
constexpr std::uint32_t kMaxFrameBytes = 2 * 1024 * 1024;
constexpr int kMaxFragments = 4096;
constexpr std::size_t kMaxFramesInFlight = 4;
constexpr std::int64_t kAssemblyTimeoutMs = 150;
constexpr std::int64_t kSourceTimeoutMs = 1000;
constexpr std::int64_t kDecodeTimeoutMs = 1000;
constexpr std::int64_t kStatisticsIntervalMs = 1000;
constexpr std::size_t kRetiredLimit = 256;

std::uint16_t ReadU16BigEndian(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t ReadU32BigEndian(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

/** 严格数字 IPv4 字面量校验；Start 在 WSAStartup 之前使用，因此不调用 Winsock。 */
bool IsIpv4Literal(const std::string& text) {
    int parts = 0;
    int value = 0;
    int digits = 0;
    for (const char character : text) {
        if (character == '.') {
            if (digits == 0 || value > 255 || parts >= 3) {
                return false;
            }
            ++parts;
            digits = 0;
            value = 0;
            continue;
        }
        if (character < '0' || character > '9') {
            return false;
        }
        value = value * 10 + (character - '0');
        ++digits;
        if (digits > 3) {
            return false;
        }
    }
    return parts == 3 && digits > 0 && value <= 255;
}

bool ValidVideoSettings(const VideoSettings& settings, std::string* error) {
    if (!IsIpv4Literal(settings.address)) {
        *error = "监听地址必须是数字 IPv4（例如 0.0.0.0）";
        return false;
    }
    // VideoSettings::port 是 uint16_t；0 表示未配置，其余值都在合法范围内。
    if (settings.port == 0) {
        *error = "监听端口必须在 1-65535 之间";
        return false;
    }
    if (settings.index_base != 0 && settings.index_base != 1) {
        *error = "分片起始序号只能是 0 或 1";
        return false;
    }
    return true;
}

std::string WinsockErrorText(const char* action, int code) {
    return std::string(action) + "，Winsock 错误码 " + std::to_string(code);
}

/**
 * 单个 VideoReceiver 会话的内部运行时。
 *
 * video_receiver.h 没有 socket、启动结果或“清屏/重开参考链”标志的成员，但：
 *  - Stop 必须能从 UI 线程 shutdown 接收线程正在使用的 socket；
 *  - Start 必须同步拿到 bind 与 HEVC 初始化结果，才能按头文件契约返回 false；
 *  - 解码线程必须在来源超时后丢弃参考帧、在无输出超时后清空显示邮箱。
 * 因此用 this 指针索引这个进程内控制块。收包热路径只读原子标志，不持全局锁；
 * 控制块由 Start 注册、Stop（或启动失败清理）注销，工作线程各持 shared_ptr，
 * 注销后仍能安全完成收尾。
 */
struct SessionRuntime {
    std::mutex mutex;  ///< 保护 socket 与启动字段；不保护热路径队列/统计。
    std::condition_variable startup_cv;
    SOCKET socket = INVALID_SOCKET;
    bool receive_done = false;
    bool receive_ok = false;
    std::string receive_error;
    bool decoder_done = false;
    bool decoder_ok = false;
    std::string decoder_error;
    std::atomic<bool> clear_frame_requested{false};    ///< 请求清空显示邮箱并回调界面。
    std::atomic<bool> decoder_reset_requested{false};  ///< 请求丢弃参考帧，等待关键帧。
    std::atomic<std::int64_t> last_decoded_ms{0};      ///< 最近成功解码的单调毫秒。
};

std::mutex g_runtime_mutex;
std::unordered_map<const VideoReceiver*, std::shared_ptr<SessionRuntime>> g_runtimes;

void RegisterSessionRuntime(const VideoReceiver* receiver,
                            const std::shared_ptr<SessionRuntime>& runtime) {
    std::lock_guard lock(g_runtime_mutex);
    g_runtimes[receiver] = runtime;
}

std::shared_ptr<SessionRuntime> FindSessionRuntime(const VideoReceiver* receiver) {
    std::lock_guard lock(g_runtime_mutex);
    const auto entry = g_runtimes.find(receiver);
    return entry == g_runtimes.end() ? nullptr : entry->second;
}

void UnregisterSessionRuntime(const VideoReceiver* receiver) {
    std::lock_guard lock(g_runtime_mutex);
    g_runtimes.erase(receiver);
}

/** Stop/启动失败清理时唤醒阻塞在 recvfrom 的接收线程；只 shutdown，不 close。 */
void ShutdownSessionSocket(const VideoReceiver* receiver) {
    const auto runtime = FindSessionRuntime(receiver);
    if (!runtime) {
        return;
    }
    std::lock_guard lock(runtime->mutex);
    if (runtime->socket != INVALID_SOCKET) {
        ::shutdown(runtime->socket, SD_BOTH);
    }
}

void FinishReceiveStartup(const std::shared_ptr<SessionRuntime>& runtime, bool ok,
                          std::string error) {
    {
        std::lock_guard lock(runtime->mutex);
        runtime->receive_done = true;
        runtime->receive_ok = ok;
        runtime->receive_error = std::move(error);
    }
    runtime->startup_cv.notify_all();
}

void FinishDecoderStartup(const std::shared_ptr<SessionRuntime>& runtime, bool ok,
                          std::string error) {
    {
        std::lock_guard lock(runtime->mutex);
        runtime->decoder_done = true;
        runtime->decoder_ok = ok;
        runtime->decoder_error = std::move(error);
    }
    runtime->startup_cv.notify_all();
}

/** 等待接收/解码线程报告初始化结果；超时按失败处理，调用方负责 join。 */
bool WaitForStartup(const std::shared_ptr<SessionRuntime>& runtime, bool receive_stage,
                    std::string* error) {
    std::unique_lock lock(runtime->mutex);
    const bool is_signaled = runtime->startup_cv.wait_for(
        lock, std::chrono::seconds(5), [&runtime, receive_stage] {
            return receive_stage ? runtime->receive_done : runtime->decoder_done;
        });
    if (!is_signaled) {
        if (error) {
            *error = receive_stage ? "UDP 监听初始化超时" : "HEVC 解码器初始化超时";
        }
        return false;
    }
    const bool ok = receive_stage ? runtime->receive_ok : runtime->decoder_ok;
    if (error) {
        *error = receive_stage ? runtime->receive_error : runtime->decoder_error;
    }
    return ok;
}

/**
 * 单来源官方 UDP 重组器；只在接收线程调用，不需要内部锁。
 *
 * 逐条移植 src/video/video_assembler.cpp 的校验与淘汰规则：支持变长分片、帧号回绕、
 * 同编号重复片、4 帧在途预算和 150ms 期限。区别仅是这里不对外暴露 invalid/duplicate/
 * incomplete 计数，因为 VideoStatistics 没有对应字段。
 */
class Reassembler final {
   public:
    explicit Reassembler(int index_base) : index_base_(index_base) {}

    /** 来源切换/超时后清空全部在途状态与“已拒绝”历史。 */
    void Reset() {
        frames_.clear();
        retired_.clear();
        has_output_ = false;
        last_output_ = 0;
    }

    /** 丢弃超过 150ms 未组完的帧，并让该帧号在当前编号窗口内不再被接受。 */
    void Expire(std::int64_t now_ms) {
        std::vector<std::uint16_t> expired;
        for (const auto& entry : frames_) {
            if (now_ms - entry.second.started_ms > kAssemblyTimeoutMs) {
                expired.push_back(entry.first);
            }
        }
        for (const auto frame_id : expired) {
            Retire(frame_id);
        }
    }

    /** 当前在途帧数量；用于判断首个数据报是否进入组帧并据此锁定来源。 */
    std::size_t pending_count() const { return frames_.size(); }

    /**
     * 校验并复制一个数据报。
     *
     * @return 组帧完成时返回完整 HEVC 负载；非法、重复、未完成或已过期返回空。
     */
    std::vector<std::uint8_t> Push(const std::uint8_t* datagram, std::size_t length,
                                   std::int64_t now_ms) {
        Expire(now_ms);
        if (length <= kDatagramHeaderBytes ||
            length > static_cast<std::size_t>(kMaxDatagramBytes)) {
            return {};
        }
        const std::uint16_t frame_id = ReadU16BigEndian(datagram);
        const int index = static_cast<int>(ReadU16BigEndian(datagram + 2)) - index_base_;
        const std::uint32_t frame_size = ReadU32BigEndian(datagram + 4);
        if (frame_size == 0 || frame_size > kMaxFrameBytes || index < 0 ||
            index >= kMaxFragments || static_cast<std::uint32_t>(index) >= frame_size ||
            static_cast<std::uint32_t>(length - kDatagramHeaderBytes) > frame_size) {
            return {};
        }
        if (retired_.contains(frame_id) || (has_output_ && !Newer(frame_id, last_output_))) {
            return {};
        }

        auto frame_entry = frames_.find(frame_id);
        if (frame_entry == frames_.end()) {
            if (frames_.size() == kMaxFramesInFlight) {
                const auto oldest = std::min_element(
                    frames_.begin(), frames_.end(), [](const auto& left, const auto& right) {
                        return left.second.started_ms < right.second.started_ms;
                    });
                Retire(oldest->first);
            }
            Frame fresh;
            fresh.size = frame_size;
            fresh.started_ms = now_ms;
            frame_entry = frames_.emplace(frame_id, std::move(fresh)).first;
        }
        Frame& frame = frame_entry->second;

        std::vector<std::uint8_t> payload(datagram + kDatagramHeaderBytes, datagram + length);
        if (frame.size != frame_size ||
            (frame.parts.contains(index) && frame.parts.at(index) != payload)) {
            Retire(frame_id);
            return {};
        }
        if (frame.parts.contains(index)) {
            return {};  // 相同分片重发：忽略，不改变在途帧。
        }
        frame.received_bytes += static_cast<std::uint32_t>(payload.size());
        if (frame.received_bytes > frame_size) {
            Retire(frame_id);
            return {};
        }
        frame.parts.emplace(index, std::move(payload));
        if (frame.received_bytes != frame_size) {
            return {};
        }
        // 字节数相等仍可能缺片/序号不连续；必须 0..n-1 全部到齐才允许输出。
        if (frame.parts.begin()->first != 0 ||
            frame.parts.rbegin()->first != static_cast<int>(frame.parts.size()) - 1) {
            Retire(frame_id);
            return {};
        }

        std::vector<std::uint8_t> output;
        output.reserve(frame_size);
        for (const auto& part : frame.parts) {
            output.insert(output.end(), part.second.begin(), part.second.end());
        }
        last_output_ = frame_id;
        has_output_ = true;
        Retire(frame_id);
        // 已输出的帧之后，所有不比它新的在途帧都不可能再被使用，立即淘汰。
        std::vector<std::uint16_t> stale;
        for (const auto& entry : frames_) {
            if (!Newer(entry.first, frame_id)) {
                stale.push_back(entry.first);
            }
        }
        for (const auto stale_id : stale) {
            Retire(stale_id);
        }
        return output;
    }

   private:
    struct Frame {
        std::uint32_t size = 0;
        std::int64_t started_ms = 0;
        std::uint32_t received_bytes = 0;
        std::map<int, std::vector<std::uint8_t>> parts;  ///< 逻辑分片号 -> 负载，按序输出。
    };

    /** RFC 1982 半区间比较；16 位帧号回绕后仍能判断候选是否比 previous 新。 */
    static bool Newer(std::uint16_t candidate, std::uint16_t previous) {
        const auto distance = static_cast<std::uint16_t>(candidate - previous);
        return distance != 0 && distance < 32768;
    }

    void Retire(std::uint16_t frame_id) {
        frames_.erase(frame_id);
        retired_.insert(frame_id);
        // 只保留当前编号附近的拒绝记录，避免长时间运行无限增长或阻碍完整回绕。
        if (retired_.size() > kRetiredLimit) {
            for (auto it = retired_.begin(); it != retired_.end();) {
                if (Newer(frame_id, *it) && static_cast<std::uint16_t>(frame_id - *it) > 128) {
                    it = retired_.erase(it);
                } else {
                    ++it;
                }
            }
            if (retired_.size() > kRetiredLimit) {
                retired_.clear();
                retired_.insert(frame_id);
            }
        }
    }

    int index_base_;
    std::map<std::uint16_t, Frame> frames_;
    std::set<std::uint16_t> retired_;
    bool has_output_ = false;
    std::uint16_t last_output_ = 0;
};

/** 设置 UDP 选项并绑定监听地址；只由接收线程调用，失败写入中文原因。 */
bool ConfigureReceiveSocket(SOCKET socket, const VideoSettings& settings, std::string* error) {
    // 与 Qt 的 DontShareAddress 等价：独占绑定，阻止其它进程同时占用图传端口。
    // 不使用 SO_REUSEADDR——Windows 上它允许端口共享，会让第二个实例悄悄收不到包。
    BOOL exclusive_address = TRUE;
    if (::setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive_address),
                     static_cast<int>(sizeof(exclusive_address))) == SOCKET_ERROR) {
        *error = WinsockErrorText("设置 SO_EXCLUSIVEADDRUSE 失败", WSAGetLastError());
        return false;
    }
    // 8 MiB 只是请求值，实际容量由 Windows 裁剪；失败不阻断接收。
    int receive_buffer = 8 * 1024 * 1024;
    ::setsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receive_buffer),
                 static_cast<int>(sizeof(receive_buffer)));
    // 5ms 超时让收包线程定期检查停止、来源超时与 1 秒统计；shutdown 也会立即唤醒 recvfrom。
    DWORD timeout_ms = kReceiveTimeoutMs;
    if (::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&timeout_ms),
                     static_cast<int>(sizeof(timeout_ms))) == SOCKET_ERROR) {
        *error = WinsockErrorText("设置 UDP 接收超时失败", WSAGetLastError());
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(settings.port);
    if (InetPtonA(AF_INET, settings.address.c_str(), &address.sin_addr) != 1) {
        *error = "监听地址不是合法的数字 IPv4：" + settings.address;
        return false;
    }
    if (::bind(socket, reinterpret_cast<const sockaddr*>(&address),
               static_cast<int>(sizeof(address))) == SOCKET_ERROR) {
        *error = "UDP 绑定 " + settings.address + ":" + std::to_string(settings.port) +
                 " 失败，Winsock 错误码 " + std::to_string(WSAGetLastError());
        return false;
    }
    return true;
}

}  // namespace

VideoReceiver::VideoReceiver() = default;

VideoReceiver::~VideoReceiver() { Stop(); }

bool VideoReceiver::Start(const VideoSettings& settings, FrameHandler on_frame,
                          StatisticsHandler on_statistics, std::wstring* error) {
    if (running_.load(std::memory_order_relaxed)) {
        if (error) {
            error->clear();
        }
        return true;
    }
    // 清理上一次会话（可能因错误已自行停止）遗留的线程与队列。
    Stop();

    /**
     * 启动失败清理：与 Stop 相同的 join/清空顺序，但保留“图传启动失败”状态供界面显示。
     * 不从工作线程调用；所有可 join 的线程在这里回收。
     */
    auto reject = [&](const std::string& message) {
        running_.store(false, std::memory_order_relaxed);
        {
            std::lock_guard lock(queue_mutex_);
            stopping_ = true;
        }
        queue_wake_.notify_all();
        ShutdownSessionSocket(this);
        if (receive_thread_.joinable()) {
            receive_thread_.join();
        }
        if (decode_thread_.joinable()) {
            decode_thread_.join();
        }
        {
            std::lock_guard lock(queue_mutex_);
            decode_queue_.clear();
            stopping_ = false;
        }
        {
            std::lock_guard lock(frame_mutex_);
            latest_frame_.reset();
        }
        UnregisterSessionRuntime(this);
        on_frame_ = {};
        on_statistics_ = {};
        {
            std::lock_guard lock(status_mutex_);
            error_ = message;
            status_ = "图传启动失败：" + message;
        }
        Logger::Instance().Write(LogLevel::kError, "video", "start_failed", message);
        if (error) {
            *error = ToWide(message);
        }
        return false;
    };

    std::string validation_error;
    if (!ValidVideoSettings(settings, &validation_error)) {
        return reject(validation_error);
    }

    const auto runtime = std::make_shared<SessionRuntime>();

    {
        std::lock_guard lock(queue_mutex_);
        decode_queue_.clear();
        stopping_ = false;
    }
    {
        std::lock_guard lock(frame_mutex_);
        latest_frame_.reset();
    }
    {
        std::lock_guard lock(status_mutex_);
        statistics_ = VideoStatistics{};
        error_.clear();
        status_ = "正在监听 " + settings.address + ":" + std::to_string(settings.port);
    }
    on_frame_ = std::move(on_frame);
    on_statistics_ = std::move(on_statistics);
    expected_address_ = settings.address;
    // VideoSettings 没有机器人编号字段；保留成员为零，避免把来源 IP 当身份。
    expected_robot_id_ = 0;

    // 所有可能抛异常的字符串/回调准备完成后才注册控制块；此后失败统一走 reject 注销。
    RegisterSessionRuntime(this, runtime);
    running_.store(true, std::memory_order_relaxed);
    try {
        receive_thread_ = std::thread(&VideoReceiver::ReceiveLoop, this, settings);
    } catch (const std::system_error& exception) {
        return reject("无法创建 UDP 接收线程：" + std::string(exception.what()));
    }

    std::string startup_error;
    if (!WaitForStartup(runtime, true, &startup_error)) {
        if (startup_error.empty()) {
            startup_error = "UDP 监听初始化失败";
        }
        return reject(startup_error);
    }
    // 绑定成功后接收线程仍可能在启动窗口内因 recvfrom 致命错误自行停止。
    if (!running_.load(std::memory_order_relaxed)) {
        const std::string runtime_error = this->error();
        return reject(runtime_error.empty() ? "UDP 接收线程在启动阶段停止" : runtime_error);
    }

    try {
        decode_thread_ = std::thread(&VideoReceiver::DecodeLoop, this);
    } catch (const std::system_error& exception) {
        return reject("无法创建 HEVC 解码线程：" + std::string(exception.what()));
    }
    if (!WaitForStartup(runtime, false, &startup_error)) {
        if (startup_error.empty()) {
            startup_error = "HEVC 解码器初始化失败";
        }
        return reject(startup_error);
    }
    // 解码器初始化成功后会话仍可能已因接收侧错误停止；不能在此时报告启动成功。
    if (!running_.load(std::memory_order_relaxed)) {
        const std::string runtime_error = this->error();
        return reject(runtime_error.empty() ? "图传会话在启动阶段停止" : runtime_error);
    }

    Logger::Instance().Write(LogLevel::kInfo, "video", "session_started",
                             "{\"address\":\"" + settings.address + "\",\"port\":" +
                                 std::to_string(settings.port) + ",\"index_base\":" +
                                 std::to_string(settings.index_base) + "}");
    if (error) {
        error->clear();
    }
    return true;
}

void VideoReceiver::Stop() {
    // 先置停止并唤醒所有等待者，再唤醒 socket；两个 join 保证回调不会再访问调用方对象。
    const bool was_active = running_.exchange(false, std::memory_order_relaxed) ||
                            receive_thread_.joinable() || decode_thread_.joinable();
    {
        std::lock_guard lock(queue_mutex_);
        stopping_ = true;
    }
    queue_wake_.notify_all();
    ShutdownSessionSocket(this);
    if (receive_thread_.joinable()) {
        receive_thread_.join();
    }
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    {
        std::lock_guard lock(queue_mutex_);
        decode_queue_.clear();
        // 下一次 Start 复用同一对象；只有在两个线程都已 join 后才能清除停止位。
        stopping_ = false;
    }
    {
        std::lock_guard lock(frame_mutex_);
        latest_frame_.reset();
    }
    UnregisterSessionRuntime(this);
    // 回调可能捕获 UI 对象；join 后清空，避免下个会话前保留悬空引用。
    on_frame_ = {};
    on_statistics_ = {};
    {
        std::lock_guard lock(status_mutex_);
        statistics_.fps = -1;
        statistics_.width = 0;
        statistics_.height = 0;
        statistics_.source_address.clear();
        statistics_.source_port = 0;
        status_ = error_.empty() ? "已停止" : "已停止；最近错误：" + error_;
    }
    if (was_active) {
        Logger::Instance().Write(LogLevel::kInfo, "video", "session_stopped");
    }
}

std::shared_ptr<const VideoFrame> VideoReceiver::TakeLatestFrame() {
    // 只读单槽邮箱，不移除槽位：界面每次收到 kBackendFrame 都可能重取，若取走即清空，
    // 多条唤醒消息中后到的空结果会把 ArenaView 刚显示的同一帧误清掉。槽位只在解码线程
    // 发布新帧/清屏或 Stop 时改变，重复返回同一 shared_ptr 是安全的。
    std::lock_guard lock(frame_mutex_);
    return latest_frame_;
}

VideoStatistics VideoReceiver::statistics() const {
    std::lock_guard lock(status_mutex_);
    return statistics_;
}

std::string VideoReceiver::status() const {
    std::lock_guard lock(status_mutex_);
    return status_;
}

std::string VideoReceiver::error() const {
    std::lock_guard lock(status_mutex_);
    return error_;
}

void VideoReceiver::SetError(const std::string& error) {
    {
        std::lock_guard lock(status_mutex_);
        error_ = error;
        status_ = "图传错误：" + error;
        statistics_.fps = -1;
        statistics_.source_address.clear();
        statistics_.source_port = 0;
    }
    running_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard lock(queue_mutex_);
        stopping_ = true;
    }
    queue_wake_.notify_all();
    // 工作线程不能 join 自己；这里只停止并唤醒，线程回收交给 UI 线程 Stop/下一次 Start。
    ShutdownSessionSocket(this);
    Logger::Instance().Write(LogLevel::kError, "video", "session_error", error);
}

void VideoReceiver::UpdateSource(const std::string& address, int port) {
    std::lock_guard lock(status_mutex_);
    statistics_.source_address = address;
    statistics_.source_port = port;
}

void VideoReceiver::PublishFrame(std::shared_ptr<VideoFrame> frame) {
    if (!frame) {
        return;
    }
    {
        std::lock_guard lock(frame_mutex_);
        latest_frame_ = std::move(frame);
    }
    // 只在解码线程调用；界面层必须在回调里 PostMessage 切回 UI 线程。
    if (on_frame_) {
        on_frame_();
    }
}

void VideoReceiver::ReceiveLoop(VideoSettings settings) {
    const auto runtime = FindSessionRuntime(this);
    if (!runtime) {
        return;
    }

    WSADATA wsa_data{};
    const int startup_result = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (startup_result != 0) {
        FinishReceiveStartup(runtime, false,
                             WinsockErrorText("WSAStartup 初始化失败", startup_result));
        return;
    }

    SOCKET socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket == INVALID_SOCKET) {
        FinishReceiveStartup(runtime, false,
                             WinsockErrorText("无法创建 UDP socket", WSAGetLastError()));
        ::WSACleanup();
        return;
    }

    std::string setup_error;
    if (!ConfigureReceiveSocket(socket, settings, &setup_error)) {
        FinishReceiveStartup(runtime, false, setup_error);
        ::closesocket(socket);
        ::WSACleanup();
        return;
    }
    {
        std::lock_guard lock(runtime->mutex);
        runtime->socket = socket;
        runtime->receive_ok = true;
        runtime->receive_done = true;
    }
    runtime->startup_cv.notify_all();

    Reassembler assembler(settings.index_base);
    std::vector<std::uint8_t> buffer(65535);  // UDP 最大数据报；协议层再限制到 1400。
    IN_ADDR source_address{};
    std::uint16_t source_port = 0;
    bool has_source = false;
    std::string source_text;
    std::int64_t last_packet_ms = -1;
    std::int64_t next_statistics_ms = MonotonicMillis() + kStatisticsIntervalMs;
    std::int64_t last_statistics_ms = MonotonicMillis();
    std::uint64_t last_reported_decoded = 0;

    while (true) {
        const std::int64_t now_ms = MonotonicMillis();
        {
            std::lock_guard lock(queue_mutex_);
            if (stopping_) {
                break;
            }
        }

        assembler.Expire(now_ms);

        // 来源停包超过 1 秒：解除锁定、清空在途帧/解码队列/画面，允许发送端重启后重锁。
        if (has_source && last_packet_ms >= 0 && now_ms - last_packet_ms > kSourceTimeoutMs) {
            has_source = false;
            source_address = IN_ADDR{};
            source_port = 0;
            source_text.clear();
            last_packet_ms = -1;
            assembler.Reset();
            UpdateSource(std::string(), 0);
            runtime->decoder_reset_requested.store(true, std::memory_order_relaxed);
            runtime->last_decoded_ms.store(0, std::memory_order_relaxed);
            {
                std::lock_guard lock(queue_mutex_);
                decode_queue_.clear();
            }
            runtime->clear_frame_requested.store(true, std::memory_order_relaxed);
            queue_wake_.notify_all();
            {
                std::lock_guard lock(status_mutex_);
                statistics_.fps = -1;
                statistics_.width = 0;
                statistics_.height = 0;
                status_ = "图传中断，等待画面";
                last_reported_decoded = statistics_.frames_decoded;
            }
            last_statistics_ms = now_ms;
            Logger::Instance().Write(LogLevel::kWarning, "video", "source_timeout");
        }

        // 曾经成功解码但 1 秒没有新画面：清空显示，避免旧帧冒充实时画面。
        const std::int64_t last_decoded_ms =
            runtime->last_decoded_ms.load(std::memory_order_relaxed);
        if (last_decoded_ms > 0 && now_ms - last_decoded_ms > kDecodeTimeoutMs) {
            runtime->last_decoded_ms.store(0, std::memory_order_relaxed);
            runtime->clear_frame_requested.store(true, std::memory_order_relaxed);
            queue_wake_.notify_all();
            {
                std::lock_guard lock(status_mutex_);
                statistics_.fps = 0;
                statistics_.width = 0;
                statistics_.height = 0;
                status_ = "图传中断，等待画面";
                last_reported_decoded = statistics_.frames_decoded;
            }
            last_statistics_ms = now_ms;
            Logger::Instance().Write(LogLevel::kWarning, "video", "output_timeout");
        }

        // 统计快照每 1 秒发布一次；解码线程与收包线程只在自己字段上写入 statistics_。
        if (now_ms >= next_statistics_ms) {
            VideoStatistics snapshot;
            {
                std::lock_guard lock(status_mutex_);
                snapshot = statistics_;
                const std::int64_t elapsed_ms = now_ms - last_statistics_ms;
                if (elapsed_ms >= 500) {
                    const std::uint64_t decoded_delta =
                        snapshot.frames_decoded >= last_reported_decoded
                            ? snapshot.frames_decoded - last_reported_decoded
                            : 0;
                    snapshot.fps = static_cast<int>(
                        (decoded_delta * 1000 + static_cast<std::uint64_t>(elapsed_ms) / 2) /
                        static_cast<std::uint64_t>(elapsed_ms));
                } else {
                    snapshot.fps = -1;
                }
                statistics_.fps = snapshot.fps;
                last_reported_decoded = snapshot.frames_decoded;
            }
            last_statistics_ms = now_ms;
            next_statistics_ms = now_ms + kStatisticsIntervalMs;
            if (on_statistics_) {
                on_statistics_(snapshot);
            }
        }

        sockaddr_in from{};
        int from_length = static_cast<int>(sizeof(from));
        const int length =
            ::recvfrom(socket, reinterpret_cast<char*>(buffer.data()),
                       static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr*>(&from),
                       &from_length);
        if (length == SOCKET_ERROR) {
            const int code = WSAGetLastError();
            bool is_stopping = false;
            {
                std::lock_guard lock(queue_mutex_);
                is_stopping = stopping_;
            }
            if (is_stopping) {
                break;
            }
            if (code == WSAETIMEDOUT || code == WSAEWOULDBLOCK) {
                continue;
            }
            // UDP 的 ICMP 端口不可达等瞬态错误可能表现为这些错误码；继续等待下一包。
            if (code == WSAEINTR || code == WSAECONNRESET || code == WSAENETRESET) {
                continue;
            }
            SetError(WinsockErrorText("UDP 接收失败", code));
            break;
        }

        const std::int64_t received_ms = MonotonicMillis();
        const bool is_from_source =
            has_source && from.sin_addr.s_addr == source_address.s_addr &&
            ntohs(from.sin_port) == source_port;
        if (has_source && !is_from_source) {
            continue;  // 锁定后其他发送端的数据报直接丢弃，不计数、不进入重组器。
        }
        if (is_from_source) {
            std::lock_guard lock(status_mutex_);
            ++statistics_.datagrams;
            statistics_.bytes += static_cast<std::uint64_t>(length);
        }
        if (length <= static_cast<int>(kDatagramHeaderBytes) || length > kMaxDatagramBytes) {
            // 长度非法包不改变来源锁定；已锁定来源仍计入 datagrams/bytes。
            continue;
        }

        std::vector<std::uint8_t> unit =
            assembler.Push(buffer.data(), static_cast<std::size_t>(length), received_ms);
        if (unit.empty() && assembler.pending_count() == 0) {
            continue;
        }
        if (!has_source) {
            // 第一个能进入组帧（或已有在途分片）的数据报才锁定来源，而不是任意包。
            has_source = true;
            source_address = from.sin_addr;
            source_port = ntohs(from.sin_port);
            char address_text[INET_ADDRSTRLEN]{};
            if (InetNtopA(AF_INET, &from.sin_addr, address_text, sizeof(address_text)) ==
                nullptr) {
                address_text[0] = '?';
            }
            source_text.assign(address_text);
            UpdateSource(source_text, static_cast<int>(source_port));
            {
                std::lock_guard lock(status_mutex_);
                ++statistics_.datagrams;
                statistics_.bytes += static_cast<std::uint64_t>(length);
            }
            Logger::Instance().Write(LogLevel::kInfo, "video", "source_locked",
                                     "{\"address\":\"" + source_text + "\",\"port\":" +
                                         std::to_string(source_port) + "}");
        }
        last_packet_ms = received_ms;

        if (unit.empty()) {
            continue;
        }
        {
            std::lock_guard lock(status_mutex_);
            ++statistics_.frames_assembled;
        }

        AssembledFrame assembled;
        assembled.hevc = std::move(unit);
        assembled.captured_ms = MonotonicMillis();
        bool was_dropped = false;
        {
            std::lock_guard lock(queue_mutex_);
            // 有界队列：满 3 个时丢最旧，保留最新组帧；丢弃只影响待解码参考链。
            if (decode_queue_.size() >= kMaxDecodeQueue) {
                decode_queue_.pop_front();
                was_dropped = true;
            }
            decode_queue_.push_back(std::move(assembled));
        }
        queue_wake_.notify_one();
        if (was_dropped) {
            std::lock_guard lock(status_mutex_);
            ++statistics_.frames_dropped;
        }
    }

    // 接收线程是 socket 唯一 close 者；先在控制块中摘除句柄，再关闭，避免 Stop 竞态。
    {
        std::lock_guard lock(runtime->mutex);
        if (runtime->socket == socket) {
            runtime->socket = INVALID_SOCKET;
        }
    }
    ::closesocket(socket);
    ::WSACleanup();
}

void VideoReceiver::DecodeLoop() {
    const auto runtime = FindSessionRuntime(this);
    if (!runtime) {
        SetError("图传内部会话状态丢失");
        return;
    }

    HevcDecoder decoder;
    std::string decoder_error;
    if (!decoder.Initialize(&decoder_error)) {
        const std::string message = "视频解码器初始化失败：" + decoder_error;
        FinishDecoderStartup(runtime, false, message);
        SetError(message);
        return;
    }
    FinishDecoderStartup(runtime, true, std::string());

    while (true) {
        bool should_clear_frame = false;
        bool has_frame = false;
        bool should_reset_decoder = false;
        AssembledFrame assembled;
        {
            std::unique_lock lock(queue_mutex_);
            queue_wake_.wait(lock, [this, &runtime] {
                return stopping_ || !decode_queue_.empty() ||
                       runtime->clear_frame_requested.load(std::memory_order_relaxed);
            });
            if (stopping_) {
                break;
            }
            if (runtime->clear_frame_requested.exchange(false, std::memory_order_relaxed)) {
                should_clear_frame = true;
            } else {
                assembled = std::move(decode_queue_.front());
                decode_queue_.pop_front();
                has_frame = true;
                should_reset_decoder =
                    runtime->decoder_reset_requested.exchange(false, std::memory_order_relaxed);
            }
        }

        if (should_clear_frame) {
            if (runtime->decoder_reset_requested.exchange(false, std::memory_order_relaxed)) {
                decoder.Reset();
            }
            {
                std::lock_guard lock(frame_mutex_);
                latest_frame_.reset();
            }
            // 清屏也通过解码线程回调，保持 FrameHandler 只在解码线程执行的头文件契约。
            if (on_frame_) {
                on_frame_();
            }
            continue;
        }
        if (!has_frame) {
            continue;
        }
        if (should_reset_decoder) {
            // 来源已切换/超时：丢弃旧参考链，下一帧依赖发送端的关键帧恢复。
            decoder.Reset();
        }

        VideoFrame decoded;
        std::string decode_error;
        const bool accepted =
            decoder.Decode(assembled.hevc.data(), assembled.hevc.size(), &decoded, &decode_error);
        if (!accepted) {
            std::lock_guard lock(status_mutex_);
            ++statistics_.decode_errors;
            continue;
        }
        if (decoded.bgra.empty()) {
            // 数据包被解码器接受但没有画面（重排/缓冲），不是错误，也不刷新统计。
            continue;
        }
        if (runtime->clear_frame_requested.load(std::memory_order_relaxed)) {
            // 解码期间来源超时或输出超时，旧画面不能再放回单槽邮箱。
            continue;
        }

        const std::int64_t captured_ms =
            decoded.captured_ms > 0 ? decoded.captured_ms : MonotonicMillis();
        decoded.captured_ms = captured_ms;
        {
            std::lock_guard lock(status_mutex_);
            ++statistics_.frames_decoded;
            statistics_.width = decoded.width;
            statistics_.height = decoded.height;
            status_ = "正在接收";
        }
        runtime->last_decoded_ms.store(captured_ms, std::memory_order_relaxed);
        PublishFrame(std::make_shared<VideoFrame>(std::move(decoded)));
    }
}

}  // namespace pip
