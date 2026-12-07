#include "video/hevc_decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <cstring>
#include <utility>

#include "common/clock.h"
#include "video/video_frame.h"

namespace pip {
namespace {

/** 与 Qt 版一致的显示分辨率上限；超限帧直接丢弃，避免恶意/异常码流撑爆内存。 */
constexpr int kMaxVideoWidth = 1920;
constexpr int kMaxVideoHeight = 1080;
/** 单帧重组上限与组帧器一致；解码器不替代网络层的长度校验。 */
constexpr int kMaxAccessUnitBytes = 2 * 1024 * 1024;

/** FFmpeg 负返回码转成可读文本；只用于错误说明，不参与控制流。 */
std::string AvErrorText(int code) {
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    if (av_strerror(code, buffer, sizeof(buffer)) < 0) {
        return "FFmpeg 错误码 " + std::to_string(code);
    }
    return std::string(buffer);
}

}  // namespace

HevcDecoder::HevcDecoder() = default;

HevcDecoder::~HevcDecoder() {
    // 释放顺序：先转换器，再 packet/frame，最后 codec 上下文。全部由解码线程析构。
    if (sws_) {
        sws_freeContext(sws_);
        sws_ = nullptr;
    }
    av_packet_free(&packet_);
    av_frame_free(&frame_);
    avcodec_free_context(&context_);
}

bool HevcDecoder::Initialize(std::string* error) {
    if (error) {
        error->clear();
    }
    if (context_) {
        return true;
    }

    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    if (!codec) {
        if (error) {
            *error = "当前 FFmpeg 不包含 HEVC 软件解码器";
        }
        return false;
    }

    if (!frame_) {
        frame_ = av_frame_alloc();
    }
    if (!packet_) {
        packet_ = av_packet_alloc();
    }
    if (!frame_ || !packet_) {
        av_frame_free(&frame_);
        av_packet_free(&packet_);
        if (error) {
            *error = "无法分配 HEVC 解码帧或数据包";
        }
        return false;
    }

    context_ = avcodec_alloc_context3(codec);
    if (!context_) {
        av_frame_free(&frame_);
        av_packet_free(&packet_);
        if (error) {
            *error = "无法分配 HEVC 解码上下文";
        }
        return false;
    }

    // 与 Qt 版参数保持一致：单线程、禁用截断/波前并行。FFmpeg 7 的 HEVC 内部并行在
    // 1080p 实流中曾出现 avcodec_send_packet 长时间不返回，导致 Stop 的 join 卡住；
    // 这里优先保证停止可预期。软件解码吞吐量尚未在本机实测，后续只能按实测调整。
    context_->thread_count = 1;
    context_->thread_type = 0;
    // packet 不使用媒体 PTS 做播放调度；时间基准只为保持与 Qt 版参数一致。
    context_->pkt_timebase = AVRational{1, 1000000};
    // LOW_DELAY 要求尽早吐出画面；COPY_OPAQUE 保留把本机时间元数据关联到实际输出帧的
    // 能力（当前 MFC 实现只按解码完成时刻记 captured_ms，不依赖 packet opaque）。
    context_->flags |= AV_CODEC_FLAG_LOW_DELAY | AV_CODEC_FLAG_COPY_OPAQUE;
    context_->max_pixels = kMaxVideoWidth * kMaxVideoHeight;
    context_->err_recognition = AV_EF_CAREFUL;

    const int result = avcodec_open2(context_, codec, nullptr);
    if (result < 0) {
        const std::string message = "HEVC 解码器打开失败：" + AvErrorText(result);
        avcodec_free_context(&context_);
        av_frame_free(&frame_);
        av_packet_free(&packet_);
        if (error) {
            *error = message;
        }
        return false;
    }
    return true;
}

bool HevcDecoder::Decode(const std::uint8_t* data, std::size_t size, VideoFrame* out,
                         std::string* error) {
    if (error) {
        error->clear();
    }
    if (!out) {
        if (error) {
            *error = "HEVC 解码输出指针为空";
        }
        return false;
    }
    // 失败时不能把上一帧的像素或尺寸留给调用方，否则界面会重复显示旧画面。
    *out = VideoFrame{};

    if (!context_ || !frame_ || !packet_) {
        if (error) {
            *error = "HEVC 解码器尚未初始化";
        }
        return false;
    }
    if (!data || size == 0) {
        if (error) {
            *error = "HEVC 访问单元为空";
        }
        return false;
    }
    if (size > static_cast<std::size_t>(kMaxAccessUnitBytes)) {
        if (error) {
            *error = "HEVC 访问单元超过 2 MiB 上限";
        }
        return false;
    }

    av_packet_unref(packet_);
    // av_new_packet 会额外分配 FFmpeg 要求的 AV_INPUT_BUFFER_PADDING_SIZE 尾部填充；
    // 不能直接把外部 vector 的 data 塞进 packet，否则解码器可能越界读取。
    int result = av_new_packet(packet_, static_cast<int>(size));
    if (result < 0) {
        if (error) {
            *error = "HEVC 数据包内存分配失败：" + AvErrorText(result);
        }
        return false;
    }
    std::memcpy(packet_->data, data, size);

    result = avcodec_send_packet(context_, packet_);
    // send 成功后 packet 已被解码器引用或消费；及时释放本地缓冲，降低峰值内存。
    av_packet_unref(packet_);
    if (result < 0) {
        // EAGAIN 表示上次输出未排空，属于调用方协议错误；其他发送错误通常意味着
        // 码流损坏或缺少参数集，清空参考链，等待下一个携带参数集的关键帧。
        if (result != AVERROR(EAGAIN)) {
            avcodec_flush_buffers(context_);
        }
        if (error) {
            *error = "HEVC 数据不可解码：" + AvErrorText(result);
        }
        return false;
    }

    bool produced = false;
    while (true) {
        result = avcodec_receive_frame(context_, frame_);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
            // EAGAIN 是正常状态：解码器需要更多码流才能输出画面，不是错误。
            break;
        }
        if (result < 0) {
            avcodec_flush_buffers(context_);
            av_frame_unref(frame_);
            if (produced) {
                // 已有可显示的完整帧优先交付；错误留给下一次调用重新暴露。
                if (error) {
                    error->clear();
                }
                return true;
            }
            if (error) {
                *error = "HEVC 接收画面失败：" + AvErrorText(result);
            }
            return false;
        }

        // 逐帧校验与 Qt 版一致：超限或标记损坏的帧丢弃，但保持解码会话。
        if (frame_->width <= 0 || frame_->height <= 0 || frame_->width > kMaxVideoWidth ||
            frame_->height > kMaxVideoHeight ||
            (frame_->flags & AV_FRAME_FLAG_CORRUPT) != 0) {
            av_frame_unref(frame_);
            continue;
        }

        VideoFrame candidate;
        if (!Convert(frame_, &candidate, error)) {
            av_frame_unref(frame_);
            if (produced) {
                if (error) {
                    error->clear();
                }
                return true;
            }
            return false;
        }
        // 本机单调毫秒，表示该画面完成解码并转成 BGRA 的时刻，不是摄像头采集时间。
        candidate.captured_ms = MonotonicMillis();
        *out = std::move(candidate);
        produced = true;
        av_frame_unref(frame_);
    }

