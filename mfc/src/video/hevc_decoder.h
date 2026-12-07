#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace pip {

struct VideoFrame;

/**
 * FFmpeg 7 软件 HEVC 解码器（libavcodec 61 / libswscale 8）。
 *
 * 所有权与线程约束：
 *  - 本类内部不加锁；默认构造、Initialize、Decode、Reset 和析构必须在同一解码线程调用。
 *  - 每次 Decode 只接收一个已按帧号完整重组的 Annex B 访问单元（AU）；本类不解析 UDP
 *    分片，也不保存历史 GOP 或为播放做平滑缓存。
 *  - 输出固定为 BGRA（AV_PIX_FMT_BGRA），步长严格等于 width * 4，行序自上而下；
 *    VideoFrame::bgra 是紧凑的 std::vector，可直接交给 Windows DIB/GDI 显示。
 *  - Decode 返回 true 仅表示数据包已被解码器接受，可能因解码器内部重排暂未输出画面，
 *    此时 out 为空（width == 0、bgra 为空）；返回 false 才表示 FFmpeg 调用失败，error
 *    给出中文原因。一次调用产生多帧时只保留最后一帧，符合"最新帧"显示语义。
 *  - 资源在析构时释放；Reset 只丢弃参考帧和缓存，不重新打开 codec，下一帧需要携带
 *    参数集的关键帧才能恢复。
 */
class HevcDecoder final {
   public:
    HevcDecoder();
    ~HevcDecoder();

    HevcDecoder(const HevcDecoder&) = delete;
    HevcDecoder& operator=(const HevcDecoder&) = delete;

    /**
     * 创建并打开 HEVC 软解上下文。
     *
     * @param error 失败原因（可为空）；成功时清空。
     * @return 已成功打开返回 true；重复调用直接返回 true。失败时对象仍可安全析构。
     */
    bool Initialize(std::string* error);

    /**
     * 解码一个完整 Annex B 访问单元。
     *
     * @param data 码流起始地址，不能为空；只在本次调用内读取。
     * @param size 码流字节数，范围 (0, 2 MiB]。
     * @param out 输出 BGRA 帧；进入时清空，未产生画面时保持空帧。
     * @param error 失败原因（可为空）；返回 true 时清空。
     * @return 数据包被解码器接受返回 true；分配、发送或接收失败返回 false。
     *
     * 调用方必须用 out.bgra 是否为空判断本次是否真的有画面可显示，不能只看返回值。
     */
    bool Decode(const std::uint8_t* data, std::size_t size, VideoFrame* out, std::string* error);

    /** 最近一次成功输出帧的像素宽度；从未输出或 Reset 后为 0。 */
    int width() const { return width_; }

    /** 最近一次成功输出帧的像素高度；从未输出或 Reset 后为 0。 */
    int height() const { return height_; }

    /** 丢弃内部参考帧、缓存和未取出的输出；不释放 codec，由解码线程在源切换后调用。 */
    void Reset();

   private:
    /** 把解码器帧转换成紧凑 BGRA；失败写 error 并清空 out。 */
    bool Convert(const AVFrame* frame, VideoFrame* out, std::string* error);

    AVCodecContext* context_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* packet_ = nullptr;
    SwsContext* sws_ = nullptr;  ///< 缓存同一线程的色彩转换器，规格变化时由 sws 自动重建。
    int width_ = 0;
    int height_ = 0;
};

}  // namespace pip
