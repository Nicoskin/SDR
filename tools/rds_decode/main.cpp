// RDS offline decoder — разработка против записи fm_capture.iq.
// Тракт: IQ -> дециматор -> ЧМ-дискриминатор -> MPX -> downconvert 57 кГц ->
// НЧ -> поиск битрейта -> согласованный фильтр biphase -> дифф.детект ->
// синхро блоков (26,16) -> группы 0A/0B (PS) и 2A/2B (RadioText).
//
// Запуск:  ./build-wsl/rds_decode [capture.iq]
//          ./build-wsl/rds_decode selftest   — самопроверка декодера на синтетике
#include "dsp/fft.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using cf = std::complex<float>;
using cd = std::complex<double>;

namespace {

struct Meta { double fs = 2400000, freq = 100e6; };

Meta loadMeta(const std::string& path) {
    Meta m; FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return m;
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
        double v;
        if (std::sscanf(line, "fs=%lf", &v) == 1) m.fs = v;
        else if (std::sscanf(line, "freq_hz=%lf", &v) == 1) m.freq = v;
    }
    std::fclose(f); return m;
}

std::vector<cf> loadIQ(const std::string& path) {
    std::vector<cf> out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { std::fprintf(stderr, "не открыть %s\n", path.c_str()); return out; }
    std::fseek(f, 0, SEEK_END); long bytes = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    size_t nsamp = bytes / (2 * sizeof(int16_t));
    out.resize(nsamp);
    std::vector<int16_t> buf(2 * nsamp);
    if (std::fread(buf.data(), sizeof(int16_t), buf.size(), f) != buf.size())
        std::fprintf(stderr, "предупреждение: частичное чтение\n");
    std::fclose(f);
    for (size_t i = 0; i < nsamp; ++i)
        out[i] = cf(buf[2 * i] / 32768.f, buf[2 * i + 1] / 32768.f);
    return out;
}

std::vector<float> lowpassTaps(double cutoff, double fs, int ntaps) {
    std::vector<float> h(ntaps); double fc = cutoff / fs; int M = ntaps - 1; double sum = 0;
    for (int i = 0; i < ntaps; ++i) {
        double n = i - M / 2.0;
        double s = (std::abs(n) < 1e-9) ? 2 * fc : std::sin(2 * M_PI * fc * n) / (M_PI * n);
        double w = 0.54 - 0.46 * std::cos(2 * M_PI * i / M);
        h[i] = (float)(s * w); sum += h[i];
    }
    for (auto& x : h) x /= sum; return h;
}

std::vector<cf> decimate(const std::vector<cf>& in, const std::vector<float>& h, int D) {
    std::vector<cf> out; out.reserve(in.size() / D + 1);
    size_t taps = h.size();
    for (size_t i = 0; i + taps <= in.size(); i += D) {
        cf acc(0, 0);
        for (size_t k = 0; k < taps; ++k) acc += in[i + k] * h[k];
        out.push_back(acc);
    }
    return out;
}

double bandEnergy(const std::vector<float>& mpx, double fs, double f0, double bw) {
    const int N = 8192; std::vector<double> acc(N, 0.0); int frames = 0;
    for (size_t off = 0; off + N <= mpx.size(); off += N) {
        std::vector<cd> w(N);
        for (int i = 0; i < N; ++i) w[i] = cd(mpx[off + i], 0.0);
        auto S = sdr::fft(w);
        for (int i = 0; i < N; ++i) acc[i] += std::norm(S[i]);
        ++frames;
    }
    if (!frames) return 0;
    double e = 0; int lo = (int)((f0 - bw) / fs * N), hi = (int)((f0 + bw) / fs * N);
    for (int i = std::max(0, lo); i <= std::min(N - 1, hi); ++i) e += acc[i] / frames;
    return e;
}

// ---- RDS код (26,16): offset-слова, синдром, контрольное слово ----
constexpr uint16_t OFF_A = 0x0FC, OFF_B = 0x198, OFF_C = 0x168, OFF_Cp = 0x350, OFF_D = 0x1B4;
constexpr uint32_t GPOLY = 0x5B9; // x^10+x^8+x^7+x^5+x^4+x^3+1

uint16_t syndrome(uint32_t block26) {
    uint32_t reg = 0;
    for (int i = 25; i >= 0; --i) {
        reg = (reg << 1) | ((block26 >> i) & 1);
        if (reg & 0x400) reg ^= GPOLY;
    }
    return (uint16_t)(reg & 0x3FF);
}
uint16_t checkword(uint16_t info, uint16_t off) {
    uint32_t r = 0, msg = ((uint32_t)info) << 10;
    for (int i = 25; i >= 0; --i) { r = (r << 1) | ((msg >> i) & 1); if (r & 0x400) r ^= GPOLY; }
    return (uint16_t)((r & 0x3FF) ^ off);
}

char rdsChar(uint8_t c) { return (c >= 0x20 && c < 0x7F) ? (char)c : '.'; }

