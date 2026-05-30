#include "transport/loopback_io.h"

#include <algorithm>
#include <chrono>

namespace sdr {

void LoopbackIO::close() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    cv_.notify_all();
}

int LoopbackIO::transmit(const SampleVec& samples) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fifo_.insert(fifo_.end(), samples.begin(), samples.end());
    }
    cv_.notify_all();
    return static_cast<int>(samples.size());
}

int LoopbackIO::receive(SampleVec& out, int max_samples, int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this] { return !fifo_.empty() || closed_; })) {
        out.clear();
        return 0; // таймаут
    }

    int n = static_cast<int>(std::min<size_t>(fifo_.size(), static_cast<size_t>(max_samples)));
    out.assign(fifo_.begin(), fifo_.begin() + n);
    fifo_.erase(fifo_.begin(), fifo_.begin() + n);
    return n;
}

} // namespace sdr
