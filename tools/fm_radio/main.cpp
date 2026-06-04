// FM Radio — приёмник WBFM-вещания (моно) на ADALM-Pluto.
// Тракт: IQ @Fs -> дециматор ×D1 (MPX 240 кГц) -> ЧМ-дискриминатор ->
//        де-эмфазис 50/75 мкс -> НЧ 15 кГц + дециматор ×5 (48 кГц) -> SDL_audio.
// Fs выбирается из кратных 240 кГц (промежуточный MPX и аудио фиксированы).
// Есть выбор устройства аудиовывода, тест-тон, настройка полосы и усиления,
// спектр RF для поиска станций.
//
// ВНИМАНИЕ: вещательный FM 88–108 МГц ниже штатного диапазона Pluto (325 МГц).
// На AD9361 достижимо 70 МГц–6 ГГц только при разблокированной прошивке.
#include "transport/pluto_io.h"
#include "core/runtime_config.h"
#include "dsp/fft.h"
#include "rds/rds.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include "implot.h"

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace sdr;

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

    std::vector<T> process(const T* in, size_t n) {
        buf.insert(buf.end(), in, in + n);
        std::vector<T> out;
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

bool sliderFreq(double* mhz) {
    float f = (float)*mhz;
    bool ch = false;
    ImGui::SetNextItemWidth(-90);
    if (ImGui::SliderFloat("##freq", &f, 87.5f, 108.0f, "%.1f МГц")) { *mhz = f; ch = true; }
    ImGui::SameLine();
    if (ImGui::Button("-0.1")) { *mhz = std::max(70.0, *mhz - 0.1); ch = true; }
    ImGui::SameLine();
    if (ImGui::Button("+0.1")) { *mhz = std::min(108.0, *mhz + 0.1); ch = true; }
    return ch;
}

} // namespace

