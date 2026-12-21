// FM Radio — приёмник WBFM-вещания (моно) на ADALM-Pluto.
// Тракт: IQ @Fs -> дециматор ×D1 (MPX 240 кГц) -> ЧМ-дискриминатор ->
//        де-эмфазис 50/75 мкс -> НЧ 15 кГц + дециматор ×5 (48 кГц) -> SDL_audio.
// Fs выбирается из кратных 240 кГц (промежуточный MPX и аудио фиксированы).
// Есть выбор устройства аудиовывода, тест-тон, настройка полосы и усиления,
// спектр RF для поиска станций.
//
// ВНИМАНИЕ: вещательный FM 88–108 МГц ниже штатного диапазона Pluto (325 МГц).
// На AD9361 достижимо 70 МГц–6 ГГц только при разблокированной прошивке.
#include "receiver.h"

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
using namespace fm;
namespace {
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

    Receiver receiver;
    Controls controls;
    View view;
    // --- настройки RF ---
    auto& rf = controls.rf;
    rf.rx_freq_hz = 100.0e6;
    rf.tx_freq_hz = 100.0e6;
    rf.sample_rate_hz = 2400000.0;
    rf.bandwidth_hz = 300000;
    rf.rx_gain_db = 60;
    rf.tx_gain_db = -89;           // минимум — приёмник не излучает
    rf.pluto_loopback = 0;
    char uri[128]; std::snprintf(uri, sizeof(uri), "%s", "ip:192.168.2.1");
    double freq_mhz = rf.rx_freq_hz / 1e6;
    auto& volume = controls.volume;
    auto& deemph = controls.deemph;                // 0 = 50 мкс, 1 = 75 мкс
    auto& chan_width_khz = controls.width;  // слышимая полоса (цифровой канальный фильтр)

    // Fs: узкие (кратные 240 кГц) — для звука; широкие — режим ОБЗОРА (видно все
    // станции в спектре, звук шумный/неточный, для прослушивания вернуть ≤2.88).
    static const char* fsItems[] = {"1.2 МГц", "1.44 МГц", "1.92 МГц", "2.4 МГц", "2.88 МГц",
                                    "5 МГц (обзор)"};
    static const double fsVals[] = {1200000, 1440000, 1920000, 2400000, 2880000, 5000000};
    int fsIdx = 3; // 2.4 МГц

