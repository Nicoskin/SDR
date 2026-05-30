#ifndef SDR_LIB_DSP_FFT_H
#define SDR_LIB_DSP_FFT_H

#include <complex>
#include <vector>

namespace sdr {

int nearest_power_of_two(int n);
std::vector<std::complex<double>> fft(const std::vector<std::complex<double>>& num);
std::vector<std::complex<double>> ifft(const std::vector<std::complex<double>>& num);
std::vector<std::complex<double>> fftshift(const std::vector<std::complex<double>>& num);

} // namespace sdr

#endif // SDR_LIB_DSP_FFT_H
