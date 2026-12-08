#pragma once

#include <windows.h>

#include <gdiplus.h>

#include <cstdint>
#include <string>
#include <vector>

#include "app/preferences.h"

namespace pip::theme {

/**
 * 界面配色。
 *
 * 取自 Qt/QML 版本的欢迎页与按钮定义（深蓝底、金色强调、冷白文字），MFC 版保持同一
 * 视觉语言；alpha 通道直接参与 GDI+ 合成。颜色值不得散落在绘制代码中。
 */
struct Palette {
    Gdiplus::Color background;      ///< 窗口底色，图片不可用时的回退。
    Gdiplus::Color background_deep; ///< 更深的底色，用于视频区留黑边。
    Gdiplus::Color panel;           ///< 菜单/卡片底：深蓝半透明。
    Gdiplus::Color panel_hover;     ///< 悬停态面板。
    Gdiplus::Color panel_solid;     ///< 不透明面板（设置页）。
    Gdiplus::Color accent;          ///< 金色主动作 #FFDA80。
    Gdiplus::Color accent_soft;     ///< 浅金 #FFE7B5。
    Gdiplus::Color accent_text;     ///< 金色按钮上的深色文字 #183A4E。
    Gdiplus::Color text;            ///< 主文字 #F4F8FC。
    Gdiplus::Color text_secondary;  ///< 次级文字 #E3F1FA。
    Gdiplus::Color text_muted;      ///< 弱化文字 #9AABB7。
    Gdiplus::Color border;          ///< 分隔线 #69879C。
    Gdiplus::Color red;             ///< 红方 #E5484D。
    Gdiplus::Color blue;            ///< 蓝方 #4C8DFF。
    Gdiplus::Color success;         ///< 正常/在线 #7BD88F。
    Gdiplus::Color warning;         ///< 警告 #FFB454。
    Gdiplus::Color danger;          ///< 错误 #FF6B6B。
};

/** 全局唯一配色；返回引用，生命周期与进程相同。 */
const Palette& Colors();

/** 当前 UI 缩放：系统 DPI 比例 × 用户档位（0.9/1.0/1.1）。 */
float Scale();

/** 更新系统 DPI（1.0 为 96 DPI）；重建字体缓存。 */
void SetDpi(float dpi_scale);

/** 更新用户档位；重建字体缓存。 */
void SetUiSize(UiSize size);

/** 逻辑像素 → 设备像素，四舍五入；所有布局计算都经过它。 */
float Px(float logical);

/** 正文字体族（随包 Noto Sans SC）；不可用时回退微软雅黑。 */
const wchar_t* BodyFamily();

/** 展示字体族（随包 Barlow）；不可用时回退正文字体。 */
const wchar_t* DisplayFamily();

/**
 * 取一个缓存的字体。
 *
 * @param logical_px 逻辑像素字号，内部按 Scale() 换算。
 * @param weight 400 常规、500 中等、700 粗体。
 * @return 字体指针，所有权归主题模块；切换 DPI/档位后旧指针失效。
 */
Gdiplus::Font* Font(float logical_px, int weight = 400);

/**
 * 取一个精确像素字号的缓存字体（不乘 DPI 与 UI 档位）。
 *
 * 供 HUD 等已按设计画布自行缩放的模块使用：字号由调用方按 s = min(W/2560, H/1440)
 * 换算好后传入，避免再被 DPI 缩放一次。
 */
Gdiplus::Font* FontPx(int pixel_size, int weight = 400);

/** 注册随包字体（私有、不可枚举）；失败时保留系统字体回退。 */
void LoadBundledFonts(const std::wstring& assets_directory);

/**
 * 原生控件字体（CEdit/CButton 使用）。
 *
 * @param logical_px 逻辑像素字号。
 * @param bold 是否加粗。
 * @return 缓存的 HFONT，所有权归主题模块；不得 DeleteObject，切换 DPI/档位后失效。
 */
HFONT ControlFont(float logical_px = 13.0F, bool bold = false);

/** 释放字体缓存与字体注册；退出前调用。 */
void Shutdown();

}  // namespace pip::theme