int main(int argc, char** argv) {
    // В WSL SDL по умолчанию может выбрать ALSA (никуда не выводит). PulseAudio
    // через WSLg проксирует звук в Windows. Форсируем pulse, если есть сервер и
    // пользователь сам не задал драйвер.
    if (!SDL_getenv("SDL_AUDIODRIVER") && SDL_getenv("PULSE_SERVER"))
        SDL_setenv("SDL_AUDIODRIVER", "pulseaudio", 1);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_AUDIO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("FM Radio",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1300, 884, // +30%
        (SDL_WindowFlags)(SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI));
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1,
        SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "config/fm_radio.ini";
    ImGui::StyleColorsDark();
    {
        static const char* fonts[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        };
        const ImWchar* r = io.Fonts->GetGlyphRangesCyrillic();
        for (auto* f : fonts) if (io.Fonts->AddFontFromFileTTF(f, 18.0f, nullptr, r)) break;
    }
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    // --- аудиовывод (устройство по умолчанию: в WSLg это RDP Sink -> Windows) ---
    SDL_AudioDeviceID adev = 0;
    std::string audioErr;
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

    // --- настройки RF ---
    RfConfig rf;
    rf.rx_freq_hz = 100.0e6;
    rf.tx_freq_hz = 100.0e6;
    rf.sample_rate_hz = 2400000.0;
    rf.bandwidth_hz = 300000;
    rf.rx_gain_db = 60;
    rf.tx_gain_db = -89;           // минимум — приёмник не излучает
    rf.pluto_loopback = 0;
    char uri[128]; std::snprintf(uri, sizeof(uri), "%s", "ip:192.168.2.1");
    double freq_mhz = rf.rx_freq_hz / 1e6;
    float volume = 0.6f;
    int deemph = 0;                // 0 = 50 мкс, 1 = 75 мкс
    float chan_width_khz = 180.f;  // слышимая полоса (цифровой канальный фильтр)

    // Fs: узкие (кратные 240 кГц) — для звука; широкие — режим ОБЗОРА (видно все
    // станции в спектре, звук шумный/неточный, для прослушивания вернуть ≤2.88).
    static const char* fsItems[] = {"1.2 МГц", "1.44 МГц", "1.92 МГц", "2.4 МГц", "2.88 МГц",
                                    "5 МГц (обзор)"};
    static const double fsVals[] = {1200000, 1440000, 1920000, 2400000, 2880000, 5000000};
    int fsIdx = 3; // 2.4 МГц

    std::unique_ptr<PlutoIO> dev;
    bool running = false;
    std::string status = "не запущено";

    // Запись IQ в файл (для офлайн-разработки RDS): CS16 interleaved + сайдкар.
    FILE* rec = nullptr;
    long long rec_remaining = 0, rec_total = 0;

    // --- DSP-состояние ---
    DecimFIR<std::complex<float>> dec1;
    DecimFIR<float> dec2;
    RdsDecoder rds;                  // живой RDS-декодер (имя станции + радиотекст)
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
        double tau = (deemph == 0) ? 50e-6 : 75e-6;
        return (float)(1.0 - std::exp(-1.0 / (kFsMpx * tau)));
    };

    // --- спектр RF ---
    const int Nf = 512;
    std::vector<float> spec(Nf, -120.f), hold(Nf, -200.f), faxis(Nf, 0.f);
    auto rebuildAxis = [&]() {
        double f0 = rf.rx_freq_hz / 1e6, span = rf.sample_rate_hz / 1e6;
        for (int i = 0; i < Nf; ++i) faxis[i] = (float)(f0 - span / 2 + span * i / (Nf - 1));
    };
    rebuildAxis();
    double rx_level_db = -120, audio_peak = 0;

    // --- свип-панорама всего диапазона ---
    float scan_start = 88.0f, scan_stop = 108.0f;
    const int kPanN = 1200;
    const double kScanUsable = 0.5; // берём центральные 50% сегмента (плотнее -> ровнее стыки)
    std::vector<float> panorama(kPanN, -150.f), panFreq(kPanN, 0.f);
    bool have_panorama = false, scanning = false;
    std::vector<double> scanCenters; size_t scanIdx = 0; double scanSettleUntil = 0;

    auto startDev = [&]() {
        rf.rx_freq_hz = freq_mhz * 1e6;
        rf.tx_freq_hz = rf.rx_freq_hz;
        rf.pluto_uri = uri;
        dev = std::make_unique<PlutoIO>(rf, /*rx_only=*/true); // приёмник не излучает
        if (dev->open()) {
            running = true;
            status = dev->info().empty() ? "приём" : dev->info();
            rebuildDsp();
            prev_iq = {0.f, 0.f}; deemph_y = 0.f;
            rds.reset(); rdsBuf.clear();
            if (adev) SDL_ClearQueuedAudio(adev);
            rebuildAxis();
        } else {
            status = "ошибка: " + dev->lastError();
            dev.reset();
        }
    };
    auto stopDev = [&]() {
        running = false; dev.reset(); status = "остановлено";
        if (adev) SDL_ClearQueuedAudio(adev);
    };
    auto restartIfRunning = [&]() { if (running) { stopDev(); startDev(); } };

    auto stopScan = [&]() {
        scanning = false;
        if (dev) {
            dev->setBandwidth(rf.bandwidth_hz, rf.bandwidth_hz);     // вернуть узкую полосу
            dev->setFrequency(freq_mhz * 1e6, freq_mhz * 1e6);       // вернуть на станцию
            dev->flushRx();                                         // выкинуть хлам скана (без лага)
        }
        if (adev) SDL_ClearQueuedAudio(adev);
        openAudio();                                                // поднять аудио после простоя
    };
    auto startScan = [&]() {
        if (!running || !dev) return;
        double span = rf.sample_rate_hz / 1e6, step = std::max(0.3, span * kScanUsable);
        scanCenters.clear();
        for (double c = scan_start; c <= scan_stop + step * 0.5; c += step) scanCenters.push_back(c);
        for (int i = 0; i < kPanN; ++i) {
            panorama[i] = -150.f;
            panFreq[i] = scan_start + (scan_stop - scan_start) * i / (kPanN - 1);
        }
        scanIdx = 0; scanning = true; have_panorama = true;
        dev->setBandwidth(rf.sample_rate_hz, rf.sample_rate_hz); // широкая полоса -> плоский сегмент
        dev->setFrequency(scanCenters[0] * 1e6, scanCenters[0] * 1e6);
        dev->flushRx();
        scanSettleUntil = SDL_GetTicks() / 1000.0 + 0.10;
    };

    bool open = true;
    while (open) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL2_ProcessEvent(&e);
            if (e.type == SDL_QUIT) open = false;
            if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE &&
                e.window.windowID == SDL_GetWindowID(window)) open = false;
        }

        // --- свип-панорама: один шаг скана (перестройка + накопление max-hold) ---
        if (scanning && running && dev) {
            double now_s = SDL_GetTicks() / 1000.0;
            SampleVec rx; int n = dev->receive(rx, 65536, 0);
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
            SampleVec rx;
            int n = dev->receive(rx, 131072, 0);
            if (n > 0) {
                double pw = 0;
                for (int i = 0; i < n; ++i)
                    pw += (double)rx[i].real() * rx[i].real() + (double)rx[i].imag() * rx[i].imag();
                rx_level_db = 20.0 * std::log10(std::sqrt(pw / n) / 32768.0 + 1e-9);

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

                // Запись сырого IQ (CS16) для офлайн-разработки RDS.
                if (rec && rec_remaining > 0) {
                    int w = (int)std::min((long long)n, rec_remaining);
                    static std::vector<int16_t> tmp;
                    tmp.resize((size_t)w * 2);
                    for (int i = 0; i < w; ++i) {
                        tmp[2 * i]     = (int16_t)std::lround(rx[i].real());
                        tmp[2 * i + 1] = (int16_t)std::lround(rx[i].imag());
                    }
                    std::fwrite(tmp.data(), sizeof(int16_t), tmp.size(), rec);
                    rec_remaining -= w;
                    if (rec_remaining <= 0) { std::fclose(rec); rec = nullptr; }
                }

                std::vector<std::complex<float>> iq(n);
                for (int i = 0; i < n; ++i)
                    iq[i] = { rx[i].real() / 32768.f, rx[i].imag() / 32768.f };

                auto mpx = dec1.process(iq.data(), iq.size());

                std::vector<float> demod(mpx.size());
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
                    rds.decodeWindow(rdsBuf, fsMpxActual);
                    rdsBuf.clear();
                }

                auto audio = dec2.process(demod.data(), demod.size());

                audio_peak = 0;
                for (auto& s : audio) {
                    s *= volume * 4.0f;
                    if (s > 1.f) s = 1.f; else if (s < -1.f) s = -1.f;
                    audio_peak = std::max(audio_peak, (double)std::abs(s));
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
            static double audio_ok_t = 0; double nowt = SDL_GetTicks() / 1000.0;
            if (running && adev && !scanning) {
                Uint32 q = SDL_GetQueuedAudioSize(adev);
                Uint32 maxq = (Uint32)(kAudioRate * sizeof(float) * 0.4);
                if (q < maxq * 9 / 10) audio_ok_t = nowt;        // очередь убывает -> живо
                else if (nowt - audio_ok_t > 1.5) { openAudio(); audio_ok_t = nowt; } // встало -> kick
            } else {
                audio_ok_t = nowt;
            }
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        int winW = 0, winH = 0; SDL_GetWindowSize(window, &winW, &winH);
        const float leftW = 360.0f;
        const ImGuiWindowFlags pin = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse;

        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("FM-приёмник", nullptr, pin);

        ImGui::InputText("URI", uri, sizeof(uri));
        ImGui::TextDisabled("usb:X.Y.Z или ip:192.168.2.1");
        ImGui::Spacing();

        // Частота: выбор не перестраивает сразу — только по кнопке «Настроиться».
        ImGui::TextUnformatted("Частота (выбор)");
        sliderFreq(&freq_mhz);
        double fm = freq_mhz;
        if (ImGui::InputDouble("МГц##fin", &fm, 0.1, 1.0, "%.1f")) freq_mhz = std::clamp(fm, 70.0, 108.0);
        bool tuned = running && std::abs(rf.rx_freq_hz / 1e6 - freq_mhz) < 1e-6;
        char btn[64]; std::snprintf(btn, sizeof btn, "Настроиться: %.1f МГц", freq_mhz);
        ImGui::BeginDisabled(tuned);
        if (ImGui::Button(btn, ImVec2(-1, 0))) { if (running) restartIfRunning(); }
        ImGui::EndDisabled();

        // Полоса/Fs.
        if (ImGui::Combo("Полоса Fs", &fsIdx, fsItems, IM_ARRAYSIZE(fsItems))) {
            rf.sample_rate_hz = fsVals[fsIdx];
            rebuildDsp(); rebuildAxis(); restartIfRunning();
        }
        float bw = (float)(rf.bandwidth_hz / 1000.0);
        if (ImGui::SliderFloat("Аналог. полоса, кГц", &bw, 100.f, 6000.f, "%.0f")) {
            rf.bandwidth_hz = bw * 1000.0; restartIfRunning();
        }
        // Цифровой канальный фильтр (мгновенно, без перезапуска). Узкая полоса
        // режет шум и соседние станции по краям; ниже ~120 кГц пропадёт RDS.
        if (ImGui::SliderFloat("Слышимая полоса, кГц", &chan_width_khz, 100.f, 220.f, "%.0f"))
            rebuildDsp();

        float g = (float)rf.rx_gain_db;
        if (ImGui::SliderFloat("Усиление RX, дБ", &g, 0.f, 73.f, "%.0f")) rf.rx_gain_db = g;
        ImGui::SliderFloat("Громкость", &volume, 0.f, 1.f, "%.2f");
        static const char* deItems[] = {"50 мкс (РФ/ЕС)", "75 мкс (США)"};
        ImGui::Combo("Де-эмфазис", &deemph, deItems, 2);

        ImGui::Spacing();
        if (!running) {
            if (ImGui::Button("Старт", ImVec2(-1, 0))) startDev();
        } else {
            if (ImGui::Button("Стоп", ImVec2(-1, 0))) stopDev();
        }

        // --- свип-панорама ---
        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextUnformatted("Панорама диапазона");
        ImGui::SetNextItemWidth(64); ImGui::InputFloat("от##scl", &scan_start, 0, 0, "%.1f");
        ImGui::SameLine(); ImGui::SetNextItemWidth(64); ImGui::InputFloat("до, МГц##sch", &scan_stop, 0, 0, "%.1f");
        if (!scanning) {
            ImGui::BeginDisabled(!running);
            if (ImGui::Button("Сканировать диапазон", ImVec2(-1, 0))) startScan();
            ImGui::EndDisabled();
            if (!running) ImGui::TextDisabled("(сначала «Старт»)");
            else ImGui::TextDisabled("во время скана звук молчит");
        } else {
            float pr = scanCenters.empty() ? 0.f : (float)scanIdx / scanCenters.size();
            ImGui::ProgressBar(pr, ImVec2(-1, 0), "сканирую…");
            if (ImGui::Button("Стоп скан", ImVec2(-1, 0))) stopScan();
        }

        // --- аудио ---
        ImGui::Spacing(); ImGui::Separator();
        if (ImGui::Button("Тест-тон 1 кГц") && adev) {
            std::vector<float> t(kAudioRate / 2);
            for (size_t i = 0; i < t.size(); ++i)
                t[i] = 0.3f * std::sin(2.f * (float)M_PI * 1000.f * i / kAudioRate);
            SDL_QueueAudio(adev, t.data(), (Uint32)(t.size() * sizeof(float)));
        }
        if (!adev) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "аудио не открыто: %s", audioErr.c_str());

        // Запись IQ для разработки RDS.
        ImGui::Spacing();
        if (!rec) {
            if (ImGui::Button("Записать IQ 6с (для RDS)") && running) {
                rec = std::fopen("fm_capture.iq", "wb");
                if (rec) {
                    FILE* meta = std::fopen("fm_capture.txt", "w");
                    if (meta) {
                        std::fprintf(meta, "fs=%.0f\nfreq_hz=%.0f\nformat=cs16_interleaved\n",
                                     rf.sample_rate_hz, rf.rx_freq_hz);
                        std::fclose(meta);
                    }
                    rec_total = rec_remaining = (long long)(6.0 * rf.sample_rate_hz);
                }
            }
            if (rec_total > 0) ImGui::TextDisabled("сохранено: fm_capture.iq");
        } else {
            ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "запись IQ: %.0f%%",
                               100.0 * (rec_total - rec_remaining) / rec_total);
        }

        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextWrapped("%s", status.c_str());
        ImGui::Text("Уровень RX: %.1f дБFS", rx_level_db);
        ImGui::Text("Аудио пик: %.2f", audio_peak);
        if (adev)
            ImGui::Text("Очередь аудио: %.0f мс",
                        1000.0 * SDL_GetQueuedAudioSize(adev) / (sizeof(float) * kAudioRate));
        float sig = (float)std::clamp((rx_level_db + 80.0) / 60.0, 0.0, 1.0);
        ImGui::ProgressBar(sig, ImVec2(-1, 0), "сигнал");

        // --- RDS: имя станции + радиотекст ---
        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextUnformatted("RDS");
        std::string psName = rds.ps();
        while (!psName.empty() && psName.back() == ' ') psName.pop_back();
        if (!psName.empty())
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1), "Станция: %s", psName.c_str());
        else
            ImGui::TextDisabled("Станция: (ожидание RDS…)");
        if (rds.pi() >= 0) ImGui::Text("PI: 0x%04X   групп: %d", rds.pi(), rds.groups());
        std::string rt = rds.rt();
        if (!rt.empty()) ImGui::TextWrapped("Текст: %s", rt.c_str());

        ImGui::End();

        // ---------- спектр RF ----------
        ImGui::SetNextWindowPos(ImVec2(leftW, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2((float)winW - leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("Спектр RF", nullptr, pin);

        // Панорама всего диапазона (если был скан) — сверху.
        if (have_panorama) {
            ImGui::TextDisabled("Панорама %.1f–%.1f МГц (max-hold по скану); пики = станции",
                                scan_start, scan_stop);
            if (ImPlot::BeginPlot("##pano", ImVec2(-1, winH * 0.42f))) {
                ImPlot::SetupAxes("МГц", "дБFS");
                ImPlot::SetupAxisLimits(ImAxis_Y1, -120, 0, ImPlotCond_Once);
                ImPlot::SetupAxisLimits(ImAxis_X1, scan_start, scan_stop, ImPlotCond_Once); // Once -> можно зумить по X
                ImPlot::PlotLine("панорама", panFreq.data(), panorama.data(), kPanN);
                double cf = freq_mhz; ImPlot::PlotInfLines("выбрано", &cf, 1);
                ImPlot::EndPlot();
            }
            ImGui::Separator();
        }

        ImGui::TextDisabled("Текущий обзор %.2f МГц; слышимая полоса %.0f кГц (между ─ ─)",
                            rf.sample_rate_hz / 1e6, chan_width_khz);
        if (ImPlot::BeginPlot("##rf", ImVec2(-1, -1))) {
            ImPlot::SetupAxes("МГц", "дБFS");
            ImPlot::SetupAxisLimits(ImAxis_Y1, -120, 0, ImPlotCond_Once);
            ImPlot::PlotLine("спектр", faxis.data(), spec.data(), Nf);
            double cf = freq_mhz; // выбранная (нажми «Настроиться» чтобы перейти)
            ImPlot::PlotInfLines("выбрано", &cf, 1);
            // Границы слышимой полосы (канальный фильтр) — что реально слушаем.
            double edges[2] = { freq_mhz - chan_width_khz / 2000.0,
                                freq_mhz + chan_width_khz / 2000.0 };
            ImPlot::PlotInfLines("края канала", edges, 2);
            ImPlot::EndPlot();
        }
        ImGui::End();

        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 20, 20, 24, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    stopDev();
    if (adev) SDL_CloseAudioDevice(adev);
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
