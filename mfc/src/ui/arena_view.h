#pragma once

#include <afxwin.h>

#include "app/client_controller.h"
#include "ui/draw.h"
#include "ui/hud_view.h"
#include "ui/video_view.h"

namespace pip {

/**
 * 比赛页（arena）。
 *
 * 组成：视频层（等比居中、留黑边）→ HUD 叠层 → 无画面占位与 Esc 提示。
 * 只读 ClientController 快照；视频帧通过 OnFrameAvailable 拉取，绝不在后台线程绘制。
 *
 * 线程约束：全部方法只在 UI 线程调用。
 */
class ArenaView final : public CWnd {
   public:
    ArenaView();
    ~ArenaView() override;

    bool Create(CWnd* parent, ClientController* controller);

    /** 重新读取快照并重绘（数据/状态变化时调用）。 */
    void Refresh();

    /** 有新帧：取走最新帧并局部重绘。 */
    void OnFrameAvailable();

   protected:
    afx_msg void OnPaint();
    afx_msg BOOL OnEraseBkgnd(CDC* dc);
    afx_msg void OnSize(UINT type, int width, int height);
    afx_msg void OnKeyDown(UINT character, UINT repeat, UINT flags);
    afx_msg void OnLButtonDown(UINT flags, CPoint point);
    afx_msg void OnMouseMove(UINT flags, CPoint point);
    DECLARE_MESSAGE_MAP()

   private:
    void PaintPlaceholder(Gdiplus::Graphics& graphics, const CRect& client);
    void PaintHud(Gdiplus::Graphics& graphics, const CRect& client);

    ClientController* controller_ = nullptr;
    VideoView video_;
    HudView hud_;
    bool has_frame_ = false;
    bool mouse_inside_ = false;
};

}  // namespace pip
