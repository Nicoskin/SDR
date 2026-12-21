#ifndef SDR_CORE_APP_CONTEXT_H
#define SDR_CORE_APP_CONTEXT_H

#include "core/concurrent_queue.h"
#include "core/runtime_config.h"
#include "core/types.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace sdr {

// Одно сообщение чата для обмена UI <-> радио.
struct ChatMessage {
    enum class Origin { Local, Remote, System };
    Origin      origin = Origin::Local;
    std::string author;
    std::string text;
    long long   epoch_ms = 0;      // время постановки/получения
    bool        acked    = false;  // для исходящих с ARQ

    // Идентификатор клиента (назначается UI), переживает путь UI->MAC и
    // возвращается в квитанции, чтобы UI отметил доставку нужного сообщения.
    uint32_t    client_id = 0;

    // Служебная квитанция доставки (не отображается как текст): ack_notice=true
    // означает "сообщение с client_id доставлено (failed=false) или потеряно".
    bool        ack_notice = false;
    bool        failed     = false;

    // Передача файла.
    bool                 is_file = false;
    std::string          filename;
    std::vector<uint8_t> file_data;
};

// Метрики линка, обновляются потоком радио, читаются UI.
struct LinkStats {
    std::atomic<double>   tx_throughput_bps{0.0};
    std::atomic<double>   rx_throughput_bps{0.0};
    std::atomic<double>   rx_avg_bps{0.0};
    std::atomic<double>   rx_max_bps{0.0};
    std::atomic<uint64_t> frames_tx{0};
    std::atomic<uint64_t> frames_rx{0};
    std::atomic<uint64_t> frames_crc_ok{0};
    std::atomic<uint64_t> frames_crc_bad{0};
    std::atomic<double>   snr_db{0.0};
    std::atomic<bool>     link_up{false};

    // Диагностика SDR/потока приёма.
    std::atomic<bool>     rx_streaming{false}; // транспорт реально отдаёт отсчёты
    std::atomic<double>   rx_level_db{-120.0};  // уровень RX (RMS), дБ отн. полной шкалы
    std::atomic<double>   rx_sps{0.0};          // отсчётов в секунду

    // ARQ
    std::atomic<uint64_t> acks{0};
    std::atomic<uint64_t> retransmits{0};
    std::atomic<uint64_t> dropped{0};
    std::atomic<uint64_t> unacked{0}; // текущее число ожидающих ACK кадров
};

// Буфер спектрограммы (водопад). Заполняется потоком радио, читается UI.
struct SpectrumBuffer {
    std::atomic<bool>   enabled{false};
    std::atomic<int>    fft_size{128};     // размер FFT (бины спектра)
    std::atomic<int>    interval_ms{100};  // период строки в простое (без сигнала), мс
    std::atomic<bool>   paused{false};
    std::atomic<float>  db_min{-100.0f};   // нижняя граница цветовой шкалы, dBFS
    std::atomic<float>  db_max{-20.0f};    // верхняя граница, dBFS
    std::atomic<int>    rows_target{120};  // сколько строк показывать (высота водопада)
    std::atomic<int>    rows_per_sec{30};  // скорость прокрутки, строк/с (макс ~ SR/FFT)
    std::atomic<double> sample_rate{1e6};  // для расчёта макс. скорости/строк
    // Single UI consumer. Read only new rows, newest first. If the UI falls
    // behind, the ring holds exactly the visible history.
    struct Update {
        int bins = 0, rows = 0, head = 0, count = 0;
        std::vector<float> data;
    };

    void push(const std::vector<float>& row) {
        if (row.empty()) return;
        std::lock_guard lock(mu_);
        int height = std::clamp(rows_target.load(), 2, 6000);
        if (bins_ != int(row.size()) || height != rows_) {
            bins_ = int(row.size());
            rows_ = height;
            history_.assign(size_t(rows_) * bins_, -120.f);
            head_ = 0;
            dirty_ = rows_;
        }
        head_ = head_ ? head_ - 1 : rows_ - 1;
        std::copy(row.begin(), row.end(), history_.begin() + head_ * bins_);
        dirty_ = std::min(rows_, dirty_ + 1);
    }

    void read(Update& update, bool refresh = false) {
        std::lock_guard lock(mu_);
        update.bins = bins_;
        update.rows = rows_;
        update.head = head_;
        update.count = refresh ? rows_ : dirty_;
        int first = std::min(update.count, rows_ - head_);
        update.data.resize(size_t(update.count) * bins_);
        if (update.count) {
            std::copy_n(history_.begin() + head_ * bins_, first * bins_, update.data.begin());
            std::copy_n(history_.begin(), (update.count - first) * bins_,
                        update.data.begin() + first * bins_);
        }
        dirty_ = 0;
    }

private:
    std::mutex mu_;
    int bins_ = 0, rows_ = 0, head_ = 0, dirty_ = 0;
    std::vector<float> history_;
};

// Буфер созвездия (эквализованные QAM-символы). Заполняется радио, читается UI.
struct ConstellationBuffer {
    mutable std::mutex mu;
    SampleVec points;
    std::atomic<uint64_t> gen{0};   // ++ при каждом новом наборе (UI ловит новые пачки)
    void set(const SampleVec& p) { std::lock_guard<std::mutex> l(mu); points = p; gen.fetch_add(1); }
    SampleVec get() const { std::lock_guard<std::mutex> l(mu); return points; }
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
    SpectrumBuffer spectrum;
    ConstellationBuffer constellation;

    // Сырой RX-поток для спектра (его обрабатывает ОТДЕЛЬНЫЙ поток, чтобы не
    // конкурировать с демодуляцией за CPU). Поток радио сюда только копирует.
    std::mutex         spectrum_in_mu;
    SampleVec          spectrum_in;

    // Снимок конфига для потока радио (копия под локом).
    RuntimeConfig snapshot() const {
        std::lock_guard<std::mutex> lock(config_mutex);
        return config;
    }
};

} // namespace sdr

#endif // SDR_CORE_APP_CONTEXT_H
