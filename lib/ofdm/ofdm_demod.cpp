#include "ofdm/ofdm_demod.h"
#include "dsp/fft.h"
#include "ofdm/ofdm_mod.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

#ifdef _OPENMP
#include <omp.h>
#endif

namespace sdr {

OFDM_demod::OFDM_demod(const OfdmParams& params, bool amplitude_pilots_high_)
    : p(params), amplitude_pilots_high(amplitude_pilots_high_) {
    if (p.cp_mode == 0) CP_len = static_cast<int>(p.n_fft / 12.8 * 0.9);
    else                CP_len = p.n_fft / 4;
}

std::vector<cd> OFDM_demod::demodulate(const std::vector<cd>& signal) {
    std::vector<cd> demod_signal;
    OFDM_mod ofdm_mod(p, amplitude_pilots_high);
    const OFDM_Data_S data = OFDM_Data_S(p, amplitude_pilots_high);
    auto pss = ofdm_mod.mapPSS();
    auto corr_pss = correlation(signal, pss);
    auto indexs_pss = find_ind_pss(corr_pss, 0.87f);
    if (indexs_pss.empty()) return demod_signal;
    sinr(signal, indexs_pss[0]);

    // Оставляем только слоты, полностью помещающиеся в сигнале (иначе
    // extract_slots вышел бы за границы — внутри OpenMP это фатально).
    int CPs_len;
    if (p.cp_mode == 0)
        CPs_len = static_cast<int>(p.n_fft / 12.8 + (p.n_fft / 12.8 * 0.9) * (p.syms_per_slot - 1));
    else
        CPs_len = p.n_fft / 4 * p.syms_per_slot;
    int need = p.n_fft * (p.syms_per_slot + 1) + CPs_len;
    {
        std::vector<int> fit;
        for (int idx : indexs_pss)
            if (idx >= 0 && idx + need <= static_cast<int>(signal.size())) fit.push_back(idx);
        indexs_pss = std::move(fit);
    }
    if (indexs_pss.empty()) return demod_signal;

    std::vector<std::vector<cd>> demod_slot_results(indexs_pss.size());

    #pragma omp parallel for
    for (size_t n_slot = 0; n_slot < indexs_pss.size(); ++n_slot) {
        demod_slot_results[n_slot] = demodulateSlot(signal, n_slot, indexs_pss, data);
        if (indexs_pss.size() >= 50) displayProgress(n_slot, indexs_pss.size());
    }

    for (const auto& slot_result : demod_slot_results) {
        demod_signal.insert(demod_signal.end(), slot_result.begin(), slot_result.end());
    }
    if (indexs_pss.size() >= 50) std::cout << std::endl;

    return demod_signal;
}

std::vector<cd> OFDM_demod::demodulateSlot(const std::vector<cd>& signal, size_t n_slot,
                                           const std::vector<int>& indexs_pss, const OFDM_Data_S& data) {
    auto one_slot = extract_slots(signal, indexs_pss, static_cast<int>(n_slot));
    if (static_cast<int>(one_slot.size()) < p.n_fft + CP_len) return {};
    auto corr_cp_arr = corr_cp(one_slot);
    auto indexs_cp = find_ind_cp(corr_cp_arr);
    std::vector<cd> demod_slot;
    auto data_indices = data.data_indices;

    #pragma omp parallel for
    for (size_t n_symb = 0; n_symb < static_cast<size_t>(p.syms_per_slot); ++n_symb) {
        auto one_symb = extract_symb(one_slot, indexs_cp, static_cast<int>(n_symb));
        auto one_symb_freq = fft(one_symb);
        one_symb_freq = fftshift(one_symb_freq);
        auto inter_H = interpolated_H(one_symb_freq, static_cast<int>(n_slot), static_cast<int>(n_symb), data);

        one_symb_freq = divideByChannel(one_symb_freq, inter_H);
        #pragma omp critical
        {
            for (auto ind : data_indices) demod_slot.push_back(one_symb_freq[ind]);
        }
    }
    return demod_slot;
}

std::vector<cd> OFDM_demod::divideByChannel(const std::vector<cd>& one_symb_freq, const std::vector<cd>& inter_H) {
    std::vector<cd> result = one_symb_freq;
    for (int k_s = 0; k_s < p.n_fft; ++k_s) {
        result[k_s] = one_symb_freq[k_s] / inter_H[k_s];
    }
    return result;
}

void OFDM_demod::displayProgress(size_t n_slot, size_t total_slots) {
    #pragma omp critical
    {
#ifdef _OPENMP
        if (omp_get_thread_num() == 0) {
            int progress = static_cast<int>(100.0 * (n_slot + 1) / total_slots * omp_get_num_threads());
#else
        {
            int progress = static_cast<int>(100.0 * (n_slot + 1) / total_slots);
#endif
            if (progress > 100) progress = 100;
            std::cout << "\r[" << progress << "%]";
            std::cout.flush();
        }
    }
}

std::vector<cd> OFDM_demod::convolve_fft(const std::vector<cd>& vec1, const std::vector<cd>& vec2) {
    int n1 = static_cast<int>(vec1.size());
    int n2 = static_cast<int>(vec2.size());
    int n = nearest_power_of_two(n1 + n2 - 1);

    std::vector<cd> padded_vec1(n, 0);
    std::vector<cd> padded_vec2(n, 0);
    std::copy(vec1.begin(), vec1.end(), padded_vec1.begin());
    std::copy(vec2.rbegin(), vec2.rend(), padded_vec2.begin());
    for (int i = 0; i < n2; ++i) padded_vec2[i] = std::conj(padded_vec2[i]);

    auto fft_vec1 = fft(padded_vec1);
    auto fft_vec2 = fft(padded_vec2);
    std::vector<cd> fft_product(n);
    for (int i = 0; i < n; ++i) fft_product[i] = fft_vec1[i] * fft_vec2[i];

    return ifft(fft_product);
}

std::vector<double> OFDM_demod::correlation(const std::vector<cd>& y1, const std::vector<cd>& y2) {
    size_t len1 = y1.size();
    size_t len2 = y2.size();
    size_t maxShift = len1 - len2 + 1;
    std::vector<double> result(maxShift, 0.0);

    double normY2 = 0.0;
    for (const auto& v : y2) normY2 += std::norm(v);
    normY2 = std::sqrt(normY2);

    #pragma omp parallel for
    for (size_t shift = 0; shift < maxShift; ++shift) {
        std::complex<double> sum(0.0, 0.0);
        double normY1 = 0.0;
        for (size_t i = 0; i < len2; ++i) {
            sum += y1[i + shift] * std::conj(y2[i]);
            normY1 += std::norm(y1[i + shift]);
        }
        double normFactor = std::sqrt(normY1) * normY2;
        result[shift] = std::abs(sum) / normFactor;
    }
    return result;
}

std::vector<int> OFDM_demod::find_ind_pss(const std::vector<double> corr, float threshold) {
    std::vector<int> indexs;
    for (int i = 0; i < static_cast<int>(corr.size()); ++i) {
        if (corr[i] > threshold) indexs.push_back(i);
    }
    return indexs;
}

std::vector<cd> OFDM_demod::extract_slots(const std::vector<cd>& signal, const std::vector<int>& indices, int n_slot) {
    // Не бросаем исключений (вызывается внутри OpenMP): при выходе за границы
    // возвращаем пустой вектор — вызывающий пропустит слот.
    if (n_slot >= static_cast<int>(indices.size())) return {};

    int CPs_len;
    if (p.cp_mode == 0)
        CPs_len = static_cast<int>(p.n_fft / 12.8 + (p.n_fft / 12.8 * 0.9) * (p.syms_per_slot - 1));
    else
        CPs_len = p.n_fft / 4 * p.syms_per_slot;

    int start_index = indices[n_slot] + p.n_fft;
    int end_index = start_index + p.n_fft * p.syms_per_slot + CPs_len;

    if (start_index < 0 || end_index > static_cast<int>(signal.size())) return {};
    return std::vector<cd>(signal.begin() + start_index, signal.begin() + end_index);
}

std::vector<cd> OFDM_demod::extract_symb(const std::vector<cd>& signal, const std::vector<int>& indices, int n_symb) {
    // Всегда возвращаем n_fft отсчётов (недостающие — нули), без исключений.
    std::vector<cd> result(p.n_fft, cd(0, 0));
    if (n_symb >= static_cast<int>(indices.size())) return result;

    int start_index = indices[n_symb] + CP_len;
    for (int i = 0; i < p.n_fft; ++i) {
        int s = start_index + i;
        if (s >= 0 && s < static_cast<int>(signal.size())) result[i] = signal[s];
    }
    return result;
}

std::vector<double> OFDM_demod::corr_cp(const std::vector<cd>& slot_signal) {
    std::vector<double> corr(slot_signal.size(), 0.0);
    for (int i = 0; i <= static_cast<int>(slot_signal.size()) - p.n_fft - CP_len; ++i) {
        std::vector<cd> first_win(slot_signal.begin() + i, slot_signal.begin() + i + CP_len);
        std::vector<cd> second_win(slot_signal.begin() + i + p.n_fft, slot_signal.begin() + i + p.n_fft + CP_len);
        std::vector<double> correlat = correlation(first_win, second_win);
        double correlat_cp = 0.0;
        for (auto var : correlat) correlat_cp += var;
        corr[i] = correlat_cp;
    }
    return corr;
}

std::vector<int> OFDM_demod::find_ind_cp_normal(const std::vector<double>& corr_cp) {
    std::vector<int> indices;
    int first_end = (p.n_fft + CP_len) / 2;
    auto max_it_first = std::max_element(corr_cp.begin(), corr_cp.begin() + first_end);
    indices.push_back(static_cast<int>(std::distance(corr_cp.begin(), max_it_first)));

    for (int i = first_end; i < static_cast<int>(corr_cp.size()); i += p.n_fft + CP_len) {
        int end = std::min(i + p.n_fft + CP_len, static_cast<int>(corr_cp.size()));
        auto max_it = std::max_element(corr_cp.begin() + i, corr_cp.begin() + end);
        indices.push_back(static_cast<int>(std::distance(corr_cp.begin(), max_it)));
    }
    return indices;
}

std::vector<int> OFDM_demod::find_ind_cp_extended(const std::vector<double>& corr_cp) {
    std::vector<int> indices;
    int first_end = (p.n_fft + CP_len) / 2;
    auto max_it_first = std::max_element(corr_cp.begin(), corr_cp.begin() + first_end);
    indices.push_back(static_cast<int>(std::distance(corr_cp.begin(), max_it_first)));

    for (int i = first_end; i < static_cast<int>(corr_cp.size()) - p.n_fft - CP_len; i += p.n_fft + CP_len) {
        int end = std::min(i + p.n_fft + CP_len, static_cast<int>(corr_cp.size()));
        auto max_it = std::max_element(corr_cp.begin() + i, corr_cp.begin() + end);
        indices.push_back(static_cast<int>(std::distance(corr_cp.begin(), max_it)));
    }
    return indices;
}

std::vector<int> OFDM_demod::find_ind_cp(const std::vector<double>& corr_cp) {
    if (p.cp_mode == 0) return find_ind_cp_normal(corr_cp);
    return find_ind_cp_extended(corr_cp);
}

std::vector<cd> OFDM_demod::interpolated_H(const std::vector<cd>& signal, int n_slot, int n_symb, const OFDM_Data_S& data) {
    std::vector<cd> H_channel(p.n_pilots);
    std::vector<cd> interpolated_signal(p.n_fft);

    std::vector<int> pilots_ind = data.pilot_indices;
    auto pilot_val = data.refs[n_slot % 20][n_symb];

    int k = 0;
    for (int idx : pilots_ind) {
        H_channel[k++] = signal[idx] / pilot_val[k];
        interpolated_signal[idx] = H_channel[k - 1];
    }

    int end_range = p.n_fft - p.n_guard / 2;
    for (size_t i = 0; i < pilots_ind.size() - 1; ++i) {
        int start_idx = pilots_ind[i];
        int end_idx = std::min(pilots_ind[i + 1], end_range);
        cd start_val = interpolated_signal[start_idx];
        cd end_val = interpolated_signal[end_idx];
        for (int j = start_idx + 1; j < end_idx; ++j) {
            double alpha = static_cast<double>(j - start_idx) / (end_idx - start_idx);
            interpolated_signal[j] = start_val * (1.0 - alpha) + end_val * alpha;
        }
    }

    int last_pilot = pilots_ind.back();
    cd last_val = interpolated_signal[last_pilot];
    for (int j = last_pilot + 1; j < end_range; ++j) interpolated_signal[j] = last_val;

    return interpolated_signal;
}

double OFDM_demod::calculate_power(const std::vector<cd>& signal) {
    double power = 0.0;
    for (size_t i = 0; i < signal.size(); ++i) power += std::norm(signal[i]);
    return power / signal.size();
}

void OFDM_demod::sinr(const std::vector<cd>& signal, int first_ind_pss) {
    if (first_ind_pss - CP_len - p.n_fft < 0) return;
    std::vector<cd> sig(signal.begin() + first_ind_pss, signal.begin() + first_ind_pss + p.n_fft);
    std::vector<cd> noise(signal.begin() + first_ind_pss - CP_len - p.n_fft, signal.begin() + first_ind_pss - CP_len);

    double signal_power = calculate_power(sig);
    double noise_power = calculate_power(noise);
    double s = 10 * std::log10(signal_power / noise_power) + 1.5;
    last_sinr_db = s;
#ifdef SDR_OFDM_VERBOSE
    std::cout << "SINR: " << s << " dB" << std::endl;
#else
    (void)s;
#endif
}

} // namespace sdr
