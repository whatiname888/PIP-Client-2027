#include "ui/client_menu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <tuple>

#include "app/preferences.h"
#include "common/logger.h"
#include "common/paths.h"
#include "common/strings.h"
#include "ui/theme.h"
#include "ui/ui_commands.h"

namespace pip {
namespace {

int S(float logical) { return static_cast<int>(std::lround(theme::Px(logical))); }

std::wstring ToW(const std::string& text) { return ToWide(text); }

/** 兵种中文名；与偏好枚举顺序无关，按枚举显式映射。 */
std::wstring RoleLabelForUi(Role role) {
    switch (role) {
        case Role::kHeavy:
            return L"重装";
        case Role::kInfantry3:
            return L"步兵 3 号";
        case Role::kInfantry4:
            return L"步兵 4 号";
        case Role::kInfantry5:
            return L"步兵 5 号";
        case Role::kAerial:
            return L"空中系统";
        case Role::kSentry:
            return L"哨兵";
        case Role::kDart:
            return L"飞镖";
        case Role::kRadar:
            return L"雷达";
    }
    return L"机器人";
}

/** 固定兵种顺序，供“兵种芯片”遍历使用。 */
const std::array<Role, 8>& RoleOrder() {
    static const std::array<Role, 8> roles = {
        Role::kHeavy,  Role::kInfantry3, Role::kInfantry4, Role::kInfantry5,
        Role::kAerial, Role::kSentry,    Role::kDart,      Role::kRadar};
    return roles;
}

}  // namespace

BEGIN_MESSAGE_MAP(ClientMenu, CWnd)
ON_WM_PAINT()
ON_WM_ERASEBKGND()
ON_WM_SIZE()
ON_WM_LBUTTONDOWN()
ON_WM_MOUSEMOVE()
ON_WM_KEYDOWN()
ON_WM_CTLCOLOR()
END_MESSAGE_MAP()

ClientMenu::ClientMenu() = default;

ClientMenu::~ClientMenu() { DestroyEdits(); }

bool ClientMenu::Create(CWnd* parent, ClientController* controller, CWnd* frame) {
    controller_ = controller;
    frame_ = frame;
    const CString class_name = AfxRegisterWndClass(CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS,
                                                   ::LoadCursorW(nullptr, IDC_ARROW));
    if (!CWnd::Create(class_name, nullptr, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, CRect(0, 0, 0, 0),
                parent, 0)) {
        return false;
    }
    ShowWindow(SW_HIDE);
    return true;
}

void ClientMenu::Show(Panel panel) {
    panel_ = panel;
    ShowWindow(SW_SHOW);
    // 浮层必须显式提到同级最上层：arena 视图是后创建的兄弟窗口，ShowWindow 不保证盖住它。
    SetWindowPos(&CWnd::wndTop, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    Rebuild();
    SetFocus();
}

void ClientMenu::Hide() {
    DestroyEdits();
    ShowWindow(SW_HIDE);
}

void ClientMenu::Refresh() {
    if (!IsWindowVisible()) {
        return;
    }
    // 只重绘：高频后台消息不能重建编辑控件，否则会打断用户正在输入的内容。
    // 需要重建（编辑控件/按钮集合变化）的路径只有 Show、OnSize 和操作后的 Invoke。
    InvalidateRect(nullptr, FALSE);
}

void ClientMenu::OnSize(UINT type, int width, int height) {
    CWnd::OnSize(type, width, height);
    if (width > 0 && height > 0 && IsWindowVisible()) {
        Rebuild();
    }
}

void ClientMenu::Rebuild() {
    Layout();
    BuildFields();
    InvalidateRect(nullptr, FALSE);
}

void ClientMenu::DestroyEdits() {
    for (auto& field : fields_) {
        if (field.edit) {
            field.edit->DestroyWindow();
            field.edit.reset();
        }
    }
}

void ClientMenu::BuildFields() {
    DestroyEdits();
    int index = 0;
    for (auto& field : fields_) {
        auto edit = std::make_unique<CEdit>();
        if (!edit->Create(WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, field.edit_rect, this,
                          2000 + index)) {
            continue;
        }
        edit->SetFont(CFont::FromHandle(theme::ControlFont(14.0F)));
        edit->SetWindowText(field.value.c_str());
        edit->SendMessageW(EM_SETLIMITTEXT, 64, 0);
        field.edit = std::move(edit);
        ++index;
    }
}

std::wstring ClientMenu::PanelTitle(Panel panel) const {
    switch (panel) {
        case Panel::kPreparation:
            return L"准备概览";
        case Panel::kSession:
            return L"接入 MQTT";
        case Panel::kVideo:
            return L"图传接收";
        case Panel::kSerial:
            return L"自定义控制器";
        case Panel::kInput:
            return L"键盘鼠标";
        case Panel::kDisplay:
            return L"显示与偏好";
        case Panel::kDiagnostics:
            return L"运行诊断";
        case Panel::kAbout:
            return L"关于";
    }
    return L"客户端";
}

void ClientMenu::Layout() {
    GetClientRect(&client_rect_);
    const int panel_width = std::min(S(1126.0F), std::max(S(720.0F), client_rect_.Width() - S(80.0F)));
    const int panel_height =
        std::min(S(605.0F), std::max(S(420.0F), client_rect_.Height() - S(80.0F)));
    panel_rect_ = CRect((client_rect_.Width() - panel_width) / 2,
                        (client_rect_.Height() - panel_height) / 2,
                        (client_rect_.Width() - panel_width) / 2 + panel_width,
                        (client_rect_.Height() - panel_height) / 2 + panel_height);

    header_rect_ = CRect(panel_rect_.left, panel_rect_.top, panel_rect_.right,
                         panel_rect_.top + S(73.0F));
    footer_rect_ = CRect(panel_rect_.left, panel_rect_.bottom - S(75.0F), panel_rect_.right,
                         panel_rect_.bottom);
    nav_rect_ = CRect(panel_rect_.left, header_rect_.bottom, panel_rect_.left + S(232.0F),
                      footer_rect_.top);
    content_rect_ = CRect(nav_rect_.right, header_rect_.bottom, panel_rect_.right, footer_rect_.top);

    // 导航项等分右侧高度，点击区域整行；超出时截断而不是重叠。
    nav_rects_.clear();
    const int nav_item_height = S(52.0F);
    int nav_y = nav_rect_.top + S(16.0F);
    for (int i = 0; i < 8; ++i) {
        nav_rects_.emplace_back(nav_rect_.left + S(12.0F), nav_y, nav_rect_.right - S(12.0F),
                                nav_y + nav_item_height);
        nav_y += nav_item_height + S(4.0F);
    }

    const Preferences& prefs = controller_->preferences();
    const auto& session = prefs.session;
    fields_.clear();
    chips_.clear();
    buttons_.clear();

    const int pad = S(32.0F);
    const int left = content_rect_.left + pad;
    const int right = content_rect_.right - pad;
    const int width = right - left;
    int y = content_rect_.top + S(24.0F) + S(46.0F) + S(30.0F);  // 标题 + 描述占位

    const auto add_field = [&](const std::wstring& label, const std::wstring& value,
                               const std::wstring& key) {
        Field field;
        field.label = label;
        field.value = value;
        field.key = key;
        field.label_rect = CRect(left, y, left + S(150.0F), y + S(50.0F));
        field.edit_rect = CRect(left + S(150.0F), y + S(8.0F), right, y + S(42.0F));
        fields_.push_back(std::move(field));
        y += S(50.0F);
    };

    const auto add_button = [&](const std::wstring& label, bool primary, bool enabled, int action) {
        const int button_width = std::max(S(104.0F), S(16.0F) * static_cast<int>(label.size()) / 2 + S(32.0F));
        buttons_.push_back(Button{CRect(0, 0, 0, 0), label, primary, enabled, action});
        buttons_.back().rect = CRect(0, 0, button_width, S(36.0F));
    };

    switch (panel_) {
        case Panel::kPreparation:
            add_button(L"连接 MQTT", true, session.robot_id != 0, kQuickConnect);
            add_button(L"断开", false, true, kDisconnect);
            add_button(L"启动图传", false, true, kStartVideo);
            add_button(L"打开串口", false, true, kOpenSerial);
            add_button(L"返回欢迎页", false, true, kReturnWelcome);
            break;
        case Panel::kSession: {
            add_field(L"本地 IPv4", ToW(session.local_address), L"session.local_address");
            add_field(L"Broker", ToW(session.broker_host), L"session.broker_host");
            add_field(L"端口", std::to_wstring(session.broker_port), L"session.broker_port");
            // 阵营芯片
            const int chip_height = S(34.0F);
            int chip_x = left;
            const std::pair<std::wstring, int> team_chips[] = {{L"红方", kTeamRed},
                                                               {L"蓝方", kTeamBlue}};
            for (int i = 0; i < 2; ++i) {
                const Team team = i == 0 ? Team::kRed : Team::kBlue;
                Chip chip;
                chip.rect = CRect(chip_x, y, chip_x + S(96.0F), y + chip_height);
                chip.action = team_chips[i].second;
                chip.selected = session.team == team;
                chips_.push_back(chip);
                chip_x += S(96.0F) + S(12.0F);
            }
            y += chip_height + S(16.0F);
            // 兵种芯片：4 列 × 2 行；用实际最后一行底部推进 y，避免多算一行盖住按钮。
            int role_x = left;
            int role_row = y;
            int role_bottom = y;
            int index = 0;
            for (const Role role : RoleOrder()) {
                Chip chip;
                chip.rect = CRect(role_x, role_row, role_x + S(150.0F), role_row + chip_height);
                chip.action = kRoleFirst + index;
                chip.selected = session.robot_id == RobotIdFor(session.team, role);
                chips_.push_back(chip);
                role_bottom = chip.rect.bottom;
                role_x += S(150.0F) + S(12.0F);
                ++index;
                if (index % 4 == 0) {
                    role_x = left;
                    role_row += chip_height + S(8.0F);
                }
            }
            y = role_bottom + S(12.0F);
            add_button(L"保存并连接", true, true, kApplyAndConnect);
            add_button(L"仅保存", false, true, kSaveFields);
            add_button(L"断开", false, true, kDisconnect);
            break;
        }
        case Panel::kVideo:
            add_field(L"监听地址", ToW(prefs.video.address), L"video.address");
            add_field(L"端口", std::to_wstring(prefs.video.port), L"video.port");
            add_field(L"索引基数", std::to_wstring(prefs.video.index_base), L"video.index_base");
            add_button(L"保存", true, true, kSaveFields);
            add_button(L"启动图传", false, true, kStartVideo);
            add_button(L"停止图传", false, true, kStopVideo);
            break;
        case Panel::kSerial:
            add_field(L"串口名", ToW(prefs.serial.port_name), L"serial.port_name");
            add_field(L"波特率", std::to_wstring(prefs.serial.baud_rate), L"serial.baud_rate");
            add_button(L"保存", true, true, kSaveFields);
            add_button(L"打开串口", false, true, kOpenSerial);
            add_button(L"关闭串口", false, true, kCloseSerial);
            break;
        case Panel::kInput:
            add_field(L"灵敏度", std::to_wstring(prefs.input.sensitivity), L"input.sensitivity");
            add_field(L"频率 (Hz)", std::to_wstring(prefs.input.frequency), L"input.frequency");
            add_button(L"保存", true, true, kSaveFields);
            add_button(L"启用输出", false, true, kInputOn);
            add_button(L"关闭输出", false, true, kInputOff);
            break;
        case Panel::kDisplay:
            add_button(L"小", false, prefs.ui_size != UiSize::kSmall, kUiSmall);
            add_button(L"中", false, prefs.ui_size != UiSize::kMedium, kUiMedium);
            add_button(L"大", false, prefs.ui_size != UiSize::kLarge, kUiLarge);
            add_button(prefs.full_screen ? L"退出全屏" : L"进入全屏", false, true, kToggleFullScreen);
            add_button(L"打开日志目录", false, true, kOpenLogs);
            break;
        case Panel::kDiagnostics:
            add_button(L"打开日志目录", false, true, kOpenLogs);
            break;
        case Panel::kAbout:
            add_button(L"打开日志目录", false, true, kOpenLogs);
            add_button(L"返回欢迎页", false, true, kReturnWelcome);
            break;
    }

    // 有输入字段/身份芯片的页面：按钮紧跟内容流式排布；纯文字页面贴内容区底部，
    // 避免按钮压住诊断文本或概览行。
    if (!buttons_.empty()) {
        const int gap = S(12.0F);
        int row_y = y + S(12.0F);
        int x = left;
        if (fields_.empty() && chips_.empty()) {
            const int rows = (static_cast<int>(buttons_.size()) + 2) / 3;
            row_y = content_rect_.bottom - S(16.0F) - rows * S(36.0F) - (rows - 1) * gap;
        }
        for (auto& button : buttons_) {
            if (x + button.rect.Width() > right) {
                x = left;
                row_y += button.rect.Height() + gap;
            }
            button.rect.MoveToXY(x, row_y);
            x += button.rect.Width() + gap;
        }
        // 极端窄窗时仍不允许盖住底部操作条：整体上移到可用区域内。
        const int max_bottom = footer_rect_.top - S(12.0F);
        if (!buttons_.empty() && buttons_.back().rect.bottom > max_bottom) {
            const int shift = buttons_.back().rect.bottom - max_bottom;
            for (auto& button : buttons_) {
                button.rect.OffsetRect(0, -shift);
            }
        }
    }
}

BOOL ClientMenu::OnEraseBkgnd(CDC* /*dc*/) { return TRUE; }

void ClientMenu::OnPaint() {
    CPaintDC dc(this);
    CRect client;
    GetClientRect(&client);
    if (client.IsRectEmpty()) {
        return;
    }
    draw::BackBuffer buffer;
    if (!buffer.Begin(dc, client)) {
        dc.FillSolidRect(&client, RGB(10, 23, 36));
        return;
    }
    if (buffer.Graphics()) {
        Gdiplus::Graphics& graphics = *buffer.Graphics();
        PaintBackdrop(graphics, client);
        PaintPanel(graphics);
        PaintHeader(graphics);
        PaintNav(graphics);
        PaintContent(graphics);
        PaintFooter(graphics);
    }
    buffer.End(dc);
}

void ClientMenu::PaintBackdrop(Gdiplus::Graphics& graphics, const CRect& client) {
    // 遮罩用高不透明度深色覆盖比赛画面，避免 HUD 文字与菜单文字互相干扰。
    Gdiplus::SolidBrush brush(Gdiplus::Color(230, 6, 14, 22));
    graphics.FillRectangle(&brush, 0.0F, 0.0F, static_cast<float>(client.Width()),
                           static_cast<float>(client.Height()));
}

void ClientMenu::PaintPanel(Gdiplus::Graphics& graphics) {
    const Gdiplus::RectF panel(static_cast<float>(panel_rect_.left),
                               static_cast<float>(panel_rect_.top),
                               static_cast<float>(panel_rect_.Width()),
                               static_cast<float>(panel_rect_.Height()));
    draw::FillRoundedRect(graphics, panel, 10.0F * theme::Scale(),
                          Gdiplus::Color(255, 35, 39, 44));
    draw::StrokeRoundedRect(graphics, panel, 10.0F * theme::Scale(), 1.0F * theme::Scale(),
                            Gdiplus::Color(60, 220, 224, 227));
}

void ClientMenu::PaintHeader(Gdiplus::Graphics& graphics) {
    const float scale = theme::Scale();
    draw::Text(graphics, PanelTitle(panel_),
               Gdiplus::RectF(static_cast<float>(header_rect_.left + S(32.0F)),
                              static_cast<float>(header_rect_.top),
                              static_cast<float>(header_rect_.Width() - S(160.0F)),
                              static_cast<float>(header_rect_.Height())),
               *theme::Font(22.0F, 700), theme::Colors().text);
    draw::Text(graphics, L"PIP CLIENT · MFC",
               Gdiplus::RectF(static_cast<float>(header_rect_.left + S(32.0F)),
                              static_cast<float>(header_rect_.top),
                              static_cast<float>(header_rect_.Width() - S(160.0F)),
                              static_cast<float>(header_rect_.Height())),
               *theme::Font(12.0F, 400), theme::Colors().text_muted, draw::Align::kNear,
               draw::Align::kFar);

    // 关闭按钮：右上角 ×，整块区域可点。
    const CRect close(header_rect_.right - S(56.0F), header_rect_.top + S(18.0F),
                      header_rect_.right - S(16.0F), header_rect_.top + S(56.0F));
    Gdiplus::Pen pen(Gdiplus::Color(220, 244, 248, 252), 2.0F * scale);
    const float inset = 10.0F * scale;
    graphics.DrawLine(&pen, static_cast<float>(close.left) + inset,
                      static_cast<float>(close.top) + inset,
                      static_cast<float>(close.right) - inset,
                      static_cast<float>(close.bottom) - inset);
    graphics.DrawLine(&pen, static_cast<float>(close.right) - inset,
                      static_cast<float>(close.top) + inset,
                      static_cast<float>(close.left) + inset,
                      static_cast<float>(close.bottom) - inset);
}

void ClientMenu::PaintNav(Gdiplus::Graphics& graphics) {
    const wchar_t* labels[] = {L"准备概览", L"接入 MQTT", L"图传接收", L"自定义控制器",
                              L"键盘鼠标", L"显示与偏好", L"运行诊断", L"关于"};
    draw::FillRoundedRect(graphics,
                          Gdiplus::RectF(static_cast<float>(nav_rect_.left),
                                         static_cast<float>(nav_rect_.top),
                                         static_cast<float>(nav_rect_.Width()),
                                         static_cast<float>(nav_rect_.Height())),
                          0.0F, Gdiplus::Color(255, 31, 35, 40));

    for (std::size_t i = 0; i < nav_rects_.size(); ++i) {
        const bool selected = static_cast<int>(i) == static_cast<int>(panel_);
        const bool hovered = static_cast<int>(i) == hover_nav_;
        const CRect& rect = nav_rects_[i];
        if (selected || hovered) {
            draw::FillRoundedRect(
                graphics,
                Gdiplus::RectF(static_cast<float>(rect.left), static_cast<float>(rect.top),
                               static_cast<float>(rect.Width()), static_cast<float>(rect.Height())),
                6.0F * theme::Scale(),
                selected ? Gdiplus::Color(255, 52, 86, 107) : Gdiplus::Color(255, 44, 48, 54));
        }
        if (selected) {
            draw::FillRoundedRect(
                graphics,
                Gdiplus::RectF(static_cast<float>(rect.left) - 3.0F * theme::Scale(),
                               static_cast<float>(rect.top) + 10.0F * theme::Scale(),
                               3.0F * theme::Scale(),
                               static_cast<float>(rect.Height()) - 20.0F * theme::Scale()),
                1.5F * theme::Scale(), theme::Colors().accent);
        }
        draw::Text(graphics, labels[i],
                   Gdiplus::RectF(static_cast<float>(rect.left + S(14.0F)),
                                  static_cast<float>(rect.top),
                                  static_cast<float>(rect.Width() - S(20.0F)),
                                  static_cast<float>(rect.Height())),
                   *theme::Font(15.0F, selected ? 700 : 400),
                   selected ? theme::Colors().text : theme::Colors().text_secondary);
    }
}

void ClientMenu::PaintContent(Gdiplus::Graphics& graphics) {
    const float scale = theme::Scale();
    const int left = content_rect_.left + S(32.0F);
    const int right = content_rect_.right - S(32.0F);

    // 描述行：每页一句话说明边界，避免用户把“已连接”误解为“机器人已执行”。
    std::wstring description;
    switch (panel_) {
        case Panel::kPreparation:
            description = L"本页只汇总本机链路状态；连接成功不代表机器人已收到指令。";
            break;
        case Panel::kSession:
            description = L"连接参数与身份保存在本机；点击“保存并连接”后才会建立 MQTT 会话。";
            break;
        case Panel::kVideo:
            description = L"UDP 图传默认 0.0.0.0:3334；进入比赛页后需在此手动开启。";
            break;
        case Panel::kSerial:
            description = L"0x0311 控制帧固定 921600/8N1；仅比赛页且开启转发时才会发送。";
            break;
        case Panel::kInput:
            description = L"键鼠输出每场默认关闭；启用后请按“WASD + 鼠标”自检，Esc 立即退出。";
            break;
        case Panel::kDisplay:
            description = L"UI 档位只影响字号与控件尺寸，不改变窗口布局比例。";
            break;
        case Panel::kDiagnostics:
            description = L"以下计数只代表本机收发，不表示远端执行或图像质量。";
            break;
        case Panel::kAbout:
            description = L"PIP Client 的 MFC 实现版本，与 Qt 版共用协议定义与资源。";
            break;
    }
    draw::Text(graphics, description,
               Gdiplus::RectF(static_cast<float>(left), static_cast<float>(content_rect_.top + S(50.0F)),
                              static_cast<float>(right - left), static_cast<float>(S(26.0F))),
               *theme::Font(13.0F, 400), theme::Colors().text_muted);

    // 字段标签（编辑框本身是原生子窗口，不在这里画）。
    for (const auto& field : fields_) {
        draw::Text(graphics, field.label,
                   Gdiplus::RectF(static_cast<float>(field.label_rect.left),
                                  static_cast<float>(field.label_rect.top),
                                  static_cast<float>(field.label_rect.Width()),
                                  static_cast<float>(field.label_rect.Height())),
                   *theme::Font(14.0F, 400), theme::Colors().text_secondary);
        draw::StrokeRoundedRect(
            graphics,
            Gdiplus::RectF(static_cast<float>(field.edit_rect.left - 1),
                           static_cast<float>(field.edit_rect.top - 1),
                           static_cast<float>(field.edit_rect.Width() + 2),
                           static_cast<float>(field.edit_rect.Height() + 2)),
            4.0F * scale, 1.0F * scale, Gdiplus::Color(255, 217, 221, 225));
    }

    // 身份/阵营芯片。
    for (const auto& chip : chips_) {
        const Gdiplus::RectF rect(static_cast<float>(chip.rect.left),
                                  static_cast<float>(chip.rect.top),
                                  static_cast<float>(chip.rect.Width()),
                                  static_cast<float>(chip.rect.Height()));
        draw::FillRoundedRect(graphics, rect, 4.0F * scale,
                              chip.selected ? Gdiplus::Color(255, 52, 86, 107)
                                            : Gdiplus::Color(255, 44, 48, 54));
        draw::StrokeRoundedRect(graphics, rect, 4.0F * scale, 1.0F * scale,
                                chip.selected ? theme::Colors().accent
                                              : Gdiplus::Color(90, 105, 135, 156));
        std::wstring label;
        if (chip.action == kTeamRed) {
            label = L"红方";
        } else if (chip.action == kTeamBlue) {
            label = L"蓝方";
        } else {
            const int role_index = chip.action - kRoleFirst;
            const std::array<Role, 8> roles = {Role::kHeavy,     Role::kInfantry3, Role::kInfantry4,
                                               Role::kInfantry5, Role::kAerial,    Role::kSentry,
                                               Role::kDart,      Role::kRadar};
            const Role role = roles[static_cast<std::size_t>(std::clamp(role_index, 0, 7))];
            const std::uint32_t id = RobotIdFor(controller_->preferences().session.team, role);
            label = RoleLabelForUi(role) + L" " + std::to_wstring(id);
        }
        draw::Text(graphics, label, rect, *theme::Font(14.0F, chip.selected ? 700 : 400),
                   chip.selected ? theme::Colors().text : theme::Colors().text_secondary,
                   draw::Align::kCenter);
    }

    // 面板专属文字。
    if (panel_ == Panel::kPreparation) {
        const auto status = PanelStatus();
        int y = content_rect_.top + S(96.0F);
        for (const auto& [name, value] : status) {
            draw::Text(graphics, name,
                       Gdiplus::RectF(static_cast<float>(left), static_cast<float>(y),
                                      static_cast<float>(S(140.0F)), static_cast<float>(S(28.0F))),
                       *theme::Font(14.0F, 400), theme::Colors().text_muted);
            draw::Text(graphics, value,
                       Gdiplus::RectF(static_cast<float>(left + S(150.0F)), static_cast<float>(y),
                                      static_cast<float>(right - left - S(150.0F)),
                                      static_cast<float>(S(28.0F))),
                       *theme::Font(14.0F, 400), theme::Colors().text);
            y += S(30.0F);
        }
    } else if (panel_ == Panel::kSerial) {
        const auto ports = SerialController::EnumeratePorts();
        std::wstring text = L"可用串口：";
        if (ports.empty()) {
            text += L"未发现";
        } else {
            for (std::size_t i = 0; i < ports.size(); ++i) {
                if (i) {
                    text += L"、";
                }
                text += ToWide(ports[i]);
            }
        }
        draw::Text(graphics, text,
                   Gdiplus::RectF(static_cast<float>(left), static_cast<float>(content_rect_.top + S(196.0F)),
                                  static_cast<float>(right - left), static_cast<float>(S(26.0F))),
                   *theme::Font(13.0F, 400), theme::Colors().text_muted);
    } else if (panel_ == Panel::kDiagnostics) {
        std::wstring text = ToWide(controller_->DiagnosticsText());
        // 逐行绘制，避免 GDI+ 自动换行把计数列打散。
        int y = content_rect_.top + S(92.0F);
        std::size_t start = 0;
        while (start < text.size() && y < content_rect_.bottom - S(96.0F)) {            const auto end = text.find(L'\n', start);
            const std::wstring line =
                text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
            draw::Text(graphics, line,
                       Gdiplus::RectF(static_cast<float>(left), static_cast<float>(y),
                                      static_cast<float>(right - left), static_cast<float>(S(24.0F))),
                       *theme::Font(13.0F, 400), theme::Colors().text_secondary);
            y += S(24.0F);
            if (end == std::wstring::npos) {
                break;
            }
            start = end + 1;
        }
    } else if (panel_ == Panel::kAbout) {
        const std::wstring lines[] = {
            std::wstring(L"版本 ") + ToWide(PIP_VERSION),
            L"实现：MFC（Microsoft Foundation Classes）+ Winsock + FFmpeg 7",
            L"协议：RoboMaster 2027 通信协议 V1.0.0（2026-10-29）",
            L"资源：与 Qt 版共用 proto/、resources/ 与 docs/design 素材",
            L"许可证：Apache-2.0（与仓库根目录一致）",
        };
        int y = content_rect_.top + S(96.0F);
        for (const auto& line : lines) {
            draw::Text(graphics, line,
                       Gdiplus::RectF(static_cast<float>(left), static_cast<float>(y),
                                      static_cast<float>(right - left), static_cast<float>(S(26.0F))),
                       *theme::Font(13.0F, 400), theme::Colors().text_secondary);
            y += S(28.0F);
        }
    }

    for (const auto& button : buttons_) {
        PaintButton(graphics, button, button.action == hover_action_);
    }
}

void ClientMenu::PaintButton(Gdiplus::Graphics& graphics, const Button& button, bool hovered) {
    const float scale = theme::Scale();
    const Gdiplus::RectF rect(static_cast<float>(button.rect.left),
                              static_cast<float>(button.rect.top),
                              static_cast<float>(button.rect.Width()),
                              static_cast<float>(button.rect.Height()));
    Gdiplus::Color background = Gdiplus::Color(220, 16, 44, 64);
    Gdiplus::Color text = theme::Colors().text;
    if (button.primary) {
        background = hovered ? theme::Colors().accent_soft : theme::Colors().accent;
        text = theme::Colors().accent_text;
    } else if (hovered) {
        background = theme::Colors().panel_hover;
    }
    if (!button.enabled) {
        background = Gdiplus::Color(255, 65, 86, 106);
        text = Gdiplus::Color(255, 154, 171, 183);
    }
    draw::FillRoundedRect(graphics, rect, 4.0F * scale, background);
    draw::StrokeRoundedRect(graphics, rect, 4.0F * scale, 1.0F * scale,
                            button.primary ? Gdiplus::Color(255, 255, 240, 191)
                                           : Gdiplus::Color(120, 105, 135, 156));
    draw::Text(graphics, button.label, rect, *theme::Font(14.0F, button.primary ? 700 : 400), text,
               draw::Align::kCenter);
}

void ClientMenu::PaintFooter(Gdiplus::Graphics& graphics) {
    const std::wstring status = L"本地端点 " + ToWide(controller_->preferences().session.local_address) +
                                L" · Broker " + ToWide(controller_->preferences().session.broker_host) +
                                L":" + std::to_wstring(controller_->preferences().session.broker_port);
    draw::Text(graphics, status,
               Gdiplus::RectF(static_cast<float>(footer_rect_.left + S(32.0F)),
                              static_cast<float>(footer_rect_.top),
                              static_cast<float>(footer_rect_.Width() - S(64.0F)),
                              static_cast<float>(footer_rect_.Height())),
               *theme::Font(12.0F, 400), theme::Colors().text_muted);
    draw::Text(graphics, L"Esc 关闭",
               Gdiplus::RectF(static_cast<float>(footer_rect_.left),
                              static_cast<float>(footer_rect_.top),
                              static_cast<float>(footer_rect_.Width() - S(32.0F)),
                              static_cast<float>(footer_rect_.Height())),
               *theme::Font(12.0F, 400), theme::Colors().text_muted, draw::Align::kFar);
}

int ClientMenu::HitButton(CPoint point) const {
    for (const auto& button : buttons_) {
        if (button.enabled && button.rect.PtInRect(point)) {
            return button.action;
        }
    }
    for (const auto& chip : chips_) {
        if (chip.rect.PtInRect(point)) {
            return chip.action;
        }
    }
    return kNone;
}

int ClientMenu::HitNav(CPoint point) const {
    for (std::size_t i = 0; i < nav_rects_.size(); ++i) {
        if (nav_rects_[i].PtInRect(point)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ClientMenu::OnLButtonDown(UINT flags, CPoint point) {
    const int nav = HitNav(point);
    if (nav >= 0) {
        panel_ = static_cast<Panel>(nav);
        Rebuild();
        return;
    }
    const CRect close(header_rect_.right - S(56.0F), header_rect_.top + S(18.0F),
                      header_rect_.right - S(16.0F), header_rect_.top + S(56.0F));
    if (close.PtInRect(point)) {
        Hide();
        return;
    }
    const int action = HitButton(point);
    if (action != kNone) {
        Invoke(action);
        return;
    }
    if (!panel_rect_.PtInRect(point)) {
        // 点击面板外关闭，保持与“模态浮层”一致的心智模型。
        Hide();
        return;
    }
    CWnd::OnLButtonDown(flags, point);
}

void ClientMenu::OnMouseMove(UINT flags, CPoint point) {
    const int nav = HitNav(point);
    const int action = HitButton(point);
    if (nav != hover_nav_ || action != hover_action_) {
        hover_nav_ = nav;
        hover_action_ = action;
        InvalidateRect(nullptr, FALSE);
        SetCursor(::LoadCursorW(nullptr, (nav >= 0 || action != kNone) ? IDC_HAND : IDC_ARROW));
    }
    CWnd::OnMouseMove(flags, point);
}

void ClientMenu::OnKeyDown(UINT character, UINT repeat, UINT flags) {
    if (character == VK_ESCAPE) {
        Hide();
        return;
    }
    CWnd::OnKeyDown(character, repeat, flags);
}

HBRUSH ClientMenu::OnCtlColor(CDC* dc, CWnd* window, UINT control_color) {
    if (control_color == CTLCOLOR_EDIT) {
        dc->SetTextColor(RGB(244, 248, 252));
        dc->SetBkColor(RGB(16, 24, 32));
        if (!edit_brush_.GetSafeHandle()) {
            edit_brush_.CreateSolidBrush(RGB(16, 24, 32));
        }
        return reinterpret_cast<HBRUSH>(edit_brush_.GetSafeHandle());
    }
    return CWnd::OnCtlColor(dc, window, control_color);
}

void ClientMenu::CollectFields() {
    for (auto& field : fields_) {
        if (!field.edit) {
            continue;
        }
        wchar_t buffer[128]{};
        field.edit->GetWindowText(buffer, 128);
        field.value = buffer;
    }
}

void ClientMenu::ApplyFields(bool connect_after) {
    CollectFields();
    Preferences prefs = controller_->preferences();
    std::wstring error;
    for (const auto& field : fields_) {
        const std::string value = ToUtf8(field.value);
        if (field.key == L"session.local_address") {
            prefs.session.local_address = value;
        } else if (field.key == L"session.broker_host") {
            prefs.session.broker_host = value;
        } else if (field.key == L"session.broker_port") {
            try {
                prefs.session.broker_port = static_cast<std::uint16_t>(std::stoi(value));
            } catch (...) {
                error = L"端口必须是 1–65535 的整数";
            }
        } else if (field.key == L"video.address") {
            prefs.video.address = value;
        } else if (field.key == L"video.port") {
            try {
                prefs.video.port = static_cast<std::uint16_t>(std::stoi(value));
            } catch (...) {
                error = L"图传端口必须是 1–65535 的整数";
            }
        } else if (field.key == L"video.index_base") {
            try {
                prefs.video.index_base = std::clamp(std::stoi(value), 0, 1);
            } catch (...) {
                error = L"索引基数只能是 0 或 1";
            }
        } else if (field.key == L"serial.port_name") {
            prefs.serial.port_name = value;
        } else if (field.key == L"serial.baud_rate") {
            try {
                prefs.serial.baud_rate = static_cast<std::uint32_t>(std::stoul(value));
            } catch (...) {
                error = L"波特率必须是整数";
            }
        } else if (field.key == L"input.sensitivity") {
            try {
                prefs.input.sensitivity = std::clamp(std::stod(value), 0.05, 10.0);
            } catch (...) {
                error = L"灵敏度必须是 0.05–10 之间的数";
            }
        } else if (field.key == L"input.frequency") {
            try {
                const int frequency = std::stoi(value);
                prefs.input.frequency = (frequency == 75) ? 75 : 200;
            } catch (...) {
                error = L"频率只能是 75 或 200";
            }
        }
    }

    if (!error.empty()) {
        Logger::Instance().Write(LogLevel::kWarning, "ui", "settings_invalid", ToUtf8(error));
        MessageBoxW(error.c_str(), L"设置未保存", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!controller_->SavePreferences(prefs, &error)) {
        MessageBoxW(error.c_str(), L"设置保存失败", MB_OK | MB_ICONERROR);
        return;
    }
    if (connect_after) {
        std::wstring connect_error;
        if (!controller_->Connect(&connect_error)) {
            MessageBoxW(connect_error.c_str(), L"连接未启动", MB_OK | MB_ICONWARNING);
        }
    }
    Rebuild();
}

void ClientMenu::Invoke(int action) {
    // 用户主动点击才触发；记录动作号便于本机排查“点了没反应”，不含任何配置内容。
    Logger::Instance().Write(LogLevel::kInfo, "ui", "menu_action",
                             "{\"action\":" + std::to_string(action) + "}");
    std::wstring error;
    switch (action) {
        case kTeamRed:
        case kTeamBlue: {
            Preferences prefs = controller_->preferences();
            prefs.session.team = action == kTeamRed ? Team::kRed : Team::kBlue;
            prefs.session.robot_id = RobotIdFor(prefs.session.team, prefs.session.role);
            controller_->SavePreferences(prefs, &error);
            Rebuild();
            break;
        }
        case kQuickConnect: {
            if (!controller_->Connect(&error)) {
                MessageBoxW(error.c_str(), L"连接未启动", MB_OK | MB_ICONWARNING);
            }
            Rebuild();
            break;
        }
        case kApplyAndConnect:
            ApplyFields(true);
            break;
        case kSaveFields:
            ApplyFields(false);
            break;
        case kDisconnect:
            controller_->Disconnect();
            Rebuild();
            break;
        case kStartVideo:
            if (!controller_->StartVideo(&error)) {
                MessageBoxW(error.c_str(), L"图传未启动", MB_OK | MB_ICONWARNING);
            }
            Rebuild();
            break;
        case kStopVideo:
            controller_->StopVideo();
            Rebuild();
            break;
        case kOpenSerial:
            if (!controller_->OpenSerial(&error)) {
                MessageBoxW(error.c_str(), L"串口未打开", MB_OK | MB_ICONWARNING);
            }
            Rebuild();
            break;
        case kCloseSerial:
            controller_->CloseSerial();
            Rebuild();
            break;
        case kInputOn:
            controller_->SetInputEnabled(true);
            Rebuild();
            break;
        case kInputOff:
            controller_->SetInputEnabled(false);
            Rebuild();
            break;
        case kUiSmall:
        case kUiMedium:
        case kUiLarge: {
            Preferences prefs = controller_->preferences();
            prefs.ui_size = action == kUiSmall   ? UiSize::kSmall
                            : action == kUiLarge ? UiSize::kLarge
                                                 : UiSize::kMedium;
            controller_->SavePreferences(prefs, &error);
            theme::SetUiSize(prefs.ui_size);
            Rebuild();
            break;
        }
        case kToggleFullScreen:
            if (frame_) {
                frame_->PostMessageW(WM_COMMAND, ui::kCmdToggleFullScreen, 0);
            }
            Rebuild();
            break;
        case kOpenLogs:
            controller_->OpenLogDirectory();
            break;
        case kReturnWelcome:
            if (frame_) {
                frame_->PostMessageW(WM_COMMAND, ui::kCmdReturnWelcome, 0);
            }
            Hide();
            break;
        default:
            if (action >= kRoleFirst && action < kRoleFirst + 8) {
                const std::array<Role, 8> roles = {
                    Role::kHeavy,     Role::kInfantry3, Role::kInfantry4, Role::kInfantry5,
                    Role::kAerial,    Role::kSentry,    Role::kDart,      Role::kRadar};
                Preferences prefs = controller_->preferences();
                prefs.session.role = roles[static_cast<std::size_t>(action - kRoleFirst)];
                prefs.session.robot_id = RobotIdFor(prefs.session.team, prefs.session.role);
                controller_->SavePreferences(prefs, &error);
                Rebuild();
            }
            break;
    }
}

std::vector<std::pair<std::wstring, std::wstring>> ClientMenu::PanelStatus() const {
    const auto& snapshot = controller_->snapshot();
    std::vector<std::pair<std::wstring, std::wstring>> rows;
    rows.emplace_back(L"机器人身份",
                      snapshot.robot_id ? std::to_wstring(snapshot.robot_id) : L"未选择");
    rows.emplace_back(L"MQTT", ToWide(snapshot.connection_state));
    rows.emplace_back(L"图传", ToWide(snapshot.video_state));
    rows.emplace_back(L"串口", ToWide(snapshot.serial_state));
    rows.emplace_back(L"键鼠输出", controller_->input_enabled() ? L"已启用" : L"未启用");
    return rows;
}

}  // namespace pip
