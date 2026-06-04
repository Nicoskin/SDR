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

} // namespace

int main(int argc, char** argv) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("Spectrum",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1100, 760,
        (SDL_WindowFlags)(SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI));
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1,
        SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "config/spectrum_probe.ini"; // layout в папке config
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
    rf.rx_freq_hz = 2400e6;         // 2400 МГц
    rf.tx_freq_hz = 2400e6;
    rf.sample_rate_hz = 10000e3;    // 10000 кГц
    rf.bandwidth_hz = 8000e3;       // 8000 кГц
    rf.rx_gain_db = 35;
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
    int rows_target = 120, rows = 120;          // высота водопада (регулируется)
    std::vector<float> waterfall(rows * N, -120.0f);
    std::vector<float> current(N, -120.0f);
    std::vector<float> freqAxis(N, 0.0f);
    std::vector<float> hold(N, -200.0f);         // max-hold между строками
    double acc = 0.0;                            // накопленные отсчёты до строки
    float db_min = -100.0f, db_max = -20.0f;
    bool paused = false;
    double level_dbfs = -120;
    std::vector<float> iqx, iqy; // сырое IQ-облако (I/Q скаттер)
    int rows_per_sec = 30;                        // скорость прокрутки, строк/с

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

        // --- приём + спектр (STFT max-hold, прокрутка в строках/сек) ---
        if (running && dev) {
            SampleVec rx;
            int n = dev->receive(rx, 65536, 0); // неблокирующе, ограниченно (легче по CPU)
            if (n > 0) {
                double pw = 0;
                for (int i = 0; i < n; ++i)
                    pw += (double)rx[i].real()*rx[i].real() + (double)rx[i].imag()*rx[i].imag();
                level_dbfs = 20.0 * std::log10(std::sqrt(pw / n) / 32768.0 + 1e-9);

                // Сырое IQ-облако: прорежаем до ~512 точек, нормируем к полной шкале.
                int istep = std::max(1, n / 512);
                iqx.clear(); iqy.clear();
                for (int i = 0; i < n; i += istep) { iqx.push_back(rx[i].real() / 32768.f); iqy.push_back(rx[i].imag() / 32768.f); }

                double sr = rf.sample_rate_hz; if (sr <= 0) sr = 1e6;
                double spr = std::max((double)N, sr / std::max(1, rows_per_sec));
                auto fold = [&](int start) {
                    std::vector<std::complex<double>> win(N, {0.0, 0.0});
                    for (int i = 0; i < N; ++i) { int idx = start + i; if (idx < (int)rx.size()) win[i] = {rx[idx].real(), rx[idx].imag()}; }
                    auto spec = fftshift(fft(win));
                    for (int i = 0; i < N; ++i) { float db = (float)(20.0*std::log10(std::abs(spec[i])/N/32768.0 + 1e-12)); if (db > hold[i]) hold[i] = db; }
                };
                int last_start = (int)rx.size() - N;
                if (last_start < 0) { fold(0); acc += rx.size(); }
                for (int start = 0; start <= last_start; start += N) {
                    fold(start); acc += N;
                    if (acc >= spr) {
                        current = hold;
                        if (!paused) {
                            if (rows_target != rows) { rows = std::clamp(rows_target, 10, 6000); waterfall.assign((size_t)rows * N, -120.0f); }
                            for (int r = rows - 1; r > 0; --r) std::copy_n(&waterfall[(r - 1) * N], N, &waterfall[r * N]);
                            std::copy(hold.begin(), hold.end(), waterfall.begin());
                        }
                        std::fill(hold.begin(), hold.end(), -200.0f);
                        acc -= spr;
                    }
                }
            }
            dev->setGains(rf.rx_gain_db, rf.tx_gain_db); // живое усиление
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        // Раскладка: настройки прижаты к левому краю, спектр — остальное.
        int winW = 0, winH = 0;
        SDL_GetWindowSize(window, &winW, &winH);
        const float leftW = 360.0f;
        const ImGuiWindowFlags pinFlags =
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse;

        // ---------- окно настроек (слева) ----------
        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("Настройки SDR", nullptr, pinFlags);
        ImGui::PushItemWidth(150.0f); // узкие поля, чтобы подписи влезали

        ImGui::InputText("URI", uri, sizeof(uri));
        ImGui::TextDisabled("usb:X.Y.Z (SoapySDRUtil --find) или ip:192.168.2.1");

        double f = rf.rx_freq_hz / 1e6, srk = rf.sample_rate_hz / 1e3, bwk = rf.bandwidth_hz / 1e3;
        if (ImGui::InputDouble("Частота RX, МГц", &f, 1.0, 10.0, "%.6g")) { rf.rx_freq_hz = rf.tx_freq_hz = f * 1e6; rebuildAxis(); }
        if (ImGui::InputDouble("Sample rate, кГц", &srk, 10.0, 100.0, "%.9g")) { rf.sample_rate_hz = srk * 1e3; rebuildAxis(); }
        if (ImGui::InputDouble("Полоса, кГц", &bwk, 10.0, 100.0, "%.9g")) rf.bandwidth_hz = bwk * 1e3;
        if (ImGui::InputDouble("RX gain, дБ (0..73)", &rf.rx_gain_db, 1.0, 5.0, "%g"))
            rf.rx_gain_db = std::clamp(rf.rx_gain_db, 0.0, 73.0);
        enumCombo("Loopback", &lb, lbItems, 3);

        if (enumCombo("Размер FFT", &fftIdx, fftItems, 4)) {
            N = fftVals[fftIdx];
            waterfall.assign((size_t)rows * N, -120.0f);
            current.assign(N, -120.0f);
            freqAxis.assign(N, 0.0f);
            hold.assign(N, -200.0f); acc = 0.0;
            rebuildAxis();
        }
        ImGui::TextUnformatted("Чувствительность, дБ");
        ImGui::SetNextItemWidth(-1);
        ImGui::DragFloatRange2("##sens", &db_min, &db_max, 1.0f, -180.0f, 10.0f, "мин %.0f", "макс %.0f");

        // Строки и скорость (ползунок + ручной ввод), макс ~ SR/FFT.
        int hardMax = std::clamp((int)(rf.sample_rate_hz / std::max(1, N)), 10, 6000);
        auto sliderInput = [](const char* label, int* v, int lo, int hi) -> bool {
            bool ch = false;
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            std::string sid = std::string("##s") + label;
            if (ImGui::SliderInt(sid.c_str(), v, lo, hi)) ch = true;
            ImGui::SameLine(); ImGui::SetNextItemWidth(72.0f);
            if (ImGui::InputInt(label, v, 0, 0)) ch = true;
            *v = std::clamp(*v, lo, hi);
            return ch;
        };
        rows_target = std::clamp(rows_target, 10, hardMax);
        sliderInput("Строк##rows", &rows_target, 10, hardMax);
        rows_per_sec = std::clamp(rows_per_sec, 1, hardMax);
        sliderInput("Скорость, стр/с##spd", &rows_per_sec, 1, hardMax);
        ImGui::Checkbox("Пауза водопада", &paused);

        ImGui::Separator();
        if (!running) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.22f, 1.0f)); // зелёный
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.70f, 0.28f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.16f, 0.45f, 0.18f, 1.0f));
            if (ImGui::Button("Старт", ImVec2(-1, 0))) {
                rf.pluto_uri = uri;
                rf.pluto_loopback = lb;
                dev = std::make_unique<PlutoIO>(rf);
                if (dev->open()) { running = true; status = dev->info(); }
                else { status = "ОШИБКА: " + dev->lastError(); dev.reset(); }
            }
            ImGui::PopStyleColor(3);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.18f, 1.0f)); // красный
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.80f, 0.24f, 0.24f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.50f, 0.14f, 0.14f, 1.0f));
            if (ImGui::Button("Стоп", ImVec2(-1, 0))) { dev->close(); dev.reset(); running = false; status = "остановлено"; }
            ImGui::PopStyleColor(3);
        }

        ImGui::Separator();
        ImGui::Text("Состояние:");
        ImGui::TextWrapped("%s", status.c_str());
        if (running) {
            ImGui::Text("Уровень RX: %.1f дБFS", level_dbfs);
            if (level_dbfs < -90) ImGui::TextColored(ImVec4(1,0.8f,0.3f,1), "очень низкий — нет сигнала/антенны?");
            ImGui::TextDisabled("loopback>0 отключает антенну (видно только свой TX)");
        }

        // IQ-созвездие (сырое облако I/Q принятого сигнала).
        ImGui::Separator();
        ImGui::Text("IQ-созвездие:");
        if (!iqx.empty() && ImPlot::BeginPlot("##iq", ImVec2(-1, 280),
                                              ImPlotFlags_NoLegend | ImPlotFlags_Equal)) {
            ImPlot::SetupAxes("I", "Q", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
            ImPlot::SetupAxisLimits(ImAxis_X1, -1.0, 1.0, ImPlotCond_Once);
            ImPlot::SetupAxisLimits(ImAxis_Y1, -1.0, 1.0, ImPlotCond_Once);
            ImPlotSpec sp; sp.Marker = ImPlotMarker_Circle; sp.MarkerSize = 1.5f;
            ImPlot::PlotScatter("iq", iqx.data(), iqy.data(), (int)iqx.size(), sp);
            ImPlot::EndPlot();
        } else if (iqx.empty()) {
            ImGui::TextDisabled("(нет данных — запустите приём)");
        }
        ImGui::PopItemWidth();
        ImGui::End();

        // ---------- окно спектра (справа, остальное место) ----------
        ImGui::SetNextWindowPos(ImVec2(leftW, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2((float)winW - leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("Спектр", nullptr, pinFlags);
        if (ImPlot::BeginPlot("Текущий спектр", ImVec2(-1, 240))) {
            ImPlot::SetupAxes("МГц", "дБFS");
            ImPlot::SetupAxisLimits(ImAxis_Y1, -130, 0, ImPlotCond_Once);
            ImPlot::PlotLine("RX", freqAxis.data(), current.data(), N);
            ImPlot::EndPlot();
        }
        // Палитра «радуга» + ось частоты (МГц), линии краёв полосы.
        double f0 = rf.rx_freq_hz / 1e6, span = rf.sample_rate_hz / 1e6, bwm = rf.bandwidth_hz / 1e6;
        double xlo = f0 - span / 2, xhi = f0 + span / 2;
        ImPlot::PushColormap(ImPlotColormap_Jet);
        if (ImPlot::BeginPlot("Водопад", ImVec2(-1, -1),
                              ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText)) {
            ImPlot::SetupAxes("частота, МГц", "время",
                              ImPlotAxisFlags_NoGridLines, ImPlotAxisFlags_NoDecorations);
            ImPlot::SetupAxisLimits(ImAxis_X1, xlo, xhi, ImPlotCond_Once);
            ImPlot::SetupAxisLimits(ImAxis_Y1, 0, 1, ImPlotCond_Once);
            ImPlot::PlotHeatmap("##wf", waterfall.data(), rows, N, db_min, db_max, nullptr,
                                ImPlotPoint(xlo, 0), ImPlotPoint(xhi, 1));
            double edges[2] = {f0 - bwm / 2, f0 + bwm / 2};
            ImPlot::PlotInfLines("полоса", edges, 2);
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
