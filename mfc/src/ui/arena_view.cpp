#include "ui/arena_view.h"

#include "common/clock.h"
#include "common/logger.h"
#include "common/strings.h"
#include "ui/theme.h"
#include "ui/ui_commands.h"

namespace pip {

BEGIN_MESSAGE_MAP(ArenaView, CWnd)
ON_WM_PAINT()
ON_WM_ERASEBKGND()
ON_WM_SIZE()
ON_WM_KEYDOWN()
ON_WM_LBUTTONDOWN()
ON_WM_MOUSEMOVE()
END_MESSAGE_MAP()

ArenaView::ArenaView() = default;
ArenaView::~ArenaView() = default;

bool ArenaView::Create(CWnd* parent, ClientController* controller) {
    controller_ = controller;
    const CString class_name =
        AfxRegisterWndClass(CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, ::LoadCursorW(nullptr, IDC_ARROW));
    return CWnd::Create(class_name, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                  CRect(0, 0, 100, 100), parent, 0) != FALSE;
}

void ArenaView::Refresh() { InvalidateRect(nullptr, FALSE); }

void ArenaView::OnFrameAvailable() {
    if (!controller_) {
        return;
    }
    video_.SetFrame(controller_->TakeLatestFrame());
    has_frame_ = video_.has_frame();
    InvalidateRect(nullptr, FALSE);
}

void ArenaView::OnPaint() {
    CPaintDC dc(this);
    CRect client;
    GetClientRect(&client);
    if (client.IsRectEmpty()) {
        return;
    }

    draw::BackBuffer buffer;
    if (!buffer.Begin(dc, client)) {
        // 缓冲创建失败时直接绘制底图，至少不留下未初始化像素。
        dc.FillSolidRect(&client, RGB(7, 16, 24));
        return;
    }

    // 视频层优先：没有帧时保持纯色底，由占位与 HUD 提供可读状态。
    video_.Paint(buffer.Dc(), client, RGB(7, 16, 24));
    if (buffer.Graphics()) {
        Gdiplus::Graphics& graphics = *buffer.Graphics();
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        if (!video_.has_frame()) {
            PaintPlaceholder(graphics, client);
        }
        PaintHud(graphics, client);
    }
    buffer.End(dc);
}

void ArenaView::PaintHud(Gdiplus::Graphics& graphics, const CRect& client) {
    if (!controller_) {
        return;
    }
    HudContext context;
    context.snapshot = controller_->snapshot();
    context.snapshot.now_ms = MonotonicMillis();
    context.video_running = controller_->video().running();
    context.video_state = context.snapshot.video_state;
    context.input_state = controller_->input_enabled() ? "已启用" : "未启用";
    context.connection = context.snapshot.connection_state;
    hud_.Paint(graphics, client, context);
}

void ArenaView::PaintPlaceholder(Gdiplus::Graphics& graphics, const CRect& client) {
    const float scale = theme::Scale();
    const float width = 640.0F * scale;
    const float height = 220.0F * scale;
    const Gdiplus::RectF card((client.Width() - width) * 0.5F, (client.Height() - height) * 0.5F,
                              width, height);
    draw::FillRoundedRect(graphics, card, 8.0F * scale, Gdiplus::Color(180, 10, 27, 40));
    draw::StrokeRoundedRect(graphics, card, 8.0F * scale, 1.0F * scale,
                            Gdiplus::Color(90, 105, 135, 156));

    std::wstring title = L"图传未启动";
    std::wstring detail = L"在客户端菜单的“图传接收”中手动开启。";
    if (controller_) {
        const auto& snapshot = controller_->snapshot();
        if (controller_->video().running()) {
            title = L"等待图传数据";
            detail = L"正在监听 UDP：" + ToWide(snapshot.video_state) + L"；收到首帧后自动显示。";
        } else if (!snapshot.connection_error.empty()) {
            detail = ToWide(snapshot.connection_error);
        }
    }

    draw::Text(graphics, title,
               Gdiplus::RectF(card.X, card.Y + 48.0F * scale, card.Width, 40.0F * scale),
               *theme::Font(28.0F, 700), theme::Colors().text, draw::Align::kCenter);
    draw::Text(graphics, detail,
               Gdiplus::RectF(card.X + 24.0F * scale, card.Y + 100.0F * scale,
                              card.Width - 48.0F * scale, 32.0F * scale),
               *theme::Font(16.0F, 400), theme::Colors().text_muted, draw::Align::kCenter);
    draw::Text(graphics, L"按 Esc 打开客户端菜单",
               Gdiplus::RectF(card.X, card.Y + 150.0F * scale, card.Width, 28.0F * scale),
               *theme::Font(15.0F, 400), theme::Colors().accent_soft, draw::Align::kCenter);
}

BOOL ArenaView::OnEraseBkgnd(CDC* /*dc*/) { return TRUE; }

void ArenaView::OnSize(UINT type, int width, int height) {
    CWnd::OnSize(type, width, height);
    InvalidateRect(nullptr, FALSE);
}

void ArenaView::OnKeyDown(UINT character, UINT repeat, UINT flags) {
    if (character == VK_ESCAPE) {
        GetParent()->PostMessageW(WM_COMMAND, MAKEWPARAM(ui::kCmdOpenMenuBase + ui::kPanelSession, 0), 0);
        return;
    }
    CWnd::OnKeyDown(character, repeat, flags);
}

void ArenaView::OnLButtonDown(UINT flags, CPoint point) {
    // 无画面时点击整个区域等同于“打开图传设置”，减少空界面无入口的困惑。
    if (!video_.has_frame()) {
        GetParent()->PostMessageW(WM_COMMAND, MAKEWPARAM(ui::kCmdOpenMenuBase + ui::kPanelVideo, 0), 0);
        return;
    }
    CWnd::OnLButtonDown(flags, point);
}

void ArenaView::OnMouseMove(UINT flags, CPoint point) {
    if (!mouse_inside_) {
        mouse_inside_ = true;
        // 进入比赛画面后把焦点交给本窗口，保证 Esc 可用。
        SetFocus();
    }
    CWnd::OnMouseMove(flags, point);
}

}  // namespace pip