    if (produced) {
        if (error) {
            error->clear();
        }
        return true;
    }
    // 数据包被接受但解码器尚未输出画面（重排/缓冲）。返回 true 且 out 为空。
    return true;
}

void HevcDecoder::Reset() {
    // 只丢参考帧和内部缓存，不释放 codec；硬件/驱动初始化成本不在每次源切换时重复支付。
    if (context_) {
        avcodec_flush_buffers(context_);
    }
    if (frame_) {
        av_frame_unref(frame_);
    }
    if (packet_) {
        av_packet_unref(packet_);
    }
    width_ = 0;
    height_ = 0;
}

bool HevcDecoder::Convert(const AVFrame* frame, VideoFrame* out, std::string* error) {
    if (!frame || !out) {
        if (error) {
            *error = "HEVC 色彩转换参数为空";
        }
        return false;
    }
    *out = VideoFrame{};

    const int width = frame->width;
    const int height = frame->height;
    if (width <= 0 || height <= 0 || width > kMaxVideoWidth || height > kMaxVideoHeight) {
        if (error) {
            *error = "HEVC 画面尺寸超出 1920x1080 上限";
        }
        return false;
    }

    // 缓存上下文按源尺寸/像素格式复用；码流分辨率变化时 sws 自动重建。
    sws_ = sws_getCachedContext(sws_, width, height, static_cast<AVPixelFormat>(frame->format),
                                width, height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr,
                                nullptr);
    if (!sws_) {
        if (error) {
            *error = "无法创建 HEVC 色彩转换器（像素格式 " +
                     std::to_string(static_cast<int>(frame->format)) + "）";
        }
        return false;
    }

    // 矩阵和范围以码流参数为准：BT.470BG/SMPTE170M 用 601，BT.2020 NCL 用 2020，
    // 其余（含未标注）按高清默认 709；AVCOL_RANGE_JPEG 为全范围，否则按有限范围。
    const int matrix = frame->colorspace == AVCOL_SPC_BT470BG ||
                               frame->colorspace == AVCOL_SPC_SMPTE170M
                           ? SWS_CS_ITU601
                       : frame->colorspace == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020
                                                                  : SWS_CS_ITU709;
    const int* coefficients = sws_getCoefficients(matrix);
    const int source_range = frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0;
    if (sws_setColorspaceDetails(sws_, coefficients, source_range, coefficients, 1, 0, 1 << 16,
                                 1 << 16) < 0) {
        if (error) {
            *error = "无法配置 HEVC 色彩矩阵和范围";
        }
        return false;
    }

    // 输出行宽固定为 width * 4；vector 连续存储，满足 GDI DIB 的 top-down 布局要求。
    out->bgra.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    std::uint8_t* destination[4] = {out->bgra.data(), nullptr, nullptr, nullptr};
    int destination_stride[4] = {width * 4, 0, 0, 0};
    const int scaled =
        sws_scale(sws_, frame->data, frame->linesize, 0, height, destination, destination_stride);
    if (scaled != height) {
        out->bgra.clear();
        if (error) {
            *error = "HEVC 画面转换为 BGRA 失败";
        }
        return false;
    }

    out->width = width;
    out->height = height;
    width_ = width;
    height_ = height;
    return true;
}

}  // namespace pip
