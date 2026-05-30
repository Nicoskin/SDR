#include "transport/udp_io.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace sdr {

namespace {
constexpr size_t kMaxSamplesPerDatagram = 4096; // 4096 * 8 байт = 32 КБ
}

bool UdpIO::open() {
    fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd_ < 0) return false;

    int yes = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    // Увеличиваем буферы сокета под крупные бурсты IQ (best-effort; ядро
    // ограничивает значением net.core.rmem_max).
    int bufsz = 8 * 1024 * 1024;
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
    ::setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(static_cast<uint16_t>(rx_port_));
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
        ::close(fd_);
        fd_ = -1;
        return false;
    }

    auto* peer = new sockaddr_in{};
    peer->sin_family = AF_INET;
    peer->sin_port = htons(static_cast<uint16_t>(tx_port_));
    if (::inet_pton(AF_INET, peer_host_.c_str(), &peer->sin_addr) <= 0) {
        delete peer;
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    peer_addr_ = peer;
    return true;
}

void UdpIO::close() {
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    if (peer_addr_) { delete static_cast<sockaddr_in*>(peer_addr_); peer_addr_ = nullptr; }
}

int UdpIO::transmit(const SampleVec& samples) {
    if (fd_ < 0 || !peer_addr_) return -1;
    auto* peer = static_cast<sockaddr_in*>(peer_addr_);

    size_t total = samples.size();
    size_t ndgrams = (total + kMaxSamplesPerDatagram - 1) / kMaxSamplesPerDatagram;
    for (size_t off = 0; off < total; off += kMaxSamplesPerDatagram) {
        size_t n = std::min(kMaxSamplesPerDatagram, total - off);
        ::sendto(fd_, reinterpret_cast<const char*>(samples.data() + off),
                 n * sizeof(Sample), 0,
                 reinterpret_cast<sockaddr*>(peer), sizeof(*peer));
        // Пейсинг для крупных бурстов: даём приёмнику вычитать датаграммы,
        // чтобы не переполнить буфер сокета (rmem_max).
        if (ndgrams > 4) ::usleep(150);
    }
    return static_cast<int>(total);
}

int UdpIO::receive(SampleVec& out, int max_samples, int timeout_ms) {
    out.clear();
    if (fd_ < 0) return -1;

    // Блокирующий приём первого датаграма с таймаутом.
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    static thread_local char buf[1 << 16];
    auto drain_one = [&](int flags) -> bool {
        ssize_t r = ::recvfrom(fd_, buf, sizeof(buf), flags, nullptr, nullptr);
        if (r <= 0) return false;
        size_t nsamp = static_cast<size_t>(r) / sizeof(Sample);
        const Sample* s = reinterpret_cast<const Sample*>(buf);
        rx_pending_.insert(rx_pending_.end(), s, s + nsamp);
        return true;
    };

    if (drain_one(0)) {
        while (drain_one(MSG_DONTWAIT)) {} // выгребаем остальное без блокировки
    }

    if (rx_pending_.empty()) return 0;

    int n = static_cast<int>(std::min<size_t>(rx_pending_.size(), static_cast<size_t>(max_samples)));
    out.assign(rx_pending_.begin(), rx_pending_.begin() + n);
    rx_pending_.erase(rx_pending_.begin(), rx_pending_.begin() + n);
    return n;
}

} // namespace sdr
