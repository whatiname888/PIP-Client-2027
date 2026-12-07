#include "serial/serial_frame.h"

#include <cstddef>

namespace pip {
namespace {

constexpr std::size_t kSequenceOffset = 3;
constexpr std::size_t kHeaderCrcOffset = 4;
constexpr std::size_t kCommandOffset = 5;
constexpr std::uint16_t kMaximumForwardSequenceStep = 127;

/** 小端读取 16 位；调用方保证 bytes 至少可读 2 字节。 */
std::uint16_t ReadLittleEndian16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8));
}

/** 小端追加 16 位。 */
void AppendLittleEndian16(std::vector<std::uint8_t>* bytes, std::uint16_t value) {
    bytes->push_back(static_cast<std::uint8_t>(value & 0xFFu));
    bytes->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

}  // namespace

std::uint8_t SerialFrame::Crc8(const std::uint8_t* data, std::size_t size) {
    // 与官方查表算法等价的反射逐位实现：init=0xff/poly=0x8c，无最终异或。
    // 逐字节、低位先出，因此不受主机字节序和结构体填充影响。
    std::uint8_t crc = 0xFF;
    if (data == nullptr) {
        return crc;
    }
    for (std::size_t index = 0; index < size; ++index) {
        crc = static_cast<std::uint8_t>(crc ^ data[index]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = static_cast<std::uint8_t>((crc >> 1) ^ ((crc & 1u) != 0u ? 0x8Cu : 0x00u));
        }
    }
    return crc;
}

std::uint16_t SerialFrame::Crc16(const std::uint8_t* data, std::size_t size) {
    // 与官方查表算法等价的反射逐位实现：init=0xffff/poly=0x8408，无最终异或。
    std::uint16_t crc = 0xFFFF;
    if (data == nullptr) {
        return crc;
    }
    for (std::size_t index = 0; index < size; ++index) {
        crc = static_cast<std::uint16_t>(crc ^ data[index]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = static_cast<std::uint16_t>((crc >> 1) ^ ((crc & 1u) != 0u ? 0x8408u : 0x0000u));
        }
    }
    return crc;
}

std::vector<std::uint8_t> SerialFrame::Build(const std::vector<std::uint8_t>& payload,
                                             std::uint8_t seq) {
    // 负载上限属于线上契约，超长直接拒绝，绝不截断后发送半个控制指令。
    if (payload.size() > kSerialMaxPayloadBytes) {
        return {};
    }

    std::vector<std::uint8_t> frame;
    frame.reserve(payload.size() + kSerialFrameOverheadBytes);
    frame.push_back(kSerialFrameSof);
    AppendLittleEndian16(&frame, static_cast<std::uint16_t>(payload.size()));
    frame.push_back(seq);
    // CRC8 只覆盖 SOF、长度和 seq 这前 4 字节，必须在追加命令字之前计算。
    frame.push_back(Crc8(frame.data(), 4));
    AppendLittleEndian16(&frame, kSerialCommandCustomControl);
    frame.insert(frame.end(), payload.begin(), payload.end());
    // CRC16 覆盖除末 2 字节以外的全部内容，此时帧尾尚未追加。
    AppendLittleEndian16(&frame, Crc16(frame.data(), frame.size()));
    return frame;
}

