#include "ui/main_frame.h"

#include <algorithm>

#include "common/logger.h"
#include "common/paths.h"
#include "common/strings.h"
#include "res/resource.h"
#include "ui/theme.h"
#include "ui/ui_commands.h"

namespace pip {
namespace {

constexpr UINT kRefreshTimerId = 1;

/** 创建窗口前读取系统 DPI 比例，保证初始尺寸按逻辑像素换算成物理像素。 */
float SystemDpiScale() {
    using GetDpiForSystemFn = UINT(WINAPI*)();
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        const auto get_dpi =
            reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"));
        if (get_dpi) {
            const UINT dpi = get_dpi();
            if (dpi > 0) {
                return static_cast<float>(dpi) / 96.0F;
            }
        }
    }
    HDC screen = GetDC(nullptr);
    const int dpi = screen ? GetDeviceCaps(screen, LOGPIXELSY) : 96;
    if (screen) {
        ReleaseDC(nullptr, screen);
    }
    return dpi > 0 ? static_cast<float>(dpi) / 96.0F : 1.0F;
}

/** 读取窗口 DPI 比例；早期系统不支持 GetDpiForWindow 时退回 96 DPI。 */
float WindowDpiScale(HWND window) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        const auto get_dpi =
            reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(user32, "GetDpiForWindow"));
        if (get_dpi) {
            const UINT dpi = get_dpi(window);
            if (dpi > 0) {
                return static_cast<float>(dpi) / 96.0F;
            }
        }
    }
    return 1.0F;
}

}  // namespace

BEGIN_MESSAGE_MAP(MainFrame, CFrameWnd)
ON_WM_CREATE()
ON_WM_SIZE()
ON_WM_PAINT()
ON_WM_ERASEBKGND()
ON_WM_CLOSE()
ON_WM_GETMINMAXINFO()
ON_WM_SETFOCUS()
ON_WM_INPUT()
ON_WM_TIMER()
ON_COMMAND(ui::kCmdEnterArena, &MainFrame::OnCmdEnterArena)
ON_COMMAND(ui::kCmdReturnWelcome, &MainFrame::OnCmdReturnWelcome)
ON_COMMAND(ui::kCmdToggleFullScreen, &MainFrame::OnCmdToggleFullScreen)
ON_COMMAND_RANGE(ui::kCmdOpenMenuBase, ui::kCmdOpenMenuBase + 7, &MainFrame::OnCmdOpenMenu)
ON_MESSAGE(ClientController::kBackendState, &MainFrame::OnBackendState)
ON_MESSAGE(ClientController::kBackendMessage, &MainFrame::OnBackendMessage)
ON_MESSAGE(ClientController::kBackendFrame, &MainFrame::OnBackendFrame)
ON_MESSAGE(ClientController::kBackendStatistics, &MainFrame::OnBackendStatistics)
ON_MESSAGE(ClientController::kBackendError, &MainFrame::OnBackendError)
ON_MESSAGE(ClientController::kBackendSerialPayload, &MainFrame::OnBackendSerialPayload)
END_MESSAGE_MAP()

MainFrame::MainFrame() = default;

MainFrame::~MainFrame() {
    if (refresh_timer_ != 0) {
        KillTimer(kRefreshTimerId);
        refresh_timer_ = 0;
    }
    // 视图指针由子窗口生命周期管理；控制器必须在窗口销毁前释放后台线程。
    menu_ = nullptr;
    arena_ = nullptr;
    welcome_ = nullptr;
    controller_.reset();
}

