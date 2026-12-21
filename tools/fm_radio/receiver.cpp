#include "receiver.h"
#include "transport/pluto_io.h"
#include "dsp/fft.h"
#include <SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <memory>

using namespace sdr;

namespace fm {
namespace {
constexpr double kFsMpx     = 240000.0;          // промежуточная скорость MPX
constexpr int    kDecim2    = 5;                 // MPX 240 кГц -> аудио 48 кГц
constexpr int    kAudioRate = (int)(kFsMpx / kDecim2); // 48000

// КИХ-ФНЧ (окно Хэмминга), нормирован на единичное усиление по постоянке.
std::vector<float> lowpassTaps(double cutoff_hz, double fs, int ntaps) {
    std::vector<float> h(ntaps);
    double fc = cutoff_hz / fs;
    int M = ntaps - 1;
    double sum = 0.0;
    for (int i = 0; i < ntaps; ++i) {
        double n = i - M / 2.0;
        double sinc = (std::abs(n) < 1e-9) ? 2 * fc : std::sin(2 * M_PI * fc * n) / (M_PI * n);
        double w = 0.54 - 0.46 * std::cos(2 * M_PI * i / M);
        h[i] = (float)(sinc * w);
        sum += h[i];
    }
    for (auto& x : h) x = (float)(x / sum);
    return h;
}

// Децимирующий КИХ с состоянием между блоками (считает только нужные выходы).
template <class T>
struct DecimFIR {
    std::vector<float> h;
    int D = 1;
    std::vector<T> buf;
    size_t pos = 0;

    void init(std::vector<float> taps, int decim) { h = std::move(taps); D = decim; buf.clear(); pos = 0; }

