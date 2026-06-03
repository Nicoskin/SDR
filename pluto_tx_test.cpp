// Тест передачи: гоним тон через PlutoIO с разными loopback и смотрим приём.
#include "transport/pluto_io.h"
#include "core/runtime_config.h"
#include "dsp/fft.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
using namespace sdr;

static void run(const char* uri, int loopback, int ts_every) {
    RfConfig rf;
    rf.pluto_uri = uri;
    rf.pluto_loopback = loopback;
    rf.pluto_timestamp_every = ts_every;
    rf.rx_freq_hz = rf.tx_freq_hz = 2.4e9;
    rf.sample_rate_hz = 4e6; rf.bandwidth_hz = 3e6;
    rf.rx_gain_db = 40; rf.tx_gain_db = 0;

    PlutoIO io(rf);
    if (!io.open()) { printf("[lb=%d] open FAIL: %s\n", loopback, io.lastError().c_str()); return; }
    printf("[lb=%d] %s\n", loopback, io.info().c_str());

    // Тон: смещение 0.15*fs, амплитуда ~8000. Льём БОЛЬШИМ непрерывным буфером,
    // чтобы TX-буфер не опустошался (без underflow) — насос отдаёт его сплошняком.
    const long M = 2000000; // ~0.5 c при 4 МГц
    SampleVec tone(M);
    for (long n = 0; n < M; ++n) {
        double ph = 2.0 * M_PI * 0.15 * n;
        tone[n] = Sample((float)(8000 * std::cos(ph)), (float)(8000 * std::sin(ph)));
    }
    io.transmit(tone);

    // Принимаем ~0.8 c, накапливая.
    SampleVec rxacc;
    auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 0.8) {
        SampleVec rx;
        int n = io.receive(rx, 131072, 50);
        if (n > 0 && (long)rxacc.size() < 3000000) rxacc.insert(rxacc.end(), rx.begin(), rx.end());
    }
    printf("[lb=%d] %s\n", loopback, io.txStats().c_str());
    io.close();

    if (rxacc.size() < 4096) { printf("[lb=%d] мало RX (%zu)\n", loopback, rxacc.size()); return; }
    // FFT окна из середины.
    int N = 4096, start = (int)rxacc.size() / 2 - N / 2;
    std::vector<std::complex<double>> win(N);
    double pw = 0;
    for (int i = 0; i < N; ++i) {
        win[i] = {rxacc[start + i].real(), rxacc[start + i].imag()};
        pw += std::norm(win[i]);
    }
    auto spec = fftshift(fft(win));
    int peak = 0; double pmax = -1;
    for (int i = 0; i < N; ++i) { double m = std::abs(spec[i]); if (m > pmax) { pmax = m; peak = i; } }
    double rms = std::sqrt(pw / N);
    double peak_off = (double)(peak - N / 2) / N;          // нормир. частота пика
    printf("[lb=%d] RX rms=%.0f (%.1f dBFS), пик на смещении %.3f (ожидаем ~0.150), |пик|/N=%.1f\n",
           loopback, rms, 20 * std::log10(rms / 32768 + 1e-9), peak_off, pmax / N);
    bool ok = std::abs(peak_off - 0.15) < 0.02 && pmax / N > rms * 0.05;
    printf("[lb=%d] TX->RX тон виден: %s\n\n", loopback, ok ? "ДА" : "НЕТ");
}

int main(int argc, char** argv) {
    const char* uri = argc > 1 ? argv[1] : "ip:192.168.2.1";
    int ts = argc > 2 ? atoi(argv[2]) : 131072;
    printf("===== timestamp_every=%d =====\n", ts);
    run(uri, 1, ts); // цифровой loopback + таймстемпы
    run(uri, 0, ts); // без loopback (антенна/кабель) + таймстемпы
    printf("===== timestamp_every=0 (как раньше) =====\n");
    run(uri, 1, 0);  // цифровой loopback без таймстемпов (контроль)
    return 0;
}
