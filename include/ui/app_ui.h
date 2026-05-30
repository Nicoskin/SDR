#ifndef SDR_UI_APP_UI_H
#define SDR_UI_APP_UI_H

namespace sdr {

struct AppContext;

// Запуск GUI на основном потоке. Возвращается после закрытия окна;
// устанавливает ctx->running = false при выходе.
void runGui(AppContext* ctx);

} // namespace sdr

#endif // SDR_UI_APP_UI_H
