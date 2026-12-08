#include "common/logger.h"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <system_error>

#include "common/strings.h"

namespace pip {
namespace {

const char* LevelLabel(LogLevel level) {
    switch (level) {
        case LogLevel::kInfo:
            return "INFO ";
        case LogLevel::kWarning:
            return "WARN ";
        case LogLevel::kError:
            return "ERROR";
    }
    return "INFO ";
}

std::string LocalTimestamp() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                  static_cast<unsigned>(time.wYear), static_cast<unsigned>(time.wMonth),
                  static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
                  static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond),
                  static_cast<unsigned>(time.wMilliseconds));
    return buffer;
}

std::string FileTimestamp() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%04u%02u%02u-%02u%02u%02u",
                  static_cast<unsigned>(time.wYear), static_cast<unsigned>(time.wMonth),
                  static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
                  static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond));
    return buffer;
}

}  // namespace

Logger& Logger::Instance() {
    static Logger logger;
    return logger;
}

Logger::~Logger() { Close(); }

bool Logger::Open(const std::wstring& directory, std::wstring* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_) {
        std::fclose(file_);
        file_ = nullptr;
    }
    directory_ = directory;

    std::error_code code;
    std::filesystem::create_directories(directory_, code);
    if (code) {
        if (error) {
            *error = L"无法创建日志目录: " + ToWide(code.message());
        }
        return false;
    }

    const std::wstring path =
        directory_ + L"\\session-" + ToWide(FileTimestamp()) + L".log";
    const errno_t open_result = _wfopen_s(&file_, path.c_str(), L"wb");
    if (open_result != 0 || !file_) {
        file_ = nullptr;
        if (error) {
            *error = L"无法打开日志文件 (errno=" + std::to_wstring(open_result) + L"): " + path;
        }
        return false;
    }
    // 使用 UTF-8 输出；Windows 控制台/编辑器都按 UTF-8 读取该文件。
    std::fprintf(file_, "%s INFO  logger  session_opened  {\"path\":\"%s\"}\n",
                 LocalTimestamp().c_str(), ToUtf8(path).c_str());
    std::fflush(file_);
    return true;
}

void Logger::Close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_) {
        std::fclose(file_);
        file_ = nullptr;
    }
}

void Logger::Write(LogLevel level, const char* component, const std::string& event,
                   const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!file_) {
        // 未打开文件时仍然把严重错误输出到调试器，便于没有配置目录的早期启动排错。
        if (level == LogLevel::kError) {
            OutputDebugStringA((std::string("[PIP] ") + component + " " + event + " " + detail + "\n").c_str());
        }
        return;
    }
    std::string line = LocalTimestamp();
    line += ' ';
    line += LevelLabel(level);
    line += ' ';
    line += component;
    line += "  ";
    line += event;
    if (!detail.empty()) {
        line += "  ";
        line += detail;
    }
    line += '\n';
    std::fwrite(line.data(), 1, line.size(), file_);
    std::fflush(file_);
}

}  // namespace pip
