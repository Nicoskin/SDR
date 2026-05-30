#include "framing/slot_framer.h"

#include <cstddef>

namespace sdr {

namespace {

uint32_t crc32(const std::vector<uint8_t>& bytes) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint8_t b : bytes) {
        crc ^= b;
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1) + 1));
    }
    return ~crc;
}

void pushByteBits(std::vector<uint8_t>& bits, uint8_t byte) {
    for (int i = 7; i >= 0; --i) bits.push_back((byte >> i) & 1);
}

void pushU32Bits(std::vector<uint8_t>& bits, uint32_t v) {
    for (int b = 3; b >= 0; --b) pushByteBits(bits, static_cast<uint8_t>((v >> (8 * b)) & 0xFF));
}

uint8_t bitsToByte(const std::vector<uint8_t>& bits, size_t off) {
    uint8_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 1) | (bits[off + i] & 1);
    return v;
}

uint32_t bitsToU32(const std::vector<uint8_t>& bits, size_t off) {
    uint32_t v = 0;
    for (int i = 0; i < 32; ++i) v = (v << 1) | (bits[off + i] & 1u);
    return v;
}

// Симметричный LFSR-скремблер (как в исходном Segmenter::scramble).
void scrambleInPlace(std::vector<uint8_t>& bits) {
    uint16_t lfsr = 0xACE1;
    for (auto& bit : bits) {
        uint8_t lsb = lfsr & 1;
        lfsr = (lfsr >> 1) | (lsb << 15);
        lfsr ^= (-static_cast<int>(lsb)) & 0xB400u;
        bit ^= lsb;
    }
}

} // namespace

std::vector<std::vector<uint8_t>> SlotFramer::frame(const std::vector<uint8_t>& payload) const {
    std::vector<uint8_t> bits;
    pushU32Bits(bits, static_cast<uint32_t>(payload.size())); // длина payload в байтах
    for (uint8_t byte : payload) pushByteBits(bits, byte);
    pushU32Bits(bits, crc32(payload));

    scrambleInPlace(bits);

    // Дополняем до кратного bits_per_slot нулями и режем на слоты.
    int bps = bits_per_slot_;
    while (static_cast<int>(bits.size()) % bps != 0) bits.push_back(0);

    std::vector<std::vector<uint8_t>> slots;
    for (size_t i = 0; i < bits.size(); i += bps)
        slots.emplace_back(bits.begin() + i, bits.begin() + i + bps);
    return slots;
}

std::vector<uint8_t> SlotFramer::deframe(const std::vector<std::vector<uint8_t>>& slots,
                                         bool& ok) const {
    ok = false;
    std::vector<uint8_t> bits;
    for (const auto& s : slots) bits.insert(bits.end(), s.begin(), s.end());

    scrambleInPlace(bits); // симметричен -> дескремблирование

    if (bits.size() < 64) return {}; // минимум len32 + crc32
    uint32_t len = bitsToU32(bits, 0);

    size_t need_bits = 32 + static_cast<size_t>(len) * 8 + 32;
    if (len > 100000 || need_bits > bits.size()) return {}; // защита от мусора

    std::vector<uint8_t> payload(len);
    for (uint32_t i = 0; i < len; ++i)
        payload[i] = bitsToByte(bits, 32 + static_cast<size_t>(i) * 8);

    uint32_t rx_crc = bitsToU32(bits, 32 + static_cast<size_t>(len) * 8);
    if (rx_crc != crc32(payload)) return {};

    ok = true;
    return payload;
}

} // namespace sdr
