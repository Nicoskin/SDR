// Spectrum Probe — минимальный диагностический инструмент.
// Только настройки SDR + спектр (линия в dBFS + водопад). Без чата/OFDM/MAC.
// Цель: быстро проверить, что Pluto реально принимает и спектр живой.
#include "transport/pluto_io.h"
#include "core/runtime_config.h"
#include "dsp/fft.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include "implot.h"

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using namespace sdr;

namespace {

bool enumCombo(const char* label, int* cur, const char* const* items, int n) {
    bool ch = false;
    if (ImGui::BeginCombo(label, items[*cur])) {
        for (int i = 0; i < n; ++i) {
            bool sel = (*cur == i);
            if (ImGui::Selectable(items[i], sel)) { *cur = i; ch = true; }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return ch;
}

// Max-hold спектр блока в dBFS (абсолютные, относительно полной шкалы int16).
void computeSpectrum(const SampleVec& blk, int N, std::vector<float>& outDb) {
    outDb.assign(N, -200.0f);
    auto one = [&](int start) {
        std::vector<std::complex<double>> win(N, {0.0, 0.0});
        for (int i = 0; i < N; ++i) {
            int idx = start + i;
            if (idx >= 0 && idx < (int)blk.size())
                win[i] = {blk[idx].real(), blk[idx].imag()};
        }
        auto spec = fftshift(fft(win));
        for (int i = 0; i < N && i < (int)spec.size(); ++i) {
            float db = (float)(20.0 * std::log10(std::abs(spec[i]) / N / 32768.0 + 1e-12));
            if (db > outDb[i]) outDb[i] = db;
        }
    };
    bool any = false;
    for (int start = 0; start + N <= (int)blk.size(); start += N) { one(start); any = true; }
    if (!any) one(0);
}

} // namespace

int main(int argc, char** argv) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("SDR Spectrum Probe",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1100, 760,
        (SDL_WindowFlags)(SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI));
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1,
        SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "spectrum_probe.ini"; // свой layout, не общий с основным приложением
    ImGui::StyleColorsDark();
    {
        static const char* fonts[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        };
        const ImWchar* r = io.Fonts->GetGlyphRangesCyrillic();
        for (auto* f : fonts) if (io.Fonts->AddFontFromFileTTF(f, 17.0f, nullptr, r)) break;
    }
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    // --- состояние ---
    RfConfig rf;
    rf.rx_freq_hz = 2.412e9;        // WiFi-канал 1 по умолчанию
    rf.tx_freq_hz = 2.412e9;
    rf.sample_rate_hz = 20e6;       // широкая полоса, чтобы видеть WiFi
    rf.bandwidth_hz = 18e6;
    rf.rx_gain_db = 50;
    char uri[128]; std::snprintf(uri, sizeof(uri), "%s", "ip:192.168.2.1");

    std::unique_ptr<PlutoIO> dev;
    bool running = false;
    std::string status = "не запущено";

    static const char* fftItems[] = {"256", "512", "1024", "2048"};
    static const int fftVals[] = {256, 512, 1024, 2048};
    int fftIdx = 1;                 // 512
    static const char* lbItems[] = {"выкл", "цифровой TX→RX", "RF"};
    int lb = 0;

    int N = fftVals[fftIdx];
    int rows = 200;
    std::vector<float> waterfall(rows * N, -120.0f);
    std::vector<float> current(N, -120.0f);
    std::vector<float> freqAxis(N, 0.0f);
    float db_min = -100.0f, db_max = -20.0f;
    bool paused = false;
    double level_dbfs = -120;
    int scroll_fps = 20; // скорость прокрутки водопада, строк/с
    auto last_scroll = std::chrono::steady_clock::now();

    auto rebuildAxis = [&]() {
        double f0 = rf.rx_freq_hz / 1e6, span = rf.sample_rate_hz / 1e6;
        for (int i = 0; i < N; ++i)
            freqAxis[i] = (float)(f0 - span / 2 + span * i / (N - 1));
    };
    rebuildAxis();

    bool open = true;
    while (open) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL2_ProcessEvent(&e);
            if (e.type == SDL_QUIT) open = false;
            if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE &&
                e.window.windowID == SDL_GetWindowID(window)) open = false;
        }

        // --- приём + спектр ---
        if (running && dev) {
            SampleVec rx;
            int n = dev->receive(rx, 262144, 0); // неблокирующе
            if (n > 0) {
                double pw = 0;
                for (int i = 0; i < n; ++i)
                    pw += (double)rx[i].real()*rx[i].real() + (double)rx[i].imag()*rx[i].imag();
                level_dbfs = 20.0 * std::log10(std::sqrt(pw / n) / 32768.0 + 1e-9);
                std::vector<float> cur;
                computeSpectrum(rx, N, cur);
                current = cur;
                auto now = std::chrono::steady_clock::now();
                int interval = 1000 / std::max(1, scroll_fps);
                if (!paused &&
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scroll).count() >= interval) {
                    last_scroll = now;
                    for (int r = rows - 1; r > 0; --r)
                        std::copy_n(&waterfall[(r - 1) * N], N, &waterfall[r * N]);
                    std::copy(cur.begin(), cur.end(), waterfall.begin());
                }
            }
            dev->setGains(rf.rx_gain_db, rf.tx_gain_db); // живое усиление
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        // ---------- окно настроек ----------
        ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(360, 740), ImGuiCond_FirstUseEver);
        ImGui::Begin("Настройки SDR");

        ImGui::InputText("URI", uri, sizeof(uri));
        ImGui::TextDisabled("usb:X.Y.Z (см. SoapySDRUtil --find) или ip:192.168.2.1");

        double f = rf.rx_freq_hz / 1e6, sr = rf.sample_rate_hz / 1e6, bw = rf.bandwidth_hz / 1e6;
        if (ImGui::InputDouble("Частота RX, МГц", &f, 1.0, 10.0, "%.6g")) { rf.rx_freq_hz = rf.tx_freq_hz = f * 1e6; rebuildAxis(); }
        if (ImGui::InputDouble("Sample rate, МГц", &sr, 1.0, 5.0, "%.6g")) { rf.sample_rate_hz = sr * 1e6; rebuildAxis(); }
        if (ImGui::InputDouble("Полоса, МГц", &bw, 1.0, 5.0, "%.6g")) rf.bandwidth_hz = bw * 1e6;
        ImGui::InputDouble("RX gain, дБ", &rf.rx_gain_db, 1.0, 5.0, "%g");
        enumCombo("Loopback", &lb, lbItems, 3);

        if (enumCombo("Размер FFT", &fftIdx, fftItems, 4)) {
            N = fftVals[fftIdx];
            waterfall.assign(rows * N, -120.0f);
            current.assign(N, -120.0f);
            freqAxis.assign(N, 0.0f);
            rebuildAxis();
        }
        ImGui::DragFloatRange2("Чувствительность, дБ", &db_min, &db_max, 1.0f, -180.0f, 10.0f, "мин %.0f", "макс %.0f");
        ImGui::SliderInt("Скорость прокрутки", &scroll_fps, 1, 60, "%d стр/с");
        ImGui::Checkbox("Пауза водопада", &paused);

        ImGui::Separator();
        if (!running) {
            if (ImGui::Button("Старт", ImVec2(-1, 0))) {
                rf.pluto_uri = uri;
                rf.pluto_loopback = lb;
                dev = std::make_unique<PlutoIO>(rf);
                if (dev->open()) { running = true; status = dev->info(); }
                else { status = "ОШИБКА: " + dev->lastError(); dev.reset(); }
            }
        } else {
            if (ImGui::Button("Стоп", ImVec2(-1, 0))) { dev->close(); dev.reset(); running = false; status = "остановлено"; }
        }

        ImGui::Separator();
        ImGui::Text("Состояние:");
        ImGui::TextWrapped("%s", status.c_str());
        if (running) {
            ImGui::Text("Уровень RX: %.1f дБFS", level_dbfs);
            if (level_dbfs < -90) ImGui::TextColored(ImVec4(1,0.8f,0.3f,1), "очень низкий — нет сигнала/антенны?");
            ImGui::TextDisabled("loopback>0 отключает антенну (видно только свой TX)");
        }
        ImGui::End();

        // ---------- окно спектра ----------
        ImGui::SetNextWindowPos(ImVec2(380, 10), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(700, 740), ImGuiCond_FirstUseEver);
        ImGui::Begin("Спектр");
        if (ImPlot::BeginPlot("Текущий спектр", ImVec2(-1, 240))) {
            ImPlot::SetupAxes("МГц", "дБFS");
            ImPlot::SetupAxisLimits(ImAxis_Y1, -130, 0, ImPlotCond_Once);
            ImPlot::PlotLine("RX", freqAxis.data(), current.data(), N);
            ImPlot::EndPlot();
        }
        // Палитра «радуга»: слабые — синие, сильные — красные.
        ImPlot::PushColormap(ImPlotColormap_Jet);
        if (ImPlot::BeginPlot("Водопад", ImVec2(-1, -1),
                              ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText)) {
            ImPlot::SetupAxes("частота", "время",
                              ImPlotAxisFlags_NoDecorations, ImPlotAxisFlags_NoDecorations);
            ImPlot::PlotHeatmap("##wf", waterfall.data(), rows, N, db_min, db_max, nullptr,
                                ImPlotPoint(0, 0), ImPlotPoint(1, 1));
            ImPlot::EndPlot();
        }
        ImPlot::PopColormap();
        ImGui::End();

        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 20, 23, 26, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    if (dev) dev->close();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
