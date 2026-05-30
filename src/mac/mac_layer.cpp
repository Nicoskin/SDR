#include "mac/mac_layer.h"

#include <algorithm>
#include <utility>

namespace sdr {

namespace {
constexpr uint8_t kTypeData = 0x00;
constexpr uint8_t kTypeAck  = 0x01;
constexpr uint8_t kSep      = 0x1F; // разделитель author|text

// Формат: author SEP type[T|F] ...  (T: текст; F: filename SEP filedata)
Bytes serializeChat(const ChatMessage& m) {
    Bytes b;
    b.insert(b.end(), m.author.begin(), m.author.end());
    b.push_back(kSep);
    if (m.is_file) {
        b.push_back('F');
        b.insert(b.end(), m.filename.begin(), m.filename.end());
        b.push_back(kSep);
        b.insert(b.end(), m.file_data.begin(), m.file_data.end());
    } else {
        b.push_back('T');
        b.insert(b.end(), m.text.begin(), m.text.end());
    }
    return b;
}

ChatMessage deserializeChat(const Bytes& b, long long now_ms, uint16_t seq) {
    ChatMessage m;
    m.origin = ChatMessage::Origin::Remote;
    m.epoch_ms = now_ms;
    m.client_id = seq;

    size_t sep1 = b.size();
    for (size_t i = 0; i < b.size(); ++i)
        if (b[i] == kSep) { sep1 = i; break; }
    m.author.assign(b.begin(), b.begin() + std::min(sep1, b.size()));
    if (sep1 + 1 >= b.size()) return m; // нет типа

    char type = static_cast<char>(b[sep1 + 1]);
    size_t rest = sep1 + 2;
    if (type == 'F') {
        m.is_file = true;
        size_t sep2 = b.size();
        for (size_t i = rest; i < b.size(); ++i)
            if (b[i] == kSep) { sep2 = i; break; }
        m.filename.assign(b.begin() + rest, b.begin() + std::min(sep2, b.size()));
        if (sep2 + 1 <= b.size()) m.file_data.assign(b.begin() + sep2 + 1, b.end());
    } else {
        m.text.assign(b.begin() + rest, b.end());
    }
    return m;
}
} // namespace

MacLayer::MacLayer(CipherKind cipher, std::string key, bool arq,
                   int ack_timeout_ms, int max_retries)
    : cipher_(cipher), key_(std::move(key)), arq_(arq),
      ack_timeout_ms_(ack_timeout_ms), max_retries_(max_retries) {}

Bytes MacLayer::buildData(uint16_t seq, uint32_t client_id, const Bytes& plain) {
    Bytes enc = cipher(cipher_, key_, seq, plain);
    Bytes f;
    f.push_back(kTypeData);
    f.push_back(static_cast<uint8_t>(seq >> 8));
    f.push_back(static_cast<uint8_t>(seq & 0xFF));
    f.push_back(static_cast<uint8_t>(client_id >> 24));
    f.push_back(static_cast<uint8_t>(client_id >> 16));
    f.push_back(static_cast<uint8_t>(client_id >> 8));
    f.push_back(static_cast<uint8_t>(client_id));
    f.insert(f.end(), enc.begin(), enc.end());
    return f;
}

Bytes MacLayer::buildAck(uint16_t seq) {
    return Bytes{kTypeAck, static_cast<uint8_t>(seq >> 8), static_cast<uint8_t>(seq & 0xFF)};
}

std::vector<Bytes> MacLayer::send(const ChatMessage& msg, long long now_ms) {
    uint16_t seq = next_seq_++;
    if (next_seq_ == 0) next_seq_ = 1;
    Bytes frame = buildData(seq, msg.client_id, serializeChat(msg));

    if (arq_) {
        pending_[seq] = Pending{frame, msg.client_id, now_ms, 0};
    }
    return {frame};
}

MacLayer::RxOut MacLayer::onFrame(const Bytes& frame, long long now_ms) {
    RxOut out;
    if (frame.empty()) return out;

    uint8_t type = frame[0];

    if (type == kTypeAck && frame.size() >= 3) {
        uint16_t seq = static_cast<uint16_t>((frame[1] << 8) | frame[2]);
        auto it = pending_.find(seq);
        if (it != pending_.end()) {
            ChatMessage notice;
            notice.ack_notice = true;
            notice.failed = false;
            notice.client_id = it->second.client_id;
            out.deliver.push_back(notice);
            pending_.erase(it);
            acks_++;
        }
        return out;
    }

    if (type == kTypeData && frame.size() >= 7) {
        uint16_t seq = static_cast<uint16_t>((frame[1] << 8) | frame[2]);
        Bytes enc(frame.begin() + 7, frame.end());
        Bytes plain = cipher(cipher_, key_, seq, enc);

        // ACK всегда (даже на дубликат — вдруг предыдущий ACK потерян).
        if (arq_) out.send.push_back(buildAck(seq));

        if (seen_.find(seq) == seen_.end()) {
            seen_.insert(seq);
            out.deliver.push_back(deserializeChat(plain, now_ms, seq));
        }
        return out;
    }

    return out; // мусор
}

std::vector<Bytes> MacLayer::tick(long long now_ms, std::vector<ChatMessage>& notices) {
    std::vector<Bytes> resend;
    std::vector<uint16_t> to_erase;

    for (auto& [seq, p] : pending_) {
        if (now_ms - p.t_sent < ack_timeout_ms_) continue;
        if (p.retries >= max_retries_) {
            ChatMessage notice;
            notice.ack_notice = true;
            notice.failed = true;
            notice.client_id = p.client_id;
            notices.push_back(notice);
            to_erase.push_back(seq);
            dropped_++;
        } else {
            p.retries++;
            p.t_sent = now_ms;
            resend.push_back(p.frame);
            retransmits_++;
        }
    }
    for (uint16_t s : to_erase) pending_.erase(s);
    return resend;
}

} // namespace sdr
