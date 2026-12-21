#pragma once

#include "core/runtime_config.h"
#include "rds/rds.h"
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace fm {
constexpr int Nf = 512;
constexpr int kPanN = 1200;

struct Controls {
    sdr::RfConfig rf;
    float volume = 0.6f;
    float width = 180.f;
    int deemph = 0;
    float scanStart = 88.f, scanStop = 108.f;
};

enum class Action { None, Start, Stop, Scan, CancelScan, Record, Tone };

struct View {
    bool running = false, scanning = false, recording = false, saved = false;
    bool audio = false, havePanorama = false;
    double level = -120, peak = 0, queuedMs = 0, recorded = 0;
    float progress = 0;
    std::string status = "не запущено", audioErr;
    sdr::RdsDecoder rds{};
    std::vector<float> spec = std::vector<float>(Nf, -120.f);
    std::vector<float> panorama = std::vector<float>(kPanN, -150.f);
    std::vector<float> panFreq = std::vector<float>(kPanN);
};

// Only the receiver thread touches Pluto, DSP state, recordings and SDL audio.
// No device or file I/O under the mailbox lock.
class Receiver {
    std::mutex mutex_;
    Controls controls_;
    std::deque<Action> pending_;
    View published_;
    void run(std::stop_token stop);
    std::jthread worker_{[this](std::stop_token stop) { run(stop); }};

public:
    void exchange(const Controls& controls, Action action, View& view) {
        std::lock_guard lock(mutex_);
        controls_ = controls;
        if (action != Action::None) pending_.push_back(action);
        view = published_;
    }

    void shutdown() {
        worker_.request_stop();
        worker_.join();
    }
};
} // namespace fm
