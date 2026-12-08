#include "ui/hud_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

#include "common/paths.h"
#include "common/strings.h"
#include "ui/theme.h"

namespace pip {
namespace {

/** 设计画布尺寸；所有 HUD 常量以此为单位，绘制时整体乘以 s。 */
constexpr float kCanvasWidth = 2560.0F;
constexpr float kCanvasHeight = 1440.0F;

/** 设计坐标 → 设备像素的仿射映射。 */
struct Mapping {
    float s = 1.0F;
    float ox = 0.0F;
    float oy = 0.0F;

    Gdiplus::RectF Rect(float x, float y, float w, float h) const {
        return Gdiplus::RectF(ox + x * s, oy + y * s, w * s, h * s);
    }
    float X(float x) const { return ox + x * s; }
    float Y(float y) const { return oy + y * s; }
    float Len(float value) const { return value * s; }
};

/** HUD 字体：设计像素按画布缩放 s 换算成设备像素，再取精确字号缓存。 */
Gdiplus::Font* HudFont(float s, float design_px, int weight) {
    const int pixel_size = std::max(6, static_cast<int>(std::lround(design_px * s)));
    return theme::FontPx(pixel_size, weight);
}

std::wstring RoleKey(Role role) {
    switch (role) {
        case Role::kHeavy:
            return L"heavy";
        case Role::kInfantry3:
            return L"infantry_3";
        case Role::kInfantry4:
            return L"infantry_4";
        case Role::kInfantry5:
            return L"infantry_5";
        case Role::kAerial:
            return L"aerial";
        case Role::kSentry:
            return L"sentry";
        case Role::kDart:
            return L"dart";
        case Role::kRadar:
            return L"radar";
    }
    return L"infantry_3";
}

std::wstring RoleLabel(Role role) {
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

std::wstring TeamKey(Team team) { return team == Team::kRed ? L"red" : L"blue"; }

/** 把 stage 编号映射为官方阶段名；未知返回空。 */
const wchar_t* StageName(std::uint32_t stage) {
    switch (stage) {
        case 0:
            return L"未开始";
        case 1:
            return L"准备";
        case 2:
            return L"自检";
        case 3:
            return L"倒计时";
        case 4:
            return L"比赛中";
        case 5:
            return L"结算";
        default:
            return L"";
    }
}

/** 时间格式 mm:ss；未知返回 "—:—"。 */
std::wstring FormatClock(bool known, int seconds) {
    if (!known) {
        return L"—:—";
    }
    if (seconds < 0) {
        seconds = 0;
    }
    wchar_t buffer[16]{};
    std::swprintf(buffer, 16, L"%d:%02d", seconds / 60, seconds % 60);
    return buffer;
}

/** 数值或未知占位。 */
std::wstring FormatValue(bool known, std::uint32_t value) {
    return known ? std::to_wstring(value) : L"—";
}

/** 绘制中性“未知”条纹条：无百分比含义，仅表示未收到数据。 */
void PaintUnknownBar(Gdiplus::Graphics& graphics, const Mapping& map, const Gdiplus::RectF& rect,
                     float radius, bool skewed) {
    draw::FillRoundedRect(graphics, rect, radius, theme::Colors().panel);
    Gdiplus::Pen pen(Gdiplus::Color(19, 168, 186, 192), std::max(1.0F, map.Len(3.0F)));
    const float period = std::max(6.0F, map.Len(12.0F));
    Gdiplus::GraphicsState state = graphics.Save();
    graphics.SetClip(rect);
    for (float x = rect.X - rect.Height; x < rect.GetRight() + rect.Height; x += period) {
        graphics.DrawLine(&pen, x, rect.GetBottom(), x + rect.Height * 0.577F, rect.Y);
    }
    (void)skewed;
    graphics.Restore(state);
}

}  // namespace

HudView::HudView() = default;
HudView::~HudView() = default;

void HudView::Paint(Gdiplus::Graphics& graphics, const CRect& client, const HudContext& context) {
    if (client.Width() <= 0 || client.Height() <= 0) {
        return;
    }
    Mapping map;
    map.s = std::min(static_cast<float>(client.Width()) / kCanvasWidth,
                     static_cast<float>(client.Height()) / kCanvasHeight);
    map.ox = (client.Width() - kCanvasWidth * map.s) * 0.5F;
    map.oy = (client.Height() - kCanvasHeight * map.s) * 0.5F;

    // 窗口边界换算到设计坐标：上下模块贴窗口边缘，避免 16:10/4:3 时被 16:9 留白推开。
    const float window_top = -map.oy / map.s;
    const float window_bottom = (client.Height() - map.oy) / map.s;
    const float window_right = (client.Width() - map.ox) / map.s;

    graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    PaintTopTeams(graphics, context, map.s, map.ox, map.oy);
    PaintScoreboard(graphics, context, map.s, map.ox, map.oy, window_top);
    PaintMinimap(graphics, context, map.s, map.ox, map.oy, window_bottom);
    PaintDashboard(graphics, context, map.s, map.ox, map.oy, window_bottom);
    PaintConnectionBadge(graphics, context, map.s, map.ox, map.oy, window_top, window_right);
}

void HudView::PaintTopTeams(Gdiplus::Graphics& graphics, const HudContext& context, float s,
                            float ox, float oy) {
    Mapping map{s, ox, oy};
    const auto& snapshot = context.snapshot;
    Team own_team = Team::kBlue;
    Role own_role = Role::kInfantry3;
    bool identity_known = false;
    if (snapshot.robot_id != 0) {
        for (const auto& option : RobotOptions()) {
            if (option.robot_id == snapshot.robot_id) {
                own_team = option.team;
                own_role = option.role;
                identity_known = true;
                break;
            }
        }
    }
    const Team enemy_team = own_team == Team::kRed ? Team::kBlue : Team::kRed;

    const float group_top = -oy / s + 48.0F;
    const float card_w = 156.0F;
    const float card_h = 204.0F;
    const float step = 188.0F;

    // 己方卡片顺序 7、3、1；血量数组索引为 1→0、3→1、4→2、7→3。
    const std::array<Role, 3> own_roles = {Role::kSentry, Role::kInfantry3, Role::kHeavy};
    const std::array<std::uint32_t, 3> own_index = {3, 1, 0};
    const std::array<Role, 3> enemy_roles = {Role::kHeavy, Role::kInfantry3, Role::kSentry};
    const std::array<std::uint32_t, 3> enemy_index = {4, 5, 7};

    for (int i = 0; i < 3; ++i) {
        const Gdiplus::RectF rect = map.Rect(53.3333F + i * step, group_top, card_w, card_h);
        const bool has_health = snapshot.has_global_units;
        const std::uint32_t health =
            has_health ? snapshot.robot_health[own_index[i]] : 0;
        const bool is_self = identity_known && own_roles[i] == own_role;
        // 只有自身有上限；其它席位官方未接入最大值，显示 "/ —"。
        const std::uint32_t max_health = is_self ? snapshot.max_health : 0;
        PaintRobotCard(graphics, CRect(static_cast<int>(rect.X), static_cast<int>(rect.Y),
                                       static_cast<int>(rect.Width), static_cast<int>(rect.Height)),
                       own_team, own_roles[i], RoleLabel(own_roles[i]), has_health, health,
                       max_health, false, 0, is_self, s);
    }

    for (int i = 0; i < 3; ++i) {
        const float x = 2453.3334F - 532.0F + i * step;
        const Gdiplus::RectF rect = map.Rect(x, group_top, card_w, card_h);
        const bool has_health = snapshot.has_global_units;
        const std::uint32_t health =
            has_health ? snapshot.robot_health[enemy_index[i]] : 0;
        PaintRobotCard(graphics, CRect(static_cast<int>(rect.X), static_cast<int>(rect.Y),
                                       static_cast<int>(rect.Width), static_cast<int>(rect.Height)),
                       enemy_team, enemy_roles[i], RoleLabel(enemy_roles[i]), has_health, health, 0,
                       false, 0, false, s);
    }
}

void HudView::PaintRobotCard(Gdiplus::Graphics& graphics, const CRect& rect, Team team, Role role,
                             const std::wstring& role_name, bool has_health, std::uint32_t health,
                             std::uint32_t max_health, bool ammo_known, std::uint32_t ammo,
                             bool self, float s) {
    const Gdiplus::RectF card(static_cast<float>(rect.left), static_cast<float>(rect.top),
                              static_cast<float>(rect.Width()), static_cast<float>(rect.Height()));
    draw::FillRoundedRect(graphics, card, 6.0F * s, Gdiplus::Color(128, 14, 29, 41));

    if (self) {
        // 自身卡片：阵营色描边表达“这是你”，不表示血量或存活状态。
        const Gdiplus::Color team_color = team == Team::kRed ? theme::Colors().red : theme::Colors().blue;
        Gdiplus::Pen pen(Gdiplus::Color(200, team_color.GetR(), team_color.GetG(), team_color.GetB()),
                         2.0F * s);
        Gdiplus::RectF outline = card;
        outline.Inflate(2.0F * s, 2.0F * s);
        graphics.DrawRectangle(&pen, outline);
    }

    // 图标：按阵营/兵种从 assets 读取 128px PNG；缺失（如 5 号步兵）画 "?"。
    // 图片缓存按路径命中，重复绘制 6 张卡不会重复解码。
    const std::wstring file = TeamKey(team) + L"_" + RoleKey(role) + L".png";
    const std::shared_ptr<Gdiplus::Image> icon = images_.Load(paths::AssetPath(file));

    const float icon_x = card.X + 13.0F * s;
    const float icon_y = card.Y + 3.0F * s;
    if (icon) {
        graphics.DrawImage(icon.get(), Gdiplus::RectF(icon_x, icon_y, 60.0F * s, 60.0F * s));
    } else {
        draw::Text(graphics, L"?", Gdiplus::RectF(icon_x, icon_y, 60.0F * s, 60.0F * s),
                   *HudFont(s, 40.0F, 700), Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
    }

    draw::Text(graphics, role_name,
               Gdiplus::RectF(card.X + 10.0F * s, card.Y + 76.0F * s, 136.0F * s, 24.0F * s),
               *HudFont(s, 20.0F, 400), Gdiplus::Color(192, 204, 213));

    const std::wstring hp_text = FormatValue(has_health, health);
    draw::Text(graphics, hp_text,
               Gdiplus::RectF(card.X + 10.0F * s, card.Y + 105.0F * s, 100.0F * s, 38.0F * s),
               *HudFont(s, 33.0F, 700), Gdiplus::Color(215, 225, 230));
    draw::Text(graphics, max_health != 0 ? L"/ " + std::to_wstring(max_health) : L"/ —",
               Gdiplus::RectF(card.X + 100.0F * s, card.Y + 120.0F * s, 50.0F * s, 20.0F * s),
               *HudFont(s, 16.0F, 400), Gdiplus::Color(215, 225, 230));

    draw::Text(graphics, L"AMMO",
               Gdiplus::RectF(card.X + 10.0F * s, card.Y + 164.0F * s, 80.0F * s, 18.0F * s),
               *HudFont(s, 16.0F, 400), Gdiplus::Color(192, 204, 213));
    draw::Text(graphics, FormatValue(ammo_known, ammo),
               Gdiplus::RectF(card.X + 96.0F * s, card.Y + 154.0F * s, 50.0F * s, 26.0F * s),
               *HudFont(s, 24.0F, 700), Gdiplus::Color(192, 204, 213), draw::Align::kFar);
}

void HudView::PaintScoreboard(Gdiplus::Graphics& graphics, const HudContext& context, float s,
                              float ox, float oy, float window_top) {
    Mapping map{s, ox, oy};
    const auto& snapshot = context.snapshot;
    const float top = window_top + 43.3333F;
    const float bar_y = map.Y(top);
    const float bar_h = map.Len(42.0F);
    const float left = map.X(830.0F);

    const Gdiplus::RectF own_track(left, bar_y, map.Len(373.0F), bar_h);
    const Gdiplus::RectF enemy_track(map.X(830.0F + 527.0F), bar_y, map.Len(373.0F), bar_h);
    PaintUnknownBar(graphics, map, own_track, 3.0F * s, false);
    PaintUnknownBar(graphics, map, enemy_track, 3.0F * s, false);

    // 控制度数值：未知显示 "—"，不使用 0 冒充。
    const bool cp_known = snapshot.has_global_units;
    draw::Text(graphics, cp_known ? std::to_wstring(snapshot.total_cp_ally) : L"—",
               Gdiplus::RectF(map.X(830.0F + 12.0F), bar_y, map.Len(349.0F), bar_h),
               *HudFont(s, 36.0F, 700), Gdiplus::Color(215, 225, 230), draw::Align::kFar);
    draw::Text(graphics, cp_known ? std::to_wstring(snapshot.total_cp_enemy) : L"—",
               Gdiplus::RectF(map.X(830.0F + 539.0F), bar_y, map.Len(349.0F), bar_h),
               *HudFont(s, 36.0F, 700), Gdiplus::Color(215, 225, 230), draw::Align::kNear);

    // 中央时间块：底块 + mm:ss；阶段名放在下方。
    const Gdiplus::RectF clock_block(map.X(830.0F + 377.0F), bar_y, map.Len(146.0F), bar_h);
    draw::FillRoundedRect(graphics, clock_block, 3.0F * s, Gdiplus::Color(38, 183, 194, 194));
    draw::Text(graphics, FormatClock(snapshot.has_game_status, snapshot.stage_countdown_sec),
               clock_block, *HudFont(s, 40.0F, 700), theme::Colors().text, draw::Align::kCenter);

    if (snapshot.has_game_status) {
        draw::Text(graphics, StageName(snapshot.current_stage),
                   Gdiplus::RectF(map.X(830.0F), map.Y(top + 124.0F), map.Len(900.0F),
                                  map.Len(26.0F)),
                   *HudFont(s, 19.0F, 400), Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
    }

    // 三个控制点：只表达 B/C/R 位置，不推断归属。
    const wchar_t* points[] = {L"B", L"C", L"R"};
    const float box = map.Len(44.0F);
    const float gap = map.Len(16.0F);
    const float total = box * 3 + gap * 2;
    float x = map.X(830.0F + 450.0F) - total * 0.5F;
    const float y = map.Y(top + 70.0F);
    for (const wchar_t* label : points) {
        Gdiplus::RectF box_rect(x, y, box, box);
        Gdiplus::Pen pen(Gdiplus::Color(193, 203, 207), 2.0F * s);
        pen.SetDashStyle(Gdiplus::DashStyleDash);
        graphics.DrawRectangle(&pen, box_rect);
        draw::Text(graphics, label, box_rect, *HudFont(s, 24.0F, 700),
                   Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
        x += box + gap;
    }

    // 中央提示：有数据时显示阶段，无数据时明确“等待比赛数据”。
    const std::wstring hint = snapshot.has_game_status ? L"" : L"等待比赛数据";
    if (!hint.empty()) {
        draw::Text(graphics, hint,
                   Gdiplus::RectF(map.X(830.0F + 240.0F), map.Y(top + 196.0F), map.Len(420.0F),
                                  map.Len(28.0F)),
                   *HudFont(s, 19.0F, 400), Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
    }
}

void HudView::PaintMinimap(Gdiplus::Graphics& graphics, const HudContext& context, float s,
                           float ox, float oy, float window_bottom) {
    Mapping map{s, ox, oy};
    const float left = -ox / s + 24.0F;
    const float top = window_bottom - 484.0F - 24.0F;
    const Gdiplus::RectF frame = map.Rect(left, top, 324.0F, 484.0F);
    draw::FillRoundedRect(graphics, frame, 4.0F * s, Gdiplus::Color(255, 65, 65, 65));
    draw::StrokeRoundedRect(graphics, frame, 4.0F * s, 2.0F * s, Gdiplus::Color(204, 173, 181, 186));

    draw::Text(graphics, L"银币大道 · 小地图",
               Gdiplus::RectF(frame.X, frame.Y + 16.0F * s, frame.Width, 28.0F * s),
               *HudFont(s, 20.0F, 400), Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
    draw::Text(graphics, L"SVG 底图未接入",
               Gdiplus::RectF(frame.X, frame.GetBottom() - 48.0F * s, frame.Width, 24.0F * s),
               *HudFont(s, 18.0F, 400), Gdiplus::Color(154, 171, 183), draw::Align::kCenter);
    (void)context;
}

void HudView::PaintDashboard(Gdiplus::Graphics& graphics, const HudContext& context, float s,
                             float ox, float oy, float window_bottom) {
    Mapping map{s, ox, oy};
    const auto& snapshot = context.snapshot;
    const float left = 700.0F;
    const float top = window_bottom - 224.0F - 48.0F;

    // 自身身份与图标
    Team own_team = Team::kBlue;
    Role own_role = Role::kInfantry3;
    bool identity_known = false;
    for (const auto& option : RobotOptions()) {
        if (option.robot_id == snapshot.robot_id) {
            own_team = option.team;
            own_role = option.role;
            identity_known = true;
            break;
        }
    }
    const Gdiplus::RectF icon_rect = map.Rect(left + 8.0F, top + 5.0F, 160.0F, 160.0F);
    if (identity_known) {
        const std::wstring file = TeamKey(own_team) + L"_" + RoleKey(own_role) + L".png";
        const auto icon = images_.Load(paths::AssetPath(file));
        if (icon) {
            graphics.DrawImage(icon.get(), icon_rect);
        } else {
            draw::Text(graphics, L"?", icon_rect, *HudFont(s, 84.0F, 700),
                       Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
        }
    } else {
        draw::Text(graphics, L"?", icon_rect, *HudFont(s, 84.0F, 700),
                   Gdiplus::Color(192, 204, 213), draw::Align::kCenter);
    }
    draw::Text(graphics, identity_known ? RoleLabel(own_role) : L"身份未配置",
               Gdiplus::RectF(map.X(left + 8.0F), map.Y(top + 170.0F), map.Len(176.0F),
                              map.Len(32.0F)),
               *HudFont(s, 20.0F, 400), Gdiplus::Color(192, 204, 213), draw::Align::kCenter);

    // 主血条：真实比例由 current_health / max_health 计算；未知时只画中性斜纹。
    const Gdiplus::RectF hp_track = map.Rect(left + 202.0F, top + 5.0F, 958.0F, 57.0F);
    PaintUnknownBar(graphics, map, hp_track, 4.0F * s, true);
    const bool hp_known = snapshot.has_static_status && snapshot.max_health > 0;
    if (hp_known) {
        const float ratio = std::clamp(
            static_cast<float>(snapshot.current_health) / static_cast<float>(snapshot.max_health),
            0.0F, 1.0F);
        if (ratio > 0.0F) {
            Gdiplus::RectF filled = hp_track;
            filled.Width *= ratio;
            draw::FillRoundedRect(graphics, filled, 4.0F * s,
                                  own_team == Team::kRed ? theme::Colors().red : theme::Colors().blue);
        }
    }
    const std::wstring hp_text =
        hp_known ? std::to_wstring(snapshot.current_health) + L" / " +
                       std::to_wstring(snapshot.max_health)
                 : L"— / —";
    draw::Text(graphics, hp_text, hp_track, *HudFont(s, 36.0F, 700), theme::Colors().text,
               draw::Align::kCenter);

    // 资源行：当前协议只接入热量，缓冲/功率显示未知单位。
    draw::Text(graphics, snapshot.has_dynamic_status
                             ? L"热量 " + std::to_wstring(static_cast<int>(std::lround(snapshot.current_heat))) + L" %"
                             : L"热量 — %",
               Gdiplus::RectF(map.X(left + 202.0F), map.Y(top + 72.0F), map.Len(466.0F),
                              map.Len(30.0F)),
               *HudFont(s, 21.0F, 400), Gdiplus::Color(192, 204, 213));
    draw::Text(graphics, L"缓冲 — J",
               Gdiplus::RectF(map.X(left + 202.0F + 492.0F), map.Y(top + 72.0F), map.Len(466.0F),
                              map.Len(30.0F)),
               *HudFont(s, 21.0F, 400), Gdiplus::Color(192, 204, 213));
    draw::Text(graphics, L"功率 — W",
               Gdiplus::RectF(map.X(left + 202.0F), map.Y(top + 117.0F), map.Len(466.0F),
                              map.Len(30.0F)),
               *HudFont(s, 21.0F, 400), Gdiplus::Color(192, 204, 213));

    // 模块灯：只有红灯素材，未接入字段一律红灯，避免伪绿。
    const wchar_t* modules[] = {L"主控", L"电源管理", L"图传", L"RFID", L"UWB",
                                L"装甲板", L"小弹丸", L"大弹丸", L"超级电容", L"灯条"};
    auto lamp = images_.Load(paths::AssetPath(L"statusbar_signallamp_red_single.png"));
    float lx = map.X(left + 202.0F);
    const float ly = map.Y(top + 167.0F);
    for (const wchar_t* name : modules) {
        if (lamp) {
            graphics.DrawImage(lamp.get(), Gdiplus::RectF(lx, ly, 20.0F * s, 22.0F * s));
        } else {
            draw::FillRoundedRect(graphics, Gdiplus::RectF(lx, ly, 20.0F * s, 22.0F * s),
                                  2.0F * s, theme::Colors().red);
        }
        lx += 20.0F * s + 3.0F * s;
        draw::Text(graphics, name, Gdiplus::RectF(lx, ly, 66.0F * s, 22.0F * s),
                   *HudFont(s, 14.0F, 400), Gdiplus::Color(192, 204, 213));
        lx += 66.0F * s + 8.0F * s;
    }
}

void HudView::PaintConnectionBadge(Gdiplus::Graphics& graphics, const HudContext& context, float s,
                                   float ox, float oy, float window_top, float window_right) {
    Mapping map{s, ox, oy};
    const auto& snapshot = context.snapshot;
    const std::wstring status =
        L"MQTT " + std::wstring(snapshot.mqtt_connected ? L"已连接" : L"未连接") + L"   ·   图传 " +
        std::wstring(context.video_running ? L"运行中" : L"已停止") + L"   ·   键鼠 " +
        (context.input_state.empty() ? std::wstring(L"—") : ToWide(context.input_state));
    draw::Text(graphics, status,
               Gdiplus::RectF(map.X(window_right - 700.0F), map.Y(window_top + 330.0F),
                              map.Len(680.0F), map.Len(26.0F)),
               *HudFont(s, 19.0F, 400), Gdiplus::Color(154, 171, 183), draw::Align::kFar);
}

}  // namespace pip
