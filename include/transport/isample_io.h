#ifndef SDR_TRANSPORT_ISAMPLE_IO_H
#define SDR_TRANSPORT_ISAMPLE_IO_H

#include "core/types.h"

#include <memory>
#include <string>

namespace sdr {

struct RuntimeConfig;

// Интерфейс транспорта отсчётов IQ.
// Реализации: LoopbackIO (память), UdpIO (IP), PlutoIO (SoapySDR).
class ISampleIO {
public:
    virtual ~ISampleIO() = default;

    virtual bool open()  = 0;
    virtual void close() = 0;

    // Передать блок отсчётов. Возвращает число переданных отсчётов (<0 — ошибка).
    virtual int transmit(const SampleVec& samples) = 0;

    // Принять до max_samples отсчётов в out (out очищается). Блокирует до
    // timeout_ms. Возвращает число принятых отсчётов (0 — таймаут, <0 — ошибка).
    virtual int receive(SampleVec& out, int max_samples, int timeout_ms) = 0;

    virtual const char* name() const = 0;

    // Текст последней ошибки (для диагностики, напр. неподключённый Pluto).
    virtual std::string lastError() const { return {}; }

    // Сводка по устройству после open() (фактические Fs/частоты и т.п.). "" если нет.
    virtual std::string info() const { return {}; }

    // Живое изменение усилений RX/TX (дБ) без перезапуска. По умолчанию no-op.
    virtual void setGains(double rx_gain_db, double tx_gain_db) { (void)rx_gain_db; (void)tx_gain_db; }
};

// Фабрика транспорта по конфигу. Бросает std::runtime_error для нереализованных.
std::unique_ptr<ISampleIO> makeTransport(const RuntimeConfig& cfg);

} // namespace sdr

#endif // SDR_TRANSPORT_ISAMPLE_IO_H
