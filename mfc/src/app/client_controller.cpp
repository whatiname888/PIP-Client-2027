#include "app/client_controller.h"

#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

#include "client_to_server.pb.h"
#include "common/clock.h"
#include "common/logger.h"
#include "common/paths.h"
#include "common/strings.h"
#include "common/win32_error.h"
#include "protocol/protocol_catalog.h"

namespace pip {
namespace {

/** 判断字符串是否为严格 IPv4 字面量；用于在连接前拒绝 "localhost" 之类解析结果不确定的输入。 */
bool IsIpv4Literal(const std::string& text) {
    int parts = 0;
    int value = 0;
    int digits = 0;
    for (const char c : text) {
        if (c == '.') {
            if (digits == 0 || value > 255 || parts >= 3) {
                return false;
            }
            ++parts;
            digits = 0;
            value = 0;
            continue;
        }
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
        ++digits;
        if (digits > 3) {
            return false;
        }
    }
    return parts == 3 && digits > 0 && value <= 255;
}

/** 官方坐标向上为正；本地 RAW INPUT 向下为正，反转只在这里应用一次。 */
double ApplyInvert(double value, bool invert_y) { return invert_y ? value : -value; }

}  // namespace

ClientController::ClientController(void* window) : window_(window), store_(paths::SettingsPath()) {}

ClientController::~ClientController() {
    // 顺序与启动相反：先停输入线程（可能正在调用 MQTT），再停串口、图传，最后停 MQTT。
    StopInputPublisher();
    serial_.Close();
    video_.Stop();
    mqtt_.Stop();
}

bool ClientController::Initialize(std::wstring* error) {
    std::wstring preference_error;
    if (!store_.Load(&preferences_, &preference_error)) {
        // 配置损坏时回退默认值并保留错误说明，界面在设置页展示，不阻止启动。
        Logger::Instance().Write(LogLevel::kWarning, "app", "preferences_invalid",
                                 ToUtf8(preference_error));
    }
    if (!preference_error.empty()) {
        snapshot_.connection_error = ToUtf8(preference_error);
    }

    mode_ = preferences_.last_mode;
    snapshot_.robot_id = preferences_.session.robot_id;
    input_frequency_.store(preferences_.input.frequency, std::memory_order_relaxed);
    initialized_ = true;
    Logger::Instance().Write(LogLevel::kInfo, "app", "preferences_loaded",
                             "{\"mode\":\"" + std::string(ToKey(preferences_.last_mode)) + "\"}");
    if (error) {
        error->clear();
    }
    return true;
}

void ClientController::UpdateSnapshotConnection() {
    switch (mqtt_.state()) {
        case MqttState::kOffline:
            snapshot_.connection_state = "offline";
            break;
        case MqttState::kConnecting:
            snapshot_.connection_state = "connecting";
            break;
        case MqttState::kReady:
            snapshot_.connection_state = "ready";
            break;
        case MqttState::kReconnecting:
            snapshot_.connection_state = "reconnecting";
            break;
        case MqttState::kError:
            snapshot_.connection_state = "error";
            break;
    }
    snapshot_.mqtt_connected = mqtt_.IsConnected();
    mqtt_ready_.store(snapshot_.mqtt_connected, std::memory_order_relaxed);
    if (!snapshot_.mqtt_connected) {
        // 断线后不得继续把旧快照当作当前比赛状态。
        ResetSnapshot(&snapshot_);
        snapshot_.robot_id = preferences_.session.robot_id;
        snapshot_.connection_state = mqtt_.state() == MqttState::kError ? "error" : snapshot_.connection_state;
    }
}

bool ClientController::SavePreferences(const Preferences& preferences, std::wstring* error) {
    PreferenceStore store(paths::SettingsPath());
    if (!store.Save(preferences, error)) {
        return false;
    }
    preferences_ = preferences;
    input_.ApplySettings(preferences_.input);
    input_frequency_.store(preferences_.input.frequency, std::memory_order_relaxed);
    snapshot_.robot_id = preferences_.session.robot_id;
    return true;
}

bool ClientController::SelectMode(GameMode mode) {
    if (page_ != Page::kWelcome || mode == GameMode::kNone) {
        return false;
    }
    mode_ = mode;
    preferences_.last_mode = mode;
    std::wstring error;
    if (!SavePreferences(preferences_, &error)) {
        // 保存失败不回滚选择，本次会话仍可进入；错误写入日志与界面提示。
        Logger::Instance().Write(LogLevel::kError, "app", "preferences_save_failed",
                                 ToUtf8(error));
        snapshot_.connection_error = ToUtf8(error);
    }
    return true;
}

bool ClientController::EnterArena(std::wstring* error) {
    if (page_ == Page::kArena) {
        return true;
    }
    page_ = Page::kArena;
    arena_active_.store(true, std::memory_order_relaxed);
    ResetSnapshot(&snapshot_);
    snapshot_.robot_id = preferences_.session.robot_id;
    snapshot_.video_state = "图传未启动";
    input_.SetContext(true, false);
    if (!input_.Attach(window_, preferences_.input, error)) {
        // 输入不可用不应阻止观赛；把原因展示在诊断里。
        Logger::Instance().Write(LogLevel::kWarning, "input", "attach_failed",
                                 error ? ToUtf8(*error) : std::string("unknown"));
    }
    // 官方行为：进入 RMUL 后图传默认停止，由设置页手动开启；这里只记录意图。
    video_requested_ = false;
    if (mode_ == GameMode::kRmuc) {
        snapshot_.video_state = "RMUC 界面尚未实现";
    }
    return true;
}

void ClientController::ReturnToWelcome() {
    Disconnect();
    StopVideo();
    CloseSerial();
    input_.Detach();
    page_ = Page::kWelcome;
    arena_active_.store(false, std::memory_order_relaxed);
    input_.SetContext(false, true);
}

bool ClientController::Connect(std::wstring* error) {
    const auto& session = preferences_.session;
    if (!IsValidRobotId(session.robot_id)) {
        if (error) {
            *error = L"请先选择机器人身份（阵营 + 兵种）";
        }
        return false;
    }
    if (session.broker_host.empty() || session.broker_port == 0) {
        if (error) {
            *error = L"MQTT 地址或端口无效";
        }
        return false;
    }
    if (!IsIpv4Literal(session.local_address)) {
        if (error) {
            *error = L"本地 IPv4 地址无效";
        }
        return false;
    }

    MqttSettings settings;
    settings.host = session.broker_host;
    settings.port = session.broker_port;
    settings.client_id = std::to_string(session.robot_id);
    settings.local_address = session.local_address;
    settings.robot_id = session.robot_id;
    // 官方实现使用 10 秒 keepalive；过短会增加无效心跳，过长会延迟断线发现。
    settings.keep_alive_sec = 10;

    const bool started = mqtt_.Start(
        settings,
        [this](MqttState state, const std::string& detail) {
            Logger::Instance().Write(state == MqttState::kError ? LogLevel::kError : LogLevel::kInfo,
                                     "mqtt", "state_changed", detail);
            PostMessageW(static_cast<HWND>(window_), kBackendState, 0, 0);
        },
        [this](const MqttMessage& message) {
            PostHeapMessage(kBackendMessage, message.topic, message.payload, message.received_ms);
        },
        [this](std::uint64_t request_id, bool sent, const std::string& detail) {
            if (!sent) {
                // 只记录失败原因，不把每条控制结果刷到界面，避免高频日志。
                Logger::Instance().Write(LogLevel::kWarning, "mqtt", "publish_failed",
                                         "{\"request\":" + std::to_string(request_id) + ",\"detail\":\"" +
                                             detail + "\"}");
            }
        });
    if (!started) {
        if (error) {
            *error = L"MQTT 会话启动失败（检查地址与本地绑定）";
        }
        return false;
    }
    session_active_ = true;
    snapshot_.connection_state = "connecting";
    Logger::Instance().Write(LogLevel::kInfo, "mqtt", "session_started",
                             "{\"host\":\"" + session.broker_host + "\",\"port\":" +
                                 std::to_string(session.broker_port) + "}");
    return true;
}

void ClientController::Disconnect() {
    mqtt_.Stop();
    session_active_ = false;
    SetInputEnabled(false);
    UpdateSnapshotConnection();
    snapshot_.connection_state = "offline";
    snapshot_.mqtt_connected = false;
    mqtt_ready_.store(false, std::memory_order_relaxed);
}

bool ClientController::StartVideo(std::wstring* error) {
    if (video_.running()) {
        return true;
    }
    VideoSettings settings = preferences_.video;
    const bool started = video_.Start(
        settings,
        [this]() { PostMessageW(static_cast<HWND>(window_), kBackendFrame, 0, 0); },
        [this](const VideoStatistics& statistics) {
            auto* copy = new VideoStatistics(statistics);
            if (!PostMessageW(static_cast<HWND>(window_), kBackendStatistics, 0,
                              reinterpret_cast<LPARAM>(copy))) {
                delete copy;
            }
        },
        error);
    if (started) {
        video_requested_ = true;
        snapshot_.video_state = "等待图传数据";
        Logger::Instance().Write(LogLevel::kInfo, "video", "session_started",
                                 "{\"address\":\"" + settings.address + "\",\"port\":" +
                                     std::to_string(settings.port) + "}");
    }
    return started;
}

void ClientController::StopVideo() {
    video_.Stop();
    video_requested_ = false;
    snapshot_.video_state = "图传已停止";
}

bool ClientController::OpenSerial(std::wstring* error) {
    if (serial_.state() == SerialState::kOpen) {
        return true;
    }
    const bool opened = serial_.Open(
        preferences_.serial,
        [this](const std::vector<std::uint8_t>& payload) {
            auto* copy = new SerialPayload{payload};
            if (!PostMessageW(static_cast<HWND>(window_), kBackendSerialPayload, 0,
                              reinterpret_cast<LPARAM>(copy))) {
                delete copy;
            }
        },
        error);
    if (opened) {
        snapshot_.serial_state = "已连接 " + preferences_.serial.port_name;
        Logger::Instance().Write(LogLevel::kInfo, "serial", "opened",
                                 "{\"port\":\"" + preferences_.serial.port_name + "\"}");
    } else {
        snapshot_.serial_state = "串口打开失败";
    }
    return opened;
}

void ClientController::CloseSerial() {
    serial_.Close();
    snapshot_.serial_state = "串口已关闭";
}

void ClientController::HandleRawInput(void* raw_input) { input_.HandleRawInput(raw_input); }

void ClientController::SetInputEnabled(bool enabled) {    if (input_enabled_ == enabled) {
        return;
    }
    input_enabled_ = enabled;
    input_.SetOutputEnabled(enabled);
    snapshot_.input_enabled = enabled;
    if (!enabled) {
        // 关闭时补发一帧中立状态，撤销机器人侧可能残留的按键与位移。
        SendNeutralFrame();
    }
}

void ClientController::SendNeutralFrame() {
    if (!mqtt_.IsConnected()) {
        return;
    }
    rm_client_to_server::KeyboardMouseControl neutral;
    neutral.set_mouse_x(0);
    neutral.set_mouse_y(0);
    neutral.set_mouse_z(0);
    neutral.set_keyboard_value(0);
    neutral.set_left_button_down(false);
    neutral.set_right_button_down(false);
    neutral.set_mid_button_down(false);
    std::string payload;
    std::string error;
    if (SerializeMessage(neutral, &payload, &error)) {
        mqtt_.Publish("KeyboardMouseControl", std::move(payload), 0, 100);
    }
    input_was_sending_ = false;
}

void ClientController::StartInputPublisher() {
    if (input_thread_running_.exchange(true)) {
        return;
    }
    input_thread_ = std::thread([this]() { InputPublisherLoop(); });
}

void ClientController::StopInputPublisher() {
    if (!input_thread_running_.exchange(false)) {
        return;
    }
    if (input_thread_.joinable()) {
        input_thread_.join();
    }
}

void ClientController::InputPublisherLoop() {
    // 以配置频率采样；使用绝对截止时间累积，避免每次 sleep 的误差叠加成漂移。
    while (input_thread_running_.load(std::memory_order_relaxed)) {
        int frequency = input_frequency_.load(std::memory_order_relaxed);
        if (frequency != 75 && frequency != 200) {
            frequency = 200;
        }
        const auto period = std::chrono::microseconds(1000000 / frequency);
        const auto next = std::chrono::steady_clock::now() + period;

        const bool sending = input_enabled_.load(std::memory_order_relaxed) &&
                             mqtt_ready_.load(std::memory_order_relaxed) &&
                             arena_active_.load(std::memory_order_relaxed);
        InputState::Sample sample = input_.state().Capture(MonotonicMicros());
        if (sending && sample.valid && sample.locked) {
            // 代次变化时清空位移水位，禁止把上一段捕获的位移一次性补发。
            if (sample.generation != input_generation_) {
                input_generation_ = sample.generation;
                input_water_x_ = sample.x;
                input_water_y_ = sample.y;
                input_water_wheel_ = sample.wheel;
                residual_x_ = residual_y_ = residual_wheel_ = 0;
            }
            const double raw_x = (sample.x - input_water_x_) * sample.sensitivity + residual_x_;
            const double raw_y =
                ApplyInvert((sample.y - input_water_y_) * sample.sensitivity, sample.invert_y) +
                residual_y_;
            const double raw_wheel = (sample.wheel - input_water_wheel_) + residual_wheel_;

            const auto clamp_int = [](double value) {
                const double low = static_cast<double>(std::numeric_limits<std::int32_t>::min());
                const double high = static_cast<double>(std::numeric_limits<std::int32_t>::max());
                return static_cast<std::int32_t>(std::clamp(value, low, high));
            };

            rm_client_to_server::KeyboardMouseControl control;
            control.set_mouse_x(clamp_int(raw_x));
            control.set_mouse_y(clamp_int(raw_y));
            control.set_mouse_z(clamp_int(raw_wheel));
            control.set_keyboard_value(sample.keyboard);
            control.set_left_button_down((sample.buttons & 0x1) != 0);
            control.set_right_button_down((sample.buttons & 0x2) != 0);
            control.set_mid_button_down((sample.buttons & 0x4) != 0);

            std::string payload;
            std::string error;
            if (SerializeMessage(control, &payload, &error)) {
                mqtt_.Publish("KeyboardMouseControl", std::move(payload), 0, 100);
                // 只有本地接受后才推进水位，避免丢帧时丢失位移。
                input_water_x_ = sample.x;
                input_water_y_ = sample.y;
                input_water_wheel_ = sample.wheel;
                residual_x_ = raw_x - std::trunc(raw_x);
                residual_y_ = raw_y - std::trunc(raw_y);
                residual_wheel_ = raw_wheel - std::trunc(raw_wheel);
                input_was_sending_ = true;
            }
        } else if (input_was_sending_) {
            SendNeutralFrame();
        }
        std::this_thread::sleep_until(next);
    }
}

void ClientController::PostHeapMessage(unsigned int message, std::string topic,
                                       std::string payload, std::int64_t received_ms) {
    auto* heap = new HeapMessage{std::move(topic), std::move(payload), received_ms};
    if (!PostMessageW(static_cast<HWND>(window_), message, 0, reinterpret_cast<LPARAM>(heap))) {
        delete heap;
    }
}

bool ClientController::HandleBackendMessage(unsigned int message, std::uintptr_t wparam,
                                            std::intptr_t lparam) {
    (void)wparam;
    switch (message) {
        case kBackendState: {
            UpdateSnapshotConnection();
            if (snapshot_.mqtt_connected) {
                StartInputPublisher();
            }
            return true;
        }
        case kBackendMessage: {
            std::unique_ptr<HeapMessage> heap(reinterpret_cast<HeapMessage*>(lparam));
            if (heap) {
                ApplyMessage(heap->topic, heap->payload);
            }
            return true;
        }
        case kBackendFrame:
            video_frames_pending_ = true;
            return true;
        case kBackendStatistics: {
            std::unique_ptr<VideoStatistics> statistics(reinterpret_cast<VideoStatistics*>(lparam));
            if (statistics) {
                video_statistics_ = *statistics;
                snapshot_.video_state = statistics->source_port != 0
                                            ? ("接收中 " + std::to_string(statistics->width) + "x" +
                                               std::to_string(statistics->height))
                                            : std::string("等待图传数据");
            }
            return true;
        }
        case kBackendError: {
            std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lparam));
            if (text) {
                snapshot_.connection_error = *text;
            }
            return true;
        }
        case kBackendSerialPayload: {
            std::unique_ptr<SerialPayload> payload(reinterpret_cast<SerialPayload*>(lparam));
            if (payload) {
                PublishCustomControl(payload->bytes);
            }
            return true;
        }
        default:
            return false;
    }
}

