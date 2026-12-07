#pragma once

#include <afxwin.h>

#include <memory>

#include "video/video_frame.h"

namespace pip {

/**
 * 视频绘制器（非窗口）。
 *
 * 持有一帧 BGRA 图像的共享引用，按 16:9 等比居中绘制，四周留黑边；不做解码或格式转换。
 * 只在 UI 线程使用；SetFrame/Clear/Paint 均不阻塞。
 */
class VideoView final {
   public:
    /** 设置要显示的最新帧；传空表示清屏。 */
    void SetFrame(std::shared_ptr<const VideoFrame> frame);

    /** 是否有可绘制帧。 */
    bool has_frame() const { return frame_ != nullptr && frame_->width > 0 && frame_->height > 0; }

    /** 当前帧尺寸；无帧返回 0。 */
    int width() const { return frame_ ? frame_->width : 0; }
    int height() const { return frame_ ? frame_->height : 0; }

    /**
     * 在 dc 的 area 区域内绘制。
     *
     * 先以背景色填满 area，再把帧按 16:9 等比缩放居中；HALFTONE 保证非整数缩放时的
     * 文字/边缘质量。帧数据在绘制期间保持有效（shared_ptr 持有）。
     */
    void Paint(CDC& dc, const CRect& area, COLORREF background);

   private:
    std::shared_ptr<const VideoFrame> frame_;
};

}  // namespace pip
