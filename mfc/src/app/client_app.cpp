#include "app/client_app.h"

#include <commctrl.h>
#include <gdiplus.h>

#include <string>

#include "common/logger.h"
#include "common/paths.h"
#include "common/strings.h"

namespace {

/** 把失败原因同时写入日志与调试输出；初始化阶段没有界面可显示。 */
void ReportStartupError(const char* event, const std::wstring& detail) {
    pip::Logger::Instance().Write(pip::LogLevel::kError, "app", event, pip::ToUtf8(detail));
    OutputDebugStringW((L"[PIP] " + detail + L"\n").c_str());
}

}  // namespace

BOOL CPIPClientApp::InitInstance() {
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&controls);

    CWinApp::InitInstance();
    AfxEnableControlContainer();

    std::wstring log_error;
    if (!pip::Logger::Instance().Open(pip::paths::LogDirectory(), &log_error)) {
        // 日志不可用不阻止启动，但必须在调试输出中留下可诊断的痕迹。
        OutputDebugStringW((L"[PIP] 日志初始化失败: " + log_error + L"\n").c_str());
    }
    pip::Logger::Instance().Write(pip::LogLevel::kInfo, "app", "application_start",
                                  "{\"version\":\"" PIP_VERSION "\"}");

    Gdiplus::GdiplusStartupInput startup_input;
    if (Gdiplus::GdiplusStartup(&gdiplus_token_, &startup_input, nullptr) != Gdiplus::Ok) {
        ReportStartupError("gdiplus_startup_failed", L"GDI+ 初始化失败，界面无法绘制。");
        return FALSE;
    }

    frame_ = std::make_unique<pip::MainFrame>();
    if (!frame_->CreateMainWindow()) {
        ReportStartupError("main_window_failed", L"主窗口创建失败。");
        return FALSE;
    }
    m_pMainWnd = frame_.get();
    frame_->ShowWindow(SW_SHOW);
    frame_->UpdateWindow();
    return TRUE;
}

int CPIPClientApp::ExitInstance() {
    // 先销毁窗口（停止全部后台线程），再关闭 GDI+，最后关闭日志，避免绘制回调写入已关闭的日志。
    frame_.reset();
    if (gdiplus_token_ != 0) {
        Gdiplus::GdiplusShutdown(gdiplus_token_);
        gdiplus_token_ = 0;
    }
    pip::Logger::Instance().Write(pip::LogLevel::kInfo, "app", "application_exit");
    pip::Logger::Instance().Close();
    return CWinApp::ExitInstance();
}
