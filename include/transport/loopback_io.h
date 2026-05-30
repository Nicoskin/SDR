#ifndef SDR_TRANSPORT_LOOPBACK_IO_H
#define SDR_TRANSPORT_LOOPBACK_IO_H

#include "transport/isample_io.h"

#include <condition_variable>
#include <deque>
#include <mutex>

namespace sdr {

// Транспорт-петля в памяти: то, что передано через transmit(), возвращается
// через receive() в этом же процессе. Для отладки DSP/чата без радио.
// Опционально применяет простую модель канала (шум) — будет добавлено позже.
class LoopbackIO : public ISampleIO {
public:
    bool open() override { return true; }
    void close() override;

    int transmit(const SampleVec& samples) override;
    int receive(SampleVec& out, int max_samples, int timeout_ms) override;

    const char* name() const override { return "loopback"; }

private:
    std::mutex              mutex_;
    std::condition_variable cv_;
    std::deque<Sample>      fifo_;
    bool                    closed_ = false;
};

} // namespace sdr

#endif // SDR_TRANSPORT_LOOPBACK_IO_H