std::vector<std::vector<std::uint8_t>> SerialFrameParser::Feed(const std::uint8_t* bytes,
                                                               std::size_t size,
                                                               std::int64_t now_ms) {
    std::vector<std::vector<std::uint8_t>> frames;

    // 残帧不能长期滞留：超时后整体丢弃并等待新输入重新同步，避免把半帧拼到后续帧上。
    if (!buffer_.empty() && now_ms - partial_since_ms_ >= kSerialPartialTimeoutMs) {
        dropped_bytes_ += buffer_.size();
        buffer_.clear();
        ++errors_;
    }

    if (bytes == nullptr) {
        size = 0;
    }

    // 逐字节推进：无论调用方一次给多少数据，内部残帧缓存始终不超过一帧（69 字节）。
    for (std::size_t index = 0; index < size; ++index) {
        if (buffer_.empty()) {
            partial_since_ms_ = now_ms;
        }
        buffer_.push_back(bytes[index]);

        while (!buffer_.empty()) {
            if (buffer_[0] != kSerialFrameSof) {
                // 噪声字节不是错误计数单位，但属于被丢弃的输入，逐字节前移恢复同步。
                buffer_.erase(buffer_.begin());
                ++dropped_bytes_;
                continue;
            }
            if (buffer_.size() < kHeaderCrcOffset + 1) {
                break;  // 至少需要 SOF、长度、seq 和 CRC8 才能判定帧头。
            }

            const std::uint16_t length = ReadLittleEndian16(buffer_.data() + 1);
            if (length > kSerialMaxPayloadBytes ||
                SerialFrame::Crc8(buffer_.data(), kHeaderCrcOffset) !=
                    buffer_[kHeaderCrcOffset]) {
                // 长度或帧头 CRC 不可信时只丢 1 字节；负载中的 0xA5 仍可能成为新帧起点。
                buffer_.erase(buffer_.begin());
                ++errors_;
                ++dropped_bytes_;
                continue;
            }

            const std::size_t frame_size =
                static_cast<std::size_t>(length) + kSerialFrameOverheadBytes;
            if (buffer_.size() < frame_size) {
                break;  // 帧头可信，等待余下字节；超时由下一次 Feed 处理。
            }

            const std::uint16_t expected_crc =
                ReadLittleEndian16(buffer_.data() + frame_size - 2);
            if (SerialFrame::Crc16(buffer_.data(), frame_size - 2) != expected_crc) {
                buffer_.erase(buffer_.begin());
                ++errors_;
                ++dropped_bytes_;
                continue;
            }

            if (ReadLittleEndian16(buffer_.data() + kCommandOffset) !=
                kSerialCommandCustomControl) {
                // 校验正确的其他命令必须整帧跳过，不能把其负载当成嵌套的 0x0311 帧。
                buffer_.erase(buffer_.begin(),
                              buffer_.begin() + static_cast<std::ptrdiff_t>(frame_size));
                ++errors_;
                dropped_bytes_ += frame_size;
                continue;
            }

            const std::uint8_t seq = buffer_[kSequenceOffset];
            const auto delta = static_cast<std::uint8_t>(seq - last_seq_);
            // 有效帧间隔不足 100 ms 时只接受模 256 前向步长 1..127；重复和逆序丢弃。
            // 沉默达到 100 ms 后 last_frame_ms_ 的窗口失效，允许重新建立序号基线。
            if (last_frame_ms_ >= 0 && now_ms - last_frame_ms_ < kSerialSequenceWindowMs &&
                (delta == 0 || delta > kMaximumForwardSequenceStep)) {
                ++discarded_sequence_;
                dropped_bytes_ += frame_size;
            } else {
                const std::uint8_t* payload = buffer_.data() + kSerialFrameHeaderBytes;
                frames.emplace_back(payload, payload + length);
                last_seq_ = seq;
                last_frame_ms_ = now_ms;
                ++accepted_;
            }
            buffer_.erase(buffer_.begin(),
                          buffer_.begin() + static_cast<std::ptrdiff_t>(frame_size));
        }
    }

    return frames;
}

std::vector<std::vector<std::uint8_t>> SerialFrameParser::Feed(
    const std::vector<std::uint8_t>& bytes, std::int64_t now_ms) {
    return Feed(bytes.data(), bytes.size(), now_ms);
}

void SerialFrameParser::Reset() { *this = SerialFrameParser{}; }

void SerialFrameParser::ResetStream() {
    // 只丢弃流内状态；统计是诊断累计值，跨连接保留到下一次 Reset。
    buffer_.clear();
    last_frame_ms_ = -1;
}

}  // namespace pip
