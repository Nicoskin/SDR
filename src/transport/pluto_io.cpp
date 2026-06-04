#include "transport/pluto_io.h"

#ifdef SDR_HAVE_SOAPY

#include <SoapySDR/Device.h>
#include <SoapySDR/Formats.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace sdr {

namespace {
inline SoapySDRDevice* dev(void* p) { return static_cast<SoapySDRDevice*>(p); }
inline SoapySDRStream* str(void* p) { return static_cast<SoapySDRStream*>(p); }
}

bool PlutoIO::open() {
    SoapySDRKwargs args = {};
    SoapySDRKwargs_set(&args, "driver", "plutosdr");
    SoapySDRKwargs_set(&args, "uri", rf_.pluto_uri.c_str());
    // Внутренний loopback AD9361 (тест на одной Pluto без кабеля).
    if (rf_.pluto_loopback != 0)
        SoapySDRKwargs_set(&args, "loopback", std::to_string(rf_.pluto_loopback).c_str());
    // Timestamp-режим прошивки: включает метки времени RX и планируемый TX.
    if (rf_.pluto_timestamp_every > 0)
        SoapySDRKwargs_set(&args, "timestamp_every", std::to_string(rf_.pluto_timestamp_every).c_str());
    SoapySDRDevice* d = SoapySDRDevice_make(&args);
    SoapySDRKwargs_clear(&args);
    if (d == nullptr) {
        err_ = std::string("SoapySDRDevice_make: ") + SoapySDRDevice_lastError();
        return false;
    }

    const size_t ch = 0;
    SoapySDRDevice_setSampleRate(d, SOAPY_SDR_RX, ch, rf_.sample_rate_hz);
    SoapySDRDevice_setSampleRate(d, SOAPY_SDR_TX, ch, rf_.sample_rate_hz);
    SoapySDRDevice_setBandwidth(d, SOAPY_SDR_RX, ch, rf_.bandwidth_hz);
    SoapySDRDevice_setBandwidth(d, SOAPY_SDR_TX, ch, rf_.bandwidth_hz);
    SoapySDRDevice_setFrequency(d, SOAPY_SDR_RX, ch, rf_.rx_freq_hz, nullptr);
    SoapySDRDevice_setFrequency(d, SOAPY_SDR_TX, ch, rf_.tx_freq_hz, nullptr);
    SoapySDRDevice_setGain(d, SOAPY_SDR_RX, ch, rf_.rx_gain_db);
    SoapySDRDevice_setGain(d, SOAPY_SDR_TX, ch, rf_.tx_gain_db);

    size_t channels[1] = {0};
    SoapySDRStream* rx = tx_only_ ? nullptr
        : SoapySDRDevice_setupStream(d, SOAPY_SDR_RX, SOAPY_SDR_CS16, channels, 1, nullptr);
    SoapySDRStream* tx = rx_only_ ? nullptr
        : SoapySDRDevice_setupStream(d, SOAPY_SDR_TX, SOAPY_SDR_CS16, channels, 1, nullptr);
    if ((!tx_only_ && rx == nullptr) || (!rx_only_ && tx == nullptr)) {
        err_ = std::string("setupStream: ") + SoapySDRDevice_lastError();
        SoapySDRDevice_unmake(d);
        return false;
    }

    mtu_ = SoapySDRDevice_getStreamMTU(d, rx ? rx : tx);
    if (rx) SoapySDRDevice_activateStream(d, rx, 0, 0, 0);
    if (tx) SoapySDRDevice_activateStream(d, tx, 0, 0, 0);

    // Читаем фактические значения с устройства (подтверждение, что приняты).
    double aSr  = SoapySDRDevice_getSampleRate(d, SOAPY_SDR_RX, ch);
    double aRxF = SoapySDRDevice_getFrequency(d, SOAPY_SDR_RX, ch);
    double aTxF = SoapySDRDevice_getFrequency(d, SOAPY_SDR_TX, ch);
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "Pluto OK: Fs=%.3f МГц, RX=%.3f МГц, TX=%.3f МГц, MTU=%lu",
                  aSr / 1e6, aRxF / 1e6, aTxF / 1e6, static_cast<unsigned long>(mtu_));
    info_ = buf;
    if (rf_.pluto_loopback == 1) info_ += " | loopback=цифровой(TX→RX)";
    else if (rf_.pluto_loopback == 2) info_ += " | loopback=RF";

    want_rx_gain_ = rf_.rx_gain_db; appl_rx_gain_ = rf_.rx_gain_db;
    want_tx_gain_ = rf_.tx_gain_db; appl_tx_gain_ = rf_.tx_gain_db;
    want_rx_freq_ = rf_.rx_freq_hz; appl_rx_freq_ = rf_.rx_freq_hz;
    want_tx_freq_ = rf_.tx_freq_hz; appl_tx_freq_ = rf_.tx_freq_hz;
    want_rx_bw_ = rf_.bandwidth_hz; appl_rx_bw_ = rf_.bandwidth_hz;
    want_tx_bw_ = rf_.bandwidth_hz; appl_tx_bw_ = rf_.bandwidth_hz;
    ns_per_sample_ = (rf_.sample_rate_hz > 0) ? 1e9 / rf_.sample_rate_hz : 250.0;

    dev_ = d; rx_ = rx; tx_ = tx;
    running_ = true;
    thread_ = std::thread(&PlutoIO::pump, this);
    return true;
}