// ===== Полный декод из MPX (вещественный, частота fs) =====
void processMpx(const std::vector<float>& mpx, double fs) {
    std::printf("Энергии: аудио@5к=%.3g пилот@19к=%.3g RDS@57к=%.3g (пусто@67к=%.3g)\n",
                bandEnergy(mpx, fs, 5000, 2000), bandEnergy(mpx, fs, 19000, 400),
                bandEnergy(mpx, fs, 57000, 3000), bandEnergy(mpx, fs, 67000, 3000));

    // 1) Downconvert 57 кГц + НЧ.
    double w57 = 2 * M_PI * 57000.0 / fs;
    std::vector<cf> zbb(mpx.size());
    for (size_t n = 0; n < mpx.size(); ++n)
        zbb[n] = mpx[n] * cf((float)std::cos(w57 * n), (float)-std::sin(w57 * n));
    auto lp = lowpassTaps(3300.0, fs, 201);
    std::vector<cf> z(zbb.size(), cf(0, 0));
    size_t taps = lp.size();
    for (size_t i = 0; i + taps <= zbb.size(); ++i) {
        cf acc(0, 0);
        for (size_t k = 0; k < taps; ++k) acc += zbb[i + k] * lp[k];
        z[i + taps / 2] = acc;
    }

    // 2-6) Демод при заданном битрейте -> когерентность + биты.
    const int SPB = 16;
    auto demodAt = [&](double br, std::vector<int>& dataOut) -> double {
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
        dataOut.assign(sym.size(), 0);
        double cohNum = 0, cohDen = 0;
        for (size_t k = 1; k < sym.size(); ++k) {
            cf d = sym[k] * std::conj(sym[k - 1]);
            dataOut[k] = (d.real() < 0) ? 1 : 0;
            cohNum += std::abs(d.real()); cohDen += std::abs(d);
        }
        return cohDen > 0 ? cohNum / cohDen : 0.0;
    };

    double bestBr = 1187.5, bestCoh = 0; std::vector<int> data;
    for (double br = 1187.5 * 0.99; br <= 1187.5 * 1.01; br += 1187.5 * 0.0002) {
        std::vector<int> d; double c = demodAt(br, d);
        if (c > bestCoh) { bestCoh = c; bestBr = br; data.swap(d); }
    }
    std::printf("Битрейт=%.3f Гц, когерентность=%.3f (>0.8 — захват), бит=%zu\n",
                bestBr, bestCoh, data.size());

    // 7) Синхро блоков + разбор групп.
    auto blockAt = [&](size_t i) {
        uint32_t b = 0; for (int k = 0; k < 26; ++k) b = (b << 1) | (data[i + k] & 1); return b;
    };
    int matches = 0;
    for (size_t i = 0; i + 26 <= data.size(); ++i) {
        uint16_t s = syndrome(blockAt(i));
        if (s == OFF_A || s == OFF_B || s == OFF_C || s == OFF_Cp || s == OFF_D) ++matches;
    }
    std::printf("Совпадений offset-слов: %d (ожид ~%zu при шуме)\n", matches, data.size() / 200);

    char ps[9] = {'?','?','?','?','?','?','?','?', 0};
    char rt[65]; std::memset(rt, ' ', 64); rt[64] = 0;
    int groups = 0, piCode = -1;
    for (size_t i = 0; i + 104 <= data.size(); ) {
        if (syndrome(blockAt(i)) != OFF_A) { ++i; continue; }
        uint32_t bA = blockAt(i), bB = blockAt(i + 26), bC = blockAt(i + 52), bD = blockAt(i + 78);
        uint16_t sB = syndrome(bB), sC = syndrome(bC), sD = syndrome(bD);
        if (sB != OFF_B || (sC != OFF_C && sC != OFF_Cp) || sD != OFF_D) { ++i; continue; }
        ++groups;
        piCode = (bA >> 10) & 0xFFFF;
        int infoB = (bB >> 10) & 0xFFFF, infoC = (bC >> 10) & 0xFFFF, infoD = (bD >> 10) & 0xFFFF;
        int gtype = (infoB >> 12) & 0xF, ver = (infoB >> 11) & 1;
        if (gtype == 0) {
            int addr = infoB & 0x3;
            ps[2 * addr] = rdsChar((infoD >> 8) & 0xFF);
            ps[2 * addr + 1] = rdsChar(infoD & 0xFF);
        } else if (gtype == 2) {
            int addr = infoB & 0xF;
            if (ver == 0) {
                if (4 * addr + 3 < 64) {
                    rt[4 * addr + 0] = rdsChar((infoC >> 8) & 0xFF);
                    rt[4 * addr + 1] = rdsChar(infoC & 0xFF);
                    rt[4 * addr + 2] = rdsChar((infoD >> 8) & 0xFF);
                    rt[4 * addr + 3] = rdsChar(infoD & 0xFF);
                }
            } else if (2 * addr + 1 < 64) {
                rt[2 * addr + 0] = rdsChar((infoD >> 8) & 0xFF);
                rt[2 * addr + 1] = rdsChar(infoD & 0xFF);
            }
        }
        i += 104;
    }
    std::printf("\n==== РЕЗУЛЬТАТ RDS ====\nГрупп: %d", groups);
    if (piCode >= 0) std::printf(", PI=0x%04X", piCode);
    std::printf("\nPS (имя): \"%s\"\nRT:       \"%s\"\n", ps, rt);
    if (groups == 0) std::printf("(групп нет — RDS слаб/отсутствует или нужна доводка)\n");
}

