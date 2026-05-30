#ifndef SDR_TRANSPORT_UDP_IO_H
#define SDR_TRANSPORT_UDP_IO_H

#include "transport/isample_io.h"

#include <string>
#include <vector>

namespace sdr {

// Транспорт отсчётов IQ поверх UDP (POSIX-сокеты, цель — WSL/Linux).
// Слушает rx_port, шлёт на peer_host:tx_port. Для диалога двух экземпляров
// на одном ПК (без эфира): у второго экземпляра tx/rx-порты меняются местами.
class UdpIO : public ISampleIO {
public:
    UdpIO(std::string peer_host, int tx_port, int rx_port)
        : peer_host_(std::move(peer_host)), tx_port_(tx_port), rx_port_(rx_port) {}
    ~UdpIO() override { close(); }

    bool open() override;
    void close() override;

    int transmit(const SampleVec& samples) override;
    int receive(SampleVec& out, int max_samples, int timeout_ms) override;

    const char* name() const override { return "udp"; }

private:
    std::string peer_host_;
    int         tx_port_;
    int         rx_port_;

    int         fd_ = -1;
    void*       peer_addr_ = nullptr; // sockaddr_in*, спрятан, чтобы не тянуть заголовки
    SampleVec   rx_pending_;          // буфер принятых отсчётов сверх max_samples
};

} // namespace sdr

#endif // SDR_TRANSPORT_UDP_IO_H
