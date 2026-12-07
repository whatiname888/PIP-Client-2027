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

#include "app/preferences.h"
#include "video/video_frame.h"

namespace pip {

/**
 * RMUL 图传接收与解码会话。
 *
 * 结构：
 *  - 接收线程：绑定 UDP、按官方分片头重组、把完整码流帧推入有界解码队列；
 *  - 解码线程：FFmpeg HEVC 软解 + sws_scale 转 BGRA，发布到单槽最新帧邮箱；
 *  - 界面线程：调用 TakeLatestFrame 取图，不阻塞解码。
 *
 * 线程约束：Start/Stop/TakeLatestFrame/statistics 只在创建线程（UI 线程）调用；
 * 回调 FrameHandler 在解码线程执行，界面层必须用 PostMessage 切回 UI 线程。
 * Stop 会 join 两个线程，回调中的对象生命周期不得短于 Stop 返回。
 */
class VideoReceiver final {
   public:
    using FrameHandler = std::function<void()>;  ///< 有新帧时触发，不携带帧所有权。
    using StatisticsHandler = std::function<void(const VideoStatistics&)>;

    VideoReceiver();
    ~VideoReceiver();

    VideoReceiver(const VideoReceiver&) = delete;
    VideoReceiver& operator=(const VideoReceiver&) = delete;

    /**
     * 开始接收。
     *
     * @param settings 监听地址/端口/索引基数，必须通过校验。
     * @param on_frame 新帧通知（解码线程调用）。
     * @param on_statistics 统计快照通知（接收线程每秒调用一次）。
     * @param error 失败原因（可为空）。
     * @return 线程已启动返回 true；端口占用、地址非法或解码器初始化失败返回 false。
     */
    bool Start(const VideoSettings& settings, FrameHandler on_frame,
               StatisticsHandler on_statistics, std::wstring* error);

    /** 停止接收并 join 线程；可重复调用，不等待远端。 */
    void Stop();

    /** 取走并共享最新一帧；无帧返回空。只在 UI 线程调用。 */
    std::shared_ptr<const VideoFrame> TakeLatestFrame();

    /** 当前统计快照；只在 UI 线程调用。 */
    VideoStatistics statistics() const;

    /** 运行状态与最近错误，供界面显示占位文字。 */
    bool running() const { return running_.load(std::memory_order_relaxed); }
    std::string status() const;
    std::string error() const;

   private:
    struct AssembledFrame {
        std::vector<std::uint8_t> hevc;
        std::int64_t captured_ms = 0;
    };

    void ReceiveLoop(VideoSettings settings);
    void DecodeLoop();
    void PublishFrame(std::shared_ptr<VideoFrame> frame);
    void SetError(const std::string& error);
    void UpdateSource(const std::string& address, int port);

    mutable std::mutex frame_mutex_;
    std::shared_ptr<const VideoFrame> latest_frame_;

    mutable std::mutex queue_mutex_;
    std::condition_variable queue_wake_;
    std::deque<AssembledFrame> decode_queue_;
    bool stopping_ = false;
    static constexpr std::size_t kMaxDecodeQueue = 3;

    std::thread receive_thread_;
    std::thread decode_thread_;
    std::atomic<bool> running_{false};

    mutable std::mutex status_mutex_;
    std::string status_ = "已停止";
    std::string error_;
    VideoStatistics statistics_;

    FrameHandler on_frame_;
    StatisticsHandler on_statistics_;
    std::string expected_address_;
    std::uint32_t expected_robot_id_ = 0;
};

}  // namespace pip
