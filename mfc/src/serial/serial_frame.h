#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pip {

/**
 * 官方 0x0311 串口帧的固定参数。
 *
 * 帧布局（所有多字节整数均为小端）：
 *
 *   偏移   长度   内容
 *   0      1      SOF = 0xA5
 *   1      2      data_length，只统计负载，范围 0..60
 *   3      1      seq，逐帧递增，255 后回绕到 0
 *   4      1      CRC8，覆盖偏移 0..3 共 4 字节
 *   5      2      cmd_id = 0x0311，线上字节为 11 03
 *   7      n      原始负载，不解释内部字段
 *   7+n    2      CRC16，覆盖偏移 0..6+n，即 frame_size-2 字节
 *
 * 整帧长度为 n+9，最大 69 字节。工程固定只接收 cmd_id=0x0311；
 * 校验正确的其他命令整帧跳过，不能把其负载当成嵌套的 0x0311 帧。
 */
inline constexpr std::uint8_t kSerialFrameSof = 0xA5;
inline constexpr std::uint16_t kSerialCommandCustomControl = 0x0311;
inline constexpr std::size_t kSerialFrameHeaderBytes = 7;
inline constexpr std::size_t kSerialFrameOverheadBytes = 9;
inline constexpr std::size_t kSerialMaxPayloadBytes = 60;
inline constexpr std::size_t kSerialMaxFrameBytes =
    kSerialMaxPayloadBytes + kSerialFrameOverheadBytes;

/**
 * 残帧寿命：不完整帧在缓存中停留达到该值即丢弃，等待新输入重新同步。
 * 单位毫秒，时间基准由调用方提供（本机单调时钟）。
 */
inline constexpr std::int64_t kSerialPartialTimeoutMs = 100;

/**
 * 序号窗口：与上一有效帧间隔小于该值时，只接受模 256 的前向步长 1..127。
 * 间隔达到该值后允许重新建立序号窗口；规则是客户端过时数据处理策略，不是重传机制。
 */
inline constexpr std::int64_t kSerialSequenceWindowMs = 100;

/**
 * 0x0311 帧的 CRC 与编码工具，只依赖标准库，便于跨平台单元测试。
 *
 * CRC8：init=0xff，反射多项式 0x8c，无最终异或。
 * CRC16：init=0xffff，反射多项式 0x8408，无最终异或。
 * 两者均使用逐位反射实现，与官方附录的查表算法等价，避免依赖主机字节序。
 */
class SerialFrame final {
   public:
    /**
     * 计算 CRC8。
     *
     * @param data 待校验字节；size 为 0 时允许为空指针。
     * @param size 字节数。
     */
    static std::uint8_t Crc8(const std::uint8_t* data, std::size_t size);

    /**
     * 计算 CRC16。
     *
     * @param data 待校验字节；size 为 0 时允许为空指针。
     * @param size 字节数。
     */
    static std::uint16_t Crc16(const std::uint8_t* data, std::size_t size);

    /**
     * 按官方封装构造一整帧（含帧头、序号、CRC8、命令字、负载和 CRC16）。
     *
     * @param payload 原始负载，最多 60 字节。
     * @param seq 序号；调用方负责逐帧推进并在 255 后回绕。
     * @return 完整帧；负载超长时返回空 vector，调用方必须判空。
     */
    static std::vector<std::uint8_t> Build(const std::vector<std::uint8_t>& payload,
                                           std::uint8_t seq);
};

/**
 * 0x0311 帧的单线程增量解析器。
 *
 * 调用方把串口读到的任意分片交给 Feed，解析器在内部缓存中维持最多一帧，按
 * SOF → 长度 → CRC8 → 整帧到齐 → CRC16 → cmd_id → 序号窗口的顺序校验，返回本批
 * 有效负载。任一步失败只前进一个字节重新同步，负载中的 0xA5 不会被当成帧尾。
 *
 * 线程归属：实例不是线程安全的；串口读取线程独占一个实例，其他线程不得调用。
 * 时间：now_ms 必须是调用方单调时钟的毫秒值，用于残帧超时和序号窗口，不要求与
 * 对端或其他进程的时间戳比较。
 */
class SerialFrameParser final {
   public:
    /**
     * 追加一段原始字节并返回本次解析出的有效负载。
     *
     * 空输入也是合法调用：它会驱动残帧超时检查，用于空闲时让滞留的半帧过期。
     *
     * @param bytes 原始字节；size 为 0 时允许为空指针。
     * @param size 字节数。
     * @param now_ms 本次调用的单调毫秒时间。
     * @return 按到达顺序排列的负载副本，每个长度 0..60；没有有效帧时为空。
     */
    std::vector<std::vector<std::uint8_t>> Feed(const std::uint8_t* bytes, std::size_t size,
                                                std::int64_t now_ms);

    /** 与指针重载相同，方便调用方直接传入读缓存 vector。 */
    std::vector<std::vector<std::uint8_t>> Feed(const std::vector<std::uint8_t>& bytes,
                                                std::int64_t now_ms);

    /** 新设备/新连接调用：清空残帧、序号状态和全部统计；不允许与 Feed 并发。 */
    void Reset();

    /** 身份或转发代次改变时清除残帧与序号窗口，累计统计保持不变。 */
    void ResetStream();

    /** 以下计数在解析器生命周期内累计，Reset 清零，仅所属线程读取。 */
    std::uint64_t AcceptedCount() const { return accepted_; }
    std::uint64_t ErrorCount() const { return errors_; }
    std::uint64_t DiscardedSequenceCount() const { return discarded_sequence_; }

    /** 因重新同步、坏帧、过期残帧或序号窗口丢弃的字节数（诊断用）。 */
    std::uint64_t DroppedBytes() const { return dropped_bytes_; }

   private:
    std::vector<std::uint8_t> buffer_;  ///< 最多一帧（69 字节），不持有外部输入视图。
    std::int64_t partial_since_ms_ = 0;  ///< 当前残帧第一个字节的接收时刻。
    std::int64_t last_frame_ms_ = -1;    ///< 上一有效帧时刻；-1 表示尚未建立窗口。
    std::uint8_t last_seq_ = 0;          ///< 上一有效帧序号。
    std::uint64_t accepted_ = 0;
    std::uint64_t errors_ = 0;
    std::uint64_t discarded_sequence_ = 0;
    std::uint64_t dropped_bytes_ = 0;
};

}  // namespace pip