void PlutoIO::close() {
    running_ = false;
    rx_cv_.notify_all();
    if (thread_.joinable()) thread_.join();

    if (dev_) {
        if (rx_) { SoapySDRDevice_deactivateStream(dev(dev_), str(rx_), 0, 0);
                   SoapySDRDevice_closeStream(dev(dev_), str(rx_)); }
        if (tx_) { SoapySDRDevice_deactivateStream(dev(dev_), str(tx_), 0, 0);
                   SoapySDRDevice_closeStream(dev(dev_), str(tx_)); }
        SoapySDRDevice_unmake(dev(dev_));
    }
    dev_ = rx_ = tx_ = nullptr;
}

void PlutoIO::pump() {
    const size_t M = mtu_ ? mtu_ : 4096;
    std::vector<int16_t> rxb(2 * M), txb(2 * M);

    while (running_.load()) {
        // --- живое изменение усилений (вызовы устройства только из насоса) ---
        double wr = want_rx_gain_.load();
        if (wr != appl_rx_gain_) { SoapySDRDevice_setGain(dev(dev_), SOAPY_SDR_RX, 0, wr); appl_rx_gain_ = wr; }
        double wt = want_tx_gain_.load();
        if (wt != appl_tx_gain_) { SoapySDRDevice_setGain(dev(dev_), SOAPY_SDR_TX, 0, wt); appl_tx_gain_ = wt; }
        // живая перестройка частоты (свип-панорама) — вызовы устройства только тут
        double wrf = want_rx_freq_.load();
        if (rx_ && wrf > 0 && wrf != appl_rx_freq_) {
            SoapySDRDevice_setFrequency(dev(dev_), SOAPY_SDR_RX, 0, wrf, nullptr); appl_rx_freq_ = wrf;
        }
        double wtf = want_tx_freq_.load();
        if (tx_ && wtf > 0 && wtf != appl_tx_freq_) {
            SoapySDRDevice_setFrequency(dev(dev_), SOAPY_SDR_TX, 0, wtf, nullptr); appl_tx_freq_ = wtf;
        }
        double wrb = want_rx_bw_.load();
        if (rx_ && wrb > 0 && wrb != appl_rx_bw_) {
            SoapySDRDevice_setBandwidth(dev(dev_), SOAPY_SDR_RX, 0, wrb); appl_rx_bw_ = wrb;
        }
        double wtb = want_tx_bw_.load();
        if (tx_ && wtb > 0 && wtb != appl_tx_bw_) {
            SoapySDRDevice_setBandwidth(dev(dev_), SOAPY_SDR_TX, 0, wtb); appl_tx_bw_ = wtb;
        }

        // --- приём (если есть RX-поток) ---
        if (rx_) {
            void* rxbuffs[] = { rxb.data() };
            int flags = 0;
            long long timeNs = 0;
            int sr = SoapySDRDevice_readStream(dev(dev_), str(rx_), rxbuffs,
                                               M, &flags, &timeNs, 200000);
            if (sr > 0) {
                if (flags & SOAPY_SDR_HAS_TIME) { rx_has_time_ = true; last_rx_time_ns_ = timeNs; }
                SampleVec cf(sr);
                for (int i = 0; i < sr; ++i)
                    cf[i] = Sample(static_cast<float>(rxb[2 * i]), static_cast<float>(rxb[2 * i + 1]));
                {
                    std::lock_guard<std::mutex> l(rx_mu_);
                    rx_fifo_.insert(rx_fifo_.end(), cf.begin(), cf.end());
                    const size_t cap = 4u * 1024 * 1024;
                    if (rx_fifo_.size() > cap)
                        rx_fifo_.erase(rx_fifo_.begin(), rx_fifo_.begin() + (rx_fifo_.size() - cap));
                }
                rx_cv_.notify_all();
            }
        }

        if (!tx_) { if (!rx_) break; continue; } // RX-only: передачи нет

        // --- передача: данные из очереди, иначе НУЛИ; непрерывный поток ---
        SampleVec chunk;
        {
            std::lock_guard<std::mutex> l(tx_mu_);
            size_t take = std::min(tx_fifo_.size(), M);
            if (take > 0) {
                chunk.assign(tx_fifo_.begin(), tx_fifo_.begin() + take);
                tx_fifo_.erase(tx_fifo_.begin(), tx_fifo_.begin() + take);
            }
        }
        size_t got = chunk.size();
        for (size_t i = 0; i < got; ++i) {
            long re = std::lround(chunk[i].real());
            long im = std::lround(chunk[i].imag());
            txb[2 * i]     = static_cast<int16_t>(std::clamp<long>(re, -32767, 32767));
            txb[2 * i + 1] = static_cast<int16_t>(std::clamp<long>(im, -32767, 32767));
        }
        for (size_t i = got; i < M; ++i) { txb[2 * i] = 0; txb[2 * i + 1] = 0; }
        // Дослыл хвоста при частичной записи -> сплошной поток без разрывов.
        size_t sent = 0;
        while (sent < M && running_.load()) {
            const void* txbuffs[] = { txb.data() + 2 * sent };
            int tflags = 0; long long t = 0;
            if (rx_ && rx_has_time_.load()) { // timestamping-прошивка (полудуплекс)
                long long earliest = last_rx_time_ns_ + 10000000LL;
                if (tx_time_ns_ < earliest) tx_time_ns_ = earliest;
                tflags = SOAPY_SDR_HAS_TIME; t = tx_time_ns_;
            }
            int st = SoapySDRDevice_writeStream(dev(dev_), str(tx_), txbuffs,
                                                M - sent, &tflags, t, 200000);
            if (st > 0) { sent += st; tx_time_ns_ += static_cast<long long>(st * ns_per_sample_); }
            else break;
        }
        tx_last_ret_ = static_cast<int>(sent);
        if (got > 0) tx_written_.fetch_add(static_cast<long long>(got));
    }
}

