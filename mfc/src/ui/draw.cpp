#include "ui/draw.h"

#include <windows.h>

#include <algorithm>
#include <vector>

#include "common/logger.h"
#include "common/strings.h"

namespace pip::draw {
namespace {

Gdiplus::GraphicsPath* RoundedPath(const Gdiplus::RectF& rect, float radius) {
    auto* path = new Gdiplus::GraphicsPath();
    const float diameter = std::min(radius * 2.0F, std::min(rect.Width, rect.Height));
    if (diameter <= 0.5F) {
        path->AddRectangle(rect);
        return path;
    }
    path->AddArc(rect.X, rect.Y, diameter, diameter, 180.0F, 90.0F);
    path->AddArc(rect.GetRight() - diameter, rect.Y, diameter, diameter, 270.0F, 90.0F);
    path->AddArc(rect.GetRight() - diameter, rect.GetBottom() - diameter, diameter, diameter, 0.0F,
                 90.0F);
    path->AddArc(rect.X, rect.GetBottom() - diameter, diameter, diameter, 90.0F, 90.0F);
    path->CloseFigure();
    return path;
}

Gdiplus::StringAlignment ToAlignment(Align align) {
    switch (align) {
        case Align::kCenter:
            return Gdiplus::StringAlignmentCenter;
        case Align::kFar:
            return Gdiplus::StringAlignmentFar;
        case Align::kNear:
            break;
    }
    return Gdiplus::StringAlignmentNear;
}

}  // namespace

void FillRoundedRect(Gdiplus::Graphics& graphics, const Gdiplus::RectF& rect, float radius,
                     const Gdiplus::Color& color) {
    Gdiplus::SolidBrush brush(color);
    if (radius <= 0.5F) {
        graphics.FillRectangle(&brush, rect);
        return;
    }
    std::unique_ptr<Gdiplus::GraphicsPath> path(RoundedPath(rect, radius));
    graphics.FillPath(&brush, path.get());
}

void StrokeRoundedRect(Gdiplus::Graphics& graphics, const Gdiplus::RectF& rect, float radius,
                       float width, const Gdiplus::Color& color) {
    Gdiplus::Pen pen(color, width);
    if (radius <= 0.5F) {
        graphics.DrawRectangle(&pen, rect);
        return;
    }
    std::unique_ptr<Gdiplus::GraphicsPath> path(RoundedPath(rect, radius));
    graphics.DrawPath(&pen, path.get());
}

void FillVerticalGradient(Gdiplus::Graphics& graphics, const Gdiplus::RectF& rect,
                          const Gdiplus::Color& top, const Gdiplus::Color& bottom) {
    Gdiplus::LinearGradientBrush brush(rect, top, bottom, Gdiplus::LinearGradientModeVertical);
    graphics.FillRectangle(&brush, rect);
}

void Text(Gdiplus::Graphics& graphics, const std::wstring& text, const Gdiplus::RectF& rect,
          Gdiplus::Font& font, const Gdiplus::Color& color, Align align_x, Align align_y,
          bool ellipsis) {
    Gdiplus::SolidBrush brush(color);
    Gdiplus::StringFormat format;
    format.SetAlignment(ToAlignment(align_x));
    format.SetLineAlignment(ToAlignment(align_y));
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap |
                          Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    if (ellipsis) {
        format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    } else {
        format.SetTrimming(Gdiplus::StringTrimmingNone);
    }
    graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    graphics.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, rect, &format, &brush);
}

Gdiplus::Color Blend(const Gdiplus::Color& foreground, const Gdiplus::Color& background) {
    const float alpha = static_cast<float>(foreground.GetA()) / 255.0F;
    const auto mix = [alpha](BYTE front, BYTE back) {
        return static_cast<BYTE>(front * alpha + back * (1.0F - alpha));
    };
    return Gdiplus::Color(255, mix(foreground.GetR(), background.GetR()),
                          mix(foreground.GetG(), background.GetG()),
                          mix(foreground.GetB(), background.GetB()));
}

ImageCache::~ImageCache() = default;
std::shared_ptr<Gdiplus::Image> ImageCache::Load(const std::wstring& path) {
    for (auto& [key, image] : entries_) {
        if (key == path) {
            return image;
        }
    }
    auto image = std::make_shared<Gdiplus::Image>(path.c_str());
    if (!image || image->GetLastStatus() != Gdiplus::Ok) {
        Logger::Instance().Write(LogLevel::kWarning, "ui", "image_load_failed",
                                 "{\"path\":\"" + ToUtf8(path) + "\"}");
        return nullptr;
    }
    entries_.emplace_back(path, image);
    return image;
}

void ImageCache::Clear() { entries_.clear(); }

BackBuffer::~BackBuffer() {
    if (previous_bitmap_) {
        memory_dc_.SelectObject(previous_bitmap_);
        bitmap_.DeleteObject();
        memory_dc_.DeleteDC();
        previous_bitmap_ = nullptr;
    }
}

bool BackBuffer::Begin(CDC& dc, const CRect& rect) {
    if (rect.Width() <= 0 || rect.Height() <= 0) {
        return false;
    }
    if (!memory_dc_.CreateCompatibleDC(&dc)) {
        return false;
    }
    if (!bitmap_.CreateCompatibleBitmap(&dc, rect.Width(), rect.Height())) {
        memory_dc_.DeleteDC();
        return false;
    }
    previous_bitmap_ = memory_dc_.SelectObject(&bitmap_);
    rect_ = rect;
    graphics_ = std::make_unique<Gdiplus::Graphics>(memory_dc_.GetSafeHdc());
    graphics_->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics_->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    graphics_->SetCompositingQuality(Gdiplus::CompositingQualityHighSpeed);
    return true;
}

void BackBuffer::End(CDC& dc) {
    if (!graphics_) {
        return;
    }
    graphics_.reset();
    dc.BitBlt(rect_.left, rect_.top, rect_.Width(), rect_.Height(), &memory_dc_, 0, 0, SRCCOPY);
    if (previous_bitmap_) {
        memory_dc_.SelectObject(previous_bitmap_);
        previous_bitmap_ = nullptr;
    }
    bitmap_.DeleteObject();
    memory_dc_.DeleteDC();
}

}  // namespace pip::draw
