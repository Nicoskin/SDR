#ifndef SDR_CORE_TYPES_H
#define SDR_CORE_TYPES_H

#include <complex>
#include <vector>
#include <cstdint>

namespace sdr {

// Тип одного комплексного отсчёта (IQ). float — компромисс скорость/память
// на границе радио. Внутренние DSP-модули (OFDM-порт) могут работать в double
// и конвертироваться на границе PHY.
using Sample    = std::complex<float>;
using SampleVec = std::vector<Sample>;

// Поток байт кадра (после MAC, до PHY).
using Bytes = std::vector<uint8_t>;

// Поток "мягких" бит/жёстких бит как 0/1 в одном байте (как в OFDM-репозитории).
using Bits = std::vector<uint8_t>;

} // namespace sdr

#endif // SDR_CORE_TYPES_H
