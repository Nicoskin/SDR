#include "phy/iphy.h"
#include "phy/null_phy.h"
#include "phy/ofdm_phy.h"
#include "phy/lora_phy.h"
#include "core/runtime_config.h"

#include <stdexcept>
#include <string>

namespace sdr {

std::unique_ptr<IPhy> makePhy(const RuntimeConfig& cfg) {
    switch (cfg.phy) {
        case PhyType::Null:
            return std::make_unique<NullPhy>();
        case PhyType::Ofdm:
            return std::make_unique<OfdmPhy>(cfg);
        case PhyType::ScOfdm:
            return std::make_unique<OfdmPhy>(cfg, /*dft_spread=*/true); // DFT-spread OFDM
        case PhyType::Lora:
            return std::make_unique<LoraPhy>(cfg);
    }
    throw std::runtime_error("неизвестный тип PHY");
}

} // namespace sdr
