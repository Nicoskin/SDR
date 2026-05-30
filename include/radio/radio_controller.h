#ifndef SDR_RADIO_RADIO_CONTROLLER_H
#define SDR_RADIO_RADIO_CONTROLLER_H

#include "core/app_context.h"
#include "radio/radio_worker.h"

#include <thread>

namespace sdr {

// Управляет жизненным циклом потока радио: старт/стоп по команде из UI.
// Каждый start() пересоздаёт транспорт и PHY по текущему снимку конфига,
// т.е. смена параметров применяется перезапуском.
class RadioController {
public:
    explicit RadioController(AppContext* ctx) : ctx_(ctx) {}
    ~RadioController() { stop(); }

    RadioController(const RadioController&) = delete;
    RadioController& operator=(const RadioController&) = delete;

    void start() {
        stop();
        ctx_->radio_run = true;
        thread_ = std::thread(runRadio, ctx_);
    }

    void stop() {
        ctx_->radio_run = false;
        if (thread_.joinable()) thread_.join();
    }

    bool active() const { return thread_.joinable(); }

private:
    AppContext* ctx_;
    std::thread thread_;
};

} // namespace sdr

#endif // SDR_RADIO_RADIO_CONTROLLER_H
