#include "common/paths.h"

#include <windows.h>

#include <array>
#include <iterator>

namespace pip {
namespace paths {
namespace {

std::wstring Environment(const wchar_t* name) {
    std::array<wchar_t, 32767> buffer{};
    const DWORD length = GetEnvironmentVariableW(name, buffer.data(),
                                                 static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return std::wstring();
    }
    return std::wstring(buffer.data(), length);
}

}  // namespace

std::wstring AppDataDirectory() {
    const std::wstring local = Environment(L"LOCALAPPDATA");
    if (local.empty()) {
        return L"PIPClientMfc";
    }
    return local + L"\\PIP\\PIPClientMfc";
}

std::wstring LogDirectory() { return AppDataDirectory() + L"\\logs"; }

std::wstring SettingsPath() { return AppDataDirectory() + L"\\settings.ini"; }

std::wstring ExecutableDirectory() {
    std::array<wchar_t, 32767> buffer{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return L".";
    }
    std::wstring path(buffer.data(), length);
    const auto separator = path.find_last_of(L'\\');
    if (separator == std::wstring::npos) {
        return L".";
    }
    return path.substr(0, separator);
}

std::wstring AssetPath(const std::wstring& file_name) {
    return AssetsDirectory() + L"\\" + file_name;
}

std::wstring AssetsDirectory() { return ExecutableDirectory() + L"\\assets"; }

}  // namespace paths
}  // namespace pip
