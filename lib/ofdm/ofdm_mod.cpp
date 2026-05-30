#include "ofdm/ofdm_mod.h"
#include "dsp/fft.h"
#include "ofdm/sequence.h"

namespace sdr {

OFDM_mod::OFDM_mod(const OfdmParams& params, bool amplitude_pilots_high_)
    : p(params), amplitude_pilots_high(amplitude_pilots_high_), data(params, amplitude_pilots_high_) {
    if (p.cp_mode == 0) CP_len = static_cast<int>(p.n_fft / 12.8);
    else                CP_len = p.n_fft / 4;
}

// OFDM модуляция: матрица IQ-символов -> отсчёты для передачи.
std::vector<cd> OFDM_mod::modulate(const std::vector<std::vector<cd>>& input_matrix) {
    std::vector<cd> output;

    auto mapped_pss = mapPSS();
    mapped_pss.insert(mapped_pss.begin(), mapped_pss.end() - CP_len, mapped_pss.end());

    uint16_t n_slot = 0;
    for (const auto& input_symbols : input_matrix) {
        output.insert(output.end(), mapped_pss.begin(), mapped_pss.end());

        for (int k = 0; k < p.syms_per_slot; ++k) {
            std::vector<cd> ofdm_symbol(
                input_symbols.begin() + k * (data.N_active_subcarriers - 1) + k,
                input_symbols.begin() + (k + 1) * (data.N_active_subcarriers - 1) + 1 + k);

            ofdm_symbol = mapData(ofdm_symbol);
            ofdm_symbol = mapPilots(ofdm_symbol, n_slot, k);
            ofdm_symbol = fftshift(ofdm_symbol);

            auto time_domain_symbol = ifft(ofdm_symbol);
            std::vector<cd> cp = addCyclicPrefix(time_domain_symbol, k);
            output.insert(output.end(), cp.begin(), cp.end());
        }
        n_slot++;
    }

    for (auto& sample : output) sample *= std::pow(2, 14);
    return output;
}

std::vector<cd> OFDM_mod::addCyclicPrefix(const std::vector<cd>& time_domain_symbol, int /*k*/) {
    std::vector<cd> cp;
    if (p.cp_mode == 0) {
        cp.assign(time_domain_symbol.end() - static_cast<long>(CP_len * 0.9), time_domain_symbol.end());
    } else {
        cp.assign(time_domain_symbol.end() - CP_len, time_domain_symbol.end());
    }
    cp.insert(cp.end(), time_domain_symbol.begin(), time_domain_symbol.end());
    return cp;
}

void OFDM_Data_S::generateIndices(int PCI) {
    data_indices.clear();
    data_indices_noPilots.clear();
    data_indices_shifted.clear();
    pbch_indices.clear();
    pilot_indices.clear();
    pilot_indices_shifted.clear();

    int left_active = p.n_guard / 2 + 1;
    int middle_subcarrier = p.n_fft / 2;
    int total_active = (N_active_subcarriers + p.n_pilots + 1);
    int pilot_interval = total_active / (p.n_pilots - 1);
    int shift = PCI;
    shift = shift % 6;

    for (int i = 0; i < total_active; ++i) {
        int current_subcarrier = left_active + i;
        if (current_subcarrier == middle_subcarrier) continue;

        data_indices_noPilots.push_back(current_subcarrier);

        int shifted_position = (current_subcarrier + (shift % 3)) % 3;
        if ((current_subcarrier < middle_subcarrier) && (shifted_position != 0)) {
            pbch_indices.push_back(current_subcarrier);
        } else if ((current_subcarrier > middle_subcarrier) && (shifted_position != 1)) {
            pbch_indices.push_back(current_subcarrier);
        }

        if ((i > (total_active - 1) / 2) &&
            (i % pilot_interval == (shift + 1) % 6) &&
            static_cast<int>(pilot_indices.size()) < p.n_pilots) {
            pilot_indices.push_back(current_subcarrier);
        } else if ((i < (total_active - 1) / 2) &&
                   (i % pilot_interval == shift) &&
                   static_cast<int>(pilot_indices.size()) < p.n_pilots) {
            pilot_indices.push_back(current_subcarrier);
        } else {
            data_indices.push_back(current_subcarrier);
        }
    }

    for (int i = 0; i < total_active; ++i) {
        int current_subcarrier = left_active + i;
        if (current_subcarrier == middle_subcarrier) continue;

        if ((i > (total_active - 1) / 2) &&
            (i % pilot_interval == (shift + 1 + 3) % 6) &&
            static_cast<int>(pilot_indices_shifted.size()) < p.n_pilots) {
            pilot_indices_shifted.push_back(current_subcarrier);
        } else if ((i < (total_active - 1) / 2) &&
                   (i % pilot_interval == (shift + 3) % 6) &&
                   static_cast<int>(pilot_indices_shifted.size()) < p.n_pilots) {
            pilot_indices_shifted.push_back(current_subcarrier);
        } else {
            data_indices_shifted.push_back(current_subcarrier);
        }
    }
}

std::vector<cd> OFDM_mod::mapPilots(std::vector<cd>& input, uint16_t num_slot, uint16_t num_symbol) {
    std::vector<cd> pilots_val = data.refs[num_slot % 20][num_symbol];
    uint16_t k = 0;
    for (int pilot_index : data.pilot_indices) {
        input[pilot_index] = pilots_val[k];
        k++;
    }
    return input;
}

std::vector<cd> OFDM_mod::mapData(const std::vector<cd>& input) {
    std::vector<cd> subcarriers(p.n_fft, 0);
    int data_index = 0;
    for (int data_pos : data.data_indices) {
        subcarriers[data_pos] = input[data_index++];
    }
    return subcarriers;
}

std::vector<cd> OFDM_mod::mapPSS(int u) {
    if (u < 0) u = p.cell_id % 3;
    std::vector<cd> subcarriers(p.n_fft, 0);
    std::vector<cd> pss;
    if (u == 0)      pss = ZadoffChu(25);
    else if (u == 1) pss = ZadoffChu(29);
    else if (u == 2) pss = ZadoffChu(34);

    int left_active = (p.n_fft / 2) - 31;
    uint8_t k = 0;
    for (int i = 0; i < 63; ++i) {
        if (i == 31) subcarriers[left_active + i] = 0;
        else         subcarriers[left_active + i] = pss[k++];
    }

    subcarriers = fftshift(subcarriers);
    subcarriers = ifft(subcarriers);
    return subcarriers;
}

std::vector<cd> OFDM_mod::mapSSS(int N_ID_cell, int subframe) {
    std::vector<cd> subcarriers(p.n_fft, 0);
    auto sss = generate_sss(N_ID_cell, subframe);
    return sss;
}

} // namespace sdr
