#include "ui/waterfall.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include <stdexcept>

void check(bool ok) {
    if (!ok) throw std::runtime_error("waterfall render mismatch");
}

int main() {
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    check(SDL_Init(SDL_INIT_VIDEO) == 0);
    auto* surface = SDL_CreateRGBSurfaceWithFormat(0, 400, 400, 32, SDL_PIXELFORMAT_ABGR8888);
    auto* renderer = SDL_CreateSoftwareRenderer(surface);
    check(renderer);
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().DisplaySize = {400, 400};
    ImGui_ImplSDLRenderer2_Init(renderer);
    sdr::SpectrumBuffer buffer;
    buffer.rows_target = 4;
    sdr::Waterfall display(renderer);

    auto draw = [&](float low) {
        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({400, 400});
        ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoDecoration);
        check(display.sync(buffer, low, 0));
        check(ImPlot::BeginPlot("##wf", {-1, -1}, ImPlotFlags_CanvasOnly));
        ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_NoDecorations, ImPlotAxisFlags_NoDecorations);
        ImPlot::SetupAxesLimits(0, 1, 0, 1, ImPlotCond_Always);
        display.plot(0, 1);
        auto top = ImPlot::PlotToPixels(0.5, 0.875);
        auto bottom = ImPlot::PlotToPixels(0.5, 0.125);
        ImPlot::EndPlot();
        ImGui::End();
        ImGui::Render();
        check(ImGui::GetDrawData()->TotalVtxCount < 1000);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
        auto pixel = [&](ImVec2 p) {
            return static_cast<Uint32*>(surface->pixels)[int(p.y) * surface->pitch / 4 + int(p.x)];
        };
        return std::pair{pixel(top), pixel(bottom)};
    };

    auto color = [](float t) {
        return ImGui::ColorConvertFloat4ToU32(ImPlot::SampleColormap(t, ImPlotColormap_Jet));
    };
    for (int i = 0; i < 10; ++i) {
        buffer.push(std::vector<float>(512, i % 2 ? 0.f : -100.f));
        auto [top, bottom] = draw(-100);
        check(top == color(i % 2));
        if (i >= 3) check(bottom == color(1 - i % 2));
    }
    check(draw(-200).second == color(127.f / 255));
    display.clear();
    check(draw(-100).first == color(1));
    display.clear();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(surface);
    SDL_Quit();
}
