#include "phy/ofdm_phy.h"

#include "core/runtime_config.h"
#include "ofdm/ofdm_mod.h"
#include "ofdm/ofdm_demod.h"
#include "qam/qam.h"

#include <cmath>
#include <vector>

namespace sdr {

namespace {

int iqBitsFromMod(ModType m) {
    switch (m) {
        case ModType::Bpsk:  return 1;
        case ModType::Qpsk:  return 2;
        case ModType::Qam16: return 4;
        case ModType::Qam64: return 6;
    }
    return 2;
}

// Поблочный унитарный DFT (M=blk) над всем вектором символов. inverse=false —
// прямой (предкодирование SC-FDMA на передаче), true — обратный (на приёме).
// Нормировка 1/sqrt(M) -> унитарно: точный round-trip и сохранение средней
// мощности на элемент (масштабирование OFDM_mod остаётся валидным). O(M^2).
void dftSpreadBlocks(std::vector<cd>& v, int blk, bool inverse) {
    if (blk <= 1) return;
    const double sgn = inverse ? +1.0 : -1.0;
    const double norm = 1.0 / std::sqrt((double)blk);
    std::vector<cd> tmp(blk);
    for (size_t off = 0; off + blk <= v.size(); off += blk) {
        for (int k = 0; k < blk; ++k) {
            cd acc(0.0, 0.0);
            for (int n = 0; n < blk; ++n) {
                double ph = sgn * 2.0 * M_PI * k * n / blk;
                acc += v[off + n] * cd(std::cos(ph), std::sin(ph));
            }
            tmp[k] = acc * norm;
        }
        for (int k = 0; k < blk; ++k) v[off + k] = tmp[k];
    }
}

OfdmParams paramsFromConfig(const RuntimeConfig& cfg) {
    OfdmParams p;
    p.n_fft         = cfg.ofdm.n_fft;
    p.n_guard       = cfg.ofdm.n_guard;
    p.n_pilots      = cfg.ofdm.n_pilots;
    p.cp_mode       = cfg.ofdm.cp_len;
    p.syms_per_slot = cfg.ofdm.syms_per_slot;
    p.cell_id       = cfg.ofdm.cell_id;
    p.iq_bits       = iqBitsFromMod(cfg.mod);
    return p;
}

} // namespace

OfdmPhy::OfdmPhy(const RuntimeConfig& cfg, bool dft_spread)
    : p_(paramsFromConfig(cfg)), framer_(p_.bits_per_slot()), dft_spread_(dft_spread) {
    omod_   = std::make_unique<OFDM_mod>(p_, amp_pilots_high_);
    odemod_ = std::make_unique<OFDM_demod>(p_, amp_pilots_high_);
    qmod_   = std::make_unique<QAM_mod>();
    qdemod_ = std::make_unique<QAM_demod>(p_.iq_bits);
}

OfdmPhy::~OfdmPhy() = default;

SampleVec OfdmPhy::modulate(const Bytes& frame) {
    auto slots = framer_.frame(frame);
    auto sym = qmod_->modulate(slots, modTypeFromBits(p_.iq_bits));
    if (dft_spread_) // SC-FDMA предкод: M-точечный DFT по блокам данных в каждом слоте
        for (auto& row : sym) dftSpreadBlocks(row, p_.n_active(), /*inverse=*/false);
    auto tx = omod_->modulate(sym); // cd, масштаб 2^14

    // Запас нулей спереди/сзади (нужно демодулятору для sinr/окна CP).
    int pad = 2 * p_.n_fft;
    SampleVec out;
    out.reserve(tx.size() + 2 * pad);
    for (int i = 0; i < pad; ++i) out.emplace_back(0.0f, 0.0f);
    for (const auto& s : tx) out.emplace_back(static_cast<float>(s.real()), static_cast<float>(s.imag()));
    for (int i = 0; i < pad; ++i) out.emplace_back(0.0f, 0.0f);
    return out;
}

std::vector<Bytes> OfdmPhy::demodulate(const SampleVec& iq) {
    for (const auto& s : iq) rx_buffer_.emplace_back(s.real(), s.imag());

    std::vector<Bytes> frames;

    // Нужно хотя бы запас + один слот, иначе ждём ещё отсчётов.
    const size_t min_proc = static_cast<size_t>(p_.n_fft) * (p_.syms_per_slot + 3);
    if (rx_buffer_.size() < min_proc) return frames;

    std::vector<cd> demod_sym;
    try {
        demod_sym = odemod_->demodulate(rx_buffer_);
    } catch (const std::exception&) {
        // Неполный слот в буфере — ждём ещё. Защита от разрастания буфера.
        if (rx_buffer_.size() > static_cast<size_t>(p_.n_fft) * 4000)
            rx_buffer_.clear();
        return frames;
    }

    if (static_cast<int>(demod_sym.size()) < p_.symbols_per_slot()) {
        if (rx_buffer_.size() > static_cast<size_t>(p_.n_fft) * 4000)
            rx_buffer_.clear();
        return frames;
    }

    last_snr_db_ = odemod_->last_sinr_db;
    if (dft_spread_) dftSpreadBlocks(demod_sym, p_.n_active(), /*inverse=*/true); // SC-FDMA де-спред

    // Сохраняем созвездие (прорежаем до ~600 точек) для отображения в UI.
    last_constellation_.clear();
    int cstep = std::max(1, (int)demod_sym.size() / 600);
    for (size_t i = 0; i < demod_sym.size(); i += cstep)
        last_constellation_.emplace_back((float)demod_sym[i].real(), (float)demod_sym[i].imag());

    auto rx_bits = qdemod_->demodulate(demod_sym);

    int bps = p_.bits_per_slot();
    std::vector<std::vector<uint8_t>> rx_slots;
    for (size_t i = 0; i + bps <= rx_bits.size(); i += bps)
        rx_slots.emplace_back(rx_bits.begin() + i, rx_bits.begin() + i + bps);

    bool ok = false;
    auto payload = framer_.deframe(rx_slots, ok);
    if (ok) {
        frames.push_back(std::move(payload));
        rx_buffer_.clear();
    } else if (rx_buffer_.size() > static_cast<size_t>(p_.n_fft) * 4000) {
        rx_buffer_.clear();
    }

    return frames;
}

} // namespace sdr
