#pragma once

#include "core/types.h"
#include "dsp/fft.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <span>

namespace sdr {

#ifdef SDR_RUST_SPECTRUM
extern "C" {
struct SpectrumPlan;
SpectrumPlan* spectrum_create(size_t n);
void spectrum_fold(SpectrumPlan*, const float* iq, double* peaks);
void spectrum_destroy(SpectrumPlan*);
}
#endif

// Streaming rectangular STFT. Keep partial windows across transport reads.
// Max in linear power is equivalent to max in dB. Shift and log once per row.
class SpectrumAnalyzer {
    SampleVec tail_;
    std::vector<double> peaks_;
    std::vector<float> row_;
    double elapsed_ = 0;
#ifdef SDR_RUST_SPECTRUM
    std::unique_ptr<SpectrumPlan, decltype(&spectrum_destroy)> plan_{nullptr, spectrum_destroy};
#endif

    void fold(const Sample* samples) {
#ifdef SDR_RUST_SPECTRUM
        if (plan_) {
            spectrum_fold(plan_.get(), reinterpret_cast<const float*>(samples), peaks_.data());
            return;
        }
#endif
        std::vector<std::complex<double>> window(samples, samples + peaks_.size());
        auto bins = fft(window);
        for (size_t i = 0; i < peaks_.size(); ++i)
            peaks_[i] = std::max(peaks_[i], std::norm(bins[i]));
    }

public:
    void reset() {
        tail_.clear();
        std::fill(peaks_.begin(), peaks_.end(), 0.0);
        elapsed_ = 0;
    }

    template<class Emit>
    void process(std::span<const Sample> input, int bins, double rate, int rowsPerSec, Emit emit) {
        size_t n = std::clamp(bins, 32, 65536);
        if (n != peaks_.size()) {
            peaks_.resize(n);
            row_.resize(n);
            tail_.reserve(n);
            reset();
#ifdef SDR_RUST_SPECTRUM
            plan_.reset(spectrum_create(n));
#endif
        }
        double period = std::max(double(n), rate / std::max(1, rowsPerSec));
        if (elapsed_ >= period) elapsed_ = 0; // speed changed
        while (!input.empty()) {
            if (tail_.empty() && input.size() >= n) {
                fold(input.data());
                input = input.subspan(n);
            } else {
                size_t take = std::min(n - tail_.size(), input.size());
                tail_.insert(tail_.end(), input.begin(), input.begin() + take);
                input = input.subspan(take);
                if (tail_.size() < n) return;
                fold(tail_.data());
                tail_.clear();
            }
            elapsed_ += n;
            if (elapsed_ < period) continue;
            elapsed_ -= period;
            for (size_t i = 0; i < n; ++i) {
                double amp = std::sqrt(peaks_[(i + n / 2) % n]) / (n * 32768.);
                row_[i] = std::max(-200., 20. * std::log10(amp + 1e-12));
            }
            emit(row_);
            std::fill(peaks_.begin(), peaks_.end(), 0.);
        }
    }
};
} // namespace sdr
