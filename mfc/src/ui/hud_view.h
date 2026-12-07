#pragma once

#include <afxwin.h>

#include <memory>
#include <string>

#include "app/match_state.h"
#include "app/preferences.h"
#include "ui/draw.h"

namespace pip {

/** HUD 绘制所需的最小上下文；避免把 ClientController 整体传进绘制层。 */
struct HudContext {
    MatchSnapshot snapshot;
    std::string video_state;    ///< 图传占位文字。
    std::string input_state;    ///< 键鼠状态文字。
    std::string connection;     ///< 连接状态文字。
    bool video_running = false;
};

/**
 * RMUL 比赛 HUD 叠层。
 *
 * 以 2560×1440 设计坐标绘制，按 min(W/2560, H/1440) 整体缩放并居中；与视频矩形解耦，
 * 不随黑边移动。未知字段按“—/未知”显示，绝不使用 0 或演示数据代替。
 *
 * 只在 UI 线程绘制；图片缓存由本对象持有。
 */
class HudView final {
   public:
    HudView();
    ~HudView();

    /** 绘制整层 HUD；graphics 已设置抗锯齿，client 为客户区像素矩形。 */
    void Paint(Gdiplus::Graphics& graphics, const CRect& client, const HudContext& context);

   private:
    void PaintTopTeams(Gdiplus::Graphics& graphics, const HudContext& context, float s, float ox,
                       float oy);
    void PaintScoreboard(Gdiplus::Graphics& graphics, const HudContext& context, float s, float ox,
                         float oy, float window_top);
    void PaintMinimap(Gdiplus::Graphics& graphics, const HudContext& context, float s, float ox,
                      float oy, float window_bottom);
    void PaintDashboard(Gdiplus::Graphics& graphics, const HudContext& context, float s, float ox,
                        float oy, float window_bottom);
    void PaintConnectionBadge(Gdiplus::Graphics& graphics, const HudContext& context, float s,
                              float ox, float oy, float window_top, float window_right);

    /** 绘制一张机器人卡片；team/role 用于选图标，health 未知时显示 "—"。 */
    void PaintRobotCard(Gdiplus::Graphics& graphics, const CRect& rect, Team team, Role role,
                        const std::wstring& role_name, bool has_health, std::uint32_t health,
                        std::uint32_t max_health, bool ammo_known, std::uint32_t ammo, bool self,
                        float s);

    draw::ImageCache images_;
};

}  // namespace pip
