#pragma once

#include <afxwin.h>

#include <memory>

#include "app/client_controller.h"
#include "ui/arena_view.h"
#include "ui/client_menu.h"
#include "ui/welcome_view.h"

namespace pip {

/**
 * 主框架窗口。
 *
 * 职责：创建并切换欢迎页/比赛页、承载客户端菜单浮层、转发后台消息、处理全局快捷键
 * （F11 全屏、Esc 菜单）。业务状态全部在 ClientController，视图只读快照。
 *
 * 线程约束：全部成员只在 UI 线程访问；后台线程只通过 PostMessage(kBackend*) 通知。
 */
class MainFrame final : public CFrameWnd {
   public:
    MainFrame();
    ~MainFrame() override;

    /** 注册窗口类并创建；失败返回 false，调用方负责退出应用。 */
    bool CreateMainWindow();

    ClientController& controller() { return *controller_; }

    /** 切换页面：隐藏另一页并刷新布局；同时关闭菜单浮层。 */
    void SwitchTo(Page page);

    /** 让当前页面重绘；后台消息处理后统一调用。 */
    void RefreshPage();

    /** 打开客户端菜单并定位到指定面板。 */
    void OpenMenu(ClientMenu::Panel panel);
    void CloseMenu();
    bool IsMenuOpen() const;

    /** 切换全屏；恢复时回到切换前的位置与样式。 */
    void ToggleFullScreen();

    BOOL PreTranslateMessage(MSG* message) override;

   protected:
    afx_msg int OnCreate(LPCREATESTRUCT create_struct);
    afx_msg void OnSize(UINT type, int width, int height);
    afx_msg void OnPaint();
    afx_msg BOOL OnEraseBkgnd(CDC* dc);
    afx_msg void OnClose();
    afx_msg void OnGetMinMaxInfo(MINMAXINFO* info);
    afx_msg void OnSetFocus(CWnd* old_window);
    afx_msg void OnRawInput(UINT input_code, HRAWINPUT raw_input);
    afx_msg void OnTimer(UINT_PTR timer_id);
    afx_msg void OnCmdEnterArena();
    afx_msg void OnCmdReturnWelcome();
    afx_msg void OnCmdToggleFullScreen();
    afx_msg void OnCmdOpenMenu(UINT command_id);
    afx_msg LRESULT OnBackendState(WPARAM wparam, LPARAM lparam);
    afx_msg LRESULT OnBackendMessage(WPARAM wparam, LPARAM lparam);
    afx_msg LRESULT OnBackendFrame(WPARAM wparam, LPARAM lparam);
    afx_msg LRESULT OnBackendStatistics(WPARAM wparam, LPARAM lparam);
    afx_msg LRESULT OnBackendError(WPARAM wparam, LPARAM lparam);
    afx_msg LRESULT OnBackendSerialPayload(WPARAM wparam, LPARAM lparam);
    DECLARE_MESSAGE_MAP()

   private:
    void LayoutChildren();
    void ApplyDpiMetrics();
    void UpdateTitle();
    void OnPageChanged();
    /** 后台消息的统一入口：交给控制器消费，再按需刷新界面。 */
    bool DispatchBackend(unsigned int message, WPARAM wparam, LPARAM lparam);

    std::unique_ptr<ClientController> controller_;
    WelcomeView* welcome_ = nullptr;
    ArenaView* arena_ = nullptr;
    ClientMenu* menu_ = nullptr;
    Page page_ = Page::kWelcome;
    bool full_screen_ = false;
    WINDOWPLACEMENT saved_placement_{};
    LONG saved_style_ = 0;
    UINT_PTR refresh_timer_ = 0;
};

}  // namespace pip
