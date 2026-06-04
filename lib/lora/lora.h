#ifndef SDR_LIB_LORA_H
#define SDR_LIB_LORA_H

#include "core/types.h"

#include <complex>
#include <cstdint>
#include <vector>

namespace sdr {

// Параметры LoRa-подобного CSS-модема. Структурно похож на LoRa (преамбула из
// up-chirp'ов, SFD из down-chirp'ов, символы = циклически сдвинутые чирпы по SF
// бит), но БЕЗ запатентованной цепочки Semtech (whitening/interleaving/Hamming/
// Gray) и со своим sync word — поэтому несовместим с оригиналом (как и требуется),
// но добавить эти блоки для совместимости можно поверх.
struct LoraParams {
    int      sf            = 7;        // spreading factor 7..12 -> N=2^SF чипов/символ
    double   bw_hz         = 125000;   // полоса чирпа
    double   sample_rate_hz = 1000000; // частота дискретизации
    uint16_t sync_word     = 0x12;     // наш sync word (Semtech = 0x34)
    int      preamble_len  = 8;        // up-chirp'ов в преамбуле
};

class LoraModem {
public:
    explicit LoraModem(const LoraParams& p);

    // Кадр (байты) -> сигнал CSS (преамбула+SFD+данные, с нулевым запасом).
    SampleVec modulate(const Bytes& frame);

    // Накапливает поток между вызовами, детектирует и декодирует кадры.
    std::vector<Bytes> demodulate(const SampleVec& iq);

    int N() const { return n_; }
    int sps() const { return sps_; }

private:
    using cd = std::complex<double>;

    LoraParams p_;
    int n_;     // 2^SF
    int osr_;   // sample_rate/bw, округлено к степени двойки
    int sps_;   // n_*osr_ — отсчётов на символ
    std::vector<cd> up_, down_; // базовые чирпы (sps_)

    SampleVec rx_buffer_;
    double    buf_max_ = 0.0;        // инкрементальный максимум энергии буфера

    // Потоковый автомат демодуляции (без пере-сканирования каждый блок).
    bool      synced_ = false;
    long      sync_start_ = 0;       // начало бурста в rx_buffer_
    int       sync_b_ = 0;           // смещение преамбулы (коррекция тайминга)
    size_t    sync_decoded_ = 0;     // сколько символов уже декодировано
    size_t    sync_total_ = ~(size_t)0; // всего символов (после чтения длины)
    std::vector<uint8_t> sync_bits_; // накопленные биты

    // value -> сигнал символа (up-chirp, циклически сдвинутый на value*osr_).
    void appendSymbol(SampleVec& out, int value, double scale) const;
    // Демод одного окна (sps_) -> номер бина пика (0..N-1) и его магнитуда.
    int demodSymbol(const cd* win, double& peak_mag) const;
};

} // namespace sdr

#endif // SDR_LIB_LORA_H
