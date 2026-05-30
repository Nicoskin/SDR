#ifndef SDR_RADIO_RADIO_WORKER_H
#define SDR_RADIO_RADIO_WORKER_H

namespace sdr {

struct AppContext;

// Точка входа потока радио. Создаёт транспорт и PHY по конфигу, гоняет цикл
// приём/передача, обменивается сообщениями с UI через очереди в AppContext.
// Работает, пока ctx->running == true.
void runRadio(AppContext* ctx);

} // namespace sdr

#endif // SDR_RADIO_RADIO_WORKER_H
