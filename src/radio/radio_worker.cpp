#include "radio/radio_worker.h"

#include "core/app_context.h"
#include "phy/iphy.h"
#include "transport/isample_io.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace sdr {

namespace {

long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

constexpr uint8_t kSep = 0x1F; // разделитель author|text

// Сериализация сообщения чата в байтовый кадр (этап 1 — без MAC/ARQ/CRC).
Bytes encodeMessage(const ChatMessage& m) {
    Bytes out;
    out.insert(out.end(), m.author.begin(), m.author.end());
    out.push_back(kSep);
    out.insert(out.end(), m.text.begin(), m.text.end());
    return out;
}

ChatMessage decodeMessage(const Bytes& frame) {
    ChatMessage m;
    m.origin = ChatMessage::Origin::Remote;
    m.epoch_ms = nowMs();
    size_t sep = frame.size();
    for (size_t i = 0; i < frame.size(); ++i) {
        if (frame[i] == kSep) { sep = i; break; }
    }
    m.author.assign(frame.begin(), frame.begin() + sep);
    if (sep < frame.size())
        m.text.assign(frame.begin() + sep + 1, frame.end());
    return m;
}

void pushSystem(AppContext* ctx, const std::string& text) {
    ChatMessage m;
    m.origin = ChatMessage::Origin::System;
    m.author = "system";
    m.text = text;
    m.epoch_ms = nowMs();
    ctx->rx_messages.push(std::move(m));
}

} // namespace

void runRadio(AppContext* ctx) {
    RuntimeConfig cfg = ctx->snapshot();

    std::unique_ptr<ISampleIO> io;
    std::unique_ptr<IPhy>      phy;
    try {
        io  = makeTransport(cfg);
        phy = makePhy(cfg);
    } catch (const std::exception& e) {
        pushSystem(ctx, std::string("Ошибка инициализации радио: ") + e.what());
        return;
    }

    if (!io->open()) {
        pushSystem(ctx, "Не удалось открыть транспорт");
        return;
    }

    pushSystem(ctx, std::string("Радио запущено: transport=") + io->name() + ", phy=" + phy->name());
    ctx->stats.link_up = true;

    const int rx_chunk = 4096;
    SampleVec rx;

    // Учёт скорости приёма по скользящему окну.
    auto window_start = std::chrono::steady_clock::now();
    uint64_t bits_in_window = 0;

    while (ctx->running.load() && ctx->radio_run.load()) {
        // 1. Передача: выгружаем все накопленные исходящие сообщения.
        while (auto msg = ctx->tx_messages.tryPop()) {
            Bytes frame = encodeMessage(*msg);
            SampleVec tx = phy->modulate(frame);
            io->transmit(tx);
            ctx->stats.frames_tx.fetch_add(1);
        }

        // 2. Приём: читаем отсчёты и демодулируем кадры.
        int n = io->receive(rx, rx_chunk, /*timeout_ms=*/100);
        if (n > 0) {
            auto frames = phy->demodulate(rx);
            if (!frames.empty()) ctx->stats.snr_db = phy->lastSnrDb();
            for (const auto& f : frames) {
                ctx->stats.frames_rx.fetch_add(1);
                bits_in_window += static_cast<uint64_t>(f.size()) * 8;
                ctx->rx_messages.push(decodeMessage(f));
            }
        }

        // 3. Обновление метрики скорости (раз в ~500 мс).
        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - window_start).count();
        if (elapsed >= 0.5) {
            ctx->stats.rx_throughput_bps = bits_in_window / elapsed;
            bits_in_window = 0;
            window_start = now;
        }
    }

    ctx->stats.link_up = false;
    io->close();
}

} // namespace sdr
