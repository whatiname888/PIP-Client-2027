#pragma once

#include <cstdio>
#include <mutex>
#include <string>

namespace pip {

/** 日志级别；只影响文本标签和筛选，不改变写入行为。 */
enum class LogLevel { kInfo, kWarning, kError };

/**
 * 会话日志。
 *
 * 每次启动在指定目录下创建独立文件（session-YYYYMMDD-HHMMSS.log），UTF-8 文本，
 * 每行包含本地时间、级别、组件、事件和可选上下文。全部方法线程安全；写入失败只降级
 * 为不写盘，不抛异常、不阻塞调用方超过一次 file 写入。
 *
 * 目录由调用者给出（默认 %LOCALAPPDATA%\PIP\PIPClientMfc\logs），日志中不得记录密钥、
 * 令牌或完整控制负载。
 */
class Logger final {
   public:
    /** 进程内单例；初始化前 Write 直接丢弃，避免启动早期崩溃路径产生空指针。 */
    static Logger& Instance();

    /**
     * 打开会话日志文件。
     *
     * @param directory 日志根目录；不存在时尝试逐级创建。
     * @param error 失败原因（可为空指针）。
     * @return 文件已打开返回 true；失败时保持关闭状态，后续 Write 被丢弃。
     */
    bool Open(const std::wstring& directory, std::wstring* error);

    /** 关闭文件；可重复调用，析构时自动执行。 */
    void Close();

    /**
     * 写一行日志。
     *
     * @param component 模块名，如 "mqtt"、"video"、"ui"。
     * @param event 稳定的事件标识，使用小写下划线，便于检索。
     * @param detail 可选上下文；不得包含密钥或大段二进制。
     */
    void Write(LogLevel level, const char* component, const std::string& event,
               const std::string& detail = std::string());

    /** 当前日志目录；未初始化时为空。 */
    const std::wstring& directory() const { return directory_; }

    /** 日志文件是否可写；诊断页据此显示降级说明。 */
    bool is_open() const { return file_ != nullptr; }

   private:
    Logger() = default;
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    mutable std::mutex mutex_;
    std::wstring directory_;
    std::FILE* file_ = nullptr;
};

}  // namespace pip
