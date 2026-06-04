// Тест SC-OFDM (DFT-spread) vs OFDM: round-trip (BER=0) + сравнение PAPR.
// Сборка (WSL):
//   g++ -std=c++17 -O2 -I include -I lib tests/scofdm_test.cpp src/phy/ofdm_phy.cpp \
//     lib/ofdm/*.cpp lib/qam/*.cpp lib/dsp/fft.cpp lib/framing/slot_framer.cpp \
//     src/core/runtime_config.cpp src/core/ini.cpp -o /tmp/scofdm && /tmp/scofdm
#include "phy/ofdm_phy.h"
#include "core/runtime_config.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace sdr;

namespace {
std::mt19937 rng(2026);

Bytes randomFrame(size_t n) {
    Bytes f(n);
    for (auto& b : f) b = (uint8_t)(rng() & 0xFF);
    return f;
}

// PAPR (дБ) по ненулевой части сигнала: 10log10(max|x|^2 / mean|x|^2).
double paprDb(const SampleVec& s) {
    double peak = 0, sum = 0; size_t cnt = 0;
    for (auto& x : s) {
        double p = (double)x.real() * x.real() + (double)x.imag() * x.imag();
        if (p > 1.0) { peak = std::max(peak, p); sum += p; ++cnt; }
    }
    if (!cnt || sum <= 0) return 0;
    return 10.0 * std::log10(peak / (sum / cnt));
}

std::vector<Bytes> feedChunked(OfdmPhy& rx, const SampleVec& sig, int chunk) {
    std::vector<Bytes> out;
    for (size_t i = 0; i < sig.size(); i += chunk) {
        size_t e = std::min(sig.size(), i + (size_t)chunk);
        SampleVec part(sig.begin() + i, sig.begin() + e);
        for (auto& f : rx.demodulate(part)) out.push_back(std::move(f));
    }
    return out;
}
} // namespace

int main() {
    RuntimeConfig cfg;            // дефолт: n_fft=128, QPSK
    cfg.phy = PhyType::Ofdm;
    cfg.mod = ModType::Qpsk;

    int fails = 0;
    double papr_ofdm = 0, papr_sc = 0;

    for (int dft = 0; dft <= 1; ++dft) {
        const char* nm = dft ? "SC-OFDM" : "OFDM";
        int ok = 0; const int trials = 10;
        double paprAcc = 0;
        for (int t = 0; t < trials; ++t) {
            OfdmPhy tx(cfg, dft != 0), rx(cfg, dft != 0);
            Bytes payload = randomFrame(40);
            SampleVec sig = tx.modulate(payload);
            paprAcc += paprDb(sig);
            auto got = feedChunked(rx, sig, 1000);
            if (!got.empty() && got[0].size() == payload.size() &&
                std::memcmp(got[0].data(), payload.data(), payload.size()) == 0)
                ++ok;
        }
        double papr = paprAcc / trials;
        if (dft) papr_sc = papr; else papr_ofdm = papr;
        bool pass = (ok == trials);
        std::printf("[%s] %s  round-trip верно=%d/%d, средний PAPR=%.2f дБ\n",
                    pass ? "PASS" : "FAIL", nm, ok, trials, papr);
        if (!pass) ++fails;
    }

    std::printf("\nPAPR: OFDM=%.2f дБ, SC-OFDM=%.2f дБ  -> выигрыш %.2f дБ %s\n",
                papr_ofdm, papr_sc, papr_ofdm - papr_sc,
                (papr_sc < papr_ofdm) ? "(SC-OFDM ниже, как и должно быть)" : "(?!)");
    std::printf("%s\n", fails ? "ИТОГ FAIL" : "ИТОГ PASS");
    return fails ? 1 : 0;
}
