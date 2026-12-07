#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace pip {

/**
 * 原生输入与 MQTT 发送线程共用的有界状态存储。
 *
 * 全部方法线程安全，不进行 I/O、不持有窗口句柄。按键以 Win32 虚拟键码记录，对外
 * 只暴露官方 16 位 keyboard_value；鼠标运动按本捕获代次累计，发送端取差值得到每周期
 * 位移。时间统一使用本机单调微秒。
 */
class InputState final {
   public:
    /** 当前采集代次的一致快照；运动量只在 generation 相同时可相减。 */
    struct Sample {
        bool valid = false;        ///< 上次事件是否仍在健康窗口内（25 ms）。
        bool locked = false;       ///< 捕获资格是否有效。
        std::uint64_t generation = 0;
        double x = 0;              ///< 累计相对位移，屏幕坐标右为正。
        double y = 0;              ///< 累计相对位移，屏幕坐标下为正。
        double wheel = 0;          ///< 累计滚轮格数（120 单位/格）。
        std::uint16_t keyboard = 0;  ///< 官方 16 位键位图。
        std::uint8_t buttons = 0;    ///< bit0 左、bit1 右、bit2 中。
        double sensitivity = 1.0;
        bool invert_y = false;
        int frequency = 200;
        std::int64_t last_event_us = 0;
    };

    /** 开始新的捕获代次；旧代次运动量作废，已按住的键保持按下状态。 */
    void BeginCapture(bool locked);
    /** 结束捕获；锁定状态置为 false，后续 Sample 不再有效。 */
    void EndCapture();

    /** 按键状态变化；同一物理键重复按下不改变状态。 */
    void SetKey(std::uint32_t virtual_key, bool down, std::int64_t now_us);

    /** 一次相对运动事件；单位与系统 RAW INPUT 相同（像素级相对量）。 */
    void AddMotion(double dx, double dy, double wheel, std::int64_t now_us);

    /** 鼠标按键变化；buttons 为 bit0/1/2 掩码。 */
    void SetButtons(std::uint8_t buttons, std::int64_t now_us);

    /** 保存灵敏度/反转/频率设置；下一次 Sample 起生效。 */
    void SetSettings(double sensitivity, bool invert_y, int frequency);

    /** 线程安全快照；有效期为最近一次事件后 25 ms。 */
    Sample Capture(std::int64_t now_us) const;

    /** 捕获代次；发送端据此判断是否需要清空位移水位。 */
    std::uint64_t generation() const;

    /** 复位全部按键与运动（失焦、停止输出时调用）。 */
    void Reset();

   private:
    void RecomputeKeyboardLocked();

    mutable std::mutex mutex_;
    std::array<std::uint32_t, 512> pressed_vk_{};  ///< 按下的虚拟键码集合，0 表示空槽。
    std::size_t pressed_count_ = 0;
    std::uint16_t keyboard_ = 0;  ///< 由按下集合派生的官方 16 位键位图。
    std::uint8_t buttons_ = 0;
    double x_ = 0;
    double y_ = 0;
    double wheel_ = 0;
    std::uint64_t generation_ = 0;
    bool locked_ = false;
    double sensitivity_ = 1.0;
    bool invert_y_ = false;
    int frequency_ = 200;
    std::int64_t last_event_us_ = 0;
};

}  // namespace pip
