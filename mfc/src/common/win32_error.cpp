#include "common/win32_error.h"

#include <windows.h>

#include <cstdio>

namespace pip {

std::wstring FormatWin32Error(unsigned long error_code) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error_code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);

    std::wstring message;
    if (length && buffer) {
        message.assign(buffer, length);
        LocalFree(buffer);
        // 系统消息常以 \r\n 结尾；统一去掉，避免日志出现多行。
        while (!message.empty() &&
               (message.back() == L'\n' || message.back() == L'\r' || message.back() == L' ')) {
            message.pop_back();
        }
    } else {
        message = L"未知系统错误";
    }

    wchar_t code[24]{};
    std::swprintf(code, 24, L"0x%08lX", error_code);
    return message + L" (" + code + L")";
}

std::wstring LastWin32Error() {
    const DWORD code = GetLastError();
    return FormatWin32Error(code);
}

}  // namespace pip
