#include "core/runtime_config.h"

#include "core/ini.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace sdr {

namespace {
std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
} // namespace

void applyOfdmDerived(OfdmConfig& o) {
    // Снап n_fft к ближайшему допустимому размеру.
    bool valid = false;
    for (int s : kOfdmFftSizes) if (o.n_fft == s) { valid = true; break; }
    if (!valid) {
        int best = kOfdmFftSizes[0];
        for (int s : kOfdmFftSizes)
            if (std::abs(s - o.n_fft) < std::abs(best - o.n_fft)) best = s;
        o.n_fft = best;
    }

    // Используемые поднесущие по LTE-подобной нумерологии (без DC):
    //   128->72(6РБ), 256->180(15), 512->300(25), 1024->600(50).
    switch (o.n_fft) {
        case 256:  o.n_used = 180; break;
        case 512:  o.n_used = 300; break;
        case 1024: o.n_used = 600; break;
        case 128:
        default:   o.n_used = 72;  break;
    }

    o.n_guard       = o.n_fft - o.n_used - 1;   // -1 на DC; для 128 даёт 55
    o.n_rb          = o.n_used / 12;
    o.n_pilots      = 2 * o.n_rb;               // 2 пилота на РБ; для 128 даёт 12
    o.syms_per_slot = (o.cp_len != 0) ? 5 : 6;  // как OFDM_SYM_IN_SLOT в config.h
}

// ----- enum -> string -------------------------------------------------------

const char* toString(Role v) {
    switch (v) {
        case Role::Tx:     return "tx";
        case Role::Rx:     return "rx";
        case Role::Duplex: return "duplex";
    }
    return "duplex";
}

const char* toString(PhyType v) {
    switch (v) {
        case PhyType::Null:   return "null";
        case PhyType::Ofdm:   return "ofdm";
        case PhyType::ScOfdm: return "sc-ofdm";
        case PhyType::Lora:   return "lora";
    }
    return "null";
}

const char* toString(TransportType v) {
    switch (v) {
        case TransportType::Loopback: return "loopback";
        case TransportType::Udp:      return "udp";
        case TransportType::Pluto:    return "pluto";
    }
    return "loopback";
}

const char* toString(ModType v) {
    switch (v) {
        case ModType::Bpsk:  return "bpsk";
        case ModType::Qpsk:  return "qpsk";
        case ModType::Qam16: return "qam16";
        case ModType::Qam64: return "qam64";
    }
    return "qpsk";
}

const char* toString(CryptoType v) {
    switch (v) {
        case CryptoType::None: return "none";
        case CryptoType::Xor:  return "xor";
        case CryptoType::Aes:  return "aes";
    }
    return "none";
}

// ----- string -> enum -------------------------------------------------------

Role roleFromString(const std::string& s, Role def) {
    std::string v = toLower(s);
    if (v == "tx") return Role::Tx;
    if (v == "rx") return Role::Rx;
    if (v == "duplex") return Role::Duplex;
    return def;
}

PhyType phyFromString(const std::string& s, PhyType def) {
    std::string v = toLower(s);
    if (v == "null") return PhyType::Null;
    if (v == "ofdm") return PhyType::Ofdm;
    if (v == "sc-ofdm" || v == "scofdm" || v == "sc_ofdm") return PhyType::ScOfdm;
    if (v == "lora") return PhyType::Lora;
    return def;
}

TransportType transportFromString(const std::string& s, TransportType def) {
    std::string v = toLower(s);
    if (v == "loopback") return TransportType::Loopback;
    if (v == "udp") return TransportType::Udp;
    if (v == "pluto") return TransportType::Pluto;
    return def;
}

ModType modFromString(const std::string& s, ModType def) {
    std::string v = toLower(s);
    if (v == "bpsk") return ModType::Bpsk;
    if (v == "qpsk") return ModType::Qpsk;
    if (v == "qam16" || v == "16qam") return ModType::Qam16;
    if (v == "qam64" || v == "64qam") return ModType::Qam64;
    return def;
}

CryptoType cryptoFromString(const std::string& s, CryptoType def) {
    std::string v = toLower(s);
    if (v == "none") return CryptoType::None;
    if (v == "xor") return CryptoType::Xor;
    if (v == "aes") return CryptoType::Aes;
    return def;
}

