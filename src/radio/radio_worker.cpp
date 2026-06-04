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
#include <thread>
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

// Спектр одного окна в dBFS (абсолютно, относительно полной шкалы int16), fftshift.
std::vector<float> rowDb(const SampleVec& s, int start, int N) {
    std::vector<std::complex<double>> win(N, {0.0, 0.0});
    for (int i = 0; i < N; ++i) {
        int idx = start + i;
        if (idx >= 0 && idx < static_cast<int>(s.size()))
            win[i] = std::complex<double>(s[idx].real(), s[idx].imag());
    }
    auto spec = fftshift(fft(win));
    std::vector<float> db(N, -200.0f);
    for (int i = 0; i < N && i < static_cast<int>(spec.size()); ++i)
        db[i] = static_cast<float>(20.0 * std::log10(std::abs(spec[i]) / N / 32768.0 + 1e-12));
    return db;
}

// Живой спектр с MAX-HOLD: FFT всех окон блока, удержание максимума по бинам.
// Строка выталкивается каждые samples_per_row отсчётов сигнала, где
// samples_per_row = sample_rate / rows_per_sec. То есть скорость прокрутки
// задаётся в строках/сек относительно сигнала (макс ~ SR/FFT = одна строка/окно).
void pushSpectrumLive(AppContext* ctx, const SampleVec& rx) {
    auto& sb = ctx->spectrum;
    if (!sb.enabled.load() || sb.paused.load() || rx.empty()) return;
    int N = sb.fft_size.load();
    if (N < 32) N = 32;

    double sr = sb.sample_rate.load();
    if (sr <= 0) sr = 1e6;
    int rps = std::clamp(sb.rows_per_sec.load(), 1, 100000);
    double samples_per_row = std::max((double)N, sr / rps); // не чаще одной строки на окно

    static std::vector<float> hold;
    static int hold_n = 0;
    static double acc = 0.0;
    if (hold_n != N) { hold.assign(N, -200.0f); hold_n = N; acc = 0; }

    auto fold = [&](int start) {
        auto db = rowDb(rx, start, N);
        for (int i = 0; i < N; ++i) hold[i] = std::max(hold[i], db[i]);
    };

    int last_start = (int)rx.size() - N;
    if (last_start < 0) { fold(0); acc += rx.size(); }
    for (int start = 0; start <= last_start; start += N) {
        fold(start);
        acc += N;
        if (acc >= samples_per_row) {
            sb.push(hold); // абсолютные dBFS, без нормировки -> Jet красит верно
            std::fill(hold.begin(), hold.end(), -200.0f);
            acc -= samples_per_row;
        }
    }
    return;
}

// Медленная прокрутка шумового пола в простое (водопад «жив» без сигнала).
void pushSpectrumIdle(AppContext* ctx) {
    auto& sb = ctx->spectrum;
    if (!sb.enabled.load() || sb.paused.load()) return;
    using namespace std::chrono;
    static steady_clock::time_point last = steady_clock::now() - seconds(1);
    auto now = steady_clock::now();
    if (duration_cast<milliseconds>(now - last).count() < sb.interval_ms.load()) return;
    last = now;
    int N = sb.fft_size.load();
    if (N < 32) N = 32;
    std::vector<float> db(N);
    for (auto& v : db) v = -100.0f + static_cast<float>(std::rand() % 6); // шумовой пол dBFS
    sb.push(db);
}

