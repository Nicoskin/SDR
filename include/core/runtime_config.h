#ifndef SDR_CORE_RUNTIME_CONFIG_H
#define SDR_CORE_RUNTIME_CONFIG_H

#include <string>
#include <cstdint>

namespace sdr {

// ----- Перечисления режимов -----------------------------------------------

enum class Role { Tx, Rx, Duplex };
enum class PhyType { Null, Ofdm, ScOfdm, Lora };      // Null = passthrough для отладки
enum class TransportType { Loopback, Udp, Pluto };
enum class ModType { Bpsk, Qpsk, Qam16, Qam64 };
enum class CryptoType { None, Xor, Aes };

// ----- Группы параметров ----------------------------------------------------

struct RfConfig {
    double tx_freq_hz     = 2.4e9;   // несущая TX
    double rx_freq_hz     = 2.4e9;   // несущая RX
    double sample_rate_hz = 4.0e6;   // частота дискретизации
    double bandwidth_hz   = 2.0e6;   // аналоговая полоса
    double tx_gain_db     = -20.0;
    double rx_gain_db     = 35.0;
    int    buffer_size    = 3840;    // отсчётов в буфере (по умолчанию как LTE 1 субкадр @ 3.84 МГц)
    std::string pluto_uri = "ip:192.168.2.1"; // usb:x.x.x | ip:pluto.local
    int    pluto_loopback = 0;       // AD9361 loopback: 0=выкл, 1=цифровой TX->RX, 2=RF (тест без кабеля)
    int    pluto_timestamp_every = 0; // 0=выкл; >0 включает timestamp-режим прошивки (метки RX + планируемый TX)
};

// Параметры OFDM (замена config.h #define из OFDM_transceiver).
// Пользователь задаёт только n_fft, cp_len и cell_id; остальные поля —
// производные, считаются applyOfdmDerived() по LTE-подобной нумерологии.
struct OfdmConfig {
    // --- задаются пользователем ---
    int n_fft   = 128;        // строго одно из kOfdmFftSizes
    int cp_len  = 0;          // 0 = обычный (normal), 1 = расширенный (extended)
    int cell_id = 0;          // N_CELL_ID (для PSS/SSS)

    // --- производные (read-only, заполняются applyOfdmDerived) ---
    int n_used        = 72;   // используемые поднесущие (без DC)
    int n_guard       = 55;   // защитные поднесущие (G_SUBCAR)
    int n_pilots      = 12;
    int n_rb          = 6;    // ресурсных блоков
    int syms_per_slot = 6;    // OFDM_SYM_IN_SLOT
};

// Допустимые размеры FFT для OFDM (число поднесущих).
inline constexpr int kOfdmFftSizes[] = {128, 256, 512, 1024};

// Пересчитывает производные параметры OFDM из n_fft и cp_len.
// При недопустимом n_fft снапит к ближайшему разрешённому.
void applyOfdmDerived(OfdmConfig& o);

// Параметры LoRa-подобного CSS-модема.
struct LoraConfig {
    int      sf               = 7;        // spreading factor 7..12
    double   bw_hz            = 125e3;    // 125/250/500 кГц
    int      cr               = 1;        // coding rate 4/(4+cr), cr=1..4
    uint16_t sync_word        = 0x12;     // наш sync word (по умолчанию != Semtech 0x34)
    bool     explicit_header  = true;
    bool     semtech_compatible = false;  // включить совместимый режим (sync 0x34 и т.п.)
};

struct CryptoConfig {
    CryptoType  type = CryptoType::None;
    std::string key  = "changeme";        // парольная фраза / ключ
};

struct ChatConfig {
    std::string nickname    = "user";
    bool        arq         = true;       // надёжная доставка (ACK + ретрансмит)
    int         ack_timeout_ms = 500;
    int         max_retries  = 10;        // раундов дослылки недостающих фрагментов
};

struct UdpConfig {
    std::string peer_host = "127.0.0.1";
    int         tx_port   = 52001;        // куда шлём (порт пира)
    int         rx_port   = 52000;        // что слушаем
};

// ----- Корневая конфигурация ------------------------------------------------

struct RuntimeConfig {
    Role          role      = Role::Duplex;
    PhyType       phy       = PhyType::Null;
    TransportType transport = TransportType::Loopback;
    ModType       mod       = ModType::Qpsk;

    RfConfig     rf;
    OfdmConfig   ofdm;
    LoraConfig   lora;
    CryptoConfig crypto;
    ChatConfig   chat;
    UdpConfig    udp;

    // Загрузка из INI-файла (отсутствующие ключи -> значения по умолчанию).
    static RuntimeConfig fromFile(const std::string& path);

    // Запись текущих значений в INI-файл.
    bool toFile(const std::string& path) const;

    // Переопределение из аргументов командной строки (key=value, --key value).
    void applyArgs(int argc, char** argv);
};

// ----- Хелперы enum <-> string ----------------------------------------------

const char* toString(Role v);
const char* toString(PhyType v);
const char* toString(TransportType v);
const char* toString(ModType v);
const char* toString(CryptoType v);

Role          roleFromString(const std::string& s, Role def = Role::Duplex);
PhyType       phyFromString(const std::string& s, PhyType def = PhyType::Null);
TransportType transportFromString(const std::string& s, TransportType def = TransportType::Loopback);
ModType       modFromString(const std::string& s, ModType def = ModType::Qpsk);
CryptoType    cryptoFromString(const std::string& s, CryptoType def = CryptoType::None);

} // namespace sdr

#endif // SDR_CORE_RUNTIME_CONFIG_H
