#include "common/clock.h"

#include <windows.h>

namespace pip {

int64_t MonotonicMicros() {
    // 频率在进程生命周期内固定；使用 static 初始化避免每帧查询系统信息。
    static const int64_t frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    // 只有达到 10 MHz 级别的 QPC 频率才用整数除法；低频计数器改用乘法后再除，避免秒级精度丢失。
    if (frequency >= 1000000) {
        return counter.QuadPart * 1000000 / frequency;
    }
    return counter.QuadPart * (1000000 / frequency);
}

int64_t MonotonicMillis() { return MonotonicMicros() / 1000; }

}  // namespace pip
