#include "qam/qam.h"
#include "qam/qam_maps.h"

#include <cmath>

namespace sdr {

QAM_demod::QAM_demod(int iq_bits) : iq_bits_(iq_bits) {
    generateConstellation(iq_bits);
}

void QAM_demod::generateConstellation(int modulation) {
    switch (modulation) {
        case 1:
            constellation = BPSK_MAP;
            for (auto& point : constellation) point /= std::sqrt(1);
            break;
        case 2:
            constellation = QPSK_MAP;
            for (auto& point : constellation) point /= std::sqrt(2);
            break;
        case 4:
            constellation = QAM16_MAP;
            for (auto& point : constellation) point /= std::sqrt(10);
            break;
        case 6:
            constellation = QAM64_MAP;
            for (auto& point : constellation) point /= std::sqrt(42);
            break;
    }
}

std::vector<double> QAM_demod::calculat_softDecision(const cd& point) {
    std::vector<double> distances;
    for (const auto& symbol : constellation) {
        distances.push_back(std::pow(std::abs(point - symbol), 2));
    }
    return distances;
}

std::vector<std::vector<double>> QAM_demod::softDecision(const std::vector<cd>& receivedSignal) {
    std::vector<std::vector<double>> softDecisions;
    for (const auto& point : receivedSignal) {
        softDecisions.push_back(calculat_softDecision(point));
    }
    return softDecisions;
}

std::vector<uint8_t> QAM_demod::demodulate(const std::vector<cd>& receivedSignal) {
    std::vector<uint8_t> bits;
    int bitsPerSymbol = iq_bits_;

    auto softD = softDecision(receivedSignal);

    for (const auto& symbolDistances : softD) {
        double minDistance = symbolDistances[0];
        int index = 0;
        for (size_t i = 1; i < symbolDistances.size(); ++i) {
            if (symbolDistances[i] < minDistance) {
                minDistance = symbolDistances[i];
                index = static_cast<int>(i);
            }
        }
        for (int i = bitsPerSymbol - 1; i >= 0; --i) {
            bits.push_back((index >> i) & 1);
        }
    }
    return bits;
}

} // namespace sdr
