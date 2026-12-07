#include "ui/video_view.h"

#include <gdiplus.h>

#include <algorithm>

namespace pip {

void VideoView::SetFrame(std::shared_ptr<const VideoFrame> frame) {
    frame_ = std::move(frame);
}

void VideoView::Paint(CDC& dc, const CRect& area, COLORREF background) {
    dc.FillSolidRect(&area, background);
    if (!has_frame()) {
        return;
    }

    // 16:9 等比居中：与官方“画面等比居中铺满、留黑边”的要求一致。
    const float frame_aspect = static_cast<float>(frame_->width) / static_cast<float>(frame_->height);
    const float area_aspect = static_cast<float>(area.Width()) / static_cast<float>(area.Height());
    int draw_width = area.Width();
    int draw_height = area.Height();
    if (area_aspect > frame_aspect) {
        draw_height = area.Height();
        draw_width = static_cast<int>(static_cast<float>(draw_height) * frame_aspect);
    } else {
        draw_width = area.Width();
        draw_height = static_cast<int>(static_cast<float>(draw_width) / frame_aspect);
    }
    const int left = area.left + (area.Width() - draw_width) / 2;
    const int top = area.top + (area.Height() - draw_height) / 2;

    Gdiplus::Graphics graphics(dc.GetSafeHdc());
    graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    // GDI+ 的 32bpp 位图按 BGRA 解释，stride 由帧宽决定；绘制期间帧对象由 shared_ptr 保活。
    Gdiplus::Bitmap bitmap(frame_->width, frame_->height, frame_->width * 4,
                           PixelFormat32bppARGB,
                           const_cast<BYTE*>(frame_->bgra.data()));
    if (bitmap.GetLastStatus() != Gdiplus::Ok) {
        return;
    }
    graphics.DrawImage(&bitmap, Gdiplus::Rect(left, top, draw_width, draw_height));
}

}  // namespace pip
