#include "transport/isample_io.h"
#include "transport/loopback_io.h"
#include "core/runtime_config.h"

#include <stdexcept>

namespace sdr {

std::unique_ptr<ISampleIO> makeTransport(const RuntimeConfig& cfg) {
    switch (cfg.transport) {
        case TransportType::Loopback:
            return std::make_unique<LoopbackIO>();
        case TransportType::Udp:
            throw std::runtime_error("транспорт 'udp' ещё не реализован (этап 3)");
        case TransportType::Pluto:
            throw std::runtime_error("транспорт 'pluto' ещё не реализован (этап 4)");
    }
    throw std::runtime_error("неизвестный транспорт");
}

} // namespace sdr
