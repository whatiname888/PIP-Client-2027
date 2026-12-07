#include "input/input_controller.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "common/clock.h"
#include "common/strings.h"
#include "common/win32_error.h"

namespace pip {
namespace {

/** 设置来自可手改的偏好文件，注册/应用前统一收敛到契约范围。 */
InputSettings SanitizeSettings(const InputSettings& settings) {
    InputSettings sanitized = settings;
    if (!std::isfinite(sanitized.sensitivity)) {
        sanitized.sensitivity = 1.0;
    }
    sanitized.sensitivity = std::clamp(sanitized.sensitivity, 0.05, 10.0);
    sanitized.frequency = sanitized.frequency == 75 ? 75 : 200;
    return sanitized;
}

/**
 * 以 RIDEV_REMOVE 撤销键盘/鼠标注册。
 *
 * @return ERROR_SUCCESS 或 RegisterRawInputDevices 的原始错误码。
 */
DWORD RemoveRawInputDevices() {
    RAWINPUTDEVICE devices[2]{};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = 0x06;  // 键盘
    devices[0].dwFlags = RIDEV_REMOVE;
    devices[0].hwndTarget = nullptr;
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = 0x02;  // 鼠标
    devices[1].dwFlags = RIDEV_REMOVE;
    devices[1].hwndTarget = nullptr;
    if (!RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE))) {
        return GetLastError();
    }
    return ERROR_SUCCESS;
}

}  // namespace

InputController::InputController() = default;

InputController::~InputController() { Detach(); }

bool InputController::Attach(void* window, const InputSettings& settings, std::wstring* error) {
    if (window == nullptr) {
        const std::wstring detail = L"输入窗口为空";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_ = ToUtf8(detail);
        }
        if (error) {
            *error = detail;
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);

    // 重新绑定窗口时先结束旧采集并撤销旧注册，避免旧 hwndTarget 继续接收 RAW INPUT。
    if (captured_) {
        captured_ = false;
        state_.EndCapture();
    }
    state_.Reset();
    RestoreCursor();
    if (registered_) {
        const DWORD removal = RemoveRawInputDevices();
        registered_ = false;
        if (removal != ERROR_SUCCESS) {
            error_ = ToUtf8(L"注销旧原始输入设备失败: " + FormatWin32Error(removal));
        }
    }

    window_ = window;
    settings_ = SanitizeSettings(settings);
    state_.SetSettings(settings_.sensitivity, settings_.invert_y, settings_.frequency);

    // 不使用 RIDEV_NOLEGACY：MFC 菜单和窗口仍需要正常键盘/鼠标消息，原生采集只旁路。
    RAWINPUTDEVICE devices[2]{};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = 0x06;  // 键盘 usage
    devices[0].dwFlags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY;
    devices[0].hwndTarget = static_cast<HWND>(window);
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = 0x02;  // 鼠标 usage
    devices[1].dwFlags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY;
    devices[1].hwndTarget = static_cast<HWND>(window);
    if (!RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE))) {
        const DWORD code = GetLastError();
        const std::wstring detail = L"注册原始输入设备失败: " + FormatWin32Error(code);
        error_ = ToUtf8(detail);
        window_ = nullptr;
        if (error) {
            *error = detail;
        }
        return false;
    }

    registered_ = true;
    error_.clear();
    if (error) {
        error->clear();
    }
    UpdateCaptureLocked();
    return true;
}

void InputController::Detach() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (registered_) {
        const DWORD removal = RemoveRawInputDevices();
        registered_ = false;
        if (removal != ERROR_SUCCESS) {
            error_ = ToUtf8(L"注销原始输入设备失败: " + FormatWin32Error(removal));
        }
    }
    if (captured_) {
        captured_ = false;
        state_.EndCapture();
    }
    state_.Reset();
    // 窗口销毁前必须先恢复光标：ShowCursor/ClipCursor 是线程局部状态，不能留给进程退出。
    RestoreCursor();
    output_enabled_ = false;
    arena_page_ = false;
    blocked_ = true;
    window_ = nullptr;
}

