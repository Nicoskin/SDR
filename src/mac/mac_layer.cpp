#include "mac/mac_layer.h"

#include <algorithm>
#include <utility>

namespace sdr {

namespace {
constexpr uint8_t kTypeData   = 0x00;
constexpr uint8_t kTypeStatus = 0x02;
constexpr uint8_t kSep        = 0x1F;   // разделитель author|text
constexpr size_t  kMaxChunk   = 128;    // полезных байт на фрагмент
constexpr int     kDataHdr    = 15;     // type1+msgid2+idx2+cnt2+cid4+node4
constexpr int     kStatusHdr  = 9;      // type1+msgid2+cnt2+node4

void put16(Bytes& b, uint16_t v) { b.push_back(v >> 8); b.push_back(v & 0xFF); }
void put32(Bytes& b, uint32_t v) {
    b.push_back(v >> 24); b.push_back(v >> 16); b.push_back(v >> 8); b.push_back(v & 0xFF);
}
uint16_t get16(const Bytes& b, size_t o) { return (uint16_t)((b[o] << 8) | b[o + 1]); }
uint32_t get32(const Bytes& b, size_t o) {
    return ((uint32_t)b[o] << 24) | ((uint32_t)b[o + 1] << 16) |
           ((uint32_t)b[o + 2] << 8) | (uint32_t)b[o + 3];
}
// Уникальный nonce шифрования на фрагмент.
uint32_t fragNonce(uint16_t msgid, uint16_t idx) { return ((uint32_t)msgid << 16) | idx; }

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

ChatMessage deserializeChat(const Bytes& b, long long now_ms) {
    ChatMessage m;
    m.origin = ChatMessage::Origin::Remote;
    m.epoch_ms = now_ms;
    size_t sep1 = b.size();
    for (size_t i = 0; i < b.size(); ++i) if (b[i] == kSep) { sep1 = i; break; }
    m.author.assign(b.begin(), b.begin() + std::min(sep1, b.size()));
    if (sep1 + 1 >= b.size()) return m;
    char type = (char)b[sep1 + 1];
    size_t rest = sep1 + 2;
    if (type == 'F') {
        m.is_file = true;
        size_t sep2 = b.size();
        for (size_t i = rest; i < b.size(); ++i) if (b[i] == kSep) { sep2 = i; break; }
        m.filename.assign(b.begin() + rest, b.begin() + std::min(sep2, b.size()));
        if (sep2 + 1 <= b.size()) m.file_data.assign(b.begin() + sep2 + 1, b.end());
    } else {
        m.text.assign(b.begin() + rest, b.end());
    }
    return m;
}
} // namespace

MacLayer::MacLayer(CipherKind cipher, std::string key, bool arq,
                   int ack_timeout_ms, int max_retries,
                   uint32_t node_id, bool filter_own)
    : cipher_(cipher), key_(std::move(key)), arq_(arq),
      ack_timeout_ms_(ack_timeout_ms), max_rounds_(std::max(1, max_retries)),
      node_id_(node_id), filter_own_(filter_own) {}

// Раунд ждёт, пока вся пачка успеет улететь и вернётся статус (масштаб от cnt).
long long MacLayer::roundTimeout(uint16_t cnt) const {
    return std::max<long long>(ack_timeout_ms_, 400 + (long long)cnt * 60);
}

Bytes MacLayer::buildData(uint16_t msgid, uint16_t idx, uint16_t cnt,
                          uint32_t cid, const Bytes& plain) {
    Bytes enc = cipher(cipher_, key_, fragNonce(msgid, idx), plain);
    Bytes f;
    f.push_back(kTypeData);
    put16(f, msgid); put16(f, idx); put16(f, cnt); put32(f, cid); put32(f, node_id_);
    f.insert(f.end(), enc.begin(), enc.end());
    return f;
}

Bytes MacLayer::buildStatus(uint16_t msgid, uint16_t cnt, const std::vector<char>& have) {
    Bytes f;
    f.push_back(kTypeStatus);
    put16(f, msgid); put16(f, cnt); put32(f, node_id_);
    size_t nbytes = (cnt + 7) / 8;
    Bytes bm(nbytes, 0);
    for (uint16_t i = 0; i < cnt && i < have.size(); ++i)
        if (have[i]) bm[i / 8] |= (uint8_t)(1 << (i % 8));
    f.insert(f.end(), bm.begin(), bm.end());
    return f;
}

std::vector<Bytes> MacLayer::send(const ChatMessage& msg, long long now_ms) {
    Bytes payload = serializeChat(msg);
    uint16_t msgid = next_msgid_++;
    if (next_msgid_ == 0) next_msgid_ = 1;
    uint16_t cnt = (uint16_t)std::max<size_t>(1, (payload.size() + kMaxChunk - 1) / kMaxChunk);

    OutMsg om;
    om.cid = msg.client_id;
    om.cnt = cnt;
    om.frames.resize(cnt);
    om.acked.assign(cnt, 0);
    om.t_last = now_ms;
    om.rounds = 0;

    std::vector<Bytes> frames;
    frames.reserve(cnt);
    for (uint16_t idx = 0; idx < cnt; ++idx) {
        size_t off = (size_t)idx * kMaxChunk;
        size_t len = std::min(kMaxChunk, payload.size() - off);
        Bytes chunk(payload.begin() + off, payload.begin() + off + len);
        om.frames[idx] = buildData(msgid, idx, cnt, msg.client_id, chunk);
        frames.push_back(om.frames[idx]);
    }
    if (arq_) out_[msgid] = std::move(om);
    return frames;
}

MacLayer::RxOut MacLayer::onFrame(const Bytes& frame, long long now_ms) {
    RxOut out;
    if (frame.empty()) return out;
    uint8_t type = frame[0];

    // ---- СТАТУС от приёмника (у передатчика) ----
    if (type == kTypeStatus && frame.size() >= (size_t)kStatusHdr) {
        uint16_t msgid = get16(frame, 1);
        uint16_t cnt   = get16(frame, 3);
        uint32_t node  = get32(frame, 5);
        if (filter_own_ && node == node_id_) return out; // своё эхо — игнор
        auto it = out_.find(msgid);
        if (it == out_.end()) return out;
        OutMsg& om = it->second;
        size_t nbytes = (cnt + 7) / 8;
        if (frame.size() < (size_t)kStatusHdr + nbytes) return out;
        int newly = 0;
        for (uint16_t i = 0; i < cnt && i < om.acked.size(); ++i) {
            bool bit = (frame[kStatusHdr + i / 8] >> (i % 8)) & 1;
            if (bit && !om.acked[i]) { om.acked[i] = 1; newly++; }
        }
        acks_ += newly;
        bool all = std::all_of(om.acked.begin(), om.acked.end(), [](char c) { return c != 0; });
        if (all) {
            ChatMessage notice; notice.ack_notice = true; notice.failed = false; notice.client_id = om.cid;
            out.deliver.push_back(notice);
            out_.erase(it);
        }
        return out;
    }

    // ---- DATA от передатчика (у приёмника) ----
    if (type == kTypeData && frame.size() >= (size_t)kDataHdr) {
        uint16_t msgid = get16(frame, 1);
        uint16_t idx   = get16(frame, 3);
        uint16_t cnt   = get16(frame, 5);
        uint32_t node  = get32(frame, 11);
        if (filter_own_ && node == node_id_) return out; // своё эхо — не показываем
        Bytes enc(frame.begin() + kDataHdr, frame.end());
        Bytes chunk = cipher(cipher_, key_, fragNonce(msgid, idx), enc);
        if (cnt == 0) return out;

        if (done_.count(msgid)) {                  // уже собрано — подтвердим всё
            std::vector<char> full(cnt, 1);
            if (arq_) out.send.push_back(buildStatus(msgid, cnt, full));
            return out;
        }

        InMsg& im = in_[msgid];
        if (im.chunks.empty()) { im.cnt = cnt; im.chunks.assign(cnt, Bytes{}); im.have.assign(cnt, 0); }
        if (idx < im.have.size() && !im.have[idx]) {
            im.chunks[idx] = std::move(chunk);
            im.have[idx] = 1;
            im.got++;
        }

        if (im.got >= im.cnt) {                    // всё собрано -> доставка + финальный STATUS
            Bytes full;
            for (auto& c : im.chunks) full.insert(full.end(), c.begin(), c.end());
            out.deliver.push_back(deserializeChat(full, now_ms));
            if (arq_) out.send.push_back(buildStatus(msgid, im.cnt, im.have));
            done_.insert(msgid);
            in_.erase(msgid);
        } else if (arq_ && now_ms - im.t_status >= 150) { // троттлим промежуточные STATUS
            im.t_status = now_ms;
            out.send.push_back(buildStatus(msgid, im.cnt, im.have));
        }
        return out;
    }
    return out;
}

std::vector<Bytes> MacLayer::tick(long long now_ms, std::vector<ChatMessage>& notices) {
    std::vector<Bytes> resend;
    std::vector<uint16_t> erase_msg;

    for (auto& [msgid, om] : out_) {
        if (now_ms - om.t_last < roundTimeout(om.cnt)) continue;
        if (om.rounds >= max_rounds_) {
            ChatMessage notice; notice.ack_notice = true; notice.failed = true; notice.client_id = om.cid;
            notices.push_back(notice);
            erase_msg.push_back(msgid);
            dropped_++;
            continue;
        }
        // Дослыаем ТОЛЬКО недостающие фрагменты.
        int sent = 0;
        for (uint16_t i = 0; i < om.cnt; ++i) {
            if (!om.acked[i]) { resend.push_back(om.frames[i]); sent++; }
        }
        om.rounds++;
        om.t_last = now_ms;
        retransmits_ += sent;
    }
    for (uint16_t m : erase_msg) out_.erase(m);
    return resend;
}

size_t MacLayer::unacked() const {
    size_t n = 0;
    for (const auto& [msgid, om] : out_)
        for (char c : om.acked) if (!c) ++n;
    return n;
}

} // namespace sdr
