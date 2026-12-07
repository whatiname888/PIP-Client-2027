#include "serial/serial_controller.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/strings.h"
#include "common/win32_error.h"
#include "serial/serial_frame.h"

namespace pip {
namespace {

/** 单次 ReadFile 的缓存上限；解析器内部另有 69 字节残帧缓存。 */
constexpr DWORD kReadBufferBytes = 4096;
/** 读间隔超时：最后一批字节到达后最多再等 25 ms，借空闲窗口驱动残帧过期检查。 */
constexpr DWORD kReadIntervalTimeoutMs = 25;
/** 无任何字节时的读总超时；同时决定 Close 等待读线程退出的上限。 */
constexpr DWORD kReadTotalTimeoutMs = 25;
/** 单帧写入超时；921600 波特率下 69 字节远小于该值。 */
constexpr DWORD kWriteTotalTimeoutMs = 1000;
/** 串口名长度上限，与 Qt 版配置校验保持一致。 */
constexpr std::size_t kMaxPortNameLength = 1024;
constexpr std::uint32_t kMaxBaudRate = 4000000;

/** 端口名必须非空、无首尾空白、无内嵌 NUL；失败时给出中文原因。 */
bool IsValidPortName(const std::string& name, std::wstring* reason) {
    if (name.empty()) {
        *reason = L"请选择或填写串口设备";
        return false;
    }
    if (name.size() > kMaxPortNameLength) {
        *reason = L"串口名称过长";
        return false;
    }
    if (name.find('\0') != std::string::npos) {
        *reason = L"串口名称不能包含 NUL";
        return false;
    }
    const auto is_space = [](unsigned char value) { return std::isspace(value) != 0; };
    if (is_space(static_cast<unsigned char>(name.front())) ||
        is_space(static_cast<unsigned char>(name.back()))) {
        *reason = L"串口名称不能包含首尾空白";
        return false;
    }
    return true;
}

/** 统一使用 \\\\.\\COMx 设备路径，避免 COM 名与普通文件名冲突。 */
std::wstring DevicePathFor(const std::string& port_name) {
    const std::wstring wide = ToWide(port_name);
    constexpr wchar_t kDevicePrefix[] = L"\\\\.\\";
    if (wide.rfind(kDevicePrefix, 0) == 0) {
        return wide;
    }
    return std::wstring(kDevicePrefix) + wide;
}

/** 把 CreateFile 失败码翻译成用户可处理的提示；未知错误保留系统原文。 */
std::wstring DescribePortOpenFailure(DWORD error_code) {
    switch (error_code) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_DEV_NOT_EXIST:
            return L"串口不存在";
        case ERROR_ACCESS_DENIED:
            return L"串口被占用或没有访问权限";
        case ERROR_INVALID_NAME:
            return L"串口名称非法";
        case ERROR_SHARING_VIOLATION:
            return L"串口正被其他程序占用";
        default:
            return FormatWin32Error(error_code);
    }
}

/**
 * 枚举 HKLM\\HARDWARE\\DEVICEMAP\\SERIALCOMM 的注册表值。
 *
 * 该键由串口驱动维护，值是 COMx 名称，不打开端口。自然序（COM2 < COM10）排序后
 * 返回，便于下拉框稳定显示；没有串口或无法读取时返回空列表，不视为错误。
 */
std::vector<std::string> EnumerateSerialRegistry() {
    std::vector<std::string> ports;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ,
                      &key) != ERROR_SUCCESS) {
        return ports;
    }

    constexpr DWORD kValueNameChars = 256;
    constexpr DWORD kValueDataChars = 256;
    for (DWORD index = 0;; ++index) {
        wchar_t value_name[kValueNameChars]{};
        DWORD value_name_size = kValueNameChars;
        wchar_t value_data[kValueDataChars]{};
        DWORD value_data_size = static_cast<DWORD>(sizeof(value_data));
        DWORD type = 0;
        const LSTATUS status =
            RegEnumValueW(key, index, value_name, &value_name_size, nullptr, &type,
                          reinterpret_cast<BYTE*>(value_data), &value_data_size);
        if (status == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (status == ERROR_MORE_DATA) {
            continue;  // 名称或数据超过固定缓冲；串口名远小于上限，跳过异常项。
        }
        if (status != ERROR_SUCCESS) {
            break;
        }
        if (type != REG_SZ && type != REG_EXPAND_SZ) {
            continue;
        }
        std::size_t length = value_data_size / sizeof(wchar_t);
        while (length > 0 && value_data[length - 1] == L'\0') {
            --length;
        }
        if (length > 0) {
            ports.push_back(ToUtf8(std::wstring(value_data, length)));
        }
    }
    RegCloseKey(key);

    const auto com_index = [](const std::string& name) {
        if (name.size() < 4 || name[0] != 'C' || name[1] != 'O' || name[2] != 'M') {
            return std::pair<bool, long long>{false, 0};
        }
        long long value = 0;
        for (std::size_t position = 3; position < name.size(); ++position) {
            if (name[position] < '0' || name[position] > '9') {
                return std::pair<bool, long long>{false, 0};
            }
            value = value * 10 + (name[position] - '0');
            if (value > 1000000) {
                return std::pair<bool, long long>{false, 0};
            }
        }
        return std::pair<bool, long long>{true, value};
    };
    std::sort(ports.begin(), ports.end(),
              [&com_index](const std::string& left, const std::string& right) {
                  const auto left_key = com_index(left);
                  const auto right_key = com_index(right);
                  if (left_key.first && right_key.first && left_key.second != right_key.second) {
                      return left_key.second < right_key.second;
                  }
                  return left < right;
              });
    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
    return ports;
}

}  // namespace

