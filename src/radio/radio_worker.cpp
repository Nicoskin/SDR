#include "radio/radio_worker.h"

#include "core/app_context.h"
#include "dsp/fft.h"
#include "mac/mac_layer.h"
#include "phy/iphy.h"
#include "transport/isample_io.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace sdr {

namespace {

long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

CipherKind cipherKindOf(CryptoType t) {
    switch (t) {
        case CryptoType::None: return CipherKind::None;
        case CryptoType::Xor:  return CipherKind::Xor;
        case CryptoType::Aes:  return CipherKind::Aes;
    }
    return CipherKind::None;
}

// Непрерывная прокрутка спектра в реальном времени: строка добавляется каждые
// interval_ms независимо от прихода пакетов. Если свежих отсчётов нет — рисуем
// шумовой пол (водопад продолжает «лететь»).
void pushSpectrum(AppContext* ctx, const SampleVec& recent, bool stale) {
    auto& sb = ctx->spectrum;
    if (!sb.enabled.load() || sb.paused.load()) return;

    using namespace std::chrono;
    static steady_clock::time_point last = steady_clock::now() - seconds(1);
    auto now = steady_clock::now();
    if (duration_cast<milliseconds>(now - last).count() < sb.interval_ms.load()) return;
    last = now;

    int N = sb.fft_size.load();
    if (N < 32) N = 32;
    std::vector<float> db(N, -120.0f);

    if (!stale && !recent.empty()) {
        std::vector<std::complex<double>> win(N, {0.0, 0.0});
        int avail = std::min(N, static_cast<int>(recent.size()));
        int start = static_cast<int>(recent.size()) - avail;
        for (int i = 0; i < avail; ++i)
            win[i] = std::complex<double>(recent[start + i].real(), recent[start + i].imag());
        auto spec = fftshift(fft(win));
        for (int i = 0; i < N && i < static_cast<int>(spec.size()); ++i)
            db[i] = static_cast<float>(20.0 * std::log10(std::abs(spec[i]) / N + 1e-9));
    } else {
        for (auto& v : db) v = -110.0f + static_cast<float>(std::rand() % 5);
    }
    sb.push(db);
}

// Сохранение принятого файла в downloads/ (имя обрезается до basename).
void saveIncomingFile(ChatMessage& m) {
    std::string base = m.filename;
    auto slash = base.find_last_of("/\\");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    if (base.empty()) base = "received.bin";

    std::error_code ec;
    std::filesystem::create_directories("downloads", ec);
    std::string path = "downloads/" + base;
    std::ofstream out(path, std::ios::binary);
    if (out) {
        out.write(reinterpret_cast<const char*>(m.file_data.data()),
                  static_cast<std::streamsize>(m.file_data.size()));
        m.text = "файл получен: " + base + " (" + std::to_string(m.file_data.size()) +
                 " байт) -> " + path;
    } else {
        m.text = "не удалось сохранить файл: " + base;
    }
    m.file_data.clear();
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

    MacLayer mac(cipherKindOf(cfg.crypto.type), cfg.crypto.key, cfg.chat.arq,
                 cfg.chat.ack_timeout_ms, cfg.chat.max_retries);

    pushSystem(ctx, std::string("Радио запущено: transport=") + io->name() +
                        ", phy=" + phy->name() +
                        ", шифр=" + toString(cfg.crypto.type) +
                        (cfg.chat.arq ? ", ARQ вкл" : ", ARQ выкл"));
    ctx->stats.link_up = true;

    auto sendFrame = [&](const Bytes& frame) {
        SampleVec tx = phy->modulate(frame);
        io->transmit(tx);
        ctx->stats.frames_tx.fetch_add(1);
    };

    const int rx_chunk = 8192;
    SampleVec rx;
    SampleVec recent; // последние отсчёты для спектра
    auto last_rx = std::chrono::steady_clock::now() - std::chrono::seconds(1);

    auto window_start = std::chrono::steady_clock::now();
    auto t_start = window_start;
    uint64_t bits_in_window = 0;
    uint64_t total_rx_bits = 0;

    while (ctx->running.load() && ctx->radio_run.load()) {
        long long now = nowMs();

        // 1. Передача исходящих сообщений (через MAC -> кадры PHY).
        while (auto msg = ctx->tx_messages.tryPop()) {
            for (const auto& frame : mac.send(*msg, now)) sendFrame(frame);
        }

        // 2. Приём. Когда спектр включён — короткий таймаут, чтобы водопад
        // прокручивался в реальном времени даже без пакетов.
        int rx_timeout = ctx->spectrum.enabled.load() ? 20 : 100;
        int n = io->receive(rx, rx_chunk, rx_timeout);
        if (n > 0) {
            int keep = std::min(static_cast<int>(rx.size()), 1024);
            recent.assign(rx.end() - keep, rx.end());
            last_rx = std::chrono::steady_clock::now();
            auto frames = phy->demodulate(rx);
            if (!frames.empty()) ctx->stats.snr_db = phy->lastSnrDb();
            for (const auto& f : frames) {
                auto out = mac.onFrame(f, now);
                for (const auto& ackFrame : out.send) sendFrame(ackFrame);
                for (auto& m : out.deliver) {
                    if (!m.ack_notice) {
                        ctx->stats.frames_rx.fetch_add(1);
                        bits_in_window += static_cast<uint64_t>(f.size()) * 8;
                        total_rx_bits += static_cast<uint64_t>(f.size()) * 8;
                        if (m.is_file) saveIncomingFile(m);
                    }
                    ctx->rx_messages.push(std::move(m));
                }
            }
        }

        // 2b. Непрерывная прокрутка спектра.
        {
            bool stale = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - last_rx).count() > 400;
            pushSpectrum(ctx, recent, stale);
        }

        // 3. ARQ-ретрансмиты по таймауту.
        std::vector<ChatMessage> notices;
        for (const auto& frame : mac.tick(now, notices)) sendFrame(frame);
        for (auto& note : notices) ctx->rx_messages.push(std::move(note));

        // 4. Статистика ARQ.
        ctx->stats.acks = mac.acks();
        ctx->stats.retransmits = mac.retransmits();
        ctx->stats.dropped = mac.dropped();
        ctx->stats.unacked = mac.unacked();

        // 5. Скорость приёма (скользящее окно ~0.5 c).
        auto now_tp = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now_tp - window_start).count();
        if (elapsed >= 0.5) {
            double cur = bits_in_window / elapsed;
            ctx->stats.rx_throughput_bps = cur;
            if (cur > ctx->stats.rx_max_bps.load()) ctx->stats.rx_max_bps = cur;
            double total_elapsed = std::chrono::duration<double>(now_tp - t_start).count();
            ctx->stats.rx_avg_bps = total_elapsed > 0 ? total_rx_bits / total_elapsed : 0.0;
            bits_in_window = 0;
            window_start = now_tp;
        }
    }

    ctx->stats.link_up = false;
    io->close();
}

} // namespace sdr
