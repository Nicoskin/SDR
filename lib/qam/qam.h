#ifndef SDR_LIB_QAM_H
#define SDR_LIB_QAM_H

#include <complex>
#include <cstdint>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace sdr {

using cd = std::complex<double>;

enum ModulationType { BPSK, QPSK, QAM16, QAM64, None };

// Бит на символ -> тип модуляции (замена IQ_MODULATION).
inline ModulationType modTypeFromBits(int iq_bits) {
    switch (iq_bits) {
        case 1: return BPSK;
        case 2: return QPSK;
        case 4: return QAM16;
        case 6: return QAM64;
        default: return QPSK;
    }
}

class QAM_mod {
public:
    // Модуляция битовой матрицы (строка = слот) в матрицу IQ-символов.
    std::vector<std::vector<cd>> modulate(const std::vector<std::vector<uint8_t>>& bits,
                                          ModulationType modulationType);

private:
    std::vector<cd> symbols;
    void setSymbols(const std::vector<cd>& symbolMap, const std::vector<int>& bits,
                    size_t symbolSize, double normalizationFactor);
    static const std::unordered_map<ModulationType, std::tuple<std::vector<cd>, size_t, double>> modulationData;
};

class QAM_demod {
public:
    // iq_bits: 1 BPSK, 2 QPSK, 4 QAM16, 6 QAM64.
    explicit QAM_demod(int iq_bits);

    std::vector<uint8_t> demodulate(const std::vector<cd>& receivedSignal);
    std::vector<std::vector<double>> softDecision(const std::vector<cd>& receivedSignal);

private:
    int iq_bits_;
    std::vector<cd> constellation;
    void generateConstellation(int modulation);
    std::vector<double> calculat_softDecision(const cd& point);
};

} // namespace sdr

#endif // SDR_LIB_QAM_H
