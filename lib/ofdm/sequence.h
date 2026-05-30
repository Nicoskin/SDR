#ifndef SDR_LIB_OFDM_SEQUENCE_H
#define SDR_LIB_OFDM_SEQUENCE_H

#include <complex>
#include <vector>

namespace sdr {

using cd = std::complex<double>;

// Генерация опорных сигналов (пилотов) LTE. n_fft/n_guard/cp_mode заменяют
// прежние макросы N_FFT/G_SUBCAR/CP_LEN.
void gen_pilots_siq(std::vector<std::vector<std::vector<cd>>>& refs,
                    int n_fft, int n_guard, int cp_mode,
                    int N_cell = 0, bool amp_pilots_high = true);

std::vector<cd> ZadoffChu(int u = 25);
std::vector<cd> generate_sss(int N_ID_cell, int subframe = 0, bool add_zero_middle = false);

} // namespace sdr

#endif // SDR_LIB_OFDM_SEQUENCE_H
