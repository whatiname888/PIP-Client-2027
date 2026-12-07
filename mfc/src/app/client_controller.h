#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app/match_state.h"
#include "app/preferences.h"
#include "input/input_controller.h"
#include "net/mqtt_client.h"
#include "serial/serial_controller.h"
#include "video/video_frame.h"
#include "video/video_receiver.h"

namespace pip {

/**
 * 应用协调器：拥有偏好、日志、MQTT、图传、串口与键鼠采集，并把状态整理成快照。
 *
 * 线程模型：本对象与全部公开方法只在 UI 线程使用。MQTT/图传/串口线程通过
 * PostMessage(kBackendMessage) 投递事件，由 UI 线程调用 HandleBackendMessage 消费；
 * 这样视图只读快照，不直接接触后台对象。
 *
 * 生命周期：构造后必须调用 Initialize；析构按“键鼠 → 串口 → 图传 → MQTT”顺序停止，
 * 保证回调不会再访问已销毁对象。
 */
class ClientController final {
   public:
    /** 后台事件消息；MainFrame 必须把这些消息转发给 HandleBackendMessage。 */
    enum : unsigned int {
        kBackendState = WM_APP + 10,     ///< 连接/图传/串口状态变化；无附加参数。
        kBackendMessage = WM_APP + 11,   ///< 收到一条官方消息；lParam 为 HeapMessage*。
        kBackendFrame = WM_APP + 12,     ///< 图传新帧就绪；需要调用 TakeLatestFrame。
        kBackendStatistics = WM_APP + 13,  ///< 图传统计更新；lParam 为 VideoStatistics*。
        kBackendError = WM_APP + 14,     ///< 后台错误文本；lParam 为 std::string*。
        kBackendSerialPayload = WM_APP + 15,  ///< 串口控制负载；lParam 为 SerialPayload*。
    };

    /** 收到消息时需要交给 UI 线程释放的堆对象。 */
    struct HeapMessage {
        std::string topic;
        std::string payload;
        std::int64_t received_ms = 0;
    };
    struct SerialPayload {
        std::vector<std::uint8_t> bytes;
    };

    /** window 接收 PostMessage，必须长于本对象。 */
    explicit ClientController(void* window);
    ~ClientController();

    ClientController(const ClientController&) = delete;
    ClientController& operator=(const ClientController&) = delete;

    /** 读取偏好、初始化路径与日志；不连接网络。 */
    bool Initialize(std::wstring* error);

    /** UI 线程消费后台事件；返回 true 表示需要刷新界面。 */
    bool HandleBackendMessage(unsigned int message, std::uintptr_t wparam, std::intptr_t lparam);

    // ---- 偏好与导航 ----
    const Preferences& preferences() const { return preferences_; }
    /** 原子保存并应用；失败不改变已应用值。 */
    bool SavePreferences(const Preferences& preferences, std::wstring* error);

    Page page() const { return page_; }
    GameMode mode() const { return mode_; }
    /** 只在欢迎页接受；成功返回 true，写入 last_mode。 */
    bool SelectMode(GameMode mode);
    /** 进入比赛页：启动图传，重置快照；不自动连接 MQTT。 */
    bool EnterArena(std::wstring* error);
    /** 返回欢迎页：停止 MQTT、图传、串口并关闭键鼠输出。 */
    void ReturnToWelcome();

    // ---- 会话 ----
    /** 校验配置后连接 MQTT；必须先选择机器人身份。 */
    bool Connect(std::wstring* error);
    void Disconnect();
    bool session_active() const { return session_active_; }

    /** 图传手动开关（设置页/占位按钮）。 */
    bool StartVideo(std::wstring* error);
    void StopVideo();

    /** 串口手动开关。 */
    bool OpenSerial(std::wstring* error);
    void CloseSerial();

    /** 键鼠输出总开关；关闭立即发送一次中立帧并释放光标。 */
    void SetInputEnabled(bool enabled);
    bool input_enabled() const { return input_enabled_.load(std::memory_order_relaxed); }

    /** 把一条 WM_INPUT 交给原生输入采集；只在 UI 线程调用，参数为 HRAWINPUT。 */
    void HandleRawInput(void* raw_input);

    // ---- 状态 ----
    const MatchSnapshot& snapshot() const { return snapshot_; }
    std::shared_ptr<const VideoFrame> TakeLatestFrame();
    InputState& input_state() { return input_.state(); }
    const InputController& input_controller() const { return input_; }
    const SerialController& serial() const { return serial_; }
    const VideoReceiver& video() const { return video_; }
    const MqttClient& mqtt() const { return mqtt_; }

    /** 诊断页文本：连接、视频、串口、输入计数，一行一项。 */
    std::string DiagnosticsText() const;

    /** 打开本机日志目录；失败返回 false。 */
    bool OpenLogDirectory() const;

   private:
    void ApplyInputSettings();
    void UpdateSnapshotConnection();
    void PublishCustomControl(const std::vector<std::uint8_t>& payload);
    void StartInputPublisher();
    void StopInputPublisher();
    void InputPublisherLoop();
    /** 发送一帧全零控制，撤销机器人侧可能残留的按键与位移；断线时静默跳过。 */
    void SendNeutralFrame();
    /** 把一条合法官方消息合并到快照，并按需输出到日志。 */
    void ApplyMessage(const std::string& topic, const std::string& payload);
    void PostHeapMessage(unsigned int message, std::string topic, std::string payload,
                         std::int64_t received_ms);

    void* window_ = nullptr;
    Preferences preferences_;
    PreferenceStore store_;
    Page page_ = Page::kWelcome;
    GameMode mode_ = GameMode::kNone;
    MatchSnapshot snapshot_;
    bool initialized_ = false;
    bool session_active_ = false;
    std::atomic<bool> input_enabled_{false};
    std::atomic<bool> mqtt_ready_{false};
    std::atomic<bool> arena_active_{false};
    bool video_requested_ = false;
    bool video_frames_pending_ = false;
    VideoStatistics video_statistics_;

    MqttClient mqtt_;
    VideoReceiver video_;
    SerialController serial_;
    InputController input_;

    std::thread input_thread_;
    std::atomic<bool> input_thread_running_{false};
    std::atomic<int> input_frequency_{200};  ///< 节拍线程只读；偏好变化时由 UI 线程更新。
    std::uint64_t input_generation_ = 0;
    double input_water_x_ = 0;
    double input_water_y_ = 0;
    double input_water_wheel_ = 0;
    double residual_x_ = 0;
    double residual_y_ = 0;
    double residual_wheel_ = 0;
    bool input_was_sending_ = false;
};

}  // namespace pip