void InputController::SetOutputEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (output_enabled_ == enabled) {
        UpdateCaptureLocked();
        return;
    }
    output_enabled_ = enabled;
    if (enabled) {
        // 新场次从空按键、零位移开始；旧场次的按住状态不能再被当成当前控制。
        state_.Reset();
        UpdateCaptureLocked();
    } else {
        UpdateCaptureLocked();  // 若在采集，结束代次并恢复光标。
        state_.Reset();         // 关闭输出必须清空按键，不能留下"仍按住"的假状态。
    }
}

void InputController::SetContext(bool arena_page, bool blocked) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool was_qualified = arena_page_ && !blocked_;
    arena_page_ = arena_page;
    blocked_ = blocked;
    UpdateCaptureLocked();
    if (was_qualified && (!arena_page_ || blocked_)) {
        // 离页/被遮挡时丢弃按键与位移；回来时用户必须重新按键，不能沿用旧状态。
        state_.Reset();
    }
}

void InputController::ApplySettings(const InputSettings& settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = SanitizeSettings(settings);
    state_.SetSettings(settings_.sensitivity, settings_.invert_y, settings_.frequency);
}

void InputController::UpdateCaptureLocked() {
    const HWND window = static_cast<HWND>(window_);
    const bool window_ready = window != nullptr && ::IsWindow(window) != FALSE &&
                              ::IsWindowVisible(window) != FALSE &&
                              ::IsIconic(window) == FALSE &&
                              ::GetForegroundWindow() == window;
    const bool should_capture = output_enabled_ && arena_page_ && !blocked_ && window_ready;

    if (should_capture && !captured_) {
        RECT rect{};
        POINT origin{};
        bool locked = false;
        if (::GetClientRect(window, &rect) != FALSE &&
            ::ClientToScreen(window, &origin) != FALSE) {
            ::OffsetRect(&rect, origin.x, origin.y);
            if (rect.right > rect.left && rect.bottom > rect.top) {
                locked = ::ClipCursor(&rect) != FALSE;
            }
        }
        // ClipCursor 失败时仍采集，但把 locked=false 交给 InputState；上层据此把本代判为
        // 无效。hidden 标记记录我们确实调用过 FALSE，恢复时必须且只能配对一次 TRUE。
        ::ShowCursor(FALSE);
        cursor_hidden_ = true;
        captured_ = true;
        state_.BeginCapture(locked);
        return;
    }

    if (!should_capture && captured_) {
        captured_ = false;
        state_.EndCapture();
        // 失焦、离页、关闭输出或窗口不可见都走这里：先结束代次，再清按键并恢复光标。
        state_.Reset();
        RestoreCursor();
        return;
    }

    if (!should_capture) {
        // RIDEV_INPUTSINK 让失焦后的下一次输入仍能到这里；即使没有新输入，SetContext/
        // SetOutputEnabled 的调用也会走到这里，确保没有遗留被裁剪或隐藏的光标。
        RestoreCursor();
    }
}

void InputController::RestoreCursor() {
    // 调用方必须持有 mutex_，且必须运行在 UI 线程：ClipCursor/ShowCursor 是线程局部状态。
    if (!cursor_hidden_) {
        return;
    }
    ::ClipCursor(nullptr);
    ::ShowCursor(TRUE);
    cursor_hidden_ = false;
}

