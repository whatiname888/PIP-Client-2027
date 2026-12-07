#pragma once

#include <string>

namespace pip {

/**
 * UTF-8 → UTF-16。
 *
 * 非法字节按 Windows 的替换字符处理，不抛异常；界面和日志层可以接受这种降级，
 * 协议层不得用本函数解析二进制负载。
 */
std::wstring ToWide(const std::string& text);

/**
 * UTF-16 → UTF-8。
 *
 * 用于日志与配置写盘；调用方保证 text 是合法 UTF-16（配置和界面文本均如此）。
 */
std::string ToUtf8(const std::wstring& text);

}  // namespace pip