    std::vector<T> out;
    std::vector<T>& process(const T* in, size_t n) {
        if (n) buf.insert(buf.end(), in, in + n);
        out.clear();
        size_t taps = h.size();
        while (pos + taps <= buf.size()) {
            T acc = T(0);
            for (size_t k = 0; k < taps; ++k) acc += buf[pos + k] * h[k];
            out.push_back(acc);
            pos += D;
        }
        if (pos > 0) { buf.erase(buf.begin(), buf.begin() + pos); pos = 0; }
        return out;
    }
};
} // namespace

void Receiver::run(std::stop_token stop) {
    using namespace std::chrono;
    View view;
    auto& running = view.running;
    auto& scanning = view.scanning;
    auto& status = view.status;
    auto& rds = view.rds;
    auto& panorama = view.panorama;
    auto& panFreq = view.panFreq;
    auto& spec = view.spec;
    auto& audioErr = view.audioErr;
    RfConfig rf;
    Controls controls;
    float chan_width_khz = controls.width;
    float scan_start = 88, scan_stop = 108;
    // --- аудиовывод (устройство по умолчанию: в WSLg это RDP Sink -> Windows) ---
    SDL_AudioDeviceID adev = 0;
    auto openAudio = [&]() {
        if (adev) { SDL_CloseAudioDevice(adev); adev = 0; }
        SDL_AudioSpec want{}, have{};
        want.freq = kAudioRate; want.format = AUDIO_F32SYS;
        want.channels = 1; want.samples = 2048; want.callback = nullptr;
        adev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        audioErr = adev ? "" : SDL_GetError();
        if (adev) SDL_PauseAudioDevice(adev, 0);
    };
    openAudio();
    std::unique_ptr<PlutoIO> dev;
    // Запись IQ в файл (для офлайн-разработки RDS): CS16 interleaved + сайдкар.
    FILE* rec = nullptr;
    long long rec_remaining = 0, rec_total = 0;

    // --- DSP-состояние ---
    DecimFIR<std::complex<float>> dec1;
    DecimFIR<float> dec2;
    std::vector<float> rdsBuf;       // сырой MPX (до де-эмфазиса) для RDS
    double fsMpxActual = 240000;     // фактическая частота MPX (для RDS)
    auto rebuildDsp = [&]() {
        int D1 = std::max(1, (int)std::lround(rf.sample_rate_hz / kFsMpx));
        fsMpxActual = rf.sample_rate_hz / D1;
        double cutoff = chan_width_khz * 500.0; // полуполоса в Гц (= width/2 * 1000)
        dec1.init(lowpassTaps(cutoff, rf.sample_rate_hz, 63), D1);
        dec2.init(lowpassTaps(15000.0, kFsMpx, 63), kDecim2);
    };
    rebuildDsp();
    std::complex<float> prev_iq{0.f, 0.f};
    float deemph_y = 0.f;
    auto deemphAlpha = [&]() {
        double tau = (controls.deemph == 0) ? 50e-6 : 75e-6;
        return (float)(1.0 - std::exp(-1.0 / (kFsMpx * tau)));
    };
    std::future<RdsDecoder> decoding;
    uint64_t station = 0, decodingStation = 0;
    std::vector<float> hold(Nf, -200.f);
    const double kScanUsable = 0.5; // берём центральные 50% сегмента (плотнее -> ровнее стыки)
    std::vector<double> scanCenters; size_t scanIdx = 0; double scanSettleUntil = 0;
    auto closeRecording = [&] {
        if (rec) {
            bool ok = std::fclose(rec) == 0;
            rec = nullptr;
            view.saved = ok && rec_remaining == 0;
            if (!ok) status = "ошибка записи IQ";
        }
    };
    auto stopDev = [&] {
        closeRecording();
        running = scanning = false;
        if (adev) SDL_ClearQueuedAudio(adev);
        dev.reset();
        status = "остановлено";
    };
    auto startDev = [&] {
        stopDev();
        rf = controls.rf;
        ++station;
        rds.reset();
        rdsBuf.clear();
        std::fill(hold.begin(), hold.end(), -200.f);
        std::fill(spec.begin(), spec.end(), -120.f);
        dev = std::make_unique<PlutoIO>(rf, /*rx_only=*/true); // приёмник не излучает
        if (dev->open()) {
            running = true;
            status = dev->info().empty() ? "приём" : dev->info();
            rebuildDsp();
            prev_iq = {0.f, 0.f}; deemph_y = 0.f;
        } else {
            status = "ошибка: " + dev->lastError();
            dev.reset();
        }
    };

    auto stopScan = [&]() {
        scanning = false;
        if (dev) {
            dev->setBandwidth(rf.bandwidth_hz, rf.bandwidth_hz);     // вернуть узкую полосу
            dev->setFrequency(rf.rx_freq_hz, rf.rx_freq_hz);       // вернуть на станцию
            dev->flushRx();                                         // выкинуть хлам скана (без лага)
        }
        if (adev) SDL_ClearQueuedAudio(adev);
        openAudio();                                                // поднять аудио после простоя
    };
    auto startScan = [&] {
        scan_start = controls.scanStart;
        scan_stop = controls.scanStop;
        if (!running || rec || !(scan_start >= 70 && scan_start < scan_stop && scan_stop <= 108)) return;
        if (adev) SDL_ClearQueuedAudio(adev);
        double span = rf.sample_rate_hz / 1e6, step = std::max(0.3, span * kScanUsable);
        scanCenters.clear();
        for (double c = scan_start; c <= scan_stop + step * 0.5; c += step) scanCenters.push_back(c);
        for (int i = 0; i < kPanN; ++i) {
            panorama[i] = -150.f;
            panFreq[i] = scan_start + (scan_stop - scan_start) * i / (kPanN - 1);
        }
        scanIdx = 0; scanning = true; view.havePanorama = true;
        dev->setBandwidth(rf.sample_rate_hz, rf.sample_rate_hz); // широкая полоса -> плоский сегмент
        dev->setFrequency(scanCenters[0] * 1e6, scanCenters[0] * 1e6);
        dev->flushRx();
        scanSettleUntil = SDL_GetTicks() / 1000.0 + 0.10;
    };

    SampleVec rx;
    std::vector<float> demod;
    std::vector<int16_t> tmp;
    auto nextPublish = steady_clock::now();
    double audio_ok_t = 0;
    while (!stop.stop_requested()) {
        Action action = Action::None;
        {
            std::lock_guard lock(mutex_);
            controls = controls_;
            if (!pending_.empty()) {
                action = pending_.front();
                pending_.pop_front();
            }
        }
        if (action == Action::Start) startDev();
        if (action == Action::Stop) stopDev();
        if (action == Action::Scan) startScan();
        if (action == Action::CancelScan && scanning) stopScan();
        if (action == Action::Tone && adev) {
            std::vector<float> t(kAudioRate / 2);
            for (size_t i = 0; i < t.size(); ++i)
                t[i] = 0.3f * std::sin(2.f * (float)M_PI * 1000.f * i / kAudioRate);
            SDL_QueueAudio(adev, t.data(), (Uint32)(t.size() * sizeof(float)));
        }
        if (action == Action::Record && running && !scanning && !rec) {
            view.saved = false;
            rec = std::fopen("fm_capture.iq", "wb");
            if (rec) {
                FILE* meta = std::fopen("fm_capture.txt", "w");
                if (meta) {
                    std::fprintf(meta, "fs=%.0f\nfreq_hz=%.0f\nformat=cs16_interleaved\n",
                                 rf.sample_rate_hz, rf.rx_freq_hz);
                    std::fclose(meta);
                }
                rec_total = rec_remaining = (long long)(6.0 * rf.sample_rate_hz);
            } else status = "не удалось открыть fm_capture.iq";
        }
        if (running) {
            dev->setGains(controls.rf.rx_gain_db, rf.tx_gain_db);
            if (controls.rf.bandwidth_hz != rf.bandwidth_hz) {
                rf.bandwidth_hz = controls.rf.bandwidth_hz;
                if (!scanning) dev->setBandwidth(rf.bandwidth_hz, rf.bandwidth_hz);
            }
            if (chan_width_khz != controls.width) {
                chan_width_khz = controls.width;
                rebuildDsp();
            }
        }
        if (decoding.valid() && decoding.wait_for(0ms) == std::future_status::ready) {
            auto result = decoding.get();
            if (station == decodingStation) rds = result;
        }
        if (!running) std::this_thread::sleep_for(10ms);
        bool publish = action != Action::None || steady_clock::now() >= nextPublish;

        // --- свип-панорама: один шаг скана (перестройка + накопление max-hold) ---
        if (scanning && running && dev) {
            double now_s = SDL_GetTicks() / 1000.0;
            int n = dev->receive(rx, 65536, 15);
            if (now_s >= scanSettleUntil && n >= Nf) {
                std::vector<std::complex<double>> win(Nf);
                for (int i = 0; i < Nf; ++i) win[i] = {rx[i].real(), rx[i].imag()};
                auto S = fftshift(fft(win));
                double center = scanCenters[scanIdx], span = rf.sample_rate_hz / 1e6;
                for (int i = 0; i < Nf; ++i) {
                    double f = center - span / 2 + span * i / (Nf - 1);
                    if (f < scan_start || f > scan_stop) continue;
                    if (std::abs(f - center) > span * kScanUsable * 0.5) continue; // только центр сегмента
                    int bi = (int)std::lround((f - scan_start) / (scan_stop - scan_start) * (kPanN - 1));
                    if (bi >= 0 && bi < kPanN) {
                        float db = (float)(20.0 * std::log10(std::abs(S[i]) / Nf / 32768.0 + 1e-12));
                        if (db > panorama[bi]) panorama[bi] = db;
                    }
                }
                if (++scanIdx >= scanCenters.size()) stopScan();
                else { dev->setFrequency(scanCenters[scanIdx] * 1e6, scanCenters[scanIdx] * 1e6);
                       dev->flushRx(); scanSettleUntil = now_s + 0.08; }
            }
        }
        // --- приём + демодуляция (когда не сканируем) ---
        else if (running && dev) {
            int n = dev->receive(rx, 32768, 15);
            if (n > 0) {
                if (publish) {
                    double pw = 0;
                    for (int i = 0; i < n; ++i)
                        pw += (double)rx[i].real() * rx[i].real() + (double)rx[i].imag() * rx[i].imag();
                    view.level = 20.0 * std::log10(std::sqrt(pw / n) / 32768.0 + 1e-9);

                    if (n >= Nf) {
                        std::vector<std::complex<double>> win(Nf);
                        for (int i = 0; i < Nf; ++i) win[i] = {rx[i].real(), rx[i].imag()};
                        auto S = fftshift(fft(win));
                        for (int i = 0; i < Nf; ++i) {
                            float db = (float)(20.0 * std::log10(std::abs(S[i]) / Nf / 32768.0 + 1e-12));
                            hold[i] = std::max(hold[i] - 0.5f, db);
                            spec[i] = hold[i];
                        }
                    }
                }

                // Запись сырого IQ (CS16) для офлайн-разработки RDS.
                if (rec && rec_remaining > 0) {
                    int w = (int)std::min((long long)n, rec_remaining);
                    tmp.resize((size_t)w * 2);
                    for (int i = 0; i < w; ++i) {
                        tmp[2 * i]     = (int16_t)std::lround(rx[i].real());
                        tmp[2 * i + 1] = (int16_t)std::lround(rx[i].imag());
                    }
                    if (std::fwrite(tmp.data(), sizeof(int16_t), tmp.size(), rec) != tmp.size()) {
                        status = "ошибка записи IQ";
                        closeRecording();
                    } else {
                        rec_remaining -= w;
                        if (!rec_remaining) closeRecording();
                    }
                }

                for (auto& sample : rx) sample *= 1.f / 32768.f;
                const auto& mpx = dec1.process(rx.data(), rx.size());
                demod.resize(mpx.size());
                float a = deemphAlpha();
                for (size_t i = 0; i < mpx.size(); ++i) {
                    std::complex<float> d = mpx[i] * std::conj(prev_iq);
                    prev_iq = mpx[i];
                    float ang = std::atan2(d.imag(), d.real());
                    float s = ang / (float)M_PI;
                    rdsBuf.push_back(s);            // сырой MPX для RDS (до де-эмфазиса)
                    deemph_y += a * (s - deemph_y);
                    demod[i] = deemph_y;
                }
                // RDS: декодируем окно ~1.6 с (накопление PS/RT между окнами).
                if (rdsBuf.size() >= (size_t)(fsMpxActual * 1.6)) {
                    // One outstanding window at most. A slow decoder cannot stall audio.
                    if (!decoding.valid()) {
                        decodingStation = station;
                        decoding = std::async(std::launch::async,
                            [decoder = rds, window = std::move(rdsBuf), fs = fsMpxActual]() mutable {
                                decoder.decodeWindow(window, fs);
                                return decoder;
                            });
                    }
                    rdsBuf.clear();
                }

                auto& audio = dec2.process(demod.data(), demod.size());

                view.peak = 0;
                for (auto& s : audio) {
                    s *= controls.volume * 4.0f;
                    if (s > 1.f) s = 1.f; else if (s < -1.f) s = -1.f;
                    view.peak = std::max(view.peak, (double)std::abs(s));
                }

                if (adev && !audio.empty()) {
                    Uint32 queued = SDL_GetQueuedAudioSize(adev);
                    Uint32 maxq = (Uint32)(kAudioRate * sizeof(float) * 0.4);
                    if (queued > maxq * 3) SDL_ClearQueuedAudio(adev);
                    if (queued < maxq)
                        SDL_QueueAudio(adev, audio.data(), (Uint32)(audio.size() * sizeof(float)));
                }
            }
        }

        // Аудио-watchdog: в WSLg pulse-синк может «уснуть» после простоя (например
        // после скана) — очередь перестаёт убывать. Если она держится полной >1.5 с,
        // переоткрываем устройство, чтобы возобновить воспроизведение.
        {
            double nowt = SDL_GetTicks() / 1000.0;
            if (running && adev && !scanning) {
                Uint32 q = SDL_GetQueuedAudioSize(adev);
                Uint32 maxq = (Uint32)(kAudioRate * sizeof(float) * 0.4);
                if (q < maxq * 9 / 10) audio_ok_t = nowt;        // очередь убывает -> живо
                else if (nowt - audio_ok_t > 1.5) { openAudio(); audio_ok_t = nowt; } // встало -> kick
            } else {
                audio_ok_t = nowt;
            }
        }
        if (publish) {
            nextPublish = steady_clock::now() + 16ms;
            view.audio = adev != 0;
            view.queuedMs = adev ? 1000. * SDL_GetQueuedAudioSize(adev) / (sizeof(float) * kAudioRate) : 0;
            view.progress = scanning ? float(scanIdx) / scanCenters.size() : 0;
            view.recording = rec != nullptr;
            view.recorded = rec ? 100. * (rec_total - rec_remaining) / rec_total : 0;
            std::lock_guard lock(mutex_);
            published_ = view;
        }
    }
    stopDev();
    if (adev) SDL_CloseAudioDevice(adev);
}
} // namespace fm
