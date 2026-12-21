#include "receiver.h"
#include "transport/pluto_io.h"
#include <SDL.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

// Link the real FM worker with a paced synthetic receiver, no Soapy or hardware.
namespace {
std::atomic<int> blocks{0};
}

namespace sdr {
bool PlutoIO::open() { return rx_only_; }
void PlutoIO::close() {}
int PlutoIO::transmit(const SampleVec&) { throw std::logic_error("unexpected TX"); }
void PlutoIO::setGains(double, double) {}
void PlutoIO::setFrequency(double, double) {}
void PlutoIO::setBandwidth(double, double) {}
void PlutoIO::flushRx() {}

int PlutoIO::receive(SampleVec& out, int limit, int) {
    constexpr int n = 12000;
    if (limit < n) throw std::logic_error("short buffer");
    // 10 kHz offset at 1.2 MS/s. FM detector sees a constant 10/120.
    static const SampleVec tone = [] {
        SampleVec samples(n);
        for (int i = 0; i < n; ++i)
            samples[i] = std::polar(16384.f, float(2 * M_PI * (i % 120) / 120));
        return samples;
    }();
    out = tone;
    ++blocks;
    std::this_thread::sleep_for(2ms);
    return n;
}
} // namespace sdr

int main() {
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_TIMER)) return 1;
    fm::Receiver receiver;
    fm::Controls controls;
    controls.rf.sample_rate_hz = 1200000;
    fm::View view;
    auto waitFor = [&](fm::Action action, auto ready) {
        receiver.exchange(controls, action, view);
        auto deadline = std::chrono::steady_clock::now() + 4s;
        do {
            std::this_thread::sleep_for(5ms);
            receiver.exchange(controls, fm::Action::None, view);
            if (ready()) return;
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("FM worker timeout");
    };
    waitFor(fm::Action::Start, [&] {
        return view.running && view.audio && std::abs(view.peak - 0.2) < 0.001 &&
               std::abs(view.level + 6.02) < 0.01;
    });
    // The UI can stall and skip multiple RDS windows without stopping RX.
    auto start = std::chrono::steady_clock::now();
    while (blocks < 340) {
        if (std::chrono::steady_clock::now() - start > 5s) return 2;
        std::this_thread::sleep_for(10ms);
    }
    controls.volume = 0;
    waitFor(fm::Action::None, [&] { return view.peak == 0; });
    waitFor(fm::Action::Scan, [&] { return view.scanning; });
    waitFor(fm::Action::CancelScan, [&] { return !view.scanning && view.havePanorama; });
    waitFor(fm::Action::Stop, [&] { return !view.running; });
    receiver.shutdown();
    SDL_Quit();
}
