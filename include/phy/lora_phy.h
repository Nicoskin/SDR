#ifndef SDR_PHY_LORA_PHY_H
#define SDR_PHY_LORA_PHY_H

#include "phy/iphy.h"
#include "lora/lora.h"

namespace sdr {

struct RuntimeConfig;

// PHY на основе LoRa-подобного CSS-модема.
class LoraPhy : public IPhy {
public:
    explicit LoraPhy(const RuntimeConfig& cfg);
    SampleVec modulate(const Bytes& frame) override;
    std::vector<Bytes> demodulate(const SampleVec& iq) override;
    const char* name() const override { return "lora"; }

private:
    LoraModem modem_;
};

} // namespace sdr

#endif // SDR_PHY_LORA_PHY_H
