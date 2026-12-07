#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/preferences.h"

namespace pip {

/** 串口链路状态；只表示本机端口，不表示图传链路或机器人执行。 */
enum class SerialState { kClosed, kOpening, kOpen, kError };

/**
 * 自定义控制器串口（官方 0x0311 帧）。
 *
 * 工作线程独占 COM 句柄：按 ReadFile 阻塞读取、按帧头/长度/校验重组，取出最多 60 字节
 * 负载后通过回调交给上层，由上层编码为 CustomControl 并发布。发送方向把负载封装成
 * 同格式帧。所有方法线程安全，但 Open/Close 只应从 UI 线程调用。
 */
class SerialController final {
   public:
    using PayloadHandler = std::function<void(const std::vector<std::uint8_t>& payload)>;

    SerialController();
    ~SerialController();

    SerialController(const SerialController&) = delete;
    SerialController& operator=(const SerialController&) = delete;

    /**
     * 打开串口并启动读取线程。
     *
     * @param settings 端口名与波特率；0x0311 固定 8N1、无流控。
     * @param on_payload 每帧负载回调，在读取线程执行。
     * @param error 失败原因（可为空）。
     * @return 已打开返回 true；端口不存在、被占用或参数非法返回 false。
     */
    bool Open(const SerialSettings& settings, PayloadHandler on_payload, std::wstring* error);

    /** 关闭句柄并 join 读取线程；可重复调用。 */
    void Close();

    /**
     * 发送一帧 0x0311，负载最多 60 字节。
     *
     * @return 已整体写出返回 true；未打开或负载超长返回 false，error 给出原因。
     */
    bool SendPayload(const std::vector<std::uint8_t>& payload, std::wstring* error);

    SerialState state() const { return state_.load(std::memory_order_relaxed); }
    std::string port_name() const;
    std::string error() const;

    /** 枚举系统串口，返回形如 "COM3" 的名称列表；不打开端口。 */
    static std::vector<std::string> EnumeratePorts();

    /** 累计收发帧数（诊断用）。 */
    struct Statistics {
        std::uint64_t received_frames = 0;
        std::uint64_t sent_frames = 0;
        std::uint64_t parse_errors = 0;
        std::uint64_t dropped_bytes = 0;
    };
    Statistics statistics() const;

   private:
    void ReadLoop();
    void SetError(const std::string& error);

    std::thread reader_;
    std::atomic<bool> stopping_{false};
    std::atomic<SerialState> state_{SerialState::kClosed};

    mutable std::mutex handle_mutex_;
    void* handle_ = nullptr;  ///< HANDLE，声明为 void* 避免在头文件引入 windows.h。

    mutable std::mutex status_mutex_;
    std::string port_name_;
    std::string error_;
    Statistics statistics_;

    PayloadHandler on_payload_;
};

}  // namespace pip
