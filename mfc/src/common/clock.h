#pragma once

#include <cstdint>

namespace pip {

/**
 * 本机单调时钟，单位微秒。
 *
 * 基于 QueryPerformanceCounter，保证同一进程内单调不减；只用于测量本机时间差、
 * 限频和超时判断，不得与对端（服务器或其他机器）的时间戳相减。
 */
int64_t MonotonicMicros();

/**
 * 本机单调时钟，单位毫秒；语义与 MonotonicMicros 相同，只做单位换算。
 */
int64_t MonotonicMillis();

}  // namespace pip
