#include "lora/lora.h"

#include "dsp/fft.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sdr {

namespace {
int nearestPow2(int x) {
    int p = 1;
    while (p * 2 <= x) p *= 2;
    if (x - p > p * 2 - x) p *= 2; // ближайшая степень двойки
    return std::max(1, p);
}
uint16_t crc16(const Bytes& d) {
    uint16_t c = 0xFFFF;
    for (uint8_t b : d) {
        c ^= (uint16_t)b << 8;
        for (int i = 0; i < 8; ++i) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}
} // namespace

LoraModem::LoraModem(const LoraParams& p) : p_(p) {
    n_   = 1 << p_.sf;
    osr_ = nearestPow2(std::max(1, (int)std::lround(p_.sample_rate_hz / p_.bw_hz)));
    sps_ = n_ * osr_;
    up_.resize(sps_);
    down_.resize(sps_);
    // Базовый up-chirp: phi(n) = pi*N*((n/sps)^2 - n/sps), частота -bw/2..+bw/2.
    for (int n = 0; n < sps_; ++n) {
        double t = (double)n / sps_;
        double phi = M_PI * n_ * (t * t - t);
        up_[n]   = std::polar(1.0, phi);
        down_[n] = std::conj(up_[n]);
    }
}

void LoraModem::appendSymbol(SampleVec& out, int value, double scale) const {
    int shift = (value % n_) * osr_;
    for (int n = 0; n < sps_; ++n) {
        const cd& c = up_[(n + shift) % sps_];
        out.emplace_back((float)(c.real() * scale), (float)(c.imag() * scale));
    }
}

int LoraModem::demodSymbol(const cd* win, double& peak_mag) const {
    std::vector<cd> de(sps_);
    // dechirp: умножаем на conj(up) = down
    for (int n = 0; n < sps_; ++n) de[n] = win[n] * down_[n];
    auto spec = fft(de);
    double best = -1.0; int bk = 0;
    for (int k = 0; k < n_; ++k) {
        double m = 0.0;
        for (int j = 0; j < osr_; ++j) {
            int idx = k + j * n_;
            if (idx < (int)spec.size()) m += std::abs(spec[idx]);
        }
        if (m > best) { best = m; bk = k; }
    }
    peak_mag = best;
    return bk;
}

SampleVec LoraModem::modulate(const Bytes& frame) {
    // payload = [len16][frame][crc16]
    Bytes payload;
    payload.push_back((uint8_t)((frame.size() >> 8) & 0xFF));
    payload.push_back((uint8_t)(frame.size() & 0xFF));
    payload.insert(payload.end(), frame.begin(), frame.end());
    uint16_t crc = crc16(payload);
    payload.push_back((uint8_t)(crc >> 8));
    payload.push_back((uint8_t)(crc & 0xFF));

    std::vector<uint8_t> bits;
    bits.reserve(payload.size() * 8);
    for (uint8_t b : payload)
        for (int i = 7; i >= 0; --i) bits.push_back((b >> i) & 1);
    while (bits.size() % p_.sf) bits.push_back(0);

    SampleVec sig;
    const double scale = 8192.0;
    sig.insert(sig.end(), sps_, Sample(0.0f, 0.0f));               // запас спереди
    for (int i = 0; i < p_.preamble_len; ++i) appendSymbol(sig, 0, scale); // преамбула (up)
    appendSymbol(sig, (p_.sync_word >> 4) & 0xF, scale);           // sync word, 2 символа
    appendSymbol(sig, p_.sync_word & 0xF, scale);
    for (int i = 0; i < 2; ++i) {                                  // SFD: 2 down-chirp'а
        for (int n = 0; n < sps_; ++n)
            sig.emplace_back((float)(down_[n].real() * scale), (float)(down_[n].imag() * scale));
    }
    for (size_t i = 0; i < bits.size(); i += p_.sf) {              // данные
        int v = 0;
        for (int j = 0; j < p_.sf; ++j) v = (v << 1) | bits[i + j];
        appendSymbol(sig, v, scale);
    }
    sig.insert(sig.end(), sps_, Sample(0.0f, 0.0f));               // запас сзади
    return sig;
}

std::vector<Bytes> LoraModem::demodulate(const SampleVec& iq) {
    rx_buffer_.insert(rx_buffer_.end(), iq.begin(), iq.end());
    std::vector<Bytes> frames;

    const int header_syms = p_.preamble_len + 2 /*sync*/ + 2 /*SFD*/;
    auto toCd = [](const Sample& s) { return std::complex<double>(s.real(), s.imag()); };

    while (true) {
        size_t avail = rx_buffer_.size();
        if (avail < (size_t)(header_syms + 4) * sps_) break;

        // 1. Энергетический детектор начала бурста.
        double maxp = 0.0;
        for (const auto& s : rx_buffer_) maxp = std::max(maxp, (double)std::norm(s));
        if (maxp < 1.0) { // тишина
            if (rx_buffer_.size() > (size_t)sps_) rx_buffer_.clear();
            break;
        }
        double thr = maxp * 0.1;
        size_t bstart = 0;
        while (bstart < avail && (double)std::norm(rx_buffer_[bstart]) < thr) ++bstart;
        if (bstart + (size_t)(header_syms + 3) * sps_ > avail) break; // ждём ещё

        // 2. Проверяем преамбулу прямо с bstart: несколько up-chirp'ов подряд должны
        // дать пик в ОДНОМ бине (он же = смещение тайминга). Перебор не нужен —
        // смещение корректируется этим бином b. Это дёшево (preamble_len FFT).
        std::vector<cd> w(sps_);
        long best_o = (long)bstart;
        int b_bin = -1;
        bool good = true;
        long avg_bin = 0; int checked = 0;
        for (int s = 0; s < p_.preamble_len; ++s) {
            long o = best_o + (long)s * sps_;
            if (o + sps_ > (long)avail) { good = false; break; }
            for (int n = 0; n < sps_; ++n) w[n] = toCd(rx_buffer_[o + n]);
            double mg;
            int kk = demodSymbol(w.data(), mg);
            if (b_bin < 0) b_bin = kk;
            if (std::abs(kk - b_bin) > 1) { good = false; break; } // не преамбула
            avg_bin += kk; ++checked;
        }
        if (!good || checked < p_.preamble_len) { // не преамбула — ищем дальше
            rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + std::min(avail, (size_t)bstart + sps_));
            continue;
        }
        b_bin = (int)(avg_bin / std::max(1, checked));

        long data_start = best_o + (long)header_syms * sps_;

        // 3. Декодируем символы (значение = (бин - смещение преамбулы) mod N).
        std::vector<cd> win(sps_);
        std::vector<uint8_t> bits;
        size_t total_syms = SIZE_MAX;
        bool need_more = false;
        for (size_t i = 0; ; ++i) {
            if (total_syms != SIZE_MAX && i >= total_syms) break;
            long pos = data_start + (long)i * sps_;
            if (pos + sps_ > (long)avail) { need_more = true; break; }
            for (int n = 0; n < sps_; ++n) win[n] = toCd(rx_buffer_[pos + n]);
            double mag;
            int k = demodSymbol(win.data(), mag);
            int v = ((k - b_bin) % n_ + n_) % n_;
            for (int j = p_.sf - 1; j >= 0; --j) bits.push_back((v >> j) & 1);

            if (total_syms == SIZE_MAX && bits.size() >= 16) {
                int L = 0; for (int q = 0; q < 16; ++q) L = (L << 1) | bits[q];
                size_t total_bytes = (size_t)L + 2 + 2; // len16 + payload + crc16
                size_t total_bits = total_bytes * 8;
                total_syms = (total_bits + p_.sf - 1) / p_.sf;
                if (L > 100000) { total_syms = 0; break; } // мусор
            }
        }
        if (need_more) break; // ждём остаток сигнала

        // 4. Биты -> байты, проверка CRC.
        bool ok = false; Bytes frame;
        if (total_syms != SIZE_MAX && total_syms > 0) {
            Bytes bytes;
            for (size_t i = 0; i + 8 <= bits.size(); i += 8) {
                int v = 0; for (int j = 0; j < 8; ++j) v = (v << 1) | bits[i + j];
                bytes.push_back((uint8_t)v);
            }
            if (bytes.size() >= 4) {
                size_t L = ((size_t)bytes[0] << 8) | bytes[1];
                if (4 + L <= bytes.size() + 0 && 2 + L + 2 <= bytes.size()) {
                    Bytes head(bytes.begin(), bytes.begin() + 2 + L);
                    uint16_t rc = (uint16_t)((bytes[2 + L] << 8) | bytes[2 + L + 1]);
                    if (crc16(head) == rc) {
                        frame.assign(bytes.begin() + 2, bytes.begin() + 2 + L);
                        ok = true;
                    }
                }
            }
        }

        size_t consume;
        if (ok) {
            frames.push_back(std::move(frame));
            consume = (size_t)data_start + total_syms * sps_;
        } else {
            consume = (size_t)best_o + sps_; // пропускаем и ищем дальше
        }
        consume = std::min(consume, rx_buffer_.size());
        rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + consume);
    }

    // Защита от разрастания буфера (~несколько крупных кадров).
    const size_t cap = std::max<size_t>((size_t)sps_ * 4000, 4u * 1024 * 1024);
    if (rx_buffer_.size() > cap)
        rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + (rx_buffer_.size() - cap));
    return frames;
}

} // namespace sdr