// ----- загрузка/сохранение --------------------------------------------------

RuntimeConfig RuntimeConfig::fromFile(const std::string& path) {
    RuntimeConfig c; // дефолты
    Ini ini;
    if (!ini.load(path)) {
        return c; // файла нет — работаем на дефолтах
    }

    c.role      = roleFromString(ini.getString("general", "role", toString(c.role)), c.role);
    c.phy       = phyFromString(ini.getString("general", "phy", toString(c.phy)), c.phy);
    c.transport = transportFromString(ini.getString("general", "transport", toString(c.transport)), c.transport);
    c.mod       = modFromString(ini.getString("general", "modulation", toString(c.mod)), c.mod);

    c.rf.tx_freq_hz     = ini.getDouble("rf", "tx_freq_hz", c.rf.tx_freq_hz);
    c.rf.rx_freq_hz     = ini.getDouble("rf", "rx_freq_hz", c.rf.rx_freq_hz);
    c.rf.sample_rate_hz = ini.getDouble("rf", "sample_rate_hz", c.rf.sample_rate_hz);
    c.rf.bandwidth_hz   = ini.getDouble("rf", "bandwidth_hz", c.rf.bandwidth_hz);
    c.rf.tx_gain_db     = ini.getDouble("rf", "tx_gain_db", c.rf.tx_gain_db);
    c.rf.rx_gain_db     = ini.getDouble("rf", "rx_gain_db", c.rf.rx_gain_db);
    c.rf.buffer_size    = ini.getInt("rf", "buffer_size", c.rf.buffer_size);
    c.rf.pluto_uri      = ini.getString("rf", "pluto_uri", c.rf.pluto_uri);
    c.rf.pluto_loopback = ini.getInt("rf", "pluto_loopback", c.rf.pluto_loopback);
    c.rf.pluto_timestamp_every = ini.getInt("rf", "pluto_timestamp_every", c.rf.pluto_timestamp_every);

    c.ofdm.n_fft   = ini.getInt("ofdm", "n_fft", c.ofdm.n_fft);
    c.ofdm.cp_len  = ini.getInt("ofdm", "cp_len", c.ofdm.cp_len);
    c.ofdm.cell_id = ini.getInt("ofdm", "cell_id", c.ofdm.cell_id);
    applyOfdmDerived(c.ofdm); // guard/pilots/rb/syms_per_slot — производные

    c.lora.sf                = ini.getInt("lora", "sf", c.lora.sf);
    c.lora.bw_hz             = ini.getDouble("lora", "bw_hz", c.lora.bw_hz);
    c.lora.cr                = ini.getInt("lora", "cr", c.lora.cr);
    c.lora.sync_word         = static_cast<uint16_t>(ini.getInt("lora", "sync_word", c.lora.sync_word));
    c.lora.explicit_header   = ini.getBool("lora", "explicit_header", c.lora.explicit_header);
    c.lora.semtech_compatible = ini.getBool("lora", "semtech_compatible", c.lora.semtech_compatible);

    c.crypto.type = cryptoFromString(ini.getString("crypto", "type", toString(c.crypto.type)), c.crypto.type);
    c.crypto.key  = ini.getString("crypto", "key", c.crypto.key);

    c.chat.nickname      = ini.getString("chat", "nickname", c.chat.nickname);
    c.chat.arq           = ini.getBool("chat", "arq", c.chat.arq);
    c.chat.ack_timeout_ms = ini.getInt("chat", "ack_timeout_ms", c.chat.ack_timeout_ms);
    c.chat.max_retries   = ini.getInt("chat", "max_retries", c.chat.max_retries);

    c.udp.peer_host = ini.getString("udp", "peer_host", c.udp.peer_host);
    c.udp.tx_port   = ini.getInt("udp", "tx_port", c.udp.tx_port);
    c.udp.rx_port   = ini.getInt("udp", "rx_port", c.udp.rx_port);

    return c;
}

