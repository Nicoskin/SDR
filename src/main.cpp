#include "core/app_context.h"
#include "core/runtime_config.h"
#include "radio/radio_worker.h"
#include "ui/app_ui.h"

#include <cstdio>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    // Путь к конфигу: первый аргумент без '=' (иначе config/default.ini).
    std::string config_path = "config/default.ini";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.find('=') == std::string::npos && a.rfind("--", 0) != 0) {
            config_path = a;
            break;
        }
    }

    sdr::AppContext ctx;
    ctx.config = sdr::RuntimeConfig::fromFile(config_path);
    ctx.config.applyArgs(argc, argv); // переопределения key=value

    std::printf("Конфиг: %s | transport=%s phy=%s role=%s\n",
                config_path.c_str(),
                sdr::toString(ctx.config.transport),
                sdr::toString(ctx.config.phy),
                sdr::toString(ctx.config.role));

    // Поток радио + GUI на основном потоке.
    std::thread radio(sdr::runRadio, &ctx);
    sdr::runGui(&ctx);   // блокирует до закрытия окна, выставляет running=false

    ctx.running = false;
    ctx.tx_messages.close();
    ctx.rx_messages.close();
    if (radio.joinable()) radio.join();

    return 0;
}