void PlutoIO::setGains(double rx_gain_db, double tx_gain_db) {
    want_rx_gain_ = rx_gain_db; // применяется в потоке-насосе (вызовы устройства)
    want_tx_gain_ = tx_gain_db;
}

void PlutoIO::setFrequency(double rx_freq_hz, double tx_freq_hz) {
    want_rx_freq_ = rx_freq_hz; // применяется в потоке-насосе
    want_tx_freq_ = tx_freq_hz;
}

void PlutoIO::setBandwidth(double rx_bw_hz, double tx_bw_hz) {
    want_rx_bw_ = rx_bw_hz; // применяется в потоке-насосе
    want_tx_bw_ = tx_bw_hz;
}

void PlutoIO::flushRx() {
    std::lock_guard<std::mutex> l(rx_mu_);
    rx_fifo_.clear();
}

std::string PlutoIO::txStats() const {
    char b[192];
    std::snprintf(b, sizeof(b),
                  "TX: записано=%lld отсч, послед. writeStream=%d, RX-таймстемпы=%s",
                  (long long)tx_written_.load(), tx_last_ret_.load(),
                  rx_has_time_.load() ? "да" : "нет");
    return b;
}

int PlutoIO::transmit(const SampleVec& samples) {
    std::lock_guard<std::mutex> l(tx_mu_);
    // Кап TX-очереди: непрерывная генерация (джаммер) не должна разносить буфер.
    const size_t cap = 4u * 1024 * 1024;
    if (tx_fifo_.size() >= cap) return 0;
    tx_fifo_.insert(tx_fifo_.end(), samples.begin(), samples.end());
    return static_cast<int>(samples.size());
}

size_t PlutoIO::txPending() const {
    std::lock_guard<std::mutex> l(tx_mu_);
    return tx_fifo_.size();
}

int PlutoIO::receive(SampleVec& out, int max_samples, int timeout_ms) {
    std::unique_lock<std::mutex> l(rx_mu_);
    if (!rx_cv_.wait_for(l, std::chrono::milliseconds(timeout_ms),
                         [this] { return !rx_fifo_.empty() || !running_.load(); })) {
        out.clear();
        return 0;
    }
    int n = static_cast<int>(std::min<size_t>(rx_fifo_.size(), static_cast<size_t>(max_samples)));
    out.assign(rx_fifo_.begin(), rx_fifo_.begin() + n);
    rx_fifo_.erase(rx_fifo_.begin(), rx_fifo_.begin() + n);
    return n;
}

} // namespace sdr

#else // !SDR_HAVE_SOAPY — заглушки, если собрано без SoapySDR

namespace sdr {
bool PlutoIO::open() { err_ = "собрано без SoapySDR (установите SoapySDR и пересоберите)"; return false; }
void PlutoIO::close() {}
void PlutoIO::pump() {}
int  PlutoIO::transmit(const SampleVec&) { return -1; }
int  PlutoIO::receive(SampleVec& out, int, int) { out.clear(); return -1; }
void PlutoIO::setGains(double, double) {}
void PlutoIO::setFrequency(double, double) {}
void PlutoIO::setBandwidth(double, double) {}
void PlutoIO::flushRx() {}
std::string PlutoIO::txStats() const { return {}; }
size_t PlutoIO::txPending() const { return 0; }
} // namespace sdr

#endif
