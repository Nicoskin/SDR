#pragma once

#include "core/app_context.h"
#include <SDL.h>
#ifdef SDR_HAVE_IMPLOT
#include "implot.h"
#include <array>
#endif

namespace sdr {

class Waterfall {
#ifdef SDR_HAVE_IMPLOT
    SDL_Renderer* renderer_;
    SDL_Texture* texture_ = nullptr;
    SpectrumBuffer::Update update_;
    std::array<Uint32, 256> colors_{};
    std::vector<Uint32> pixels_;
    float min_ = 0, max_ = 0;

public:
    explicit Waterfall(SDL_Renderer* renderer) : renderer_(renderer) {
        for (size_t i = 0; i < colors_.size(); ++i)
            colors_[i] = ImGui::ColorConvertFloat4ToU32(
                ImPlot::SampleColormap(i / 255.f, ImPlotColormap_Jet));
    }

    void clear() {
        if (texture_) SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }

    bool sync(SpectrumBuffer& buffer, float low, float high) {
        auto& u = update_;
        int w = u.bins, h = u.rows;
        buffer.read(u, !texture_ || low != min_ || high != max_);
        if (!u.bins) return false;
        if (w != u.bins || h != u.rows) clear();
        if (!texture_) {
            texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888,
                                         SDL_TEXTUREACCESS_STREAMING, u.bins, u.rows);
            if (!texture_) return false;
        }
        if (!u.count) return true;
        min_ = low;
        max_ = high;
        float scale = 255.f / std::max(0.001f, high - low);
        pixels_.resize(u.data.size());
        for (size_t i = 0; i < pixels_.size(); ++i)
            pixels_[i] = colors_[int(std::clamp((u.data[i] - low) * scale, 0.f, 255.f))];

        // Both uploads and drawing split at the wrap point. No scrolling copies.
        int first = std::min(u.count, u.rows - u.head);
        SDL_Rect a{0, u.head, u.bins, first}, b{0, 0, u.bins, u.count - first};
        int pitch = u.bins * sizeof(Uint32);
        if (SDL_UpdateTexture(texture_, &a, pixels_.data(), pitch) ||
            (b.h && SDL_UpdateTexture(texture_, &b, pixels_.data() + first * u.bins, pitch))) {
            clear();
            return false;
        }
        return true;
    }

    void plot(double left, double right) const {
        float split = float(update_.head) / update_.rows;
        auto id = reinterpret_cast<ImTextureID>(texture_);
        ImPlot::PlotImage("##history1", id, {left, split}, {right, 1}, {0, split}, {1, 1});
        if (split > 0)
            ImPlot::PlotImage("##history2", id, {left, 0}, {right, split}, {0, 0}, {1, split});
    }
#else
public:
    explicit Waterfall(SDL_Renderer*) {}
    void clear() {}
#endif
};
} // namespace sdr
