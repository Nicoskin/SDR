#ifndef SDR_PHY_IPHY_H
#define SDR_PHY_IPHY_H

#include "core/types.h"

#include <memory>

namespace sdr {

struct RuntimeConfig;

// Интерфейс физического уровня: кадр (байты) <-> отсчёты IQ.
// Реализации: NullPhy (passthrough), OfdmPhy, ScOfdmPhy, LoraPhy.
class IPhy {
public:
    virtual ~IPhy() = default;

    // Модуляция кадра в отсчёты для передачи.
    virtual SampleVec modulate(const Bytes& frame) = 0;

    // Демодуляция принятых отсчётов. Может вернуть 0..N кадров.
    // Возвращает все успешно декодированные кадры из переданного блока отсчётов.
    virtual std::vector<Bytes> demodulate(const SampleVec& iq) = 0;

    // Имя для UI/логов.
    virtual const char* name() const = 0;

    // Оценка SNR/SINR последнего принятого кадра (дБ). 0, если не поддерживается.
    virtual double lastSnrDb() const { return 0.0; }

    // Последнее принятое созвездие (эквализованные QAM-символы) для отображения.
    // Пусто, если PHY не имеет дискретного созвездия (LoRa/Null).
    virtual SampleVec takeConstellation() { return {}; }
};

// Фабрика PHY по конфигу. Бросает std::runtime_error для нереализованных режимов.
std::unique_ptr<IPhy> makePhy(const RuntimeConfig& cfg);

} // namespace sdr

#endif // SDR_PHY_IPHY_H
