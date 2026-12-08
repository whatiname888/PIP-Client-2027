#include "input/input_state.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace pip {
namespace {

/** 有效虚拟键码为 1..511 共 511 个；数组 512 槽，最多使用其中 511 槽。 */
constexpr std::size_t kPressedKeyCapacity = 511;
constexpr std::uint32_t kMaximumVirtualKey = 511;

/** 健康窗口：最近一次输入事件后 25 ms 内快照才可用于控制。 */
constexpr std::int64_t kHealthWindowUs = 25000;

/** 累计位移的异常上限；超过即认为本代捕获不可信，按 Qt 版行为作废。 */
constexpr double kMaximumMotionMagnitude = 1e12;

/**
 * 官方 keyboard_value 的固定位映射；返回 bit 下标，不参与协议的键返回 -1。
 *
 * 右 Shift 与右 Ctrl 合并到左侧同一 bit：Raw Input 的 VKey 在不同驱动上可能报
 * VK_SHIFT 或 VK_CONTROL，也可能报具体的 VK_LSHIFT、VK_RSHIFT 等键，因此两组都接受。
 */
int KeyboardBitForVirtualKey(std::uint32_t virtual_key) {
    switch (virtual_key) {
        case 0x57:  // W
            return 0;
        case 0x53:  // S
            return 1;
        case 0x41:  // A
            return 2;
        case 0x44:  // D
            return 3;
        case 0x10:  // VK_SHIFT
        case 0xA0:  // VK_LSHIFT
        case 0xA1:  // VK_RSHIFT
            return 4;
        case 0x11:  // VK_CONTROL
        case 0xA2:  // VK_LCONTROL
        case 0xA3:  // VK_RCONTROL
            return 5;
        case 0x51:  // Q
            return 6;
        case 0x45:  // E
            return 7;
        case 0x52:  // R
            return 8;
        case 0x46:  // F
            return 9;
        case 0x47:  // G
            return 10;
        case 0x5A:  // Z
            return 11;
        case 0x58:  // X
            return 12;
        case 0x43:  // C
            return 13;
        case 0x56:  // V
            return 14;
        case 0x42:  // B
            return 15;
        default:
            return -1;
    }
}

}  // namespace

void InputState::BeginCapture(bool locked) {
    std::lock_guard<std::mutex> lock(mutex_);
    // 新代次：上一代累计位移不能在发送端继续当作本代基线。
    ++generation_;
    locked_ = locked;
    x_ = 0;
    y_ = 0;
    wheel_ = 0;
    // 已按住的键保持：物理键没有收到释放事件，跨代次丢弃会造成"必须重按"。
}

void InputState::EndCapture() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    locked_ = false;
    // 位移属于已结束的代次；调用方若还要清除按键，应显式调用 Reset。
    x_ = 0;
    y_ = 0;
    wheel_ = 0;
}

void InputState::SetKey(std::uint32_t virtual_key, bool down, std::int64_t now_us) {
    if (virtual_key == 0 || virtual_key > kMaximumVirtualKey) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t index = pressed_count_;
    for (std::size_t position = 0; position < pressed_count_; ++position) {
        if (pressed_vk_[position] == virtual_key) {
            index = position;
            break;
        }
    }

    if (down) {
        if (index != pressed_count_) {
            // 同一物理键的重复按下不改变集合，只刷新健康时间，避免自动重复被当成失效。
            last_event_us_ = now_us;
            return;
        }
        if (pressed_count_ >= kPressedKeyCapacity) {
            return;  // 有效 VK 只有 511 个，正常路径不可达；防御异常输入。
        }
        pressed_vk_[pressed_count_] = virtual_key;
        ++pressed_count_;
    } else {
        if (index == pressed_count_) {
            // 按下发生在本次采集开始前时可能没有记录；释放仍算一次输入事件。
            last_event_us_ = now_us;
            return;
        }
        pressed_vk_[index] = pressed_vk_[pressed_count_ - 1];
        pressed_vk_[pressed_count_ - 1] = 0;  // 清理尾部，避免残留旧键码被误读。
        --pressed_count_;
    }

    last_event_us_ = now_us;
    RecomputeKeyboardLocked();
}

void InputState::AddMotion(double dx, double dy, double wheel, std::int64_t now_us) {
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(wheel)) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    last_event_us_ = now_us;
    const double next_x = x_ + dx;
    const double next_y = y_ + dy;
    const double next_wheel = wheel_ + wheel;
    if (std::abs(next_x) > kMaximumMotionMagnitude ||
        std::abs(next_y) > kMaximumMotionMagnitude ||
        std::abs(next_wheel) > kMaximumMotionMagnitude) {
        // 超出真实设备能力的累计量不允许无限增长；作废本代，等待下一次 BeginCapture。
        locked_ = false;
        x_ = 0;
        y_ = 0;
        wheel_ = 0;
        return;
    }
    x_ = next_x;
    y_ = next_y;
    wheel_ = next_wheel;
}

void InputState::SetButtons(std::uint8_t buttons, std::int64_t now_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    // 只保存 bit0/bit1/bit2；侧键不进入官方 buttons 字段。
    buttons_ = static_cast<std::uint8_t>(buttons & 0x07u);
    last_event_us_ = now_us;
}

void InputState::SetSettings(double sensitivity, bool invert_y, int frequency) {
    std::lock_guard<std::mutex> lock(mutex_);
    // 设置来自可手改的偏好文件，必须在此收敛范围，不能把 0 或 NaN 传给乘法路径。
    if (!std::isfinite(sensitivity)) {
        sensitivity = 1.0;
    }
    sensitivity_ = std::clamp(sensitivity, 0.05, 10.0);
    invert_y_ = invert_y;
    frequency_ = frequency == 75 ? 75 : 200;
}

InputState::Sample InputState::Capture(std::int64_t now_us) const {
    std::lock_guard<std::mutex> lock(mutex_);

    Sample sample;
    sample.generation = generation_;
    sample.x = x_;
    sample.y = y_;
    sample.wheel = wheel_;
    // 键位与按钮返回真实状态即使 valid=false：调用方仍需要它们维护物理按键集合，
    // 是否允许发送由 valid 决定。键位图在按下集合变化时已算好，这里只读缓存。
    sample.keyboard = keyboard_;
    sample.buttons = buttons_;
    sample.sensitivity = sensitivity_;
    sample.invert_y = invert_y_;
    sample.frequency = frequency_;
    sample.last_event_us = last_event_us_;
    sample.locked = locked_;
    sample.valid = locked_ && now_us >= last_event_us_ &&
                   now_us - last_event_us_ <= kHealthWindowUs;
    return sample;
}

std::uint64_t InputState::generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return generation_;
}

void InputState::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    pressed_vk_.fill(0);
    pressed_count_ = 0;
    keyboard_ = 0;
    buttons_ = 0;
    x_ = 0;
    y_ = 0;
    wheel_ = 0;
    locked_ = false;
    last_event_us_ = 0;
    // 清零位移必须换代：发送端只比较同代次样本，否则会把归零误算成一次反向位移。
    ++generation_;
}

void InputState::RecomputeKeyboardLocked() {
    std::uint16_t keyboard = 0;
    for (std::size_t index = 0; index < pressed_count_; ++index) {
        const int bit = KeyboardBitForVirtualKey(pressed_vk_[index]);
        if (bit >= 0) {
            keyboard |= static_cast<std::uint16_t>(1u << bit);
        }
    }
    keyboard_ = keyboard;
}

}  // namespace pip
