#include "lora/lora.h"

#include "dsp/fft.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace sdr {

namespace {
// Диагностика демода по env SDR_LORA_VERBOSE=1 (печать в stderr на редких
// событиях: синхра / провал CRC заголовка / результат кадра). Помогает понять,
// что именно ломается в эфире (нет синхры? синхра есть, но CRC бьётся?).
bool loraVerbose() {
    static int v = -1;
    if (v < 0) { const char* e = std::getenv("SDR_LORA_VERBOSE"); v = (e && *e && *e != '0') ? 1 : 0; }
    return v != 0;
}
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
// CRC-8 (poly 0x07, init 0x00) для защиты заголовка.
uint8_t crc8(const Bytes& d) {
    uint8_t c = 0x00;
    for (uint8_t b : d) {
        c ^= b;
        for (int i = 0; i < 8; ++i) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
    }
    return c;
}

// Формат кадра внутри CSS-символов (явный заголовок со своим CRC):
//   [len:16][flags:8][hdr_crc8]  затем  [frame...][crc16]
// hdr_crc8 защищает (len,flags) → битая длина не вызывает runaway-декод.
constexpr int kHdrLen   = 3;            // len16 + flags8
constexpr int kHdrBytes = kHdrLen + 1;  // + hdr_crc8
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
    // payload = [len16][flags8][hdr_crc8] + [frame][crc16]
    Bytes payload;
    payload.push_back((uint8_t)((frame.size() >> 8) & 0xFF)); // len hi
    payload.push_back((uint8_t)(frame.size() & 0xFF));        // len lo
    payload.push_back(0x00);                                  // flags (резерв)
    payload.push_back(crc8(payload));                         // hdr_crc8 над len+flags
    payload.insert(payload.end(), frame.begin(), frame.end());
    uint16_t crc = crc16(frame);                              // crc16 над payload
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
    // Дописываем в буфер + инкрементальный максимум энергии (без O(buf) скана).
    for (const auto& s : iq) buf_max_ = std::max(buf_max_, (double)std::norm(s));
    rx_buffer_.insert(rx_buffer_.end(), iq.begin(), iq.end());

    std::vector<Bytes> frames;
    const int header_syms = p_.preamble_len + 2 /*sync*/ + 2 /*SFD*/;
    const size_t NONE = ~(size_t)0;
    auto toCd = [](const Sample& s) { return std::complex<double>(s.real(), s.imag()); };
    auto recomputeMax = [&]() {
        buf_max_ = 0.0;
        for (const auto& s : rx_buffer_) buf_max_ = std::max(buf_max_, (double)std::norm(s));
    };

    while (true) {
        size_t avail = rx_buffer_.size();

        // ---- захват преамбулы (только если ещё не синхронизированы) ----
        if (!synced_) {
            if (avail < (size_t)(header_syms + 4) * sps_) break;
            if (buf_max_ < 1.0) { rx_buffer_.clear(); buf_max_ = 0.0; break; } // тишина
            double thr = buf_max_ * 0.1;
            size_t bstart = 0;
            while (bstart < avail && (double)std::norm(rx_buffer_[bstart]) < thr) ++bstart;
            if (bstart + (size_t)(header_syms + 3) * sps_ > avail) break; // ждём ещё

            std::vector<cd> w(sps_);
            // Точное сэмпл-выравнивание: смещение с максимальным пиком 1-го символа
            // преамбулы (граница символа). Делается один раз на захват, не на блок.
            {
                double best_mag = -1.0; long best_o = (long)bstart;
                for (long o = (long)bstart - osr_; o <= (long)bstart + osr_; ++o) {
                    if (o < 0 || o + sps_ > (long)avail) continue;
                    for (int n = 0; n < sps_; ++n) w[n] = toCd(rx_buffer_[o + n]);
                    double mg; demodSymbol(w.data(), mg);
                    if (mg > best_mag) { best_mag = mg; best_o = o; }
                }
                bstart = (size_t)std::max(0L, best_o);
            }

            int b_bin = -1; bool good = true; long avg = 0; int chk = 0;
            for (int s = 0; s < p_.preamble_len; ++s) {
                long o = (long)bstart + (long)s * sps_;
                if (o + sps_ > (long)avail) { good = false; break; }
                for (int n = 0; n < sps_; ++n) w[n] = toCd(rx_buffer_[o + n]);
                double mg; int kk = demodSymbol(w.data(), mg);
                if (b_bin < 0) b_bin = kk;
                if (std::abs(kk - b_bin) > 1) { good = false; break; }
                avg += kk; ++chk;
            }
            bool reject = (!good || chk < p_.preamble_len);
            int bb = reject ? 0 : (int)(avg / std::max(1, chk));

            // Верификация sync word (2 символа после преамбулы) — отсекает ЛОЖНЫЕ
            // синхронизации по шуму/чужому сигналу. Без неё демод в эфире цепляется
            // за шум и проглатывает реальный бурст (в чистом loopback шума нет, потому
            // и не проявлялось). Значение символа = (бин - bb) mod N, циклически ±1.
            if (!reject) {
                const int sw[2] = {(p_.sync_word >> 4) & 0xF, p_.sync_word & 0xF};
                for (int s = 0; s < 2; ++s) {
                    long o = (long)bstart + (long)(p_.preamble_len + s) * sps_;
                    if (o + sps_ > (long)avail) { reject = true; break; }
                    for (int n = 0; n < sps_; ++n) w[n] = toCd(rx_buffer_[o + n]);
                    double mg; int kk = demodSymbol(w.data(), mg);
                    int v = ((kk - bb) % n_ + n_) % n_;
                    int d = std::abs(v - sw[s]); d = std::min(d, n_ - d); // циклическое расстояние
                    if (d > 1) { reject = true; break; }
                }
            }
            if (reject) { // не наш кадр — двигаемся дальше
                rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + std::min(avail, bstart + (size_t)sps_));
                recomputeMax();
                continue;
            }
            synced_ = true;
            sync_start_ = (long)bstart;
            sync_b_ = bb;
            sync_decoded_ = 0; sync_total_ = NONE; sync_bits_.clear();
            if (loraVerbose())
                std::fprintf(stderr, "[lora] СИНХРА: bstart=%ld b=%d sps=%d avail=%zu\n",
                             (long)bstart, bb, sps_, avail);
        }

