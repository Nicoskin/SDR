#ifndef SDR_PHY_NULL_PHY_H
#define SDR_PHY_NULL_PHY_H

#include "phy/iphy.h"

namespace sdr {

// Passthrough-PHY для отладки конвейера до реальных модемов.
// Кадрирование на уровне отсчётов: [преамбула][длина][полезные байты],
// каждый байт кодируется как один отсчёт (real = значение байта).
// Демодулятор накапливает поток между вызовами (как настоящий PHY), находит
// преамбулы и отдаёт полностью принятые кадры. Без потерь поверх LoopbackIO.
class NullPhy : public IPhy {
public:
    SampleVec modulate(const Bytes& frame) override;
    std::vector<Bytes> demodulate(const SampleVec& iq) override;
    const char* name() const override { return "null"; }

private:
    SampleVec rx_buffer_; // накопитель потока между вызовами
};

} // namespace sdr

#endif // SDR_PHY_NULL_PHY_H
