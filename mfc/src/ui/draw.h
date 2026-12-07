#pragma once

#include <afxwin.h>

#include <gdiplus.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pip::draw {

/**
 * GDI+ 绘制辅助。
 *
 * 所有函数显式接收 Graphics 与坐标，不持有窗口状态；缓存对象（字体、图片）由调用方
 * 持有并在 UI 线程使用。坐标为设备像素，调用方负责乘以 DPI 缩放。
 */

/** 带抗锯齿的圆角矩形填充；radius 为四角半径（像素）。 */
void FillRoundedRect(Gdiplus::Graphics& graphics, const Gdiplus::RectF& rect, float radius,
                     const Gdiplus::Color& color);

/** 圆角矩形描边；width 为线宽（像素）。 */
void StrokeRoundedRect(Gdiplus::Graphics& graphics, const Gdiplus::RectF& rect, float radius,
                       float width, const Gdiplus::Color& color);

/** 线性渐变填充（垂直）；用于欢迎页底部与卡片高光。 */
void FillVerticalGradient(Gdiplus::Graphics& graphics, const Gdiplus::RectF& rect,
                          const Gdiplus::Color& top, const Gdiplus::Color& bottom);

/** 文本对齐方式；水平与垂直分别指定，避免每个调用点重复组合 StringFormat。 */
enum class Align { kNear, kCenter, kFar };

/**
 * 绘制单行文本。
 *
 * @param font 已按 DPI/档位创建好的字体，调用方持有。
 * @param align_x/align_y 文本块在 rect 内的对齐方式。
 * @param ellipsis 超宽时是否省略尾部；false 表示允许溢出。
 */
void Text(Gdiplus::Graphics& graphics, const std::wstring& text, const Gdiplus::RectF& rect,
          Gdiplus::Font& font, const Gdiplus::Color& color, Align align_x = Align::kNear,
          Align align_y = Align::kCenter, bool ellipsis = true);

/** 图片缓存：按文件路径加载一次，失败返回 nullptr 并记录一次日志。 */
class ImageCache final {
   public:
    ImageCache() = default;
    ~ImageCache();
    ImageCache(const ImageCache&) = delete;
    ImageCache& operator=(const ImageCache&) = delete;

    /** 加载 PNG/JPG；同一路径只解码一次。 */
    std::shared_ptr<Gdiplus::Image> Load(const std::wstring& path);

    /** 清空缓存（切换 UI 档位或退出前调用）。 */
    void Clear();

   private:
    std::vector<std::pair<std::wstring, std::shared_ptr<Gdiplus::Image>>> entries_;
};

/** 把 ARGB 颜色按 alpha 混合到不透明背景上；用于半透明面板。 */
Gdiplus::Color Blend(const Gdiplus::Color& foreground, const Gdiplus::Color& background);

/**
 * 双缓冲绘制上下文。
 *
 * Begin 创建与目标等大的内存位图并在其上建立 GDI+ Graphics；End 一次性 BitBlt 回目标，
 * 避免逐元素闪烁。只在 UI 线程使用，Begin/End 必须成对。
 */
class BackBuffer final {
   public:
    BackBuffer() = default;
    ~BackBuffer();
    BackBuffer(const BackBuffer&) = delete;
    BackBuffer& operator=(const BackBuffer&) = delete;

    /** 准备与 dc 客户区等大的缓冲；失败时 IsValid 为 false，调用方应退化为直接绘制。 */
    bool Begin(CDC& dc, const CRect& rect);

    /** 缓冲上的绘图上下文；Begin 失败时返回空指针。 */
    Gdiplus::Graphics* Graphics() { return graphics_.get(); }

    /** 缓冲对应的 DC；用于 GDI 绘制（视频 StretchDIBits）或创建子 Graphics。 */
    CDC& Dc() { return memory_dc_; }

    /** 把缓冲贴回目标 DC 并释放资源；未 Begin 时无操作。 */
    void End(CDC& dc);

    bool IsValid() const { return !!graphics_; }

   private:
    CDC memory_dc_;
    CBitmap bitmap_;
    CBitmap* previous_bitmap_ = nullptr;
    std::unique_ptr<Gdiplus::Graphics> graphics_;
    CRect rect_;
};

}  // namespace pip::draw