// ===== Синтетический MPX с известным RDS (для самопроверки декодера) =====
std::vector<float> synthMpx(double fs, double seconds, double snrDb) {
    // Группы 0A: PI=0x1234, PS="TESTFM12" (8 симв), повтор.
    const char* PS = "TESTFM12"; uint16_t PI = 0x1234;
    std::vector<int> bits; // диф-кодированный поток bi-phase бит
    auto pushBlock = [&](uint16_t info, uint16_t off, std::vector<int>& out) {
        uint16_t chk = checkword(info, off);
        for (int i = 15; i >= 0; --i) out.push_back((info >> i) & 1);
        for (int i = 9; i >= 0; --i) out.push_back((chk >> i) & 1);
    };
    std::vector<int> raw;
    int ngroups = (int)(seconds * 1187.5 / 104) + 2;
    for (int g = 0; g < ngroups; ++g) {
        int addr = g & 3;
        uint16_t infoB = (0 << 12) | (0 << 11) | (0 << 5) | (addr & 3); // 0A, addr
        uint16_t infoD = ((uint8_t)PS[2 * addr] << 8) | (uint8_t)PS[2 * addr + 1];
        pushBlock(PI, OFF_A, raw);
        pushBlock(infoB, OFF_B, raw);
        pushBlock(0x0000, OFF_C, raw);
        pushBlock(infoD, OFF_D, raw);
    }
    // дифференциальное кодирование: e[k]=e[k-1]^raw[k]
    std::vector<int> enc(raw.size()); int prev = 0;
    for (size_t k = 0; k < raw.size(); ++k) { enc[k] = prev ^ raw[k]; prev = enc[k]; }

    size_t N = (size_t)(seconds * fs);
    std::vector<float> mpx(N, 0.f);
    std::mt19937 rng(7); std::normal_distribution<double> nd(0, 1);
    double sig = std::pow(10.0, snrDb / 20.0); // относит. амплитуда RDS к шуму
    for (size_t n = 0; n < N; ++n) {
        double t = n / fs;
        double bitpos = t * 1187.5; size_t bi = (size_t)bitpos;
        double frac = bitpos - bi;
        double bp = 0;
        if (bi < enc.size()) {
            double pol = (enc[bi] ? 1.0 : -1.0);
            bp = pol * (frac < 0.5 ? 1.0 : -1.0); // bi-phase
        }
        double pilot = 0.3 * std::cos(2 * M_PI * 19000 * t);
        double rds = 0.4 * sig * bp * std::cos(2 * M_PI * 57000 * t);
        mpx[n] = (float)(pilot + rds + nd(rng) * 0.05);
    }
    std::printf("Синтетика: PI=0x%04X PS=\"%s\", групп=%d, SNR=%.0f дБ\n", PI, PS, ngroups, snrDb);
    return mpx;
}

} // namespace

int main(int argc, char** argv) {
    std::string arg = (argc > 1) ? argv[1] : "fm_capture.iq";

    if (arg == "selftest") {
        double fs = 240000;
        double snr = (argc > 2) ? std::atof(argv[2]) : 20.0;
        auto mpx = synthMpx(fs, 6.0, snr);
        processMpx(mpx, fs);
        return 0;
    }

    std::string metaPath = arg.substr(0, arg.find_last_of('.')) + ".txt";
    Meta meta = loadMeta(metaPath);
    auto iq = loadIQ(arg);
    std::printf("Загружено %zu IQ, fs=%.0f, freq=%.3f МГц (%.2f с)\n",
                iq.size(), meta.fs, meta.freq / 1e6, iq.size() / meta.fs);
    if (iq.size() < 100000) { std::fprintf(stderr, "мало данных\n"); return 1; }

    const double fsMpx = 240000.0;
    int D1 = std::max(1, (int)std::lround(meta.fs / fsMpx));
    double fs = meta.fs / D1;
    auto base = decimate(iq, lowpassTaps(100000.0, meta.fs, 127), D1);
    std::printf("Дециматор IQ ×%d -> MPX %.0f Гц, %zu отсч\n", D1, fs, base.size());

    std::vector<float> mpx(base.size()); cf prev(0, 0);
    for (size_t i = 0; i < base.size(); ++i) {
        cf d = base[i] * std::conj(prev); prev = base[i];
        mpx[i] = std::atan2(d.imag(), d.real()) / (float)M_PI;
    }
    processMpx(mpx, fs);
    return 0;
}