// Отдельный поток спектра: тянет сырой RX из ctx->spectrum_in и считает водопад.
// Так тяжёлые FFT не задерживают демодуляцию в потоке радио.
void runSpectrum(AppContext* ctx) {
    using namespace std::chrono;
    auto last_data = steady_clock::now() - seconds(1);
    while (ctx->running.load() && ctx->radio_run.load()) {
        SampleVec chunk;
        {
            std::lock_guard<std::mutex> l(ctx->spectrum_in_mu);
            size_t take = std::min(ctx->spectrum_in.size(), (size_t)65536);
            if (take > 0) {
                chunk.assign(ctx->spectrum_in.begin(), ctx->spectrum_in.begin() + take);
                ctx->spectrum_in.erase(ctx->spectrum_in.begin(), ctx->spectrum_in.begin() + take);
            }
        }
        if (!chunk.empty()) {
            pushSpectrumLive(ctx, chunk);
            last_data = steady_clock::now();
        } else {
            if (duration_cast<milliseconds>(steady_clock::now() - last_data).count() > 200)
                pushSpectrumIdle(ctx);
            std::this_thread::sleep_for(milliseconds(8));
        }
    }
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
        std::string e = io->lastError();
        pushSystem(ctx, "Не удалось открыть транспорт" + (e.empty() ? "" : ": " + e));
        return;
    }

    // Идентификатор узла (стабилен в пределах процесса; у двух приложений разный).
    static const uint32_t node_id = static_cast<uint32_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()) ^
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&cfg));
    // Без loopback на Pluto свой TX просачивается в RX — фильтруем собственные кадры,
    // чтобы не показывать свои сообщения как принятые.
    bool filter_own = (cfg.transport == TransportType::Pluto && cfg.rf.pluto_loopback == 0);

    MacLayer mac(cipherKindOf(cfg.crypto.type), cfg.crypto.key, cfg.chat.arq,
                 cfg.chat.ack_timeout_ms, cfg.chat.max_retries, node_id, filter_own);

    // Сброс скоростных метрик при (пере)запуске радио.
    ctx->stats.rx_throughput_bps = 0.0;
    ctx->stats.rx_avg_bps = 0.0;
    ctx->stats.rx_max_bps = 0.0;
    ctx->stats.rx_streaming = false;
    ctx->stats.rx_level_db = -120.0;
    ctx->stats.rx_sps = 0.0;
    ctx->spectrum.enabled = true; // спектр активен, пока работает радио
    ctx->spectrum.sample_rate = cfg.rf.sample_rate_hz;

    pushSystem(ctx, std::string("Радио запущено: transport=") + io->name() +
                        ", phy=" + phy->name() +
                        ", шифр=" + toString(cfg.crypto.type) +
                        (cfg.chat.arq ? ", ARQ вкл" : ", ARQ выкл"));
    {
        std::string devinfo = io->info();
        if (!devinfo.empty()) pushSystem(ctx, devinfo);
    }
    ctx->stats.link_up = true;

    // Для Pluto короткий одиночный бурст приёмник не успевает поймать. Как в
    // рабочем pluto-chat (tx_cyclic_buffer) — повторяем бурст, заполняя ~65 мс
    // непрерывной передачи, чтобы приёмник поймал хотя бы одну копию (ARQ добьёт).
    const bool is_pluto = std::string(io->name()) == "pluto";
    auto sendFrame = [&](const Bytes& frame) {
        SampleVec tx = phy->modulate(frame);
        if (is_pluto && !tx.empty()) {
            // Один кадр повторяем в пределах ОДНОГО отправления (~32 мс), чтобы
            // свободно работающий приёмник успел поймать чистую копию. Это не
            // аппаратный cyclic: отправили — и всё, поток вернулся к нулям.
            const size_t target = 131072; // ~32 мс при 4 МГц
            SampleVec rep;
            rep.reserve(target + tx.size());
            int copies = 0;
            // Любой бурст шлём минимум 2 раза (и добиваем до target) — больше шансов
            // поймать чистую копию даже для длинных кадров.
            while ((rep.size() < target || copies < 2) && copies < 200) {
                rep.insert(rep.end(), tx.begin(), tx.end());
                ++copies;
            }
            tx.swap(rep);
        }
        io->transmit(tx);
        ctx->stats.frames_tx.fetch_add(1);
    };

    const int rx_chunk = 8192;
    SampleVec rx;
    auto last_rx = std::chrono::steady_clock::now() - std::chrono::seconds(1);

    // Для непрерывного приёма (Pluto) включаем энергетический гейт: полный
    // OFDM-демодулятор запускается только когда энергия блока заметно выше
    // оценки шумового пола — иначе демод гоняется по шуму и грузит CPU на 100%.
    const bool gate = is_pluto;
    double noise_floor = -1.0;
    int demod_hangover = 0; // дотягиваем демод несколько блоков после бурста

    auto window_start = std::chrono::steady_clock::now();
    auto t_start = window_start;
    uint64_t bits_in_window = 0;
    uint64_t total_rx_bits = 0;
    uint64_t samples_in_window = 0;

    std::thread spec_thread(runSpectrum, ctx); // спектр — в своём потоке

    while (ctx->running.load() && ctx->radio_run.load()) {
        long long now = nowMs();

        // 0. Живое применение усилений и роли из конфига (без перезапуска радио).
        Role role_now;
        {
            std::lock_guard<std::mutex> lk(ctx->config_mutex);
            io->setGains(ctx->config.rf.rx_gain_db, ctx->config.rf.tx_gain_db);
            role_now = ctx->config.role;
        }
        // role влияет ТОЛЬКО на отправку своих сообщений; приём/спектр/ACK всегда
        // работают, поэтому переключение роли не ломает спектр и обратимо.
        bool can_tx = (role_now != Role::Rx);

        // 1. Передача исходящих сообщений (через MAC -> кадры PHY).
        while (auto msg = ctx->tx_messages.tryPop()) {
            if (can_tx)
                for (const auto& frame : mac.send(*msg, now)) sendFrame(frame);
        }

        // 2. Приём. Когда спектр включён — короткий таймаут, чтобы водопад
        // прокручивался в реальном времени даже без пакетов.
        int rx_timeout = ctx->spectrum.enabled.load() ? 20 : 100;
        int n = io->receive(rx, rx_chunk, rx_timeout);
        if (n > 0) {
            // Спектр считается в ОТДЕЛЬНОМ потоке — сюда только копируем RX.
            if (ctx->spectrum.enabled.load()) {
                std::lock_guard<std::mutex> l(ctx->spectrum_in_mu);
                ctx->spectrum_in.insert(ctx->spectrum_in.end(), rx.begin(), rx.end());
                size_t cap = (size_t)std::max(1.0, cfg.rf.sample_rate_hz * 2.0); // ~2 c
                if (ctx->spectrum_in.size() > cap)
                    ctx->spectrum_in.erase(ctx->spectrum_in.begin(),
                                           ctx->spectrum_in.begin() + (ctx->spectrum_in.size() - cap));
            }
            last_rx = std::chrono::steady_clock::now();

            // Диагностика SDR: уровень RX (RMS) и темп отсчётов.
            double pw = 0.0;
            for (int i = 0; i < n; ++i)
                pw += static_cast<double>(rx[i].real()) * rx[i].real() +
                      static_cast<double>(rx[i].imag()) * rx[i].imag();
            double rms = std::sqrt(pw / std::max(1, n));
            ctx->stats.rx_level_db = 20.0 * std::log10(rms / 32768.0 + 1e-9);
            ctx->stats.rx_streaming = true;
            samples_in_window += static_cast<uint64_t>(n);

            // Энергетический гейт (только для непрерывного приёма).
            double meanpw = pw / std::max(1, n);
            bool active = true;
            if (gate) {
                if (noise_floor < 0) noise_floor = meanpw;
                active = meanpw > noise_floor * 8.0 + 1.0;
                noise_floor = (active ? 0.999 : 0.95) * noise_floor +
                              (active ? 0.001 : 0.05) * meanpw;
            }

            if (active) demod_hangover = 4;
            bool do_demod = active || demod_hangover > 0;
            if (!active && demod_hangover > 0) --demod_hangover;

            if (do_demod) {
                auto frames = phy->demodulate(rx);
                auto cpts = phy->takeConstellation();
                if (!cpts.empty()) ctx->constellation.set(cpts);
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
        }

        // 2b. Диагностика простоя (прокрутку спектра ведёт отдельный поток).
        {
            auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - last_rx).count();
            if (idle_ms > 1000) {            // транспорт перестал отдавать данные
                ctx->stats.rx_streaming = false;
                ctx->stats.rx_level_db = -120.0;
                ctx->stats.rx_sps = 0.0;
            }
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
            ctx->stats.rx_sps = samples_in_window / elapsed;
            bits_in_window = 0;
            samples_in_window = 0;
            window_start = now_tp;
        }
    }

    ctx->stats.link_up = false;
    ctx->spectrum.enabled = false;
    if (spec_thread.joinable()) spec_thread.join(); // дождаться поток спектра
    {
        std::lock_guard<std::mutex> l(ctx->spectrum_in_mu);
        ctx->spectrum_in.clear();
    }
    io->close();
}

} // namespace sdr