void ClientController::PublishCustomControl(const std::vector<std::uint8_t>& payload) {
    if (!mqtt_.IsConnected() || payload.size() > 60) {
        return;
    }
    rm_client_to_server::CustomControl control;
    control.set_data(payload.data(), payload.size());
    std::string bytes;
    std::string error;
    if (SerializeMessage(control, &bytes, &error)) {
        mqtt_.Publish("CustomControl", std::move(bytes), 0, 100);
    }
}

void ClientController::ApplyMessage(const std::string& topic, const std::string& payload) {
    std::string error;
    const auto message = ParseMessage(topic, payload, &error);
    if (!message) {
        Logger::Instance().Write(LogLevel::kWarning, "protocol", "parse_failed",
                                 "{\"topic\":\"" + topic + "\",\"detail\":\"" + error + "\"}");
        return;
    }
    if (!ValidateMessage(*message, preferences_.session.robot_id, &error)) {
        Logger::Instance().Write(LogLevel::kWarning, "protocol", "validation_failed",
                                 "{\"topic\":\"" + topic + "\",\"detail\":\"" + error + "\"}");
        return;
    }
    ApplyOfficialMessage(topic, *message, preferences_.session.robot_id, &snapshot_);
}

const MatchSnapshot& ClientController::snapshot() const { return snapshot_; }

