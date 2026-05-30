#ifndef SDR_LIB_CRYPTO_H
#define SDR_LIB_CRYPTO_H

#include <cstdint>
#include <string>
#include <vector>

namespace sdr {

enum class CipherKind { None, Xor, Aes };

// Симметричное шифрование (без внешних библиотек).
//  - None: данные без изменений.
//  - Xor:  поточный XOR-скремблер (keystream от ключа и nonce).
//  - Aes:  AES-128 в режиме CTR (encrypt == decrypt).
// nonce обязан совпадать на TX и RX (используем seq кадра).
std::vector<uint8_t> cipher(CipherKind kind, const std::string& key,
                            uint32_t nonce, const std::vector<uint8_t>& data);

} // namespace sdr

#endif // SDR_LIB_CRYPTO_H