bool RuntimeConfig::toFile(const std::string& path) const {
    Ini ini;
    ini.set("general", "role", toString(role));
    ini.set("general", "phy", toString(phy));
    ini.set("general", "transport", toString(transport));
    ini.set("general", "modulation", toString(mod));

    ini.set("rf", "tx_freq_hz", std::to_string(rf.tx_freq_hz));
    ini.set("rf", "rx_freq_hz", std::to_string(rf.rx_freq_hz));
    ini.set("rf", "sample_rate_hz", std::to_string(rf.sample_rate_hz));
    ini.set("rf", "bandwidth_hz", std::to_string(rf.bandwidth_hz));
    ini.set("rf", "tx_gain_db", std::to_string(rf.tx_gain_db));
    ini.set("rf", "rx_gain_db", std::to_string(rf.rx_gain_db));
    ini.set("rf", "buffer_size", std::to_string(rf.buffer_size));
    ini.set("rf", "pluto_uri", rf.pluto_uri);
    ini.set("rf", "pluto_loopback", std::to_string(rf.pluto_loopback));
    ini.set("rf", "pluto_timestamp_every", std::to_string(rf.pluto_timestamp_every));

    ini.set("ofdm", "n_fft", std::to_string(ofdm.n_fft));
    ini.set("ofdm", "cp_len", std::to_string(ofdm.cp_len));
    ini.set("ofdm", "cell_id", std::to_string(ofdm.cell_id));

    ini.set("lora", "sf", std::to_string(lora.sf));
    ini.set("lora", "bw_hz", std::to_string(lora.bw_hz));
    ini.set("lora", "cr", std::to_string(lora.cr));
    ini.set("lora", "sync_word", std::to_string(lora.sync_word));
    ini.set("lora", "explicit_header", lora.explicit_header ? "true" : "false");
    ini.set("lora", "semtech_compatible", lora.semtech_compatible ? "true" : "false");

    ini.set("crypto", "type", toString(crypto.type));
    ini.set("crypto", "key", crypto.key);

    ini.set("chat", "nickname", chat.nickname);
    ini.set("chat", "arq", chat.arq ? "true" : "false");
    ini.set("chat", "ack_timeout_ms", std::to_string(chat.ack_timeout_ms));
    ini.set("chat", "max_retries", std::to_string(chat.max_retries));

    ini.set("udp", "peer_host", udp.peer_host);
    ini.set("udp", "tx_port", std::to_string(udp.tx_port));
    ini.set("udp", "rx_port", std::to_string(udp.rx_port));

    return ini.save(path);
}

void RuntimeConfig::applyArgs(int argc, char** argv) {
    // Поддержка простых переопределений: key=value.
    // Примеры: transport=pluto rf.pluto_uri=usb:1.4.5 chat.nickname=alice
    auto apply = [this](const std::string& key, const std::string& val) {
        if (key == "role")              role = roleFromString(val, role);
        else if (key == "phy")          phy = phyFromString(val, phy);
        else if (key == "transport")    transport = transportFromString(val, transport);
        else if (key == "modulation")   mod = modFromString(val, mod);
        else if (key == "rf.pluto_uri") rf.pluto_uri = val;
        else if (key == "rf.pluto_loopback") rf.pluto_loopback = std::stoi(val);
        else if (key == "rf.pluto_timestamp_every") rf.pluto_timestamp_every = std::stoi(val);
        else if (key == "rf.tx_freq_hz")     rf.tx_freq_hz = std::stod(val);
        else if (key == "rf.rx_freq_hz")     rf.rx_freq_hz = std::stod(val);
        else if (key == "rf.sample_rate_hz") rf.sample_rate_hz = std::stod(val);
        else if (key == "rf.bandwidth_hz")   rf.bandwidth_hz = std::stod(val);
        else if (key == "rf.tx_gain_db")     rf.tx_gain_db = std::stod(val);
        else if (key == "rf.rx_gain_db")     rf.rx_gain_db = std::stod(val);
        else if (key == "chat.nickname")     chat.nickname = val;
        else if (key == "udp.peer_host")     udp.peer_host = val;
        else if (key == "udp.tx_port")       udp.tx_port = std::stoi(val);
        else if (key == "udp.rx_port")       udp.rx_port = std::stoi(val);
        else if (key == "crypto.type")       crypto.type = cryptoFromString(val, crypto.type);
        else if (key == "crypto.key")        crypto.key = val;
    };

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto eq = a.find('=');
        if (eq == std::string::npos) continue;
        try {
            apply(a.substr(0, eq), a.substr(eq + 1));
        } catch (...) {
            // игнорируем некорректные значения
        }
    }
}

} // namespace sdr
