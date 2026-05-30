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
class OfdmPhy : public IPhy {
public:
    explicit OfdmPhy(const RuntimeConfig& cfg);
    ~OfdmPhy() override;

    SampleVec modulate(const Bytes& frame) override;
    std::vector<Bytes> demodulate(const SampleVec& iq) override;
    const char* name() const override { return "ofdm"; }
    double lastSnrDb() const override { return last_snr_db_; }

private:
    OfdmParams p_;
    SlotFramer framer_;
    bool amp_pilots_high_ = true;
    double last_snr_db_ = 0.0;

    std::unique_ptr<OFDM_mod>   omod_;
    std::unique_ptr<OFDM_demod> odemod_;
    std::unique_ptr<QAM_mod>    qmod_;
    std::unique_ptr<QAM_demod>  qdemod_;

    std::vector<std::complex<double>> rx_buffer_; // накопитель потока приёма
};

} // namespace sdr

#endif // SDR_PHY_OFDM_PHY_H