        // ---- декодируем НОВЫЕ символы (каждый ровно один раз) ----
        long data_start = sync_start_ + (long)header_syms * sps_;
        std::vector<cd> win(sps_);
        bool need_more = false;
        for (size_t i = sync_decoded_; ; ++i) {
            if (sync_total_ != NONE && i >= sync_total_) break;
            long pos = data_start + (long)i * sps_;
            if (pos + sps_ > (long)rx_buffer_.size()) { need_more = true; break; }
            for (int n = 0; n < sps_; ++n) win[n] = toCd(rx_buffer_[pos + n]);
            double mg; int k = demodSymbol(win.data(), mg);
            int v = ((k - sync_b_) % n_ + n_) % n_;
            for (int j = p_.sf - 1; j >= 0; --j) sync_bits_.push_back((v >> j) & 1);
            sync_decoded_ = i + 1;
            if (sync_total_ == NONE && sync_bits_.size() >= (size_t)kHdrBytes * 8) {
                // Собрать заголовок и проверить его CRC до расчёта длины.
                uint8_t hb[kHdrBytes];
                for (int q = 0; q < kHdrBytes; ++q) {
                    int v = 0; for (int j = 0; j < 8; ++j) v = (v << 1) | sync_bits_[q * 8 + j];
                    hb[q] = (uint8_t)v;
                }
                Bytes hd(hb, hb + kHdrLen);
                if (crc8(hd) != hb[kHdrLen]) { // битый заголовок -> ресинк
                    if (loraVerbose()) std::fprintf(stderr, "[lora] CRC ЗАГОЛОВКА бит\n");
                    sync_total_ = 0; break;
                }
                size_t L = ((size_t)hb[0] << 8) | hb[1];
                if (L > 100000) { sync_total_ = 0; break; }
                sync_total_ = ((size_t)kHdrBytes + L + 2) * 8; // hdr + frame + crc16
                sync_total_ = (sync_total_ + p_.sf - 1) / p_.sf;
            }
        }

        if (need_more) {
            // Бурст не завершается, буфер разросся -> сброс синхронизации.
            if (rx_buffer_.size() - (size_t)sync_start_ > (size_t)sps_ * 6000) {
                synced_ = false;
                rx_buffer_.erase(rx_buffer_.begin(),
                                 rx_buffer_.begin() + std::min(rx_buffer_.size(), (size_t)sync_start_ + sps_));
                recomputeMax();
                continue;
            }
            break; // ждём остаток
        }

        // ---- кадр собран: биты -> байты -> CRC ----
        bool ok = false; Bytes frame;
        if (sync_total_ != NONE && sync_total_ > 0) {
            Bytes bytes;
            for (size_t i = 0; i + 8 <= sync_bits_.size(); i += 8) {
                int v = 0; for (int j = 0; j < 8; ++j) v = (v << 1) | sync_bits_[i + j];
                bytes.push_back((uint8_t)v);
            }
            if (bytes.size() >= (size_t)kHdrBytes) {
                Bytes hd(bytes.begin(), bytes.begin() + kHdrLen);
                if (crc8(hd) == bytes[kHdrLen]) {                 // заголовок цел
                    size_t L = ((size_t)bytes[0] << 8) | bytes[1];
                    if ((size_t)kHdrBytes + L + 2 <= bytes.size()) {
                        Bytes body(bytes.begin() + kHdrBytes, bytes.begin() + kHdrBytes + L);
                        uint16_t rc = (uint16_t)((bytes[kHdrBytes + L] << 8) | bytes[kHdrBytes + L + 1]);
                        if (crc16(body) == rc) { frame = std::move(body); ok = true; }
                    }
                }
            }
        }
        if (loraVerbose())
            std::fprintf(stderr, "[lora] КАДР %s, длина=%zu байт\n",
                         ok ? "OK (CRC сошёлся)" : "ОТБРОШЕН (CRC данных бит)", frame.size());
        size_t consume = ok ? (size_t)(data_start + (long)sync_total_ * sps_)
                            : (size_t)(sync_start_ + sps_);
        consume = std::min(consume, rx_buffer_.size());
        rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + consume);
        recomputeMax();
        synced_ = false;
        if (ok) frames.push_back(std::move(frame));
    }

    // Жёсткий предел буфера в простое (не синхронизированы).
    if (!synced_) {
        const size_t cap = std::max<size_t>((size_t)sps_ * 7000, 4u * 1024 * 1024);
        if (rx_buffer_.size() > cap) {
            rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + (rx_buffer_.size() - cap));
            recomputeMax();
        }
    }
    return frames;
}

} // namespace sdr