SerialController::SerialController() = default;

SerialController::~SerialController() { Close(); }

bool SerialController::Open(const SerialSettings& settings, PayloadHandler on_payload,
                            std::wstring* error) {
    // Open/Close 只从 UI 线程调用；先释放旧句柄和读线程，避免新旧连接共用端口。
    Close();

    const auto fail = [&](const std::wstring& detail) {
        if (error) {
            *error = detail;
        }
        SetError(ToUtf8(detail));
        state_.store(SerialState::kError, std::memory_order_relaxed);
        return false;
    };

    std::wstring reason;
    if (!IsValidPortName(settings.port_name, &reason)) {
        return fail(reason);
    }
    if (settings.baud_rate < 1 || settings.baud_rate > kMaxBaudRate) {
        return fail(L"波特率须为 1–4000000 的整数");
    }
    const std::wstring device_path = DevicePathFor(settings.port_name);
    if (device_path.size() <= 4) {
        return fail(L"串口名称不是有效的 UTF-8 文本");
    }

    state_.store(SerialState::kOpening, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        port_name_ = settings.port_name;
        error_.clear();
        statistics_ = Statistics{};
    }
    on_payload_ = std::move(on_payload);
    stopping_.store(false, std::memory_order_relaxed);

    // 共享模式 0：独占端口，避免两个进程交错读写同一控制器。
    HANDLE handle =
        CreateFileW(device_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        // GetLastError 必须紧邻 CreateFile 保存：ToWide/FormatMessage 等调用会覆盖它。
        const DWORD code = GetLastError();
        return fail(L"打开串口 " + ToWide(settings.port_name) + L" 失败: " +
                    DescribePortOpenFailure(code));
    }

    const auto close_handle = [&handle] {
        if (handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    };

    // 驱动缓冲与读线程缓存解耦：驱动侧各 4 KiB，读线程按 25 ms 超时批量取走。
    if (!SetupComm(handle, kReadBufferBytes, kReadBufferBytes)) {
        const DWORD code = GetLastError();
        close_handle();
        return fail(L"配置串口缓冲区失败: " + FormatWin32Error(code));
    }

    DCB dcb{};
    dcb.DCBlength = static_cast<DWORD>(sizeof(dcb));
    if (!GetCommState(handle, &dcb)) {
        const DWORD code = GetLastError();
        close_handle();
        return fail(L"读取串口参数失败: " + FormatWin32Error(code));
    }
    dcb.BaudRate = static_cast<DWORD>(settings.baud_rate);
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;  // 只做线路使能，不参与流控。
    dcb.fDsrSensitivity = FALSE;
    dcb.fTXContinueOnXoff = TRUE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    if (!SetCommState(handle, &dcb)) {
        const DWORD code = GetLastError();
        close_handle();
        return fail(L"应用串口参数失败（921600/8N1/无流控可能不被驱动支持）: " +
                    FormatWin32Error(code));
    }

    COMMTIMEOUTS timeouts{};
    // 读：最后字节后等待 25 ms 即返回；完全无数据时 25 ms 返回 0 字节，用于残帧超时。
    timeouts.ReadIntervalTimeout = kReadIntervalTimeoutMs;
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.ReadTotalTimeoutConstant = kReadTotalTimeoutMs;
    timeouts.WriteTotalTimeoutMultiplier = 0;
    timeouts.WriteTotalTimeoutConstant = kWriteTotalTimeoutMs;
    if (!SetCommTimeouts(handle, &timeouts)) {
        const DWORD code = GetLastError();
        close_handle();
        return fail(L"配置串口超时失败: " + FormatWin32Error(code));
    }

    // 打开后清掉驱动内打开前积压的输入，只接受本代新数据。
    if (!PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR)) {
        const DWORD code = GetLastError();
        close_handle();
        return fail(L"清理串口缓冲失败: " + FormatWin32Error(code));
    }

    // 同步 ReadFile + 超时轮询不依赖 WaitCommEvent；掩码仍登记，便于驱动上报线路错误。
    if (!SetCommMask(handle, EV_RXCHAR | EV_ERR)) {
        const DWORD code = GetLastError();
        close_handle();
        return fail(L"配置串口事件掩码失败: " + FormatWin32Error(code));
    }

    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        handle_ = handle;
    }
    state_.store(SerialState::kOpen, std::memory_order_relaxed);

    try {
        reader_ = std::thread(&SerialController::ReadLoop, this);
    } catch (const std::system_error& exception) {
        {
            std::lock_guard<std::mutex> lock(handle_mutex_);
            handle_ = nullptr;
        }
        close_handle();
        on_payload_ = nullptr;
        state_.store(SerialState::kError, std::memory_order_relaxed);
        const std::wstring detail =
            L"创建串口读取线程失败: " + ToWide(std::string(exception.what()));
        SetError(ToUtf8(detail));
        if (error) {
            *error = detail;
        }
        return false;
    }

    if (error) {
        error->clear();
    }
    return true;
}

