#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "app/preferences.h"
#include "input/input_state.h"

namespace pip {

/**
 * 原生键鼠采集入口（RAW INPUT）。
 *
 * 注册键盘/鼠标到界面窗口；WM_INPUT 到达时由 MainFrame 调用 HandleRawInput。只有
 * 输出开关打开且当前页面为比赛页时才会把事件写入 InputState；关闭时立即释放光标并
 * 清空按键，避免旧按住状态被当作当前控制。
 *
 * 线程约束：Attach/Detach/SetOutputEnabled/HandleRawInput 只在 UI 线程调用；
 * InputState 可被任意线程读取。
 */
class InputController final {
   public:
    InputController();
    ~InputController();

    InputController(const InputController&) = delete;
    InputController& operator=(const InputController&) = delete;

    /**
     * 向窗口注册 RAW INPUT 设备并应用设置。
     *
     * @param window 接收 WM_INPUT 的窗口；必须已创建。
     * @param error 失败原因（可为空）。
     */
    bool Attach(void* window, const InputSettings& settings, std::wstring* error);

    /** 注销设备、恢复光标并清理捕获状态。 */
    void Detach();

    /** 处理一条 WM_INPUT；非 RAW INPUT 或采集未启用时忽略。 */
    void HandleRawInput(void* raw_input_handle);

    /** 打开/关闭本场输出；关闭时释放光标锁定并丢弃位移。 */
    void SetOutputEnabled(bool enabled);

    /** 页面资格：只有比赛页且无遮挡时允许采集。 */
    void SetContext(bool arena_page, bool blocked);

    /** 灵敏度/反转/频率设置；保存后由控制器调用。 */
    void ApplySettings(const InputSettings& settings);

    /** 共享输入状态；发送线程按帧读取。 */
    InputState& state() { return state_; }
    const InputState& state() const { return state_; }

    bool output_enabled() const { return output_enabled_; }
    bool captured() const { return captured_; }

    /** 最近错误（注册失败、设备丢失等）。 */
    std::string error() const;

   private:
    void UpdateCaptureLocked();
    void RestoreCursor();

    mutable std::mutex mutex_;
    void* window_ = nullptr;
    bool registered_ = false;
    bool output_enabled_ = false;
    bool arena_page_ = false;
    bool blocked_ = true;
    bool captured_ = false;
    bool cursor_hidden_ = false;
    InputSettings settings_;
    InputState state_;
    std::string error_;
};

}  // namespace pip
