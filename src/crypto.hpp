#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gearup::crypto {

// Pure C++20 RFC 1321 MD5 (matches nbase::AdjustKeySize @ 0x43b280, NID_md5 = 4).
std::array<uint8_t, 16> md5(std::span<const uint8_t> data) noexcept;
std::array<uint8_t, 16> md5(std::string_view text) noexcept;
std::string to_hex(std::span<const uint8_t> data);

// Matches gearup_booster.exe nbase::AdjustKeySize(16, &key) @ 0x56b5e0:
//   - if key.size() < 16: replace with raw 16-byte MD5(key)
//   - if key.size() > 16: truncate to first 16 bytes
std::array<uint8_t, 16> adjust_key_size_16(std::string_view key) noexcept;

// Pure C++20 stateful RC4 stream cipher (matches nbase::Openssl_Encrypt_Stream<1> @ 0x5742a0).
// Control Plane uses two independent continuous instances per TCP session: one for TX, one for RX.
class StatefulRc4 {
public:
    StatefulRc4() = default;
    explicit StatefulRc4(std::span<const uint8_t> key) { init(key); }

    void init(std::span<const uint8_t> key) noexcept;
    void process_in_place(std::span<uint8_t> data) noexcept;
    std::vector<uint8_t> process(std::span<const uint8_t> data);

    bool initialized() const noexcept { return initialized_; }

private:
    std::array<uint8_t, 256> s_{};
    uint8_t i_ = 0;
    uint8_t j_ = 0;
    bool initialized_ = false;
};

// Pure C++20 RFC 2268 RC2-128-ECB with PKCS#7 padding.
// Matches gearup_booster.exe nbase::Openssl_Encrypt_Symmetry_Key<0x0a> @ 0x574790
// (OpenSSL EVP_rc2_ecb(), NID = 38, block_size = 8, key_len = 16, effective_bits = 128).
class Rc2Ecb128 {
public:
    Rc2Ecb128() = default;
    explicit Rc2Ecb128(std::span<const uint8_t, 16> key) { set_key(key); }

    void set_key(std::span<const uint8_t, 16> key) noexcept;
    std::vector<uint8_t> encrypt_pkcs7(std::span<const uint8_t> plaintext) const;
    std::optional<std::vector<uint8_t>> decrypt_pkcs7(std::span<const uint8_t> ciphertext) const;

private:
    std::array<uint16_t, 64> ek_{};
    bool ready_ = false;

    void encrypt_block(const uint8_t in[8], uint8_t out[8]) const noexcept;
    void decrypt_block(const uint8_t in[8], uint8_t out[8]) const noexcept;
};

// 512-bit RSA keypair (e = 65537) built directly on OpenSSL BIGNUM so it works reliably
// across OpenSSL 1.1 / 3.x / 4.x regardless of EVP minimum-key-size security policies.
// Matches Control Plane cmd=1 handshake (gearup_booster.exe @ 0x56c240 & 0x6b081d).
class Rsa512Keypair {
public:
    Rsa512Keypair() = default;
    ~Rsa512Keypair();

    Rsa512Keypair(const Rsa512Keypair&) = delete;
    Rsa512Keypair& operator=(const Rsa512Keypair&) = delete;
    Rsa512Keypair(Rsa512Keypair&& other) noexcept;
    Rsa512Keypair& operator=(Rsa512Keypair&& other) noexcept;

    static std::optional<Rsa512Keypair> generate();

    // 64-byte big-endian modulus n (MSB guaranteed >= 0x80).
    std::array<uint8_t, 64> modulus_be() const;

    // Builds exact Control Plane cmd=1 Body:
    //   0x00 || n_64_be || random_padding(10..59 bytes, each in 0..99).
    std::vector<uint8_t> build_gearup_pubkey_body() const;

    // PKCS#1 v1.5 decryption of 64-byte ciphertext (e.g. 16-byte RC4 session key).
    std::optional<std::vector<uint8_t>> decrypt_pkcs1_v15(std::span<const uint8_t> ciphertext) const;

    // PKCS#1 v1.5 encryption helper (for isolated unit tests).
    std::optional<std::vector<uint8_t>> encrypt_pkcs1_v15(std::span<const uint8_t> plaintext) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

// Matches tun2proxy.dll @ 0x10088ad0: single-byte XOR when key_byte != 0.
void xor_in_place(std::span<uint8_t> data, uint8_t key_byte) noexcept;

// Bounded zlib helpers for Control Plane Packet.Compress == 1.
std::optional<std::vector<uint8_t>> zlib_decompress(std::span<const uint8_t> compressed,
                                                    std::size_t max_output = 16u * 1024u * 1024u);
std::optional<std::vector<uint8_t>> zlib_compress(std::span<const uint8_t> raw);

// Secure random bytes via OpenSSL RAND_bytes.
bool random_bytes(std::span<uint8_t> out) noexcept;

}  // namespace gearup::crypto
