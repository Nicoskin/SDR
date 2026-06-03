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

// MAC с фрагментацией и SELECTIVE-REPEAT ARQ.
// Сообщение/файл бьётся на куски (msgid + idx из cnt). Передатчик шлёт всю пачку
// один раз; приёмник отвечает СТАТУСОМ — битовой картой принятых фрагментов;
// передатчик по таймауту раунда дослыает ТОЛЬКО недостающие. Так нет лавины
// ретрансмитов, и битый кусок переотправляется адресно.
//   DATA   : [0x00 msgid16 idx16 cnt16 cid32 payload(шифр.)]
//   STATUS : [0x02 msgid16 cnt16 bitmap(ceil(cnt/8))]
// Используется ОДНИМ потоком радио (без внутренних блокировок).
class MacLayer {
public:
    MacLayer(CipherKind cipher, std::string key, bool arq,
             int ack_timeout_ms, int max_retries,
             uint32_t node_id = 0, bool filter_own = false);

    std::vector<Bytes> send(const ChatMessage& msg, long long now_ms);

    struct RxOut {
        std::vector<ChatMessage> deliver; // в UI (сообщения и квитанции)
        std::vector<Bytes>       send;    // отправить (STATUS)
    };
    RxOut onFrame(const Bytes& frame, long long now_ms);

    // Раундовые дослылки недостающих фрагментов по таймауту.
    std::vector<Bytes> tick(long long now_ms, std::vector<ChatMessage>& notices);

    uint64_t acks() const { return acks_; }
    uint64_t retransmits() const { return retransmits_; }
    uint64_t dropped() const { return dropped_; }
    size_t   unacked() const;

private:
    struct OutMsg {
        uint32_t           cid = 0;
        uint16_t           cnt = 0;
        std::vector<Bytes> frames;  // готовые DATA по idx (для дослылки)
        std::vector<char>  acked;   // принят ли фрагмент (по STATUS)
        long long          t_last = 0;
        int                rounds = 0;
    };
    struct InMsg {
        uint16_t           cnt = 0;
        std::vector<Bytes> chunks;
        std::vector<char>  have;
        uint16_t           got = 0;
        long long          t_status = 0; // троттлинг отправки STATUS
    };

    CipherKind  cipher_;
    std::string key_;
    bool        arq_;
    int         ack_timeout_ms_;
    int         max_rounds_;
    uint32_t    node_id_;     // наш идентификатор узла (метка в кадрах)
    bool        filter_own_;  // игнорировать собственные кадры (своё эхо без loopback)

    uint16_t next_msgid_ = 1;

    std::unordered_map<uint16_t, OutMsg> out_;       // msgid -> исходящее (у передатчика)
    std::unordered_map<uint16_t, InMsg> in_;         // msgid -> сборка (у приёмника)
    std::unordered_set<uint16_t>        done_;       // уже собранные msgid

    uint64_t acks_ = 0, retransmits_ = 0, dropped_ = 0;

    long long roundTimeout(uint16_t cnt) const;
    Bytes buildData(uint16_t msgid, uint16_t idx, uint16_t cnt, uint32_t cid, const Bytes& plain);
    Bytes buildStatus(uint16_t msgid, uint16_t cnt, const std::vector<char>& have);
};

} // namespace sdr

#endif // SDR_MAC_MAC_LAYER_H
