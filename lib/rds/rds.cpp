#include "rds/rds.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>

namespace sdr {

namespace {
using cf = std::complex<float>;

constexpr uint16_t OFF_A = 0x0FC, OFF_B = 0x198, OFF_C = 0x168, OFF_Cp = 0x350, OFF_D = 0x1B4;
constexpr uint32_t GPOLY = 0x5B9;

uint16_t syndrome(uint32_t block26) {
    uint32_t reg = 0;
    for (int i = 25; i >= 0; --i) {
        reg = (reg << 1) | ((block26 >> i) & 1);
        if (reg & 0x400) reg ^= GPOLY;
    }
    return (uint16_t)(reg & 0x3FF);
}

std::vector<float> lowpassTaps(double cutoff, double fs, int ntaps) {
    std::vector<float> h(ntaps); double fc = cutoff / fs; int M = ntaps - 1; double sum = 0;
    for (int i = 0; i < ntaps; ++i) {
        double n = i - M / 2.0;
        double s = (std::abs(n) < 1e-9) ? 2 * fc : std::sin(2 * M_PI * fc * n) / (M_PI * n);
        double w = 0.54 - 0.46 * std::cos(2 * M_PI * i / M);
        h[i] = (float)(s * w); sum += h[i];
    }
    for (auto& x : h) x = (float)(x / sum); return h;
}

char rdsChar(uint8_t c) { return (c >= 0x20 && c < 0x7F) ? (char)c : ' '; }
} // namespace

void RdsDecoder::reset() {
    std::memset(ps_, ' ', sizeof ps_);
    rt_inited_ = false; rt_ab_ = -1; pi_ = -1; groups_ = 0; locked_ = false;
}

void RdsDecoder::decodeWindow(const std::vector<float>& mpx, double fs) {
    if (mpx.size() < (size_t)(fs * 0.3)) return; // слишком короткое окно

    // 1) Downconvert 57 кГц + НЧ 3.3 кГц.
    double w57 = 2 * M_PI * 57000.0 / fs;
    std::vector<cf> zbb(mpx.size());
    for (size_t n = 0; n < mpx.size(); ++n)
        zbb[n] = mpx[n] * cf((float)std::cos(w57 * n), (float)-std::sin(w57 * n));
    auto lp = lowpassTaps(3300.0, fs, 151);
    size_t taps = lp.size();
    std::vector<cf> z(zbb.size(), cf(0, 0));
    for (size_t i = 0; i + taps <= zbb.size(); ++i) {
        cf acc(0, 0);
        for (size_t k = 0; k < taps; ++k) acc += zbb[i + k] * lp[k];
        z[i + taps / 2] = acc;
    }

    // 2) Демод при битрейте br -> биты + когерентность.
    const int SPB = 16;
    auto demodAt = [&](double br, std::vector<int>& out) -> double {
        double step = fs / (br * SPB);
        size_t Nrs = (size_t)(z.size() / step);
        std::vector<cf> zr(Nrs);
        for (size_t m = 0; m < Nrs; ++m) {
            double sp = m * step; size_t i0 = (size_t)sp; double fr = sp - i0;
            cf a = z[i0], b = (i0 + 1 < z.size()) ? z[i0 + 1] : z[i0];
            zr[m] = a * (float)(1 - fr) + b * (float)fr;
        }
        std::vector<cf> mf(Nrs, cf(0, 0));
        for (size_t m = SPB; m < Nrs; ++m) {
            cf acc(0, 0);
            for (int k = 0; k < SPB; ++k) acc += zr[m - SPB + k] * (float)(k < SPB / 2 ? 1 : -1);
            mf[m] = acc;
        }
        int bestPhase = 0; double bestE = -1;
        for (int p = 0; p < SPB; ++p) {
            double e = 0; for (size_t m = p; m < Nrs; m += SPB) e += std::abs(mf[m]);
            if (e > bestE) { bestE = e; bestPhase = p; }
        }
        std::vector<cf> sym;
        for (size_t m = bestPhase; m < Nrs; m += SPB) sym.push_back(mf[m]);
        out.assign(sym.size(), 0);
        double num = 0, den = 0;
        for (size_t k = 1; k < sym.size(); ++k) {
            cf d = sym[k] * std::conj(sym[k - 1]);
            out[k] = (d.real() < 0) ? 1 : 0;
            num += std::abs(d.real()); den += std::abs(d);
        }
        return den > 0 ? num / den : 0.0;
    };

    // Небольшой поиск битрейта (тактовая SDR ≠ ровно номинал).
    double bestCoh = 0; std::vector<int> data;
    for (double br = 1187.5 * 0.997; br <= 1187.5 * 1.003; br += 1187.5 * 0.0005) {
        std::vector<int> d; double c = demodAt(br, d);
        if (c > bestCoh) { bestCoh = c; data.swap(d); }
    }
    locked_ = bestCoh > 0.8;
    if (data.size() < 120) return;

    // 3) Синхро блоков + разбор групп; накопление PS/RT.
    auto blockAt = [&](size_t i) {
        uint32_t b = 0; for (int k = 0; k < 26; ++k) b = (b << 1) | (data[i + k] & 1); return b;
    };
    for (size_t i = 0; i + 104 <= data.size(); ) {
        if (syndrome(blockAt(i)) != OFF_A) { ++i; continue; }
        uint32_t bA = blockAt(i), bB = blockAt(i + 26), bC = blockAt(i + 52), bD = blockAt(i + 78);
        uint16_t sB = syndrome(bB), sC = syndrome(bC), sD = syndrome(bD);
        if (sB != OFF_B || (sC != OFF_C && sC != OFF_Cp) || sD != OFF_D) { ++i; continue; }
        ++groups_;
        pi_ = (bA >> 10) & 0xFFFF;
        int infoB = (bB >> 10) & 0xFFFF, infoC = (bC >> 10) & 0xFFFF, infoD = (bD >> 10) & 0xFFFF;
        int gtype = (infoB >> 12) & 0xF, ver = (infoB >> 11) & 1;
        if (gtype == 0) {                       // 0A/0B: имя станции
            int addr = infoB & 0x3;
            ps_[2 * addr]     = rdsChar((infoD >> 8) & 0xFF);
            ps_[2 * addr + 1] = rdsChar(infoD & 0xFF);
        } else if (gtype == 2) {                 // 2A/2B: радиотекст
            int ab = (infoB >> 4) & 1;
            if (ab != rt_ab_) { std::memset(rt_, ' ', sizeof rt_); rt_ab_ = ab; rt_inited_ = true; }
            int addr = infoB & 0xF;
            if (ver == 0) {
                if (4 * addr + 3 < 64) {
                    rt_[4 * addr + 0] = rdsChar((infoC >> 8) & 0xFF);
                    rt_[4 * addr + 1] = rdsChar(infoC & 0xFF);
                    rt_[4 * addr + 2] = rdsChar((infoD >> 8) & 0xFF);
                    rt_[4 * addr + 3] = rdsChar(infoD & 0xFF);
                }
            } else if (2 * addr + 1 < 64) {
                rt_[2 * addr + 0] = rdsChar((infoD >> 8) & 0xFF);
                rt_[2 * addr + 1] = rdsChar(infoD & 0xFF);
            }
        }
        i += 104;
    }
}

std::string RdsDecoder::ps() const { return std::string(ps_, ps_ + 8); }
std::string RdsDecoder::rt() const {
    if (!rt_inited_) return "";
    std::string s(rt_, rt_ + 64);
    size_t e = s.find_last_not_of(' ');
    return e == std::string::npos ? "" : s.substr(0, e + 1);
}

} // namespace sdr
