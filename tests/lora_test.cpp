// Standalone-тест LoRa-модема (LoraModem): round-trip, чанки, шум, сдвиг, CFO.
// Сборка (WSL):
//   g++ -std=c++17 -O2 -I include -I lib tests/lora_test.cpp \
//       lib/lora/lora.cpp lib/dsp/fft.cpp -o /tmp/lora_test && /tmp/lora_test
#include "lora/lora.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace sdr;

namespace {

std::mt19937 g_rng(12345);

Bytes makeFrame(size_t n) {
    Bytes f(n);
    for (size_t i = 0; i < n; ++i) f[i] = (uint8_t)(g_rng() & 0xFF);
    return f;
}

// AWGN на заданный SNR (дБ) относительно средней мощности сигнала в "горячих"
// отсчётах (амплитуда чирпа ~scale=8192). Считаем мощность по ненулевым.
void addNoise(SampleVec& s, double snr_db) {
    double p = 0; size_t cnt = 0;
    for (auto& x : s) { double m = std::norm(x); if (m > 1.0) { p += m; ++cnt; } }
    if (cnt == 0) return;
    p /= cnt;
    double npow = p / std::pow(10.0, snr_db / 10.0);
    double sigma = std::sqrt(npow / 2.0);
    std::normal_distribution<double> nd(0.0, sigma);
    for (auto& x : s)
        x += Sample((float)nd(g_rng), (float)nd(g_rng));
}

// Постоянный сдвиг частоты (CFO), Гц.
void addCfo(SampleVec& s, double cfo_hz, double fs) {
    double w = 2.0 * M_PI * cfo_hz / fs;
    for (size_t n = 0; n < s.size(); ++n) {
        double ph = w * (double)n;
        Sample r((float)std::cos(ph), (float)std::sin(ph));
        s[n] *= r;
    }
}

// Дробный сдвиг тайминга: добавить k нулей спереди.
void addLead(SampleVec& s, int k) {
    s.insert(s.begin(), k, Sample(0.f, 0.f));
}

bool eq(const Bytes& a, const Bytes& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

struct Result { int sent = 0, decoded = 0, correct = 0; };

// Скармливаем сигнал демодулятору чанками chunk; собираем все кадры.
std::vector<Bytes> feedChunked(LoraModem& m, const SampleVec& sig, int chunk) {
    std::vector<Bytes> out;
    for (size_t i = 0; i < sig.size(); i += chunk) {
        size_t e = std::min(sig.size(), i + (size_t)chunk);
        SampleVec part(sig.begin() + i, sig.begin() + e);
        auto fr = m.demodulate(part);
        for (auto& f : fr) out.push_back(std::move(f));
    }
    // финальный «дренаж» — добить хвостом нулей, чтобы завершить последний бурст
    SampleVec tail(m.sps() * 2, Sample(0.f, 0.f));
    auto fr = m.demodulate(tail);
    for (auto& f : fr) out.push_back(std::move(f));
    return out;
}

LoraParams params(int sf, double bw, double fs) {
    LoraParams p; p.sf = sf; p.bw_hz = bw; p.sample_rate_hz = fs; return p;
}

// Блок чистого шума длиной n (уровень — как AWGN-«пол» приёмника).
SampleVec noiseBlock(int n, double sigma) {
    std::normal_distribution<double> nd(0.0, sigma);
    SampleVec b(n);
    for (auto& x : b) x = Sample((float)nd(g_rng), (float)nd(g_rng));
    return b;
}

// Точная копия логики radio_worker: подаём поток чанками по 8192 через
// энергетический гейт (active = meanpw > noise_floor*8+1, hangover=4); демод
// вызывается ТОЛЬКО на «активных» блоках (+hangover). Если gate=false — всегда.
std::vector<Bytes> feedLikeWorker(LoraModem& m, const SampleVec& stream, bool gate) {
    std::vector<Bytes> out;
    const int chunk = 8192;
    double noise_floor = -1.0; int hangover = 0;
    for (size_t i = 0; i < stream.size(); i += chunk) {
        size_t e = std::min(stream.size(), i + (size_t)chunk);
        SampleVec blk(stream.begin() + i, stream.begin() + e);
        double pw = 0; for (auto& s : blk) pw += std::norm(s);
        double meanpw = pw / std::max((size_t)1, blk.size());
        bool active = true;
        if (gate) {
            if (noise_floor < 0) noise_floor = meanpw;
            active = meanpw > noise_floor * 8.0 + 1.0;
            noise_floor = (active ? 0.999 : 0.95) * noise_floor + (active ? 0.001 : 0.05) * meanpw;
        }
        if (active) hangover = 4;
        bool do_demod = active || hangover > 0;
        if (!active && hangover > 0) --hangover;
        if (do_demod) { auto fr = m.demodulate(blk); for (auto& f : fr) out.push_back(std::move(f)); }
    }
    return out;
}

// Один прогон: kучу кадров одной длины, опц. шум/cfo/lead, чанк.
Result run(const LoraParams& p, int nframes, size_t flen, int chunk,
           double snr_db, double cfo_hz, int lead) {
    Result r;
    for (int i = 0; i < nframes; ++i) {
        LoraModem mod(p), dem(p);
        Bytes f = makeFrame(flen);
        SampleVec sig = mod.modulate(f);
        if (lead) addLead(sig, lead);
        if (cfo_hz != 0) addCfo(sig, cfo_hz, p.sample_rate_hz);
        if (snr_db < 200) addNoise(sig, snr_db);
        auto got = feedChunked(dem, sig, chunk);
        r.sent++;
        if (!got.empty()) {
            r.decoded++;
            if (eq(got[0], f)) r.correct++;
        }
    }
    return r;
}

void report(const char* name, const Result& r) {
    bool pass = (r.correct == r.sent);
    std::printf("  [%s] %s  отправлено=%d декодировано=%d верно=%d\n",
                pass ? "PASS" : "FAIL", name, r.sent, r.decoded, r.correct);
}

} // namespace

int main() {
    int fails = 0;
    auto check = [&](const char* name, const Result& r) {
        report(name, r);
        if (r.correct != r.sent) ++fails;
    };

    std::printf("== LoRa round-trip (чисто) ==\n");
    // Типичная конфигурация после «Подстроить под передачу»: BW125k, fs=1M, OSR8.
    for (int sf : {7, 9, 10}) {
        LoraParams p = params(sf, 125000, 1000000);
        char nm[64]; std::snprintf(nm, sizeof nm, "SF%d целиком 40B", sf);
        check(nm, run(p, 5, 40, 1 << 30, 250, 0, 0));
        std::snprintf(nm, sizeof nm, "SF%d чанки8192 40B", sf);
        check(nm, run(p, 5, 40, 8192, 250, 0, 0));
        std::snprintf(nm, sizeof nm, "SF%d чанки8192 133B", sf);
        check(nm, run(p, 5, 133, 8192, 250, 0, 0));
    }

    std::printf("== разные fs/OSR ==\n");
    check("SF7 fs500k чанки8192 40B", run(params(7, 125000, 500000), 5, 40, 8192, 250, 0, 0));
    check("SF7 fs4M чанки8192 40B",   run(params(7, 125000, 4000000), 3, 40, 8192, 250, 0, 0));

    std::printf("== сдвиг тайминга (lead) ==\n");
    check("SF7 lead=123 40B",  run(params(7, 125000, 1000000), 5, 40, 8192, 250, 0, 123));
    check("SF7 lead=4001 40B", run(params(7, 125000, 1000000), 5, 40, 8192, 250, 0, 4001));

    std::printf("== AWGN (информативно, не влияет на код выхода) ==\n");
    for (double snr : {20.0, 10.0, 5.0, 0.0, -5.0}) {
        LoraParams p = params(7, 125000, 1000000);
        Result r = run(p, 20, 40, 8192, snr, 0, 50);
        std::printf("  SNR=%+5.0f дБ  верно=%d/%d\n", snr, r.correct, r.sent);
    }

    std::printf("== битый заголовок -> ресинк (выигрыш от hdr_crc) ==\n");
    {
        LoraParams p = params(7, 125000, 1000000);
        LoraModem mod(p);
        // Кадр A с повреждённым заголовком + чистый кадр B следом.
        Bytes fa = makeFrame(40), fb = makeFrame(40);
        SampleVec a = mod.modulate(fa), b = mod.modulate(fb);
        // Портим первый символ данных A (зона заголовка) — инвертируем фазу.
        int hdr_off = (int)a.size() / 2; // заведомо внутри полезной части A
        for (int n = 0; n < mod.sps() && hdr_off + n < (int)a.size(); ++n)
            a[hdr_off + n] = -a[hdr_off + n];
        SampleVec sig = a; sig.insert(sig.end(), b.begin(), b.end());
        LoraModem dem(p);
        auto got = feedChunked(dem, sig, 8192);
        // Не должно быть ложного «битого» кадра; кадр B обязан декодироваться.
        bool b_ok = false; bool false_decode = false;
        for (auto& f : got) { if (eq(f, fb)) b_ok = true; else if (!eq(f, fa)) false_decode = true; }
        std::printf("  [%s] декодов=%zu, B_ok=%d, ложных=%d\n",
                    (b_ok && !false_decode) ? "PASS" : "FAIL", got.size(), (int)b_ok, (int)false_decode);
        if (!(b_ok && !false_decode)) ++fails;
    }

    std::printf("== энергетический гейт radio_worker (бурст в шуме, чанки8192) ==\n");
    {
        LoraParams p = params(7, 125000, 1000000);
        int ok_gate = 0, ok_nogate = 0;
        const int trials = 20;
        for (int i = 0; i < trials; ++i) {
            LoraModem mod(p);
            Bytes f = makeFrame(40);
            SampleVec burst = mod.modulate(f);
            addCfo(burst, 15000, p.sample_rate_hz); // CFO как у двух радио
            addNoise(burst, 10.0);                  // SNR на «горячих» отсчётах
            // Шумовой пол приёмника (sigma ~ как в addNoise при SNR10 над scale8192).
            double sigma = std::sqrt((8192.0 * 8192.0 / std::pow(10.0, 10.0 / 10.0)) / 2.0);
            SampleVec stream = noiseBlock(8192 * 3, sigma);          // ведущий шум
            stream.insert(stream.end(), burst.begin(), burst.end()); // бурст
            SampleVec tail = noiseBlock(8192 * 3, sigma);
            stream.insert(stream.end(), tail.begin(), tail.end());   // хвостовой шум

            LoraModem d1(p); auto g = feedLikeWorker(d1, stream, true);
            LoraModem d2(p); auto n = feedLikeWorker(d2, stream, false);
            for (auto& x : g) if (eq(x, f)) { ++ok_gate; break; }
            for (auto& x : n) if (eq(x, f)) { ++ok_nogate; break; }
        }
        std::printf("  С ГЕЙТОМ:   верно=%d/%d %s\n", ok_gate, trials, ok_gate < trials ? "<-- теряет" : "");
        std::printf("  БЕЗ ГЕЙТА:  верно=%d/%d %s\n", ok_nogate, trials, ok_nogate == trials ? "<-- надёжно" : "");
    }

    std::printf("== дележ RX-потока 2 процессами одного Pluto (выброс каждого 2-го буфера) ==\n");
    {
        // Имитация: один Pluto, два процесса -> iiod отдаёт буферы по очереди,
        // каждому приложению достаётся каждый ВТОРОЙ буфер. Непрерывный LoRa-бурст
        // дробится с дырами. OFDM-бурст мал и целиком попадает в один буфер -> выживает.
        LoraParams p = params(7, 125000, 1000000);
        for (int bufsz : {4096, 16384, 65536}) {
            int ok = 0; const int trials = 10;
            for (int t = 0; t < trials; ++t) {
                LoraModem mod(p);
                Bytes f = makeFrame(40);
                SampleVec full = mod.modulate(f);
                // оставляем только чётные буферы (как «половина» одного приложения)
                SampleVec half;
                for (size_t off = 0, idx = 0; off < full.size(); off += bufsz, ++idx)
                    if (idx % 2 == 0) {
                        size_t e = std::min(full.size(), off + (size_t)bufsz);
                        half.insert(half.end(), full.begin() + off, full.begin() + e);
                    }
                LoraModem dem(p);
                auto got = feedChunked(dem, half, 8192);
                for (auto& x : got) if (eq(x, f)) { ++ok; break; }
            }
            std::printf("  буфер=%5d отсч: декод LoRa с дырами = %d/%d %s\n",
                        bufsz, ok, trials, ok == 0 ? "<-- бурст разрушен (ожидаемо)" : "");
        }
    }

    std::printf("== CFO (как у двух независимых Pluto, десятки кГц) ==\n");
    for (double cfo : {0.0, 1000.0, 5000.0, 20000.0, 40000.0, 60000.0}) {
        LoraParams p = params(7, 125000, 1000000);
        Result r = run(p, 10, 40, 8192, 250, cfo, 50);
        double bins = cfo / (p.bw_hz / (1 << p.sf)); // сдвиг пика в бинах
        std::printf("  CFO=%+7.0f Гц (~%.1f бин)  верно=%d/%d\n", cfo, bins, r.correct, r.sent);
    }

    std::printf("\n%s: критичных провалов = %d\n", fails ? "ИТОГ FAIL" : "ИТОГ PASS", fails);
    return fails ? 1 : 0;
}
