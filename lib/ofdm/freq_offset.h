#ifndef SDR_LIB_OFDM_FREQ_OFFSET_H
#define SDR_LIB_OFDM_FREQ_OFFSET_H

#include <complex>
#include <vector>

namespace sdr {

// Оценка и компенсация частотного сдвига (CFO) по корреляции с PSS.
// m — масштаб (как в исходнике), fs — частота дискретизации.
void frequency_correlation(const std::vector<std::complex<double>>& pss,
                           const std::vector<std::complex<double>>& matrix_name,
                           double m,
                           std::vector<std::complex<double>>& data_offset,
                           int fs);

} // namespace sdr

#endif // SDR_LIB_OFDM_FREQ_OFFSET_H
