#include "core/app_context.h"
#include "dsp/spectrum.h"
#include <chrono>
#include <cstdio>
#include <random>
#include <stdexcept>

using namespace sdr;

void check(bool ok) {
    if (!ok) throw std::runtime_error("spectrum mismatch");
}

// Original display calculation, with an integral number of windows per row.
template<class Emit>
void reference(std::span<const Sample> data, int n, int windows, Emit emit) {
    std::vector<float> peaks(n, -200);
    int count = 0;
    while (data.size() >= size_t(n)) {
        std::vector<std::complex<double>> input(data.begin(), data.begin() + n);
        data = data.subspan(n);
        auto bins = fftshift(fft(input));
        for (int i = 0; i < n; ++i) {
            float db = 20 * std::log10(std::abs(bins[i]) / n / 32768. + 1e-12);
            peaks[i] = std::max(peaks[i], db);
        }
        if (++count == windows) {
            emit(peaks);
            count = 0;
            std::fill(peaks.begin(), peaks.end(), -200);
        }
    }
}

int main(int argc, char**) {
    SpectrumBuffer buffer;
    SpectrumBuffer::Update u;
    buffer.rows_target = 3;
    for (float a : {1, 2, 3, 4}) buffer.push({a, -a});
    buffer.read(u);
    check(u.data == std::vector<float>({4,-4,3,-3,2,-2}));
    buffer.read(u);
    check(u.count == 0);
    buffer.push({5,-5});
    buffer.read(u);
    check(u.count == 1 && u.data[0] == 5);
    buffer.read(u, true);
    check(u.data == std::vector<float>({5,-5,4,-4,3,-3}));
    buffer.rows_target = 2;
    buffer.push({6});
    buffer.read(u);
    check(u.data == std::vector<float>({6,-120}));

    std::mt19937 rng(42);
    std::uniform_int_distribution<int> sample(-32768, 32767);
    SampleVec data(argc > 1 ? 10'240'000 : 65536);
    for (auto& z : data) z = Sample(sample(rng), sample(rng));
    SpectrumAnalyzer analyzer;
    for (int n : {128, 256, 512, 1024, 2048}) {
        for (int windows : {1, 4}) {
            analyzer.reset();
            std::vector<std::vector<float>> expected;
            auto in = std::span(data).first(65536);
            reference(in, n, windows, [&](auto& row) { expected.push_back(row); });
            size_t index = 0;
            while (!in.empty()) {
                auto chunk = in.first(std::min<size_t>(in.size(), 137));
                analyzer.process(chunk, n, n * windows, 1, [&](auto& row) {
                    auto& ref = expected.at(index++);
                    for (int i = 0; i < n; ++i) check(std::abs(row[i] - ref[i]) < 0.0001f);
                });
                in = in.subspan(chunk.size());
            }
            check(index == expected.size());
        }
    }
    if (argc > 1) {
        for (bool old : {true, false}) {
            using clock = std::chrono::steady_clock;
            double sum = 0;
            auto collect = [&](auto& row) { for (float x : row) sum += x; };
            auto start = clock::now();
            if (old) reference(data, 512, 625, collect);
            else analyzer.process(data, 512, 10'240'000, 32, collect);
            double s = std::chrono::duration<double>(clock::now() - start).count();
            std::printf("%s: %.3f s, %.2f MS/s, checksum %.4f\n",
                        old ? "original" : "new", s, data.size() / s / 1e6, sum);
        }
    }
}
