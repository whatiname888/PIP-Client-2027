#include "ui/theme.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <utility>

#include "common/logger.h"
#include "common/strings.h"

namespace pip::theme {
namespace {

/** GDI+ 颜色以 0xAARRGGBB 书写，便于和 QML 里的十六进制值直接对照。 */
Gdiplus::Color Argb(std::uint32_t value) {
    return Gdiplus::Color(static_cast<BYTE>((value >> 24) & 0xFF),
                          static_cast<BYTE>((value >> 16) & 0xFF),
                          static_cast<BYTE>((value >> 8) & 0xFF), static_cast<BYTE>(value & 0xFF));
}

const Palette kPalette{
    Argb(0xFF0B1B2A),  // background
    Argb(0xFF071018),  // background_deep
    Argb(0xDC102C40),  // panel
    Argb(0xFF34566B),  // panel_hover
    Argb(0xF223272C),  // panel_solid
    Argb(0xFFFFDA80),  // accent
    Argb(0xFFFFE7B5),  // accent_soft
    Argb(0xFF183A4E),  // accent_text
    Argb(0xFFF4F8FC),  // text
    Argb(0xFFE3F1FA),  // text_secondary
    Argb(0xFF9AABB7),  // text_muted
    Argb(0xFF69879C),  // border
    Argb(0xFFE5484D),  // red
    Argb(0xFF4C8DFF),  // blue
    Argb(0xFF7BD88F),  // success
    Argb(0xFFFFB454),  // warning
    Argb(0xFFFF6B6B),  // danger
};

float g_dpi_scale = 1.0F;
float g_ui_scale = 1.0F;
std::wstring g_body_family = L"Microsoft YaHei UI";
std::wstring g_display_family = L"Microsoft YaHei UI";

struct FontKey {
    int pixel_size = 0;
    int weight = 400;
    bool operator<(const FontKey& other) const {
        return pixel_size < other.pixel_size ||
               (pixel_size == other.pixel_size && weight < other.weight);
    }
};

std::mutex g_font_mutex;
std::map<FontKey, Gdiplus::Font*> g_fonts;
std::map<std::pair<int, bool>, HFONT> g_control_fonts;
std::vector<std::pair<std::wstring, std::wstring>> g_registered_fonts;

/** 按字体族创建一个尝试；族名不存在时返回空指针。 */
Gdiplus::Font* CreateFontForFamily(const std::wstring& family, float pixel_size, int weight) {
    Gdiplus::FontFamily font_family(family.c_str());
    if (!font_family.IsAvailable()) {
        return nullptr;
    }
    return new Gdiplus::Font(&font_family, pixel_size, Gdiplus::FontStyleRegular,
                             Gdiplus::UnitPixel);
}

}  // namespace

const Palette& Colors() { return kPalette; }

float Scale() { return g_dpi_scale * g_ui_scale; }

float Px(float logical) { return std::round(logical * Scale()); }

const wchar_t* BodyFamily() { return g_body_family.c_str(); }

const wchar_t* DisplayFamily() { return g_display_family.c_str(); }

void SetDpi(float dpi_scale) {
    if (dpi_scale <= 0.0F) {
        return;
    }
    g_dpi_scale = dpi_scale;
    std::lock_guard<std::mutex> lock(g_font_mutex);
    for (auto& [key, font] : g_fonts) {
        delete font;
    }
    g_fonts.clear();
    for (auto& [key, font] : g_control_fonts) {
        DeleteObject(font);
    }
    g_control_fonts.clear();
}

void SetUiSize(UiSize size) {
    switch (size) {
        case UiSize::kSmall:
            g_ui_scale = 0.9F;
            break;
        case UiSize::kLarge:
            g_ui_scale = 1.1F;
            break;
        case UiSize::kMedium:
            g_ui_scale = 1.0F;
            break;
    }
    std::lock_guard<std::mutex> lock(g_font_mutex);
    for (auto& [key, font] : g_fonts) {
        delete font;
    }
    g_fonts.clear();
    for (auto& [key, font] : g_control_fonts) {
        DeleteObject(font);
    }
    g_control_fonts.clear();
}

HFONT ControlFont(float logical_px, bool bold) {
    const int pixel_size = std::max(9, static_cast<int>(std::round(logical_px * Scale())));
    const auto key = std::make_pair(pixel_size, bold);
    std::lock_guard<std::mutex> lock(g_font_mutex);
    const auto found = g_control_fonts.find(key);
    if (found != g_control_fonts.end()) {
        return found->second;
    }
    LOGFONTW logfont{};
    logfont.lfHeight = -pixel_size;
    logfont.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    logfont.lfCharSet = DEFAULT_CHARSET;
    logfont.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(logfont.lfFaceName, g_body_family.c_str());
    const HFONT font = CreateFontIndirectW(&logfont);
    g_control_fonts[key] = font;
    return font;
}

Gdiplus::Font* FontPx(int pixel_size, int weight) {
    const FontKey key{pixel_size, weight};
    std::lock_guard<std::mutex> lock(g_font_mutex);
    const auto found = g_fonts.find(key);
    if (found != g_fonts.end()) {
        return found->second;
    }

    // Barlow 只提供常规/加粗两档字形；标题以外统一用正文字体，避免缺字回退出现方块。
    const bool is_display = weight >= 700;
    Gdiplus::Font* font = nullptr;
    if (is_display) {
        font = CreateFontForFamily(g_display_family, static_cast<float>(key.pixel_size), weight);
    }
    if (!font) {
        font = CreateFontForFamily(g_body_family, static_cast<float>(key.pixel_size), weight);
    }
    if (!font) {
        // 极端回退：系统自带字体；仍然失败时返回一个默认字体对象，避免绘制路径空指针。
        font = CreateFontForFamily(L"Microsoft YaHei UI", static_cast<float>(key.pixel_size), weight);
    }
    if (!font) {
        font = CreateFontForFamily(L"Segoe UI", static_cast<float>(key.pixel_size), weight);
    }
    if (!font) {
        font = new Gdiplus::Font(L"Arial", static_cast<float>(key.pixel_size),
                                 Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    }
    g_fonts[key] = font;
    return font;
}

Gdiplus::Font* Font(float logical_px, int weight) {
    return FontPx(static_cast<int>(std::round(logical_px * Scale())), weight);
}

void LoadBundledFonts(const std::wstring& assets_directory) {
    struct FontFile {
        const wchar_t* file;
        const wchar_t* family;
    };
    const FontFile files[] = {
        {L"noto_sans_sc.ttf", L"Noto Sans SC"},
        {L"barlow_bold.ttf", L"Barlow"},
        {L"barlow_medium.ttf", L"Barlow"},
    };

    bool body_loaded = false;
    bool display_loaded = false;
    for (const auto& entry : files) {
        const std::wstring path = assets_directory + L"\\" + entry.file;
        // FR_PRIVATE：只对当前进程可见，不改动系统字体；重复加载同一进程内幂等。
        if (AddFontResourceExW(path.c_str(), FR_PRIVATE, nullptr) == 0) {
            Logger::Instance().Write(LogLevel::kWarning, "ui", "font_load_failed",
                                     "{\"file\":\"" + ToUtf8(std::wstring(entry.file)) + "\"}");
            continue;
        }
        g_registered_fonts.emplace_back(path, entry.family);
        if (std::wstring(entry.file) == L"noto_sans_sc.ttf") {
            body_loaded = true;
        }
        if (std::wstring(entry.file).find(L"barlow") == 0) {
            display_loaded = true;
        }
    }

    if (body_loaded) {
        g_body_family = L"Noto Sans SC";
    }
    if (display_loaded) {
        g_display_family = L"Barlow";
    } else if (body_loaded) {
        g_display_family = g_body_family;
    }
    Logger::Instance().Write(LogLevel::kInfo, "ui", "fonts_loaded",
                             "{\"body\":" + std::to_string(body_loaded ? 1 : 0) + ",\"display\":" +
                                 std::to_string(display_loaded ? 1 : 0) + "}");
}

void Shutdown() {
    {
        std::lock_guard<std::mutex> lock(g_font_mutex);
        for (auto& [key, font] : g_fonts) {
            delete font;
        }
        g_fonts.clear();
        for (auto& [key, font] : g_control_fonts) {
            DeleteObject(font);
        }
        g_control_fonts.clear();
    }
    for (const auto& [path, family] : g_registered_fonts) {
        RemoveFontResourceExW(path.c_str(), FR_PRIVATE, nullptr);
    }
    g_registered_fonts.clear();
}

}  // namespace pip::theme
