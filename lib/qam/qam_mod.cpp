#include "qam/qam.h"
#include "qam/qam_maps.h"

#include <cmath>

namespace sdr {

const std::unordered_map<ModulationType, std::tuple<std::vector<cd>, size_t, double>>
    QAM_mod::modulationData = {
        {BPSK, {BPSK_MAP, 1, 1.0}},
        {QPSK, {QPSK_MAP, 2, 2.0}},
        {QAM16, {QAM16_MAP, 4, 10.0}},
        {QAM64, {QAM64_MAP, 6, 42.0}},
};

void QAM_mod::setSymbols(const std::vector<cd>& symbolMap, const std::vector<int>& bits,
                         size_t symbolSize, double normalizationFactor) {
    size_t numSymbols = bits.size() / symbolSize;
    symbols.resize(numSymbols);

    for (size_t i = 0; i < numSymbols; ++i) {
        int index = 0;
        for (size_t j = 0; j < symbolSize; ++j) {
            index = (index << 1) | bits[i * symbolSize + j];
        }
        symbols[i] = symbolMap[index] / std::sqrt(normalizationFactor);
    }
}

std::vector<std::vector<cd>> QAM_mod::modulate(const std::vector<std::vector<uint8_t>>& bits,
                                               ModulationType modulationType) {
    if (modulationData.find(modulationType) == modulationData.end()) {
        return {};
    }

    const auto& [symbolMap, symbolSize, normalizationFactor] = modulationData.at(modulationType);

    std::vector<std::vector<cd>> result;
    for (const auto& bitVec : bits) {
        std::vector<int> intBits(bitVec.begin(), bitVec.end());
        while (intBits.size() % symbolSize != 0) intBits.push_back(0);
        setSymbols(symbolMap, intBits, symbolSize, normalizationFactor);
        result.push_back(symbols);
    }
    return result;
}

} // namespace sdr