void SerialController::Close() {
    stopping_.store(true, std::memory_order_relaxed);
    state_.store(SerialState::kClosed, std::memory_order_relaxed);

    void* handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        handle = handle_;
    }
    if (handle != nullptr) {
        // 先取消句柄上的 I/O，再取消读线程正在阻塞的同步 ReadFile；两者都只是唤醒手段，
        // 真正的句柄关闭放在 join 之后，避免读线程访问已被系统复用的句柄值。
        ::CancelIoEx(static_cast<HANDLE>(handle), nullptr);
        if (reader_.joinable()) {
            ::CancelSynchronousIo(reader_.native_handle());
        }
    }
    if (reader_.joinable()) {
        reader_.join();
    }

    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        if (handle_ != nullptr) {
            ::CloseHandle(static_cast<HANDLE>(handle_));
            handle_ = nullptr;
        }
    }
    // 读线程退出后回调对象才可销毁，保证不会调用已失效的 std::function。
    on_payload_ = nullptr;
}

bool SerialController::SendPayload(const std::vector<std::uint8_t>& payload, std::wstring* error) {
    if (payload.size() > kSerialMaxPayloadBytes) {
        const std::wstring detail = L"串口负载最多 60 字节";
        SetError(ToUtf8(detail));
        if (error) {
            *error = detail;
        }
        return false;
    }

    // 写锁同时保护句柄生命周期和整帧顺序：不能把两帧字节交错写入同一端口。
    std::lock_guard<std::mutex> lock(handle_mutex_);
    if (handle_ == nullptr || state_.load(std::memory_order_relaxed) != SerialState::kOpen) {
        if (error) {
            *error = L"串口未打开";
        }
        return false;
    }

    std::uint8_t sequence = 0;
    {
        std::lock_guard<std::mutex> status_lock(status_mutex_);
        // sent_frames 同时充当发送序号：只有整帧写出成功才递增，失败复用当前序号，
        // 线上因此不会出现"跳号但没数据"的空洞；255 后自然按 8 位回绕。
        sequence = static_cast<std::uint8_t>(statistics_.sent_frames & 0xFFu);
    }
    const std::vector<std::uint8_t> frame = SerialFrame::Build(payload, sequence);
    if (frame.empty()) {
        if (error) {
            *error = L"串口帧编码失败";
        }
        return false;
    }

    DWORD written = 0;
    const BOOL written_ok =
        ::WriteFile(static_cast<HANDLE>(handle_), frame.data(),
                    static_cast<DWORD>(frame.size()), &written, nullptr);
    if (!written_ok || written != static_cast<DWORD>(frame.size())) {
        const DWORD code = written_ok ? ERROR_SUCCESS : GetLastError();
        const std::wstring detail =
            code == ERROR_SUCCESS ? L"写入串口不完整" : FormatWin32Error(code);
        const std::wstring message = L"发送串口失败: " + detail;
        SetError(ToUtf8(message));
        if (error) {
            *error = message;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> status_lock(status_mutex_);
        ++statistics_.sent_frames;
    }
    if (error) {
        error->clear();
    }
    return true;
}

void SerialController::ReadLoop() {
    HANDLE handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(handle_mutex_);
        handle = static_cast<HANDLE>(handle_);
    }
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        return;
    }

    // 解析器与读缓存只属于本线程；句柄在 Close join 之前保持有效，不会读到半关闭状态。
    SerialFrameParser parser;
    std::vector<std::uint8_t> buffer(kReadBufferBytes);
    while (!stopping_.load(std::memory_order_relaxed)) {
        DWORD read = 0;
        if (!::ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            const DWORD code = GetLastError();
            if (stopping_.load(std::memory_order_relaxed) || code == ERROR_OPERATION_ABORTED ||
                code == ERROR_INVALID_HANDLE) {
                break;  // Close 已取消 I/O；不把正常关闭记录成链路错误。
            }
            std::wstring detail = FormatWin32Error(code);
            DWORD communication_errors = 0;
            COMSTAT status{};
            if (::ClearCommError(handle, &communication_errors, &status) &&
                communication_errors != 0) {
                wchar_t suffix[64]{};
                std::swprintf(suffix, 64, L"，驱动错误=0x%08lX", communication_errors);
                detail += suffix;
            }
            SetError(ToUtf8(L"读取串口失败: " + detail));
            state_.store(SerialState::kError, std::memory_order_relaxed);
            break;
        }

        const std::int64_t now_ms = MonotonicMillis();
        std::vector<std::vector<std::uint8_t>> payloads;
        if (read == 0) {
            // 25 ms 无新字节：空 feed 只驱动残帧超时，不产生负载。
            payloads = parser.Feed(nullptr, 0, now_ms);
        } else {
            payloads = parser.Feed(buffer.data(), read, now_ms);
        }

        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            statistics_.received_frames = parser.AcceptedCount();
            statistics_.parse_errors = parser.ErrorCount();
            statistics_.dropped_bytes = parser.DroppedBytes();
        }

        // 回调在锁外执行：上层可能调用 PostMessage，绝不能持串口锁进入 UI 线程。
        for (const auto& payload : payloads) {
            if (on_payload_) {
                on_payload_(payload);
            }
        }
    }
}

SerialController::Statistics SerialController::statistics() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return statistics_;
}

std::string SerialController::port_name() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return port_name_;
}

std::string SerialController::error() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return error_;
}

void SerialController::SetError(const std::string& error) {
    std::lock_guard<std::mutex> lock(status_mutex_);
    error_ = error;
}

std::vector<std::string> SerialController::EnumeratePorts() { return EnumerateSerialRegistry(); }

}  // namespace pip
