#include "ui/welcome_view.h"

#include <algorithm>
#include <cmath>

#include "common/paths.h"
#include "common/strings.h"
#include "ui/theme.h"
#include "ui/ui_commands.h"

namespace pip {
namespace {

int S(float logical) { return static_cast<int>(std::lround(theme::Px(logical))); }

/** 连接状态 → 欢迎页底部文案；未知状态统一显示“尚未连接”。 */
const wchar_t* ConnectionLabel(const std::string& state) {
    if (state == "ready") {
        return L"已连接";
    }
    if (state == "connecting") {
        return L"正在连接";
    }
    if (state == "reconnecting") {
        return L"正在重连";
    }
    return L"尚未连接";
}

}  // namespace

BEGIN_MESSAGE_MAP(WelcomeView, CWnd)
ON_WM_PAINT()
ON_WM_ERASEBKGND()
ON_WM_SIZE()
ON_WM_MOUSEMOVE()
ON_WM_MOUSELEAVE()
ON_WM_LBUTTONDOWN()
ON_WM_KEYDOWN()
ON_WM_SETFOCUS()
ON_WM_SETCURSOR()
END_MESSAGE_MAP()

WelcomeView::WelcomeView() = default;
WelcomeView::~WelcomeView() = default;

bool WelcomeView::Create(CWnd* parent, ClientController* controller) {
    controller_ = controller;
    const CString class_name = AfxRegisterWndClass(
        CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, ::LoadCursorW(nullptr, IDC_ARROW), nullptr);
    if (!CWnd::Create(class_name, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, CRect(0, 0, 100, 100),
                parent, 0)) {
        return false;
    }
    // 主视觉与海报：直接使用仓库内与 Qt 版共用的资源，不复制二进制。
    background_ = images_.Load(paths::AssetPath(L"arena.jpg"));
    if (!background_) {
        background_ = images_.Load(paths::AssetPath(L"poster.jpg"));
    }
    background_failed_ = !background_;
    Layout();
    return true;
}

void WelcomeView::Refresh() {
    Layout();
    InvalidateRect(nullptr, FALSE);
}

BOOL WelcomeView::OnEraseBkgnd(CDC* /*dc*/) { return TRUE; }

void WelcomeView::OnSize(UINT type, int width, int height) {
    CWnd::OnSize(type, width, height);
    if (width > 0 && height > 0) {
        Layout();
        InvalidateRect(nullptr, FALSE);
    }
}

void WelcomeView::Layout() {
    CRect client;
    GetClientRect(&client);
    const int left = S(64.0F);
    const int width = S(370.0F);
    const int bottom = client.bottom - S(64.0F);

    // 底部操作列：进入按钮贴底，模式卡在按钮上方，标签再上一行。
    enter_rect_ = CRect(left, bottom - S(56.0F), left + width, bottom);
    const int card_height = S(72.0F);
    const int card_width = (width - S(18.0F)) / 2;
    const int cards_top = enter_rect_.top - S(12.0F) - card_height;
    rmul_rect_ = CRect(left, cards_top, left + card_width, cards_top + card_height);
    rmuc_rect_ = CRect(left + card_width + S(18.0F), cards_top, left + width,
                       cards_top + card_height);

    // 右侧工具列：四个 48×48 圆形入口，纵向排列并贴右下。
    const int tool_size = S(48.0F);
    const int gap = S(14.0F);
    int y = client.bottom - S(64.0F) - tool_size;
    for (int i = 3; i >= 0; --i) {
        tool_rects_[i] = CRect(client.right - S(48.0F) - tool_size, y,
                               client.right - S(48.0F), y + tool_size);
        y -= tool_size + gap;
    }
}

void WelcomeView::OnPaint() {
    CPaintDC dc(this);
    CRect client;
    GetClientRect(&client);
    if (client.IsRectEmpty()) {
        return;
    }
    draw::BackBuffer buffer;
    if (!buffer.Begin(dc, client)) {
        dc.FillSolidRect(&client, RGB(118, 184, 210));
        return;
    }
    if (buffer.Graphics()) {
        Gdiplus::Graphics& graphics = *buffer.Graphics();
        PaintBackground(graphics, client);
        PaintTitleBlock(graphics, client);
        PaintActions(graphics, client);
        PaintTools(graphics, client);
    }
    buffer.End(dc);
}

void WelcomeView::PaintBackground(Gdiplus::Graphics& graphics, const CRect& client) {
    // 底色接近主视觉天空，图片缺失时仍能读清白色文字。
    Gdiplus::SolidBrush base(Gdiplus::Color(255, 118, 184, 210));
    graphics.FillRectangle(&base, 0.0F, 0.0F, static_cast<float>(client.Width()),
                           static_cast<float>(client.Height()));

    if (background_) {
        // PreserveAspectCrop：等比放大到覆盖窗口后居中裁切。
        const float scale = std::max(static_cast<float>(client.Width()) / background_->GetWidth(),
                                     static_cast<float>(client.Height()) / background_->GetHeight());
        const float width = background_->GetWidth() * scale;
        const float height = background_->GetHeight() * scale;
        graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        graphics.DrawImage(background_.get(),
                           Gdiplus::RectF((client.Width() - width) * 0.5F,
                                          (client.Height() - height) * 0.5F, width, height));
    }

    // 左侧与底部渐变压暗，保证标题与操作列在亮部照片上仍然可读。
    const float width = static_cast<float>(client.Width());
    const float height = static_cast<float>(client.Height());
    Gdiplus::LinearGradientBrush left_shade(
        Gdiplus::RectF(0.0F, 0.0F, width * 0.51F, height),
        Gdiplus::Color(166, 10, 30, 48), Gdiplus::Color(0, 10, 30, 48),
        Gdiplus::LinearGradientModeHorizontal);
    graphics.FillRectangle(&left_shade, 0.0F, 0.0F, width * 0.51F, height);

    Gdiplus::LinearGradientBrush bottom_shade(
        Gdiplus::RectF(0.0F, height * 0.62F, width, height * 0.38F),
        Gdiplus::Color(0, 10, 30, 48), Gdiplus::Color(166, 10, 30, 48),
        Gdiplus::LinearGradientModeVertical);
    graphics.FillRectangle(&bottom_shade, 0.0F, height * 0.62F, width, height * 0.38F);
}

void WelcomeView::PaintTitleBlock(Gdiplus::Graphics& graphics, const CRect& client) {
    const float scale = theme::Scale();
    const float left = theme::Px(64.0F);

    draw::Text(graphics, L"PIP / CLIENT",
               Gdiplus::RectF(left, theme::Px(38.0F), theme::Px(300.0F), theme::Px(28.0F)),
               *theme::Font(18.0F, 700), Gdiplus::Color(255, 255, 255, 255));

    // 右上胶囊：赛季标识。
    const float pill_width = theme::Px(138.0F);
    const float pill_height = theme::Px(32.0F);
    const Gdiplus::RectF pill(static_cast<float>(client.Width()) - theme::Px(64.0F) - pill_width,
                              theme::Px(30.0F), pill_width, pill_height);
    draw::FillRoundedRect(graphics, pill, pill_height * 0.5F, Gdiplus::Color(176, 48, 75, 96));
    draw::Text(graphics, L"SEASON 2027", pill, *theme::Font(13.0F, 400),
               Gdiplus::Color(255, 255, 255, 255), draw::Align::kCenter);

    // 品牌区：在窗口高度 22% 与底部操作列之间取可用位置。
    const float actions_top = static_cast<float>(enter_rect_.top - S(12.0F) - S(72.0F) - S(44.0F));
    const float title_y = std::max(theme::Px(80.0F),
                                   std::min(static_cast<float>(client.Height()) * 0.22F,
                                            actions_top - theme::Px(236.0F)));
    float y = title_y;

    draw::Text(graphics, L"ROBOMASTER",
               Gdiplus::RectF(left, y, theme::Px(370.0F), theme::Px(20.0F)),
               *theme::Font(14.0F, 400), Gdiplus::Color(255, 196, 244, 255));
    y += theme::Px(24.0F);

    // PIP 使用展示字体与阴影副本，复刻原版“标题压照片”的层次。
    draw::Text(graphics, L"PIP", Gdiplus::RectF(left + 2.0F * scale, y + 4.0F * scale,
                                                theme::Px(370.0F), theme::Px(160.0F)),
               *theme::Font(138.0F, 700), Gdiplus::Color(96, 16, 32, 48), draw::Align::kNear,
               draw::Align::kNear, false);
    draw::Text(graphics, L"PIP",
               Gdiplus::RectF(left, y, theme::Px(370.0F), theme::Px(160.0F)),
               *theme::Font(138.0F, 700), Gdiplus::Color(255, 246, 248, 245), draw::Align::kNear,
               draw::Align::kNear, false);
    y += theme::Px(128.0F);

    draw::Text(graphics, L"CLIENT", Gdiplus::RectF(left, y, theme::Px(370.0F), theme::Px(40.0F)),
               *theme::Font(30.0F, 400), Gdiplus::Color(255, 255, 231, 181));
    y += theme::Px(52.0F);

    draw::FillRoundedRect(graphics, Gdiplus::RectF(left, y, theme::Px(44.0F), 2.0F * scale),
                          1.0F * scale, theme::Colors().accent);
    y += theme::Px(24.0F);

    draw::Text(graphics, L"机甲大师自定义终端",
               Gdiplus::RectF(left, y, theme::Px(370.0F), theme::Px(30.0F)),
               *theme::Font(20.0F, 500), Gdiplus::Color(255, 255, 255, 255));
    y += theme::Px(34.0F);
    draw::Text(graphics, L"选择赛事，准备出发。",
               Gdiplus::RectF(left, y, theme::Px(370.0F), theme::Px(24.0F)),
               *theme::Font(14.0F, 400), Gdiplus::Color(255, 227, 241, 250));
}

void WelcomeView::PaintActions(Gdiplus::Graphics& graphics, const CRect& client) {
    const Preferences& preferences = controller_->preferences();
    const float scale = theme::Scale();

    draw::Text(graphics, L"赛事模式",
               Gdiplus::RectF(static_cast<float>(rmul_rect_.left),
                              static_cast<float>(rmul_rect_.top - S(26.0F)),
                              static_cast<float>(rmul_rect_.Width()), static_cast<float>(S(22.0F))),
               *theme::Font(14.0F, 400), Gdiplus::Color(255, 218, 234, 245));

    PaintModeCard(graphics, rmul_rect_, L"RMUL", L"高校联盟赛",
                  preferences.last_mode == GameMode::kRmul, hover_ == Hit::kRmul);
    PaintModeCard(graphics, rmuc_rect_, L"RMUC", L"超级对抗赛",
                  preferences.last_mode == GameMode::kRmuc, hover_ == Hit::kRmuc);

    // 进入按钮：未选择赛事时禁用，文案与 QML 一致。
    const bool enabled = preferences.last_mode != GameMode::kNone;
    const bool hovered = hover_ == Hit::kEnter;
    const Gdiplus::RectF enter(static_cast<float>(enter_rect_.left),
                               static_cast<float>(enter_rect_.top),
                               static_cast<float>(enter_rect_.Width()),
                               static_cast<float>(enter_rect_.Height()));
    Gdiplus::Color enter_bg = theme::Colors().accent;
    Gdiplus::Color enter_text = theme::Colors().accent_text;
    if (!enabled) {
        enter_bg = Gdiplus::Color(255, 65, 86, 106);
        enter_text = Gdiplus::Color(255, 154, 171, 183);
    } else if (hovered) {
        enter_bg = theme::Colors().accent_soft;
    }
    draw::FillRoundedRect(graphics, enter, 4.0F * scale, enter_bg);
    draw::StrokeRoundedRect(graphics, enter, 4.0F * scale, 1.0F * scale,
                            Gdiplus::Color(255, 255, 240, 191));
    draw::Text(graphics, enabled ? L"进入赛场    →" : L"请选择赛事", enter,
               *theme::Font(20.0F, 700), enter_text, draw::Align::kCenter);

    // 底部状态：版本、连接状态、背景来源。
    const std::wstring version = std::wstring(L"v") + ToWide(PIP_VERSION) + L"     ·     " +
                                 ConnectionLabel(controller_->snapshot().connection_state);
    draw::Text(graphics, version,
               Gdiplus::RectF(static_cast<float>(rmul_rect_.left),
                              static_cast<float>(client.bottom - S(40.0F)),
                              theme::Px(600.0F), theme::Px(22.0F)),
               *theme::Font(14.0F, 400), Gdiplus::Color(255, 227, 237, 245));
    draw::Text(graphics, background_failed_ ? L"背景不可用 · 已使用备用画面"
                                            : L"背景：RoboMaster 2026 官方主视觉",
               Gdiplus::RectF(static_cast<float>(client.right) - theme::Px(420.0F),
                              static_cast<float>(client.bottom - S(40.0F)), theme::Px(372.0F),
                              theme::Px(22.0F)),
               *theme::Font(12.0F, 400), Gdiplus::Color(255, 227, 237, 245), draw::Align::kFar);

    // 连接或启动错误只在欢迎页底部提示一次，不弹窗打断。
    const std::string& error = controller_->snapshot().connection_error;
    if (!error.empty()) {
        draw::Text(graphics, ToWide(error),
                   Gdiplus::RectF(static_cast<float>(enter_rect_.left),
                                  static_cast<float>(enter_rect_.top - S(96.0F)),
                                  static_cast<float>(enter_rect_.Width()), S(22.0F)),
                   *theme::Font(13.0F, 400), Gdiplus::Color(255, 255, 226, 166));
    }
}

void WelcomeView::PaintModeCard(Gdiplus::Graphics& graphics, const CRect& rect,
                                const wchar_t* title, const wchar_t* subtitle, bool selected,
                                bool hovered) {
    const float scale = theme::Scale();
    const Gdiplus::RectF card(static_cast<float>(rect.left), static_cast<float>(rect.top),
                              static_cast<float>(rect.Width()), static_cast<float>(rect.Height()));
    if (hovered) {
        draw::FillRoundedRect(graphics, card, 4.0F * scale, Gdiplus::Color(64, 11, 36, 56));
    }
    draw::Text(graphics, title,
               Gdiplus::RectF(card.X, card.Y + 10.0F * scale, card.Width, 36.0F * scale),
               *theme::Font(26.0F, 700),
               selected ? Gdiplus::Color(255, 255, 241, 198) : Gdiplus::Color(255, 255, 255, 255));
    draw::Text(graphics, subtitle,
               Gdiplus::RectF(card.X, card.Y + 44.0F * scale, card.Width, 22.0F * scale),
               *theme::Font(14.0F, 400),
               selected ? Gdiplus::Color(255, 255, 241, 198) : Gdiplus::Color(255, 226, 237, 247));

    if (selected) {
        // 选中标记：底部 80% 宽金线 + 中央菱形。
        const float line_width = card.Width * 0.8F;
        const float line_x = card.X + (card.Width - line_width) * 0.5F;
        const float line_y = card.GetBottom() - 3.0F * scale;
        draw::FillRoundedRect(graphics, Gdiplus::RectF(line_x, line_y, line_width, 2.0F * scale),
                              1.0F * scale, theme::Colors().accent);
        Gdiplus::GraphicsState state = graphics.Save();
        graphics.TranslateTransform(line_x + line_width * 0.5F, line_y - 1.0F * scale);
        graphics.RotateTransform(45.0F);
        draw::FillRoundedRect(graphics,
                              Gdiplus::RectF(-3.0F * scale, -3.0F * scale, 6.0F * scale, 6.0F * scale),
                              0.0F, theme::Colors().accent);
        graphics.Restore(state);
    }
}

void WelcomeView::PaintTools(Gdiplus::Graphics& graphics, const CRect& /*client*/) {
    const wchar_t* labels[] = {L"设置", L"诊断", L"帮助", L"关于"};
    const float scale = theme::Scale();
    for (int i = 0; i < 4; ++i) {
        const bool hovered = hover_ == static_cast<Hit>(static_cast<int>(Hit::kSettings) + i);
        const Gdiplus::RectF rect(static_cast<float>(tool_rects_[i].left),
                                  static_cast<float>(tool_rects_[i].top),
                                  static_cast<float>(tool_rects_[i].Width()),
                                  static_cast<float>(tool_rects_[i].Height()));
        draw::FillRoundedRect(graphics, rect, rect.Height * 0.5F,
                              hovered ? Gdiplus::Color(255, 52, 86, 107)
                                      : Gdiplus::Color(220, 16, 44, 64));
        draw::StrokeRoundedRect(graphics, rect, rect.Height * 0.5F, 1.0F * scale,
                                Gdiplus::Color(120, 105, 135, 156));
        draw::Text(graphics, labels[i], rect, *theme::Font(13.0F, 400),
                   hovered ? theme::Colors().text : theme::Colors().text_secondary,
                   draw::Align::kCenter);
    }
}

WelcomeView::Hit WelcomeView::HitTest(CPoint point) const {
    if (rmul_rect_.PtInRect(point)) {
        return Hit::kRmul;
    }
    if (rmuc_rect_.PtInRect(point)) {
        return Hit::kRmuc;
    }
    if (enter_rect_.PtInRect(point)) {
        return Hit::kEnter;
    }
    for (int i = 0; i < 4; ++i) {
        if (tool_rects_[i].PtInRect(point)) {
            return static_cast<Hit>(static_cast<int>(Hit::kSettings) + i);
        }
    }
    return Hit::kNone;
}

void WelcomeView::InvalidateHit(Hit hit) {
    (void)hit;
    InvalidateRect(nullptr, FALSE);
}

void WelcomeView::Activate(Hit hit) {
    switch (hit) {
        case Hit::kRmul:
            controller_->SelectMode(GameMode::kRmul);
            Refresh();
            break;
        case Hit::kRmuc:
            controller_->SelectMode(GameMode::kRmuc);
            Refresh();
            break;
        case Hit::kEnter:
            if (controller_->preferences().last_mode != GameMode::kNone) {
                GetParent()->PostMessageW(WM_COMMAND, ui::kCmdEnterArena, 0);
            }
            break;
        case Hit::kSettings:
            GetParent()->PostMessageW(WM_COMMAND, MAKEWPARAM(ui::kCmdOpenMenuBase + ui::kPanelDisplay, 0), 0);
            break;
        case Hit::kDiagnostics:
            GetParent()->PostMessageW(WM_COMMAND,
                                      MAKEWPARAM(ui::kCmdOpenMenuBase + ui::kPanelDiagnostics, 0), 0);
            break;
        case Hit::kHelp:
            GetParent()->PostMessageW(WM_COMMAND, MAKEWPARAM(ui::kCmdOpenMenuBase + ui::kPanelAbout, 0), 0);
            break;
        case Hit::kAbout:
            GetParent()->PostMessageW(WM_COMMAND, MAKEWPARAM(ui::kCmdOpenMenuBase + ui::kPanelAbout, 0), 0);
            break;
        case Hit::kNone:
            break;
    }
}

void WelcomeView::OnMouseMove(UINT flags, CPoint point) {
    const Hit hit = HitTest(point);
    if (hit != hover_) {
        hover_ = hit;
        InvalidateHit(hit);
    }
    // 追踪离开事件，清除悬停态。
    TRACKMOUSEEVENT track{};
    track.cbSize = sizeof(track);
    track.dwFlags = TME_LEAVE;
    track.hwndTrack = m_hWnd;
    TrackMouseEvent(&track);
    CWnd::OnMouseMove(flags, point);
}

void WelcomeView::OnMouseLeave() {
    if (hover_ != Hit::kNone) {
        hover_ = Hit::kNone;
        InvalidateRect(nullptr, FALSE);
    }
    CWnd::OnMouseLeave();
}

void WelcomeView::OnLButtonDown(UINT flags, CPoint point) {
    SetFocus();
    Activate(HitTest(point));
    CWnd::OnLButtonDown(flags, point);
}

void WelcomeView::OnKeyDown(UINT character, UINT repeat, UINT flags) {
    switch (character) {
        case VK_LEFT:
            controller_->SelectMode(GameMode::kRmul);
            Refresh();
            return;
        case VK_RIGHT:
            controller_->SelectMode(GameMode::kRmuc);
            Refresh();
            return;
        case VK_RETURN:
            Activate(Hit::kEnter);
            return;
        default:
            break;
    }
    CWnd::OnKeyDown(character, repeat, flags);
}

void WelcomeView::OnSetFocus(CWnd* old_window) {
    CWnd::OnSetFocus(old_window);
    InvalidateRect(nullptr, FALSE);
}

BOOL WelcomeView::OnSetCursor(CWnd* window, UINT hit_test, UINT message) {
    CPoint point;
    GetCursorPos(&point);
    ScreenToClient(&point);
    if (HitTest(point) != Hit::kNone) {
        SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    return CWnd::OnSetCursor(window, hit_test, message);
}

}  // namespace pip
