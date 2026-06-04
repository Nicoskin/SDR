// Jammer (глушилка) — генератор помех на ADALM-Pluto для учебного стенда.
// Рекомендуется работать в эквивалент нагрузки (dummy load) или на низкой мощности.
// Формы помехи: широкополосный шум / одиночный тон / свип (chirp) / много тонов.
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
#include <complex>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

using namespace sdr;

int main(int, char**) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("Jammer",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1100, 760,
        (SDL_WindowFlags)(SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI));
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1,
        SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "config/jammer.ini";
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

    // --- настройки ---
    RfConfig rf;
    rf.rx_freq_hz = 2412e6;        // WiFi-канал 1 по умолчанию
    rf.tx_freq_hz = 2412e6;
    rf.sample_rate_hz = 5000000;   // полоса помехи
    rf.bandwidth_hz = 5000000;
    rf.tx_gain_db = 0;             // максимум (для подавления нужна мощность)
    rf.rx_gain_db = 30;
    char uri[128]; std::snprintf(uri, sizeof uri, "%s", "ip:192.168.2.1");
    double freq_mhz = 2412.0;
    float spanMHz = 5.0f;          // = sample_rate
    float amp = 0.8f;              // 0..1
    float toneOffKHz = 0.0f;       // смещение тона от центра
    float sweepHz = 50.0f;         // период свипа (сколько проходов/с)
    int   nTones = 5;

    static const char* wfItems[] = {"Шум (широкополосный)", "Тон (CW)", "Свип (chirp)", "Много тонов"};
    int wf = 0;
    bool confirmed = false;        // галочка-подтверждение перед стартом

    std::unique_ptr<PlutoIO> dev;
    bool running = false;
    std::string status = "остановлено";

    // --- состояние генератора ---
    std::mt19937 rng(12345);
    std::normal_distribution<float> nd(0.f, 1.f);
    double phase = 0;              // фаза тона
    double sweepPos = 0;          // позиция свипа [0,1)

    auto genBlock = [&](size_t N) -> SampleVec {
        SampleVec out(N);
        double Fs = rf.sample_rate_hz;
        float A = amp * 16000.f;
        if (wf == 0) {                                  // шум (ближе к полной шкале = больше мощности)
            float s = amp * 14000.f;
            for (size_t i = 0; i < N; ++i) {
                float re = nd(rng) * s, im = nd(rng) * s;
                out[i] = Sample(std::clamp(re, -32767.f, 32767.f), std::clamp(im, -32767.f, 32767.f));
            }
        } else if (wf == 1) {                           // тон CW
            double w = 2 * M_PI * (toneOffKHz * 1000.0) / Fs;
            for (size_t i = 0; i < N; ++i) {
                out[i] = Sample((float)(A * std::cos(phase)), (float)(A * std::sin(phase)));
                phase += w; if (phase > 2 * M_PI) phase -= 2 * M_PI;
            }
        } else if (wf == 2) {                           // свип (линейный chirp по полосе)
            double span = Fs * 0.95;                     // размах частоты
            double dpos = sweepHz / Fs;                  // скорость прохода
            for (size_t i = 0; i < N; ++i) {
                double finst = (sweepPos - 0.5) * span;   // -span/2..+span/2
                double w = 2 * M_PI * finst / Fs;
                out[i] = Sample((float)(A * std::cos(phase)), (float)(A * std::sin(phase)));
                phase += w; if (phase > 2 * M_PI) phase -= 2 * M_PI; if (phase < -2 * M_PI) phase += 2 * M_PI;
                sweepPos += dpos; if (sweepPos >= 1.0) sweepPos -= 1.0;
            }
        } else {                                        // много тонов
            int K = std::clamp(nTones, 1, 64);
            float a = A / std::sqrt((float)K);
            for (size_t i = 0; i < N; ++i) {
                double re = 0, im = 0;
                for (int k = 0; k < K; ++k) {
                    double off = ((double)k / (K - 1 + 1e-9) - 0.5) * Fs * 0.9;
                    double w = 2 * M_PI * off / Fs;
                    re += std::cos(w * (phase + i)); im += std::sin(w * (phase + i));
                }
                out[i] = Sample((float)(a * re), (float)(a * im));
            }
            phase += N;
        }
        return out;
    };

    auto startDev = [&]() {
        rf.rx_freq_hz = freq_mhz * 1e6; rf.tx_freq_hz = rf.rx_freq_hz;
        rf.sample_rate_hz = spanMHz * 1e6; rf.bandwidth_hz = rf.sample_rate_hz;
        rf.pluto_uri = uri;
        dev = std::make_unique<PlutoIO>(rf, /*rx_only=*/false, /*tx_only=*/true); // только передача
        if (dev->open()) { running = true; status = dev->info(); }
        else { status = "ошибка: " + dev->lastError(); dev.reset(); }
    };
    auto stopDev = [&]() { running = false; dev.reset(); status = "остановлено"; };

    // спектр генерируемого сигнала (для наглядности полосы помехи)
    double lastRms = 0;
    const int Nf = 512;
    std::vector<float> spec(Nf, -120.f), faxis(Nf, 0.f);
    auto rebuildAxis = [&]() {
        double f0 = freq_mhz, span = spanMHz;
        for (int i = 0; i < Nf; ++i) faxis[i] = (float)(f0 - span / 2 + span * i / (Nf - 1));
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

        // генерация + передача: ДЕРЖИМ TX-очередь заполненной (~250 мс), чтобы
        // насос не вставлял нули в паузах — иначе помеха выходит рваными «кадрами».
        if (running && dev) {
            size_t target = (size_t)(rf.sample_rate_hz * 0.25);
            size_t chunk = (size_t)std::clamp(rf.sample_rate_hz / 120.0, 4096.0, 131072.0);
            SampleVec last;
            for (int guard = 0; dev->txPending() < target && guard < 128; ++guard) {
                SampleVec blk = genBlock(chunk);
                dev->transmit(blk);
                last.swap(blk);
            }
            if (!last.empty()) {
                double p = 0; for (auto& s : last) p += (double)s.real()*s.real() + (double)s.imag()*s.imag();
                lastRms = std::sqrt(p / last.size());
            }
            if (last.size() >= (size_t)Nf) { // спектр последнего блока
                std::vector<std::complex<double>> w(Nf);
                for (int i = 0; i < Nf; ++i) w[i] = {last[i].real(), last[i].imag()};
                auto S = fftshift(fft(w));
                for (int i = 0; i < Nf; ++i)
                    spec[i] = (float)(20.0 * std::log10(std::abs(S[i]) / Nf / 32768.0 + 1e-12));
            }
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        int winW = 0, winH = 0; SDL_GetWindowSize(window, &winW, &winH);
        const float leftW = 380.0f;
        const ImGuiWindowFlags pin = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse;

        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("Джаммер", nullptr, pin);

        ImGui::TextDisabled("Учебный генератор помех. Рекомендуется dummy load / низкая мощность.");
        ImGui::Separator();

        ImGui::InputText("URI", uri, sizeof uri);
        ImGui::Combo("Форма помехи", &wf, wfItems, IM_ARRAYSIZE(wfItems));

        float f = (float)freq_mhz;
        if (ImGui::InputFloat("Центр, МГц", &f, 1.f, 10.f, "%.3f")) freq_mhz = std::clamp(f, 70.f, 6000.f);
        ImGui::SliderFloat("Полоса (Fs), МГц", &spanMHz, 0.5f, 10.0f, "%.2f");
        float g = (float)rf.tx_gain_db;
        if (ImGui::SliderFloat("Усиление TX, дБ", &g, -89.f, 0.f, "%.0f")) rf.tx_gain_db = g;
        ImGui::SliderFloat("Амплитуда", &amp, 0.f, 1.f, "%.2f");
        if (wf == 1) ImGui::SliderFloat("Смещение тона, кГц", &toneOffKHz,
                                        -(float)(spanMHz * 500), (float)(spanMHz * 500), "%.0f");
        if (wf == 2) ImGui::SliderFloat("Свип, Гц/с", &sweepHz, 1.f, 100000.f, "%.0f");
        if (wf == 3) ImGui::SliderInt("Число тонов", &nTones, 1, 32);

        ImGui::Spacing();
        if (!running) {
            ImGui::Checkbox("Подтверждаю запуск передачи", &confirmed);
            ImGui::BeginDisabled(!confirmed);
            if (ImGui::Button("СТАРТ передачи", ImVec2(-1, 0))) { rebuildAxis(); startDev(); }
            ImGui::EndDisabled();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.7f, 0.15f, 0.15f, 1));
            if (ImGui::Button("СТОП передачи", ImVec2(-1, 0))) stopDev();
            ImGui::PopStyleColor();
            ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "● ПЕРЕДАЧА ИДЁТ");
        }

        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextWrapped("%s", status.c_str());
        if (dev) {
            ImGui::Text("TX-очередь: %zu отсч", dev->txPending());
            ImGui::TextWrapped("%s", dev->txStats().c_str());
            ImGui::Text("RMS генерации: %.0f (из 32767)", lastRms);
        }

        ImGui::End();

        // спектр
        ImGui::SetNextWindowPos(ImVec2(leftW, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2((float)winW - leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("Спектр помехи (генерируемый)", nullptr, pin);
        if (ImPlot::BeginPlot("##jam", ImVec2(-1, -1))) {
            ImPlot::SetupAxes("МГц", "дБFS");
            ImPlot::SetupAxisLimits(ImAxis_Y1, -120, 0, ImPlotCond_Once);
            ImPlot::PlotLine("спектр", faxis.data(), spec.data(), Nf);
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
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
