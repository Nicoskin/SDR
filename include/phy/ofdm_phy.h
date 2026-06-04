#ifndef SDR_PHY_OFDM_PHY_H
#define SDR_PHY_OFDM_PHY_H

#include "phy/iphy.h"

#include "ofdm/ofdm_params.h"
#include "framing/slot_framer.h"

#include <complex>
#include <memory>
#include <vector>

namespace sdr {

struct RuntimeConfig;
class OFDM_mod;
class OFDM_demod;
class QAM_mod;
class QAM_demod;

// Физический уровень OFDM (LTE-DL-подобный): порт OFDM_transceiver под
// RuntimeConfig. Кадрирование — SlotFramer (длина+CRC), ровно под ёмкость слота.
// dft_spread=true превращает его в SC-OFDM (DFT-spread OFDM, как UL-LTE/SC-FDMA):
// QAM-символы предкодируются M-точечным унитарным DFT (M=n_active) поблочно перед
// раскладкой на поднесущие; на приёме — IDFT после частотной эквализации. Даёт
// низкий PAPR (одночастотный сигнал) при том же тракте OFDM.
class OfdmPhy : public IPhy {
public:
    explicit OfdmPhy(const RuntimeConfig& cfg, bool dft_spread = false);
    ~OfdmPhy() override;

    SampleVec modulate(const Bytes& frame) override;
    std::vector<Bytes> demodulate(const SampleVec& iq) override;
    const char* name() const override { return dft_spread_ ? "sc-ofdm" : "ofdm"; }
    double lastSnrDb() const override { return last_snr_db_; }
    SampleVec takeConstellation() override { return last_constellation_; }

private:
    OfdmParams p_;
    SlotFramer framer_;
    bool amp_pilots_high_ = true;
    bool dft_spread_ = false;
    double last_snr_db_ = 0.0;
    SampleVec last_constellation_; // прорежённые эквализ. символы для отображения

    std::unique_ptr<OFDM_mod>   omod_;
    std::unique_ptr<OFDM_demod> odemod_;
    std::unique_ptr<QAM_mod>    qmod_;
    std::unique_ptr<QAM_demod>  qdemod_;

    std::vector<std::complex<double>> rx_buffer_; // накопитель потока приёма
};

} // namespace sdr

#endif // SDR_PHY_OFDM_PHY_H