void InputController::HandleRawInput(void* raw_input_handle) {
    if (raw_input_handle == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    // 用最新前台状态判定采集资格：窗口失焦后 RIDEV_INPUTSINK 仍会收到报文，
    // 这里会立即结束采集并恢复光标，不会把后台输入写进控制状态。
    UpdateCaptureLocked();
    if (!output_enabled_ || !arena_page_ || blocked_ || !captured_) {
        return;
    }

    const HRAWINPUT handle = static_cast<HRAWINPUT>(raw_input_handle);
    UINT size = 0;
    if (::GetRawInputData(handle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0) {
        return;
    }
    if (size < sizeof(RAWINPUTHEADER) || size > 65536) {
        return;  // 异常驱动报文不分配；正常键盘/鼠标报文远小于该上限。
    }

    std::vector<BYTE> bytes(size);
    const UINT copied =
        ::GetRawInputData(handle, RID_INPUT, bytes.data(), &size, sizeof(RAWINPUTHEADER));
    if (copied == 0 || copied == UINT_MAX || copied > size) {
        const DWORD code = GetLastError();
        error_ = ToUtf8(L"读取 RAW INPUT 报文失败: " + FormatWin32Error(code));
        return;
    }
    size = copied;

    const auto& raw = *reinterpret_cast<const RAWINPUT*>(bytes.data());
    const std::int64_t now_us = MonotonicMicros();

    if (raw.header.dwType == RIM_TYPEKEYBOARD) {
        if (size < offsetof(RAWINPUT, data) + sizeof(RAWKEYBOARD)) {
            return;
        }
        const RAWKEYBOARD& key = raw.data.keyboard;
        // 0/0xFF 是驱动占位或伪键；未参与官方位图的键由 InputState 的映射表忽略。
        if (key.VKey == 0 || key.VKey == 0xFF) {
            return;
        }
        state_.SetKey(key.VKey, (key.Flags & RI_KEY_BREAK) == 0, now_us);
        return;
    }

    if (raw.header.dwType == RIM_TYPEMOUSE) {
        if (size < offsetof(RAWINPUT, data) + sizeof(RAWMOUSE)) {
            return;
        }
        const RAWMOUSE& mouse = raw.data.mouse;

        constexpr USHORT kButtonDown[3] = {RI_MOUSE_LEFT_BUTTON_DOWN,
                                           RI_MOUSE_RIGHT_BUTTON_DOWN,
                                           RI_MOUSE_MIDDLE_BUTTON_DOWN};
        constexpr USHORT kButtonUp[3] = {RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP,
                                         RI_MOUSE_MIDDLE_BUTTON_UP};
        // 契约头文件没有独立的按钮掩码成员；先取共享状态当前值，再叠加本报文的变化量。
        std::uint8_t buttons = static_cast<std::uint8_t>(state_.Capture(now_us).buttons & 0x07u);
        bool buttons_changed = false;
        for (int index = 0; index < 3; ++index) {
            const std::uint8_t mask = static_cast<std::uint8_t>(1u << index);
            if ((mouse.usButtonFlags & kButtonDown[index]) != 0) {
                buttons = static_cast<std::uint8_t>(buttons | mask);
                buttons_changed = true;
            }
            if ((mouse.usButtonFlags & kButtonUp[index]) != 0) {
                buttons = static_cast<std::uint8_t>(buttons & static_cast<std::uint8_t>(~mask));
                buttons_changed = true;
            }
        }
        if (buttons_changed) {
            state_.SetButtons(buttons, now_us);
        }

        double wheel = 0.0;
        if ((mouse.usButtonFlags & RI_MOUSE_WHEEL) != 0) {
            // 滚轮数据以 120 为一步（WHEEL_DELTA）；内部按原始单位累计，不乘灵敏度。
            wheel = static_cast<double>(static_cast<SHORT>(mouse.usButtonData));
        }

        // 绝对坐标设备（触摸、远程桌面等）不能伪装成相对鼠标；按钮和滚轮仍然有效。
        const bool relative = (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0;
        const double dx = relative ? static_cast<double>(mouse.lLastX) : 0.0;
        const double dy = relative ? static_cast<double>(mouse.lLastY) : 0.0;
        if (dx != 0.0 || dy != 0.0 || wheel != 0.0) {
            state_.AddMotion(dx, dy, wheel, now_us);
        }
    }
}

std::string InputController::error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

}  // namespace pip
