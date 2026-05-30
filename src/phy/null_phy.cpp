#include "phy/null_phy.h"

#include <cmath>

namespace sdr {

namespace {
constexpr int   kPreambleLen   = 8;
constexpr float kPreambleValue = -1.0f;  // sentinel (байты дают real в [0,255])
constexpr int   kLenFieldBytes = 4;

bool isPreambleAt(const SampleVec& s, size_t i) {
    if (i + kPreambleLen > s.size()) return false;
    for (int k = 0; k < kPreambleLen; ++k) {
        if (std::abs(s[i + k].real() - kPreambleValue) > 0.25f) return false;
    }
    return true;
}
} // namespace

SampleVec NullPhy::modulate(const Bytes& frame) {
    SampleVec out;
    out.reserve(kPreambleLen + kLenFieldBytes + frame.size());

    for (int k = 0; k < kPreambleLen; ++k)
        out.emplace_back(kPreambleValue, 0.0f);

    uint32_t len = static_cast<uint32_t>(frame.size());
    for (int b = 0; b < kLenFieldBytes; ++b)
        out.emplace_back(static_cast<float>((len >> (8 * b)) & 0xFF), 0.0f);

    for (uint8_t byte : frame)
        out.emplace_back(static_cast<float>(byte), 0.0f);

    return out;
}

std::vector<Bytes> NullPhy::demodulate(const SampleVec& iq) {
    rx_buffer_.insert(rx_buffer_.end(), iq.begin(), iq.end());

    std::vector<Bytes> frames;
    size_t pos = 0;

    while (true) {
        // Ищем преамбулу начиная с pos.
        size_t p = pos;
        bool found = false;
        for (; p + kPreambleLen <= rx_buffer_.size(); ++p) {
            if (isPreambleAt(rx_buffer_, p)) { found = true; break; }
        }
        if (!found) {
            // преамбулы нет — отбрасываем всё, кроме хвоста (на случай разрыва)
            pos = rx_buffer_.size() >= kPreambleLen ? rx_buffer_.size() - (kPreambleLen - 1) : 0;
            break;
        }

        size_t header = p + kPreambleLen;
        if (header + kLenFieldBytes > rx_buffer_.size()) {
            pos = p; // ждём остаток заголовка
            break;
        }

        uint32_t len = 0;
        for (int b = 0; b < kLenFieldBytes; ++b) {
            uint8_t byte = static_cast<uint8_t>(std::lround(rx_buffer_[header + b].real()));
            len |= static_cast<uint32_t>(byte) << (8 * b);
        }

        size_t payload = header + kLenFieldBytes;
        if (payload + len > rx_buffer_.size()) {
            pos = p; // ждём остаток полезной нагрузки
            break;
        }

        Bytes frame;
        frame.reserve(len);
        for (uint32_t i = 0; i < len; ++i) {
            frame.push_back(static_cast<uint8_t>(std::lround(rx_buffer_[payload + i].real())));
        }
        frames.push_back(std::move(frame));

        pos = payload + len; // продолжаем после этого кадра
    }

    // Срезаем обработанную часть.
    if (pos > 0 && pos <= rx_buffer_.size())
        rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + pos);

    return frames;
}

} // namespace sdr
