#ifndef SDR_LIB_OFDM_DEMOD_H
#define SDR_LIB_OFDM_DEMOD_H

#include <algorithm>
#include <complex>
#include <vector>

#include "ofdm/ofdm_mod.h"
#include "ofdm/ofdm_params.h"

namespace sdr {

class OFDM_demod {
public:
    explicit OFDM_demod(const OfdmParams& params, bool amplitude_pilots_high = true);

    std::vector<cd> demodulate(const std::vector<cd>& signal);

    std::vector<cd> convolve_fft(const std::vector<cd>& vec1, const std::vector<cd>& vec2);
    std::vector<double> correlation(const std::vector<cd>& y1, const std::vector<cd>& y2);

    double last_sinr_db = 0.0; // оценка SINR последнего демодулированного бурста

private:
    OfdmParams p;
    int CP_len;
    bool amplitude_pilots_high;

    std::vector<cd> demodulateSlot(const std::vector<cd>& signal, size_t n_slot,
                                   const std::vector<int>& indexs_pss, const OFDM_Data_S& data);
    std::vector<cd> divideByChannel(const std::vector<cd>& one_symb_freq, const std::vector<cd>& inter_H);
    void displayProgress(size_t n_slot, size_t total_slots);

    std::vector<int> find_ind_pss(const std::vector<double> corr, float threshold = 0.95);
    std::vector<int> find_ind_cp(const std::vector<double>& corr_cp);

    std::vector<cd> extract_slots(const std::vector<cd>& signal, const std::vector<int>& indices, int n_slot);
    std::vector<cd> extract_symb(const std::vector<cd>& signal, const std::vector<int>& indices, int n_symb);

    std::vector<double> corr_cp(const std::vector<cd>& slot_signal);
    std::vector<cd> interpolated_H(const std::vector<cd>& signal, int n_slot, int n_symb, const OFDM_Data_S& data);

    std::vector<int> find_ind_cp_normal(const std::vector<double>& corr_cp);
    std::vector<int> find_ind_cp_extended(const std::vector<double>& corr_cp);

    void sinr(const std::vector<cd>& signal, int first_ind_pss);
    double calculate_power(const std::vector<cd>& signal);
};

} // namespace sdr

#endif // SDR_LIB_OFDM_DEMOD_H