    std::vector<float> faxis(Nf);
    auto rebuildAxis = [&]() {
        double f0 = rf.rx_freq_hz / 1e6, span = rf.sample_rate_hz / 1e6;
        for (int i = 0; i < Nf; ++i) faxis[i] = (float)(f0 - span / 2 + span * i / (Nf - 1));
    };
    rebuildAxis();
    auto& scan_start = controls.scanStart;
    auto& scan_stop = controls.scanStop;
    bool open = true;
    while (open) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL2_ProcessEvent(&e);
            if (e.type == SDL_QUIT) open = false;
            if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE &&
                e.window.windowID == SDL_GetWindowID(window)) open = false;
        }
        Action action = Action::None;
        bool running = view.running;
        auto startDev = [&] {
            rf.rx_freq_hz = rf.tx_freq_hz = freq_mhz * 1e6;
            rf.pluto_uri = uri;
            rebuildAxis();
            action = Action::Start;
        };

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
        if (ImGui::Button(btn, ImVec2(-1, 0)) && running) startDev();
        ImGui::EndDisabled();

        // Полоса/Fs.
        if (ImGui::Combo("Полоса Fs", &fsIdx, fsItems, IM_ARRAYSIZE(fsItems))) {
            rf.sample_rate_hz = fsVals[fsIdx];
            rebuildAxis();
            if (running) action = Action::Start;
        }
        float bw = (float)(rf.bandwidth_hz / 1000.0);
        if (ImGui::SliderFloat("Аналог. полоса, кГц", &bw, 100.f, 6000.f, "%.0f")) {
            rf.bandwidth_hz = bw * 1000.0;
        }
        // Цифровой канальный фильтр (мгновенно, без перезапуска). Узкая полоса
        // режет шум и соседние станции по краям; ниже ~120 кГц пропадёт RDS.
        ImGui::SliderFloat("Слышимая полоса, кГц", &chan_width_khz, 100.f, 220.f, "%.0f");

        float g = (float)rf.rx_gain_db;
        if (ImGui::SliderFloat("Усиление RX, дБ", &g, 0.f, 73.f, "%.0f")) rf.rx_gain_db = g;
        ImGui::SliderFloat("Громкость", &volume, 0.f, 1.f, "%.2f");
        static const char* deItems[] = {"50 мкс (РФ/ЕС)", "75 мкс (США)"};
        ImGui::Combo("Де-эмфазис", &deemph, deItems, 2);

        ImGui::Spacing();
        if (!running) {
            if (ImGui::Button("Старт", ImVec2(-1, 0))) startDev();
        } else {
            if (ImGui::Button("Стоп", ImVec2(-1, 0))) action = Action::Stop;
        }

        // --- свип-панорама ---
        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextUnformatted("Панорама диапазона");
        ImGui::SetNextItemWidth(64); ImGui::InputFloat("от##scl", &scan_start, 0, 0, "%.1f");
        ImGui::SameLine(); ImGui::SetNextItemWidth(64); ImGui::InputFloat("до, МГц##sch", &scan_stop, 0, 0, "%.1f");
        if (!view.scanning) {
            bool valid = scan_start >= 70 && scan_start < scan_stop && scan_stop <= 108;
            ImGui::BeginDisabled(!running || !valid || view.recording);
            if (ImGui::Button("Сканировать диапазон", ImVec2(-1, 0))) action = Action::Scan;
            ImGui::EndDisabled();
            if (!valid) ImGui::TextDisabled("Выберите диапазон в пределах 70–108 МГц");
            else if (!running) ImGui::TextDisabled("(сначала «Старт»)");
            else ImGui::TextDisabled("во время скана звук молчит");
        } else {
            ImGui::ProgressBar(view.progress, ImVec2(-1, 0), "сканирую…");
            if (ImGui::Button("Стоп скан", ImVec2(-1, 0))) action = Action::CancelScan;
        }

        ImGui::Spacing(); ImGui::Separator();
        if (ImGui::Button("Тест-тон 1 кГц")) action = Action::Tone;
        if (!view.audioErr.empty())
            ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "аудио не открыто: %s", view.audioErr.c_str());
        ImGui::Spacing();
        if (!view.recording) {
            ImGui::BeginDisabled(!running || view.scanning);
            if (ImGui::Button("Записать IQ 6с (для RDS)")) action = Action::Record;
            ImGui::EndDisabled();
            if (view.saved) ImGui::TextDisabled("сохранено: fm_capture.iq");
        } else {
            ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "запись IQ: %.0f%%", view.recorded);
        }

        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextWrapped("%s", view.status.c_str());
        ImGui::Text("Уровень RX: %.1f дБFS", view.level);
        ImGui::Text("Аудио пик: %.2f", view.peak);
        if (view.audio) ImGui::Text("Очередь аудио: %.0f мс", view.queuedMs);
        float sig = (float)std::clamp((view.level + 80.0) / 60.0, 0.0, 1.0);
        ImGui::ProgressBar(sig, ImVec2(-1, 0), "сигнал");

        // --- RDS: имя станции + радиотекст ---
        ImGui::Spacing(); ImGui::Separator();
        ImGui::TextUnformatted("RDS");
        std::string psName = view.rds.ps();
        while (!psName.empty() && psName.back() == ' ') psName.pop_back();
        if (!psName.empty())
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1), "Станция: %s", psName.c_str());
        else
            ImGui::TextDisabled("Станция: (ожидание RDS…)");
        if (view.rds.pi() >= 0) ImGui::Text("PI: 0x%04X   групп: %d", view.rds.pi(), view.rds.groups());
        std::string rt = view.rds.rt();
        if (!rt.empty()) ImGui::TextWrapped("Текст: %s", rt.c_str());

        ImGui::End();

        // ---------- спектр RF ----------
        ImGui::SetNextWindowPos(ImVec2(leftW, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2((float)winW - leftW, (float)winH), ImGuiCond_Always);
        ImGui::Begin("Спектр RF", nullptr, pin);

        // Панорама всего диапазона (если был скан) — сверху.
        if (view.havePanorama) {
            auto& panFreq = view.panFreq;
            ImGui::TextDisabled("Панорама %.1f–%.1f МГц (max-hold по скану); пики = станции",
                                panFreq.front(), panFreq.back());
            if (ImPlot::BeginPlot("##pano", ImVec2(-1, winH * 0.42f))) {
                ImPlot::SetupAxes("МГц", "дБFS");
                ImPlot::SetupAxisLimits(ImAxis_Y1, -120, 0, ImPlotCond_Once);
                ImPlot::SetupAxisLimits(ImAxis_X1, panFreq.front(), panFreq.back(), ImPlotCond_Once); // Once -> можно зумить по X
                ImPlot::PlotLine("панорама", panFreq.data(), view.panorama.data(), kPanN);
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
            ImPlot::PlotLine("спектр", faxis.data(), view.spec.data(), Nf);
            double cf = freq_mhz; // выбранная (нажми «Настроиться» чтобы перейти)
            ImPlot::PlotInfLines("выбрано", &cf, 1);
            // Границы слышимой полосы (канальный фильтр) — что реально слушаем.
            double edges[2] = { freq_mhz - chan_width_khz / 2000.0,
                                freq_mhz + chan_width_khz / 2000.0 };
            ImPlot::PlotInfLines("края канала", edges, 2);
            ImPlot::EndPlot();
        }
        ImGui::End();

        receiver.exchange(controls, action, view);
        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 20, 20, 24, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    receiver.shutdown();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
