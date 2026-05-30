#ifndef SDR_LIB_OFDM_MOD_H
#define SDR_LIB_OFDM_MOD_H

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

#include "ofdm/ofdm_params.h"
#include "ofdm/sequence.h"

namespace sdr {

// Индексы поднесущих и опорные сигналы (пилоты). Параметры из OfdmParams.
struct OFDM_Data_S {
    OfdmParams p;

    std::vector<int> data_indices;
    std::vector<int> data_indices_noPilots;
    std::vector<int> data_indices_shifted;
    std::vector<int> pbch_indices;

    std::vector<int> pilot_indices;
    std::vector<int> pilot_indices_shifted;

    std::vector<std::vector<std::vector<cd>>> refs;
    int N_rb = 0;
    int N_active_subcarriers = 0;

    explicit OFDM_Data_S(const OfdmParams& params, bool amp_pilots_high = false) : p(params) {
        N_rb = (p.n_fft - p.n_guard - 1) / 12;
        N_active_subcarriers = p.n_fft - p.n_guard - p.n_pilots - 1;
        refs.resize(20, std::vector<std::vector<cd>>(7, std::vector<cd>(N_rb * 2, cd(0, 0))));
        generateIndices(p.cell_id);
        gen_pilots_siq(refs, p.n_fft, p.n_guard, p.cp_mode, p.cell_id, amp_pilots_high);
    }

private:
    void generateIndices(int PCI);
};

class OFDM_mod {
public:
    explicit OFDM_mod(const OfdmParams& params, bool amplitude_pilots_high = true);

    std::vector<cd> modulate(const std::vector<std::vector<cd>>& input_matrix);
    std::vector<cd> mapPSS(int u = -1);  // u<0 -> cell_id % 3
    std::vector<cd> mapSSS(int N_ID_cell, int subframe);

    const OFDM_Data_S& getData() const { return data; }

private:
    OfdmParams p;
    int CP_len;
    bool amplitude_pilots_high;
    OFDM_Data_S data;

    std::vector<cd> mapData(const std::vector<cd>& input);
    std::vector<cd> mapPilots(std::vector<cd>& input, uint16_t num_slot, uint16_t num_symbol);
    std::vector<cd> addCyclicPrefix(const std::vector<cd>& time_domain_symbol, int k);
};

} // namespace sdr

#endif // SDR_LIB_OFDM_MOD_H
