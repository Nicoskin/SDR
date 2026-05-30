#include "crypto/crypto.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace sdr {

namespace {

// ------------------------- AES-128 (компактная реализация) -----------------

const uint8_t kSBox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};

uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1b)); }

using Block = std::array<uint8_t, 16>;
using RoundKeys = std::array<uint8_t, 176>; // 11 ключей по 16 байт

RoundKeys keyExpansion(const Block& key) {
    RoundKeys rk{};
    std::memcpy(rk.data(), key.data(), 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4];
        std::memcpy(t, &rk[i - 4], 4);
        if (i % 16 == 0) {
            uint8_t tmp = t[0];
            t[0] = (uint8_t)(kSBox[t[1]] ^ rcon);
            t[1] = kSBox[t[2]];
            t[2] = kSBox[t[3]];
            t[3] = kSBox[tmp];
            rcon = xtime(rcon);
        }
        for (int j = 0; j < 4; ++j) rk[i + j] = (uint8_t)(rk[i - 16 + j] ^ t[j]);
    }
    return rk;
}

void addRoundKey(Block& s, const uint8_t* rk) {
    for (int i = 0; i < 16; ++i) s[i] ^= rk[i];
}
void subBytes(Block& s) { for (auto& b : s) b = kSBox[b]; }
void shiftRows(Block& s) {
    Block t = s;
    for (int r = 1; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            s[r + 4 * c] = t[r + 4 * ((c + r) % 4)];
}
void mixColumns(Block& s) {
    for (int c = 0; c < 4; ++c) {
        uint8_t* col = &s[4 * c];
        uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        col[0] = (uint8_t)(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
        col[1] = (uint8_t)(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
        col[2] = (uint8_t)(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
        col[3] = (uint8_t)((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
    }
}

void aesEncryptBlock(Block& s, const RoundKeys& rk) {
    addRoundKey(s, &rk[0]);
    for (int round = 1; round < 10; ++round) {
        subBytes(s);
        shiftRows(s);
        mixColumns(s);
        addRoundKey(s, &rk[16 * round]);
    }
    subBytes(s);
    shiftRows(s);
    addRoundKey(s, &rk[160]);
}

// Вывод 16-байтового ключа из парольной фразы (простое сведение для учебного
// проекта — не KDF промышленного уровня).
Block deriveKey(const std::string& pass) {
    Block k{};
    for (size_t i = 0; i < pass.size(); ++i) {
        k[i % 16] = (uint8_t)(k[i % 16] * 31 + (uint8_t)pass[i] + (uint8_t)i);
    }
    // Пара раундов перемешивания.
    RoundKeys rk = keyExpansion(k);
    aesEncryptBlock(k, rk);
    return k;
}

std::vector<uint8_t> aesCtr(const std::string& key, uint32_t nonce,
                            const std::vector<uint8_t>& data) {
    Block kb = deriveKey(key);
    RoundKeys rk = keyExpansion(kb);

    std::vector<uint8_t> out(data.size());
    uint32_t counter = 0;
    for (size_t off = 0; off < data.size(); off += 16, ++counter) {
        Block ctr{};
        ctr[0] = (uint8_t)(nonce >> 24); ctr[1] = (uint8_t)(nonce >> 16);
        ctr[2] = (uint8_t)(nonce >> 8);  ctr[3] = (uint8_t)(nonce);
        ctr[12] = (uint8_t)(counter >> 24); ctr[13] = (uint8_t)(counter >> 16);
        ctr[14] = (uint8_t)(counter >> 8);  ctr[15] = (uint8_t)(counter);
        aesEncryptBlock(ctr, rk);
        size_t n = std::min<size_t>(16, data.size() - off);
        for (size_t i = 0; i < n; ++i) out[off + i] = (uint8_t)(data[off + i] ^ ctr[i]);
    }
    return out;
}

// ------------------------- XOR-скремблер -----------------------------------

std::vector<uint8_t> xorStream(const std::string& key, uint32_t nonce,
                               const std::vector<uint8_t>& data) {
    // xorshift32, засеянный хэшем ключа и nonce.
    uint32_t state = 2166136261u ^ nonce;
    for (char c : key) state = (state ^ (uint8_t)c) * 16777619u;
    if (state == 0) state = 0x1234567;

    std::vector<uint8_t> out(data.size());
    for (size_t i = 0; i < data.size(); ++i) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        out[i] = (uint8_t)(data[i] ^ (uint8_t)(state & 0xFF));
    }
    return out;
}

} // namespace

std::vector<uint8_t> cipher(CipherKind kind, const std::string& key,
                            uint32_t nonce, const std::vector<uint8_t>& data) {
    switch (kind) {
        case CipherKind::None: return data;
        case CipherKind::Xor:  return xorStream(key, nonce, data);
        case CipherKind::Aes:  return aesCtr(key, nonce, data);
    }
    return data;
}

} // namespace sdr
