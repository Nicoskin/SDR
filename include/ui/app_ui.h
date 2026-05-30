#ifndef SDR_UI_APP_UI_H
#define SDR_UI_APP_UI_H

namespace sdr {

struct AppContext;
class RadioController;

// Запуск GUI на основном потоке. Возвращается после закрытия окна;
// устанавливает ctx->running = false при выходе.
void runGui(AppContext* ctx, RadioController* radio);

} // namespace sdr

#endif // SDR_UI_APP_UI_H
