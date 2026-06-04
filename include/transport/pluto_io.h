#ifndef SDR_TRANSPORT_PLUTO_IO_H
#define SDR_TRANSPORT_PLUTO_IO_H

#include "transport/isample_io.h"
#include "core/runtime_config.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace sdr {

// Транспорт через ADALM-Pluto+ по SoapySDR (реальный эфир).
// Внутренний поток-насос ведёт непрерывный приём и передачу (полный дуплекс
// AD9361): transmit() кладёт отсчёты в очередь TX, receive() забирает из
// очереди RX. Типы SoapySDR скрыты за void*, чтобы не тянуть заголовки сюда.
// Реальная реализация компилируется только при наличии SoapySDR (SDR_HAVE_SOAPY).
class PlutoIO : public ISampleIO {
public:
    // rx_only=true: не поднимать TX-поток (приёмник FM не излучает).
    // tx_only=true: не поднимать RX-поток (джаммер — только непрерывная передача,
    //   без readStream, чтобы TX не тормозился и шёл сплошным потоком).
    explicit PlutoIO(const RfConfig& rf, bool rx_only = false, bool tx_only = false)
        : rf_(rf), rx_only_(rx_only), tx_only_(tx_only) {}
    ~PlutoIO() override { close(); }

    bool open() override;
    void close() override;
    int  transmit(const SampleVec& samples) override;
    int  receive(SampleVec& out, int max_samples, int timeout_ms) override;
    const char* name() const override { return "pluto"; }

    std::string lastError() const override { return err_; }
    std::string info() const override { return info_; }
    std::string txStats() const;   // диагностика передачи
    size_t      txPending() const; // сколько отсчётов ждёт в TX-очереди (для подкачки)
    void setGains(double rx_gain_db, double tx_gain_db) override;
    void setFrequency(double rx_freq_hz, double tx_freq_hz); // живая перестройка (для свипа)
    void setBandwidth(double rx_bw_hz, double tx_bw_hz);      // живая смена полосы (для свипа)
    void flushRx();                                          // сбросить накопленный RX

private:
    void pump();

    RfConfig rf_;
    bool     rx_only_ = false;
    bool     tx_only_ = false;
    void*    dev_ = nullptr;
    void*    rx_  = nullptr;
    void*    tx_  = nullptr;
    unsigned long mtu_ = 0;

    std::atomic<bool>   running_{false};
    std::atomic<double> want_rx_gain_{0.0};
    std::atomic<double> want_tx_gain_{0.0};
    double              appl_rx_gain_ = 1e9; // несовпадает -> применить в насосе
    double              appl_tx_gain_ = 1e9;
    std::atomic<double> want_rx_freq_{0.0};  // живая перестройка частоты (свип)
    std::atomic<double> want_tx_freq_{0.0};
    double              appl_rx_freq_ = 1e18;
    double              appl_tx_freq_ = 1e18;
    std::atomic<double> want_rx_bw_{0.0};    // живая смена полосы (свип)
    std::atomic<double> want_tx_bw_{0.0};
    double              appl_rx_bw_ = 1e18;
    double              appl_tx_bw_ = 1e18;
    std::thread         thread_;

    std::mutex              rx_mu_;
    std::condition_variable rx_cv_;
    std::deque<Sample>      rx_fifo_;

    mutable std::mutex tx_mu_;
    std::deque<Sample> tx_fifo_;

    // Передача с таймстемпами (для timestamping-прошивки) + диагностика.
    std::atomic<bool>      rx_has_time_{false};
    long long              last_rx_time_ns_ = 0;
    long long              tx_time_ns_ = 0;
    double                 ns_per_sample_ = 0.0;
    std::atomic<long long> tx_written_{0};
    std::atomic<int>       tx_last_ret_{0};

    std::string err_;
    std::string info_;
};

} // namespace sdr

#endif // SDR_TRANSPORT_PLUTO_IO_H
