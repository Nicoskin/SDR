#include "phy/lora_phy.h"

#include "core/runtime_config.h"

namespace sdr {

namespace {
LoraParams paramsFrom(const RuntimeConfig& cfg) {
    LoraParams lp;
    lp.sf = cfg.lora.sf;
    lp.bw_hz = cfg.lora.bw_hz;
    lp.sample_rate_hz = cfg.rf.sample_rate_hz;
    // semtech_compatible -> совместимый sync word (0x34), иначе наш.
    lp.sync_word = cfg.lora.semtech_compatible ? 0x34 : cfg.lora.sync_word;
    lp.preamble_len = 8;
    return lp;
}
} // namespace

LoraPhy::LoraPhy(const RuntimeConfig& cfg) : modem_(paramsFrom(cfg)) {}

SampleVec LoraPhy::modulate(const Bytes& frame) { return modem_.modulate(frame); }

std::vector<Bytes> LoraPhy::demodulate(const SampleVec& iq) { return modem_.demodulate(iq); }

} // namespace sdr
