#include "transport/isample_io.h"
#include "transport/loopback_io.h"
#include "transport/udp_io.h"
#include "transport/pluto_io.h"
#include "core/runtime_config.h"

#include <stdexcept>

namespace sdr {

std::unique_ptr<ISampleIO> makeTransport(const RuntimeConfig& cfg) {
    switch (cfg.transport) {
        case TransportType::Loopback:
            return std::make_unique<LoopbackIO>();
        case TransportType::Udp:
            return std::make_unique<UdpIO>(cfg.udp.peer_host, cfg.udp.tx_port, cfg.udp.rx_port);
        case TransportType::Pluto:
#ifdef SDR_HAVE_SOAPY
            return std::make_unique<PlutoIO>(cfg.rf);
#else
            throw std::runtime_error("транспорт 'pluto' недоступен: собрано без SoapySDR");
#endif
    }
    throw std::runtime_error("неизвестный транспорт");
}

} // namespace sdr
