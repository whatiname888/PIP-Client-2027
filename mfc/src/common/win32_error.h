#pragma once

#include <string>

namespace pip {

/**
 * 把 Windows 错误码转成 "说明 (0x码)" 形式的可读文本。
 *
 * 仅用于日志与界面提示，不解析码值的具体含义；调用方需传入 GetLastError 的原值。
 */
std::wstring FormatWin32Error(unsigned long error_code);

/**
 * 取当前线程最近一次 Windows 错误并格式化；等价于 FormatWin32Error(GetLastError())，
 * 但会先保存值，避免格式化过程覆盖错误码。
 */
std::wstring LastWin32Error();

}  // namespace pip
