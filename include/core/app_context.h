#ifndef SDR_CORE_APP_CONTEXT_H
#define SDR_CORE_APP_CONTEXT_H

#include "core/concurrent_queue.h"
#include "core/runtime_config.h"

#include <atomic>
#include <mutex>
#include <string>

namespace sdr {

// Одно сообщение чата для обмена UI <-> радио.
struct ChatMessage {
    enum class Origin { Local, Remote, System };
    Origin      origin = Origin::Local;
    std::string author;
    std::string text;
    long long   epoch_ms = 0; // время постановки/получения
    bool        acked    = false; // для исходящих с ARQ
};

// Метрики линка, обновляются потоком радио, читаются UI.
struct LinkStats {
    std::atomic<double>   tx_throughput_bps{0.0};
    std::atomic<double>   rx_throughput_bps{0.0};
    std::atomic<uint64_t> frames_tx{0};
    std::atomic<uint64_t> frames_rx{0};
    std::atomic<uint64_t> frames_crc_ok{0};
    std::atomic<uint64_t> frames_crc_bad{0};
    std::atomic<double>   snr_db{0.0};
    std::atomic<bool>     link_up{false};
};

// Разделяемое состояние приложения. Конфиг защищён мьютексом, т.к. GUI его
// редактирует в рантайме, а поток радио читает.
struct AppContext {
    std::atomic<bool> running{true};      // живёт всё приложение (false = выход)
    std::atomic<bool> radio_run{false};   // запущен ли поток радио (старт/стоп из UI)

    // Конфиг + защита для живого редактирования из GUI.
    RuntimeConfig            config;
    mutable std::mutex       config_mutex;

    // Чат: UI -> радио (на передачу) и радио -> UI (принятое/системное).
    ConcurrentQueue<ChatMessage> tx_messages;
    ConcurrentQueue<ChatMessage> rx_messages;

    LinkStats stats;

    // Снимок конфига для потока радио (копия под локом).
    RuntimeConfig snapshot() const {
        std::lock_guard<std::mutex> lock(config_mutex);
        return config;
    }
};

} // namespace sdr

#endif // SDR_CORE_APP_CONTEXT_H
