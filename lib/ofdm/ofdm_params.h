#ifndef SDR_LIB_OFDM_PARAMS_H
#define SDR_LIB_OFDM_PARAMS_H

#include <complex>

namespace sdr {

using cd = std::complex<double>;

// Параметры OFDM-модема (замена config.h #define). Передаются в конструкторы
// OFDM_mod/OFDM_demod/OFDM_Data_S, чтобы алгоритм был runtime-настраиваемым.
struct OfdmParams {
    int n_fft         = 128;  // N_FFT
    int n_guard       = 55;   // G_SUBCAR (защитные поднесущие)
    int n_pilots      = 12;   // N_PILOTS
    int cp_mode       = 0;    // CP_LEN: 0 = обычный, 1 = расширенный
    int syms_per_slot = 6;    // OFDM_SYM_IN_SLOT
    int cell_id       = 0;    // N_CELL_ID
    int iq_bits       = 2;    // IQ_MODULATION (1 BPSK, 2 QPSK, 4 QAM16, 6 QAM64)

    // Производные величины (как в OFDM_Data_S).
    int n_active() const { return n_fft - n_guard - n_pilots - 1; }
    int n_rb()     const { return (n_fft - n_guard - 1) / 12; }

    // Число QAM-символов и бит данных, помещающихся в один слот.
    int symbols_per_slot() const { return syms_per_slot * n_active(); }
    int bits_per_slot()    const { return symbols_per_slot() * iq_bits; }
};

} // namespace sdr

#endif // SDR_LIB_OFDM_PARAMS_H
