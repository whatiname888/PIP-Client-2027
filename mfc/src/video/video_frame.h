#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pip {

/**
 * 一帧已转成 BGRA 的显示图像。
 *
 * 由解码线程创建、以 shared_ptr<const VideoFrame> 跨线程共享；宽度/高度为像素，
 * 行序自上而下、步长为 width * 4，颜色空间为 sRGB（BT.601/709 已按码流参数转换）。
 * 一帧发布后不可修改，界面线程只读。
 */
struct VideoFrame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bgra;
    std::int64_t captured_ms = 0;  ///< 本机单调毫秒（解码完成时刻）。
};

/** 图传统计；只做诊断展示，不作为业务状态。 */
struct VideoStatistics {
    std::uint64_t datagrams = 0;         ///< 收到的 UDP 数据报数。
    std::uint64_t bytes = 0;             ///< 收到的字节数。
    std::uint64_t frames_assembled = 0;  ///< 完成重组的分片组数。
    std::uint64_t frames_decoded = 0;    ///< 成功解码并转换的帧数。
    std::uint64_t frames_dropped = 0;    ///< 解码队列溢出丢弃的组数。
    std::uint64_t decode_errors = 0;     ///< FFmpeg 返回错误的次数。
    int width = 0;                       ///< 最近解码帧宽，0 表示暂无。
    int height = 0;
    int fps = -1;                        ///< 最近 1 秒解码帧率，样本不足为 -1。
    std::string source_address;          ///< 当前锁定的 UDP 源地址，空表示未锁定。
    int source_port = 0;                 ///< 当前锁定的 UDP 源端口，0 表示未锁定。
};

}  // namespace pip
