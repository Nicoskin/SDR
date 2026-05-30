#include "phy/iphy.h"
#include "phy/null_phy.h"
#include "core/runtime_config.h"

#include <stdexcept>
#include <string>

namespace sdr {

std::unique_ptr<IPhy> makePhy(const RuntimeConfig& cfg) {
    switch (cfg.phy) {
        case PhyType::Null:
            return std::make_unique<NullPhy>();
        case PhyType::Ofdm:
            throw std::runtime_error("PHY 'ofdm' ещё не реализован (этап 2)");
        case PhyType::ScOfdm:
            throw std::runtime_error("PHY 'sc-ofdm' ещё не реализован (этап 6)");
        case PhyType::Lora:
            throw std::runtime_error("PHY 'lora' ещё не реализован (этап 5)");
    }
    throw std::runtime_error("неизвестный тип PHY");
}

} // namespace sdr
