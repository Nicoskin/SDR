#ifndef SDR_LIB_SLOT_FRAMER_H
#define SDR_LIB_SLOT_FRAMER_H

#include <cstdint>
#include <vector>

namespace sdr {

// Чистое кадрирование под OFDM-слоты (замена багующего Segmenter).
// Кадр: [len32 | payload | crc32], скремблируется LFSR и режется на слоты
// ровно по bits_per_slot бит (последний слот добивается нулями).
// RX склеивает слоты, дескремблирует, читает длину, проверяет CRC.
class SlotFramer {
public:
    explicit SlotFramer(int bits_per_slot) : bits_per_slot_(bits_per_slot) {}

    // payload -> матрица бит (строка = слот, каждая длиной bits_per_slot, 0/1).
    std::vector<std::vector<uint8_t>> frame(const std::vector<uint8_t>& payload) const;

    // Склейка слотов -> payload. ok=false при ошибке CRC/длины.
    std::vector<uint8_t> deframe(const std::vector<std::vector<uint8_t>>& slots, bool& ok) const;

    int bits_per_slot() const { return bits_per_slot_; }

private:
    int bits_per_slot_;
};

} // namespace sdr

#endif // SDR_LIB_SLOT_FRAMER_H