std::shared_ptr<const VideoFrame> ClientController::TakeLatestFrame() {
    video_frames_pending_ = false;
    return video_.TakeLatestFrame();
}

std::string ClientController::DiagnosticsText() const {
    const MqttClient::Statistics mqtt = mqtt_.statistics();
    const VideoStatistics video = video_statistics_;
    const SerialController::Statistics serial = serial_.statistics();
    std::string text;
    text += "MQTT: " + snapshot_.connection_state + "  pub=" + std::to_string(mqtt.published) +
            " recv=" + std::to_string(mqtt.received) + " drop=" + std::to_string(mqtt.publish_dropped) +
            " reconnect=" + std::to_string(mqtt.reconnects) + "\n";
    text += "视频: " + snapshot_.video_state + "  " + std::to_string(video.width) + "x" +
            std::to_string(video.height) + " fps=" + std::to_string(video.fps) +
            " 收包=" + std::to_string(video.datagrams) + " 组帧=" +
            std::to_string(video.frames_assembled) + " 解码=" + std::to_string(video.frames_decoded) +
            " 丢弃=" + std::to_string(video.frames_dropped) +
            " 错误=" + std::to_string(video.decode_errors) + "\n";
    text += "串口: " + snapshot_.serial_state + "  收帧=" + std::to_string(serial.received_frames) +
            " 发帧=" + std::to_string(serial.sent_frames) + " 解析错误=" +
            std::to_string(serial.parse_errors) + "\n";
    text += "键鼠: " + std::string(input_enabled_ ? "已启用" : "未启用") + "  频率=" +
            std::to_string(preferences_.input.frequency) + "Hz  灵敏度=" +
            std::to_string(preferences_.input.sensitivity) + "\n";
    text += "身份: " + std::to_string(preferences_.session.robot_id) + "  本地=" +
            preferences_.session.local_address + "  Broker=" + preferences_.session.broker_host +
            ":" + std::to_string(preferences_.session.broker_port) + "\n";
    text += "日志: " + ToUtf8(paths::LogDirectory()) + "\n";
    return text;
}

bool ClientController::OpenLogDirectory() const {
    const std::wstring directory = paths::LogDirectory();
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr,
                                           SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

void ClientController::ApplyInputSettings() { input_.ApplySettings(preferences_.input); }

}  // namespace pip
