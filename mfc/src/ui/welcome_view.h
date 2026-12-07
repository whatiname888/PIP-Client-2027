#pragma once

#include <afxwin.h>

#include <memory>

#include "app/client_controller.h"
#include "ui/draw.h"

namespace pip {

/**
 * 欢迎页：背景主视觉 + 赛事模式选择 + 进入赛场 + 右侧工具入口。
 *
 * 只读取 ClientController 的偏好/快照，不直接联网或启动模块；进入赛场通过 WM_COMMAND
 * 交给主框架。绘制使用双缓冲，交互区域在 Layout() 中按 DPI 与 UI 档位计算。
 */
class WelcomeView final : public CWnd {
   public:
    WelcomeView();
    ~WelcomeView() override;

    /** 创建子窗口并绑定控制器；controller 必须长于本窗口。 */
    bool Create(CWnd* parent, ClientController* controller);

    /** 重新布局并重绘；偏好或页面状态变化后调用。 */
    void Refresh();

   protected:
    afx_msg void OnPaint();
    afx_msg BOOL OnEraseBkgnd(CDC* dc);
    afx_msg void OnSize(UINT type, int width, int height);
    afx_msg void OnMouseMove(UINT flags, CPoint point);
    afx_msg void OnMouseLeave();
    afx_msg void OnLButtonDown(UINT flags, CPoint point);
    afx_msg void OnKeyDown(UINT character, UINT repeat, UINT flags);
    afx_msg void OnSetFocus(CWnd* old_window);
    afx_msg BOOL OnSetCursor(CWnd* window, UINT hit_test, UINT message);
    DECLARE_MESSAGE_MAP()

   private:
    /** 可点击区域；顺序即命中优先级。 */
    enum class Hit { kNone, kRmul, kRmuc, kEnter, kSettings, kDiagnostics, kHelp, kAbout };

    void Layout();
    Hit HitTest(CPoint point) const;
    void Activate(Hit hit);
    void InvalidateHit(Hit hit);
    void PaintBackground(Gdiplus::Graphics& graphics, const CRect& client);
    void PaintTitleBlock(Gdiplus::Graphics& graphics, const CRect& client);
    void PaintActions(Gdiplus::Graphics& graphics, const CRect& client);
    void PaintTools(Gdiplus::Graphics& graphics, const CRect& client);
    void PaintModeCard(Gdiplus::Graphics& graphics, const CRect& rect, const wchar_t* title,
                       const wchar_t* subtitle, bool selected, bool hovered);

    ClientController* controller_ = nullptr;
    draw::ImageCache images_;
    std::shared_ptr<Gdiplus::Image> background_;
    bool background_failed_ = false;

    CRect rmul_rect_;
    CRect rmuc_rect_;
    CRect enter_rect_;
    CRect tool_rects_[4];
    Hit hover_ = Hit::kNone;
};

}  // namespace pip
