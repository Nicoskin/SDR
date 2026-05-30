#ifndef SDR_MAC_MAC_LAYER_H
#define SDR_MAC_MAC_LAYER_H

#include "core/app_context.h"
#include "core/types.h"
#include "crypto/crypto.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sdr {

// MAC-уровень с ARQ (stop-and-wait по каждому seq, скользящего окна нет —
// несколько кадров могут быть в полёте одновременно, каждый со своим таймером).
// Кадр: DATA [0x00 seq16 cid32 payload(шифр.)] | ACK [0x01 seq16].
// Используется ОДНИМ потоком радио (без внутренних блокировок).
class MacLayer {
public:
    MacLayer(CipherKind cipher, std::string key, bool arq,
             int ack_timeout_ms, int max_retries);

    // Исходящее сообщение чата -> кадры PHY на передачу сейчас.
    std::vector<Bytes> send(const ChatMessage& msg, long long now_ms);

    struct RxOut {
        std::vector<ChatMessage> deliver; // доставить в UI
        std::vector<Bytes>       send;    // отправить (ACK)
    };
    // Принятый кадр PHY -> доставка + ACK.
    RxOut onFrame(const Bytes& frame, long long now_ms);

    // Периодический тик: ретрансмиты по таймауту; notices — квитанции для UI
    // (ack_notice: failed=false доставлено / true потеряно после max_retries).
    std::vector<Bytes> tick(long long now_ms, std::vector<ChatMessage>& notices);

    // Счётчики ARQ (читает поток радио для обновления статистики).
    uint64_t acks() const { return acks_; }
    uint64_t retransmits() const { return retransmits_; }
    uint64_t dropped() const { return dropped_; }
    size_t   unacked() const { return pending_.size(); }

private:
    struct Pending {
        Bytes     frame;
        uint32_t  client_id;
        long long t_sent;
        int       retries;
    };

    CipherKind  cipher_;
    std::string key_;
    bool        arq_;
    int         ack_timeout_ms_;
    int         max_retries_;

    uint16_t    next_seq_ = 1;
    std::unordered_map<uint16_t, Pending> pending_;
    std::unordered_set<uint16_t>          seen_; // дедуп принятых DATA

    uint64_t acks_ = 0, retransmits_ = 0, dropped_ = 0;

    Bytes buildData(uint16_t seq, uint32_t client_id, const Bytes& plain);
    Bytes buildAck(uint16_t seq);
};

} // namespace sdr

#endif // SDR_MAC_MAC_LAYER_H