bool MainFrame::CreateMainWindow() {
    const HICON icon = static_cast<HICON>(::LoadImageW(AfxGetInstanceHandle(),
                                                       MAKEINTRESOURCEW(IDI_PIP_CLIENT),
                                                       IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    const CString class_name = AfxRegisterWndClass(
        CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, ::LoadCursorW(nullptr, IDC_ARROW), nullptr, icon);

    // 1280x720 是逻辑尺寸：按系统 DPI 换成物理像素，否则高 DPI 下自绘布局会溢出窗口。
    const float dpi_scale = SystemDpiScale();
    CRect rect(0, 0, static_cast<int>(std::lround(1280.0F * dpi_scale)),
               static_cast<int>(std::lround(720.0F * dpi_scale)));
    if (!Create(class_name, L"PIP Client (MFC)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, rect,
                nullptr, nullptr)) {
        return false;
    }
    SetIcon(icon, TRUE);
    SetIcon(icon, FALSE);
    CenterWindow();
    return true;
}

int MainFrame::OnCreate(LPCREATESTRUCT create_struct) {
    if (CFrameWnd::OnCreate(create_struct) == -1) {
        return -1;
    }

    theme::SetDpi(WindowDpiScale(m_hWnd));
    theme::LoadBundledFonts(paths::AssetsDirectory());

    controller_ = std::make_unique<ClientController>(m_hWnd);
    std::wstring error;
    if (!controller_->Initialize(&error)) {
        Logger::Instance().Write(LogLevel::kError, "app", "initialize_failed", ToUtf8(error));
    }
    theme::SetUiSize(controller_->preferences().ui_size);

    auto* welcome = new WelcomeView();
    if (!welcome->Create(this, controller_.get())) {
        delete welcome;
        return -1;
    }
    welcome_ = welcome;

    auto* arena = new ArenaView();
    if (!arena->Create(this, controller_.get())) {
        delete arena;
        return -1;
    }
    arena_ = arena;

    auto* menu = new ClientMenu();
    if (!menu->Create(this, controller_.get(), this)) {
        delete menu;
        return -1;
    }
    menu_ = menu;

    LayoutChildren();
    SwitchTo(Page::kWelcome);
    if (controller_->preferences().full_screen) {
        ToggleFullScreen();
    }
    refresh_timer_ = SetTimer(kRefreshTimerId, 1000, nullptr);
    UpdateTitle();
    Logger::Instance().Write(LogLevel::kInfo, "ui", "main_window_ready");
    return 0;
}

void MainFrame::OnSize(UINT type, int width, int height) {
    CFrameWnd::OnSize(type, width, height);
    if (width <= 0 || height <= 0) {
        return;
    }
    LayoutChildren();
}

void MainFrame::LayoutChildren() {
    if (!welcome_ && !arena_ && !menu_) {
        return;
    }
    CRect client;
    GetClientRect(&client);
    if (welcome_ && welcome_->GetSafeHwnd()) {
        welcome_->MoveWindow(&client);
    }
    if (arena_ && arena_->GetSafeHwnd()) {
        arena_->MoveWindow(&client);
    }
    if (menu_ && menu_->GetSafeHwnd()) {
        // 菜单浮层覆盖整个客户区，内部自行绘制半透明遮罩与面板。
        menu_->MoveWindow(&client);
    }
}

void MainFrame::SwitchTo(Page page) {
    page_ = page;
    if (page == Page::kArena) {
        if (welcome_) {
            welcome_->ShowWindow(SW_HIDE);
        }
        if (arena_) {
            arena_->ShowWindow(SW_SHOW);
            arena_->Refresh();
        }
    } else {
        if (arena_) {
            arena_->ShowWindow(SW_HIDE);
        }
        if (welcome_) {
            welcome_->ShowWindow(SW_SHOW);
            welcome_->Refresh();
        }
    }
    CloseMenu();
    UpdateTitle();
}

void MainFrame::RefreshPage() {
    if (page_ == Page::kArena) {
        if (arena_) {
            arena_->Refresh();
        }
    } else if (welcome_) {
        welcome_->Refresh();
    }
    if (IsMenuOpen() && menu_) {
        menu_->Refresh();
    }
}

void MainFrame::UpdateTitle() {
    CString title = L"PIP Client (MFC)";
    if (controller_) {
        const auto& session = controller_->preferences().session;
        title.AppendFormat(L" · %hs · %u", session.broker_host.c_str(), session.robot_id);
    }
    SetWindowTextW(title);
}

void MainFrame::OpenMenu(ClientMenu::Panel panel) {
    if (!menu_) {
        return;
    }
    menu_->Show(panel);
    menu_->SetFocus();
    UpdateWindow();
}

void MainFrame::CloseMenu() {
    if (menu_) {
        menu_->Hide();
    }
    if (page_ == Page::kArena) {
        if (arena_) {
            arena_->SetFocus();
        }
    }
}

bool MainFrame::IsMenuOpen() const { return menu_ && menu_->IsWindowVisible(); }

void MainFrame::ToggleFullScreen() {
    if (!full_screen_) {
        saved_style_ = GetWindowLongW(m_hWnd, GWL_STYLE);
        saved_placement_.length = sizeof(saved_placement_);
        GetWindowPlacement(&saved_placement_);

        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), &monitor);
        SetWindowLongW(m_hWnd, GWL_STYLE, saved_style_ & ~(WS_CAPTION | WS_THICKFRAME));
        SetWindowPos(nullptr, monitor.rcMonitor.left, monitor.rcMonitor.top,
                     monitor.rcMonitor.right - monitor.rcMonitor.left,
                     monitor.rcMonitor.bottom - monitor.rcMonitor.top,
                     SWP_NOZORDER | SWP_FRAMECHANGED);
        full_screen_ = true;
    } else {
        SetWindowLongW(m_hWnd, GWL_STYLE, saved_style_);
        SetWindowPlacement(&saved_placement_);
        SetWindowPos(nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        full_screen_ = false;
    }
    if (welcome_) {
        welcome_->Refresh();
    }
    if (arena_) {
        arena_->Refresh();
    }
}

BOOL MainFrame::PreTranslateMessage(MSG* message) {
    if (message->message == WM_KEYDOWN) {
        switch (message->wParam) {
            case VK_F11:
                ToggleFullScreen();
                return TRUE;
            case VK_ESCAPE:
                if (IsMenuOpen()) {
                    CloseMenu();
                } else if (page_ == Page::kArena) {
                    OpenMenu(ClientMenu::Panel::kSession);
                }
                return TRUE;
            default:
                break;
        }
    }
    return CFrameWnd::PreTranslateMessage(message);
}

bool MainFrame::DispatchBackend(unsigned int message, WPARAM wparam, LPARAM lparam) {
    if (!controller_) {
        return false;
    }
    return controller_->HandleBackendMessage(message, wparam, lparam);
}

LRESULT MainFrame::OnBackendState(WPARAM wparam, LPARAM lparam) {
    DispatchBackend(ClientController::kBackendState, wparam, lparam);
    UpdateTitle();
    RefreshPage();
    return 0;
}

LRESULT MainFrame::OnBackendMessage(WPARAM wparam, LPARAM lparam) {
    DispatchBackend(ClientController::kBackendMessage, wparam, lparam);
    RefreshPage();
    return 0;
}

LRESULT MainFrame::OnBackendFrame(WPARAM wparam, LPARAM lparam) {
    DispatchBackend(ClientController::kBackendFrame, wparam, lparam);
    if (arena_) {
        arena_->OnFrameAvailable();
    }
    return 0;
}

LRESULT MainFrame::OnBackendStatistics(WPARAM wparam, LPARAM lparam) {
    DispatchBackend(ClientController::kBackendStatistics, wparam, lparam);
    if (arena_) {
        arena_->Refresh();
    }
    return 0;
}

LRESULT MainFrame::OnBackendError(WPARAM wparam, LPARAM lparam) {
    DispatchBackend(ClientController::kBackendError, wparam, lparam);
    RefreshPage();
    return 0;
}

LRESULT MainFrame::OnBackendSerialPayload(WPARAM wparam, LPARAM lparam) {
    DispatchBackend(ClientController::kBackendSerialPayload, wparam, lparam);
    return 0;
}

void MainFrame::OnPaint() {
    CPaintDC dc(this);
    CRect client;
    GetClientRect(&client);
    dc.FillSolidRect(&client, RGB(11, 27, 42));
}

BOOL MainFrame::OnEraseBkgnd(CDC* /*dc*/) { return TRUE; }

void MainFrame::OnClose() {
    Logger::Instance().Write(LogLevel::kInfo, "ui", "main_window_close");
    CFrameWnd::OnClose();
}

void MainFrame::OnGetMinMaxInfo(MINMAXINFO* info) {
    CFrameWnd::OnGetMinMaxInfo(info);
    // 最小尺寸按 DPI 缩放，保证 HUD 与设置页不被压到不可用。
    info->ptMinTrackSize.x = static_cast<LONG>(theme::Px(960));
    info->ptMinTrackSize.y = static_cast<LONG>(theme::Px(600));
}

void MainFrame::OnSetFocus(CWnd* old_window) {
    CFrameWnd::OnSetFocus(old_window);
    if (IsMenuOpen() && menu_) {
        menu_->SetFocus();
    } else if (page_ == Page::kArena && arena_) {
        arena_->SetFocus();
    } else if (welcome_) {
        welcome_->SetFocus();
    }
}

void MainFrame::OnRawInput(UINT input_code, HRAWINPUT raw_input) {
    (void)input_code;
    if (controller_) {
        // 原生输入只在 UI 线程解析；采集是否生效由 InputController 的页面/输出开关决定。
        controller_->HandleRawInput(reinterpret_cast<void*>(raw_input));
    }
}

void MainFrame::OnTimer(UINT_PTR timer_id) {
    if (timer_id == kRefreshTimerId) {
        // 低频刷新数据新鲜度与诊断角标；不触发网络或磁盘操作。
        RefreshPage();
    }
    CFrameWnd::OnTimer(timer_id);
}

void MainFrame::OnCmdEnterArena() {
    if (!controller_) {
        return;
    }
    std::wstring error;
    if (!controller_->EnterArena(&error)) {
        MessageBoxW(error.c_str(), L"无法进入赛场", MB_OK | MB_ICONERROR);
        return;
    }
    SwitchTo(Page::kArena);
    if (arena_) {
        // 进入时清空上一场残留画面：StopVideo 后 latest_frame_ 已为空。
        arena_->OnFrameAvailable();
        arena_->Refresh();
        arena_->SetFocus();
    }
}

void MainFrame::OnCmdReturnWelcome() {
    if (!controller_) {
        return;
    }
    controller_->ReturnToWelcome();
    SwitchTo(Page::kWelcome);
    if (welcome_) {
        welcome_->SetFocus();
    }
}

void MainFrame::OnCmdToggleFullScreen() { ToggleFullScreen(); }

void MainFrame::OnCmdOpenMenu(UINT command_id) {
    const int panel = static_cast<int>(command_id - ui::kCmdOpenMenuBase);
    OpenMenu(static_cast<ClientMenu::Panel>(std::clamp(panel, 0, 7)));
}

}  // namespace pip
