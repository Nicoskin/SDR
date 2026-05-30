#include "ofdm/sequence.h"

#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace sdr {

void gen_pilots_siq(std::vector<std::vector<std::vector<cd>>>& refs,
                    int n_fft, int n_guard, int cp_mode,
                    int N_cell, bool amp_pilots_high) {
    size_t num_slots = 20;
    size_t num_symbols = 7;
    uint16_t N_rb_max = 110;
    uint16_t N_rb = ((n_fft - n_guard - 1) / 12);
    (void)N_rb; // используется ниже

    std::vector<std::vector<std::vector<int32_t>>> c(
        num_slots, std::vector<std::vector<int32_t>>(num_symbols,
                                                     std::vector<int32_t>(N_rb_max * 2 * 2, 0)));

    uint16_t N_cp = !cp_mode; // 1 — обычный CP, 0 — расширенный

    for (size_t ns = 0; ns < num_slots; ns++) {
        for (size_t l = 0; l < num_symbols; l++) {
            int c_init = 1024 * (7 * (ns + 1) + l + 1) * (2 * N_cell + 1) + 2 * N_cell + N_cp;

            int N_c = 1600;
            int Mpn = 2 * 2 * N_rb_max;

            std::vector<int8_t> x_1(N_c + Mpn + 31, 0);
            x_1[0] = 1;
            for (int n = 0; n < N_c + Mpn; n++) {
                x_1[n + 31] = (x_1[n + 3] + x_1[n]) % 2;
            }

            std::vector<int8_t> x_2(N_c + Mpn + 31, 0);
            for (int i = 0; i < 30; ++i) {
                x_2[i] = (c_init >> i) & 1;
            }
            for (int n = 0; n < N_c + Mpn; n++) {
                x_2[n + 31] = (x_2[n + 3] + x_2[n + 2] + x_2[n + 1] + x_2[n]) % 2;
            }

            for (size_t i = 0; i < static_cast<size_t>(N_rb_max) * 2 * 2; i++) {
                c[ns][l][i] = (x_1[i + N_c] + x_2[i + N_c]) % 2;
            }
        }
    }

    double multiplier = (1 / std::sqrt(2.0));
    if (amp_pilots_high) multiplier = 1;

    int mp;
    for (size_t ns = 0; ns < num_slots; ns++) {
        for (size_t l = 0; l < num_symbols; l++) {
            for (size_t m = 0; m < static_cast<size_t>(N_rb) * 2; m++) {
                mp = static_cast<int>(m) + N_rb_max - N_rb;
                refs[ns][l][m] = {
                    multiplier * (1 - 2 * c[ns][l][2 * mp + 0]),
                    multiplier * (1 - 2 * c[ns][l][2 * mp + 1])};
            }
        }
    }
}

std::vector<cd> ZadoffChu(int u) {
    std::vector<cd> zc_sequence;
    std::complex<double> j(0, 1);
    double epsilon = 0.001;
    int N = 63;

    for (int n = 0; n <= 30; n++) {
        cd zc_value = std::exp(-j * M_PI * cd(u) * cd(n) * cd(n + 1) / cd(N));
        if (std::abs(std::imag(zc_value)) < epsilon) zc_value = cd(std::real(zc_value), 0.0);
        zc_sequence.push_back(zc_value);
    }
    for (int n = 31; n <= 61; n++) {
        cd zc_value = std::exp(-j * M_PI * cd(u) * cd(n + 1) * cd(n + 2) / cd(N));
        if (std::abs(std::imag(zc_value)) < epsilon) zc_value = cd(std::real(zc_value), 0.0);
        zc_sequence.push_back(zc_value);
    }
    return zc_sequence;
}

std::vector<cd> generate_sss(int N_ID_cell, int subframe, bool add_zero_middle) {
    if (subframe != 0 && subframe != 5) {
        throw std::invalid_argument("Subframe must be 0 or 5");
    }
    int N_ID_1 = (N_ID_cell - (N_ID_cell % 3)) / 3;
    int N_ID_2 = N_ID_cell % 3;

    int q_prime = N_ID_1 / 30;
    int q = (N_ID_1 + q_prime * (q_prime + 1) / 2) / 30;
    int m_prime = N_ID_1 + q * (q + 1) / 2;
    int m0 = m_prime % 31;
    int m1 = (m0 + (m_prime / 31) + 1) % 31;

    std::vector<int8_t> x_s(31, 0);
    x_s[4] = 1;
    for (int i = 0; i <= 25; ++i) x_s[i + 5] = (x_s[i + 2] + x_s[i]) % 2;

    std::vector<int8_t> x_c(31, 0);
    x_c[4] = 1;
    for (int i = 0; i <= 25; ++i) x_c[i + 5] = (x_c[i + 3] + x_c[i]) % 2;

    std::vector<int8_t> x_z(31, 0);
    x_z[4] = 1;
    for (int i = 0; i <= 25; ++i) x_z[i + 5] = (x_z[i + 4] + x_z[i + 2] + x_z[i + 1] + x_z[i]) % 2;

    std::vector<int8_t> s_tilda(31, 0), c_tilda(31, 0), z_tilda(31, 0);
    for (int i = 0; i < 31; ++i) {
        s_tilda[i] = 1 - 2 * x_s[i];
        c_tilda[i] = 1 - 2 * x_c[i];
        z_tilda[i] = 1 - 2 * x_z[i];
    }

    std::vector<int8_t> s0_m0_n(31, 0), s1_m1_n(31, 0);
    for (int n = 0; n < 31; ++n) {
        s0_m0_n[n] = s_tilda[(n + m0) % 31];
        s1_m1_n[n] = s_tilda[(n + m1) % 31];
    }
    std::vector<int8_t> c0_n(31, 0), c1_n(31, 0);
    for (int n = 0; n < 31; ++n) {
        c0_n[n] = c_tilda[(n + N_ID_2) % 31];
        c1_n[n] = c_tilda[(n + N_ID_2 + 3) % 31];
    }
    std::vector<int8_t> z1_m0_n(31, 0), z1_m1_n(31, 0);
    for (int n = 0; n < 31; ++n) {
        z1_m0_n[n] = z_tilda[(n + (m0 % 8)) % 31];
        z1_m1_n[n] = z_tilda[(n + (m1 % 8)) % 31];
    }

    std::vector<int8_t> d_2n_sub0(62, 0), d_2n_sub5(62, 0);
    for (int n = 0; n < 31; ++n) {
        d_2n_sub0[2 * n] = s0_m0_n[n] * c0_n[n];
        d_2n_sub0[2 * n + 1] = s1_m1_n[n] * c1_n[n] * z1_m0_n[n];
        d_2n_sub5[2 * n] = s1_m1_n[n] * c0_n[n];
        d_2n_sub5[2 * n + 1] = s0_m0_n[n] * c1_n[n] * z1_m1_n[n];
    }

    std::vector<cd> result;
    const auto& d = (subframe == 0) ? d_2n_sub0 : d_2n_sub5;
    for (int8_t val : d) result.emplace_back(static_cast<double>(val), 0);

    if (add_zero_middle) result.insert(result.begin() + result.size() / 2, cd(0, 0));
    return result;
}

} // namespace sdr
