#include "crypto.hpp"

#include <openssl/bn.h>
#include <openssl/rand.h>
#include <zlib.h>

#include <algorithm>
#include <cstring>

namespace gearup::crypto {

namespace {

inline uint32_t rotl32(uint32_t x, uint32_t n) noexcept {
    return (x << n) | (x >> (32u - n));
}

inline uint16_t rotl16(uint16_t x, uint16_t n) noexcept {
    return static_cast<uint16_t>((x << n) | (x >> (16u - n)));
}

inline uint16_t rotr16(uint16_t x, uint16_t n) noexcept {
    return static_cast<uint16_t>((x >> n) | (x << (16u - n)));
}

inline uint32_t load_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline void store_le32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

// RFC 2268 PITABLE (256-byte permutation table for RC2 key schedule)
constexpr std::array<uint8_t, 256> kRc2PiTable = {
    0xd9, 0x78, 0xf9, 0xc4, 0x19, 0xdd, 0xb5, 0xed, 0x28, 0xe9, 0xfd, 0x79, 0x4a, 0xa0, 0xd8, 0x9d,
    0xc6, 0x7e, 0x37, 0x83, 0x2b, 0x76, 0x53, 0x8e, 0x62, 0x4c, 0x64, 0x88, 0x44, 0x8b, 0xfb, 0xa2,
    0x17, 0x9a, 0x59, 0xf5, 0x87, 0xb3, 0x4f, 0x13, 0x61, 0x45, 0x6d, 0x8d, 0x09, 0x81, 0x7d, 0x32,
    0xbd, 0x8f, 0x40, 0xeb, 0x86, 0xb7, 0x7b, 0x0b, 0xf0, 0x95, 0x21, 0x22, 0x5c, 0x6b, 0x4e, 0x82,
    0x54, 0xd6, 0x65, 0x93, 0xce, 0x60, 0xb2, 0x1c, 0x73, 0x56, 0xc0, 0x14, 0xa7, 0x8c, 0xf1, 0xdc,
    0x12, 0x75, 0xca, 0x1f, 0x3b, 0xbe, 0xe4, 0xd1, 0x42, 0x3d, 0xd4, 0x30, 0xa3, 0x3c, 0xb6, 0x26,
    0x6f, 0xbf, 0x0e, 0xda, 0x46, 0x69, 0x07, 0x57, 0x27, 0xf2, 0x1d, 0x9b, 0xbc, 0x94, 0x43, 0x03,
    0xf8, 0x11, 0xc7, 0xf6, 0x90, 0xef, 0x3e, 0xe7, 0x06, 0xc3, 0xd5, 0x2f, 0xc8, 0x66, 0x1e, 0xd7,
    0x08, 0xe8, 0xea, 0xde, 0x80, 0x52, 0xee, 0xf7, 0x84, 0xaa, 0x72, 0xac, 0x35, 0x4d, 0x6a, 0x2a,
    0x96, 0x1a, 0xd2, 0x71, 0x5a, 0x15, 0x49, 0x74, 0x4b, 0x9f, 0xd0, 0x5e, 0x04, 0x18, 0xa4, 0xec,
    0xc2, 0xe0, 0x41, 0x6e, 0x0f, 0x51, 0xcb, 0xcc, 0x24, 0x91, 0xaf, 0x50, 0xa1, 0xf4, 0x70, 0x39,
    0x99, 0x7c, 0x3a, 0x85, 0x23, 0xb8, 0xb4, 0x7a, 0xfc, 0x02, 0x36, 0x5b, 0x25, 0x55, 0x97, 0x31,
    0x2d, 0x5d, 0xfa, 0x98, 0xe3, 0x8a, 0x92, 0xae, 0x05, 0xdf, 0x29, 0x10, 0x67, 0x6c, 0xba, 0xc9,
    0xd3, 0x00, 0xe6, 0xcf, 0xe1, 0x9e, 0xa8, 0x2c, 0x63, 0x16, 0x01, 0x3f, 0x58, 0xe2, 0x89, 0xa9,
    0x0d, 0x38, 0x34, 0x1b, 0xab, 0x33, 0xff, 0xb0, 0xbb, 0x48, 0x0c, 0x5f, 0xb9, 0xb1, 0xcd, 0x2e,
    0xc5, 0xf3, 0xdb, 0x47, 0xe5, 0xa5, 0x9c, 0x77, 0x0a, 0xa6, 0x20, 0x68, 0xfe, 0x7f, 0xc1, 0xad,
};

constexpr std::array<uint32_t, 64> kMd5K = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
};

constexpr std::array<uint32_t, 64> kMd5S = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

void md5_compress(uint32_t state[4], const uint8_t block[64]) noexcept {
    uint32_t m[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = load_le32(block + i * 4);
    }
    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];

    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t f = 0;
        uint32_t g = 0;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5u * i + 1u) & 15u;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3u * i + 5u) & 15u;
        } else {
            f = c ^ (b | (~d));
            g = (7u * i) & 15u;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + kMd5K[i] + m[g], kMd5S[i]);
        a = tmp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

}  // namespace

std::array<uint8_t, 16> md5(std::span<const uint8_t> data) noexcept {
    uint32_t state[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    std::size_t off = 0;
    while (data.size() - off >= 64) {
        md5_compress(state, data.data() + off);
        off += 64;
    }

    uint8_t tail[128]{};
    std::size_t rem = data.size() - off;
    if (rem > 0) {
        std::memcpy(tail, data.data() + off, rem);
    }
    tail[rem] = 0x80u;
    std::size_t pad_len = (rem < 56) ? 64 : 128;
    uint64_t bit_len = static_cast<uint64_t>(data.size()) * 8ULL;
    store_le32(tail + pad_len - 8, static_cast<uint32_t>(bit_len & 0xFFFFFFFFu));
    store_le32(tail + pad_len - 4, static_cast<uint32_t>(bit_len >> 32));

    md5_compress(state, tail);
    if (pad_len == 128) {
        md5_compress(state, tail + 64);
    }

    std::array<uint8_t, 16> out{};
    for (int i = 0; i < 4; ++i) {
        store_le32(out.data() + i * 4, state[i]);
    }
    return out;
}

std::array<uint8_t, 16> md5(std::string_view text) noexcept {
    return md5(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

std::string to_hex(std::span<const uint8_t> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::array<uint8_t, 16> adjust_key_size_16(std::string_view key) noexcept {
    if (key.size() < 16) {
        return md5(key);
    }
    std::array<uint8_t, 16> out{};
    std::memcpy(out.data(), key.data(), 16);
    return out;
}

void StatefulRc4::init(std::span<const uint8_t> key) noexcept {
    for (int idx = 0; idx < 256; ++idx) {
        s_[static_cast<std::size_t>(idx)] = static_cast<uint8_t>(idx);
    }
    if (!key.empty()) {
        uint8_t j = 0;
        for (int idx = 0; idx < 256; ++idx) {
            j = static_cast<uint8_t>(j + s_[static_cast<std::size_t>(idx)] +
                                     key[static_cast<std::size_t>(idx) % key.size()]);
            std::swap(s_[static_cast<std::size_t>(idx)], s_[j]);
        }
    }
    i_ = 0;
    j_ = 0;
    initialized_ = true;
}

void StatefulRc4::process_in_place(std::span<uint8_t> data) noexcept {
    if (!initialized_) return;
    for (uint8_t& b : data) {
        i_ = static_cast<uint8_t>(i_ + 1u);
        j_ = static_cast<uint8_t>(j_ + s_[i_]);
        std::swap(s_[i_], s_[j_]);
        uint8_t k = s_[static_cast<uint8_t>(s_[i_] + s_[j_])];
        b ^= k;
    }
}

std::vector<uint8_t> StatefulRc4::process(std::span<const uint8_t> data) {
    std::vector<uint8_t> out(data.begin(), data.end());
    process_in_place(out);
    return out;
}

void Rc2Ecb128::set_key(std::span<const uint8_t, 16> key) noexcept {
    // RFC 2268 key expansion for T = 16 bytes, T1 = 128 effective bits (T8 = 16, TM = 0xFF).
    std::array<uint8_t, 128> l{};
    std::memcpy(l.data(), key.data(), 16);

    for (std::size_t i = 16; i < 128; ++i) {
        l[i] = kRc2PiTable[static_cast<uint8_t>(l[i - 1] + l[i - 16])];
    }
    // T8 = 16, TM = 0xFF => l[128 - 16] = PITABLE[l[112] & 0xFF]
    l[112] = kRc2PiTable[l[112]];
    for (int i = 111; i >= 0; --i) {
        l[static_cast<std::size_t>(i)] =
            kRc2PiTable[l[static_cast<std::size_t>(i + 1)] ^ l[static_cast<std::size_t>(i + 16)]];
    }

    for (std::size_t i = 0; i < 64; ++i) {
        ek_[i] = static_cast<uint16_t>(l[2 * i] | (static_cast<uint16_t>(l[2 * i + 1]) << 8));
    }
    ready_ = true;
}

void Rc2Ecb128::encrypt_block(const uint8_t in[8], uint8_t out[8]) const noexcept {
    uint16_t r[4] = {
        static_cast<uint16_t>(in[0] | (static_cast<uint16_t>(in[1]) << 8)),
        static_cast<uint16_t>(in[2] | (static_cast<uint16_t>(in[3]) << 8)),
        static_cast<uint16_t>(in[4] | (static_cast<uint16_t>(in[5]) << 8)),
        static_cast<uint16_t>(in[6] | (static_cast<uint16_t>(in[7]) << 8)),
    };

    std::size_t j = 0;
    auto mix_round = [&]() {
        r[0] = rotl16(static_cast<uint16_t>(r[0] + ek_[j++] + (r[3] & r[2]) + ((~r[3]) & r[1])), 1);
        r[1] = rotl16(static_cast<uint16_t>(r[1] + ek_[j++] + (r[0] & r[3]) + ((~r[0]) & r[2])), 2);
        r[2] = rotl16(static_cast<uint16_t>(r[2] + ek_[j++] + (r[1] & r[0]) + ((~r[1]) & r[3])), 3);
        r[3] = rotl16(static_cast<uint16_t>(r[3] + ek_[j++] + (r[2] & r[1]) + ((~r[2]) & r[0])), 5);
    };
    auto mash_round = [&]() {
        r[0] = static_cast<uint16_t>(r[0] + ek_[r[3] & 63u]);
        r[1] = static_cast<uint16_t>(r[1] + ek_[r[0] & 63u]);
        r[2] = static_cast<uint16_t>(r[2] + ek_[r[1] & 63u]);
        r[3] = static_cast<uint16_t>(r[3] + ek_[r[2] & 63u]);
    };

    for (int i = 0; i < 5; ++i) mix_round();
    mash_round();
    for (int i = 0; i < 6; ++i) mix_round();
    mash_round();
    for (int i = 0; i < 5; ++i) mix_round();

    for (int i = 0; i < 4; ++i) {
        out[2 * i] = static_cast<uint8_t>(r[i] & 0xFFu);
        out[2 * i + 1] = static_cast<uint8_t>((r[i] >> 8) & 0xFFu);
    }
}

void Rc2Ecb128::decrypt_block(const uint8_t in[8], uint8_t out[8]) const noexcept {
    uint16_t r[4] = {
        static_cast<uint16_t>(in[0] | (static_cast<uint16_t>(in[1]) << 8)),
        static_cast<uint16_t>(in[2] | (static_cast<uint16_t>(in[3]) << 8)),
        static_cast<uint16_t>(in[4] | (static_cast<uint16_t>(in[5]) << 8)),
        static_cast<uint16_t>(in[6] | (static_cast<uint16_t>(in[7]) << 8)),
    };

    std::size_t j = 63;
    auto r_mix_round = [&]() {
        r[3] = static_cast<uint16_t>(rotr16(r[3], 5) - ek_[j--] - (r[2] & r[1]) - ((~r[2]) & r[0]));
        r[2] = static_cast<uint16_t>(rotr16(r[2], 3) - ek_[j--] - (r[1] & r[0]) - ((~r[1]) & r[3]));
        r[1] = static_cast<uint16_t>(rotr16(r[1], 2) - ek_[j--] - (r[0] & r[3]) - ((~r[0]) & r[2]));
        r[0] = static_cast<uint16_t>(rotr16(r[0], 1) - ek_[j--] - (r[3] & r[2]) - ((~r[3]) & r[1]));
    };
    auto r_mash_round = [&]() {
        r[3] = static_cast<uint16_t>(r[3] - ek_[r[2] & 63u]);
        r[2] = static_cast<uint16_t>(r[2] - ek_[r[1] & 63u]);
        r[1] = static_cast<uint16_t>(r[1] - ek_[r[0] & 63u]);
        r[0] = static_cast<uint16_t>(r[0] - ek_[r[3] & 63u]);
    };

    for (int i = 0; i < 5; ++i) r_mix_round();
    r_mash_round();
    for (int i = 0; i < 6; ++i) r_mix_round();
    r_mash_round();
    for (int i = 0; i < 5; ++i) r_mix_round();

    for (int i = 0; i < 4; ++i) {
        out[2 * i] = static_cast<uint8_t>(r[i] & 0xFFu);
        out[2 * i + 1] = static_cast<uint8_t>((r[i] >> 8) & 0xFFu);
    }
}

std::vector<uint8_t> Rc2Ecb128::encrypt_pkcs7(std::span<const uint8_t> plaintext) const {
    if (!ready_) return {};
    std::size_t pad = 8u - (plaintext.size() % 8u);
    std::vector<uint8_t> padded(plaintext.begin(), plaintext.end());
    padded.insert(padded.end(), pad, static_cast<uint8_t>(pad));

    std::vector<uint8_t> out(padded.size());
    for (std::size_t off = 0; off < padded.size(); off += 8) {
        encrypt_block(padded.data() + off, out.data() + off);
    }
    return out;
}

std::optional<std::vector<uint8_t>> Rc2Ecb128::decrypt_pkcs7(std::span<const uint8_t> ciphertext) const {
    if (!ready_ || ciphertext.empty() || (ciphertext.size() % 8u) != 0) {
        return std::nullopt;
    }
    std::vector<uint8_t> out(ciphertext.size());
    for (std::size_t off = 0; off < ciphertext.size(); off += 8) {
        decrypt_block(ciphertext.data() + off, out.data() + off);
    }
    uint8_t pad = out.back();
    if (pad == 0 || pad > 8 || pad > out.size()) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < pad; ++i) {
        if (out[out.size() - 1 - i] != pad) {
            return std::nullopt;
        }
    }
    out.resize(out.size() - pad);
    return out;
}

struct Rsa512Keypair::Impl {
    BIGNUM* n = nullptr;
    BIGNUM* e = nullptr;
    BIGNUM* d = nullptr;

    ~Impl() {
        BN_clear_free(d);
        BN_free(e);
        BN_free(n);
    }
};

Rsa512Keypair::~Rsa512Keypair() {
    delete impl_;
}

Rsa512Keypair::Rsa512Keypair(Rsa512Keypair&& other) noexcept : impl_(other.impl_) {
    other.impl_ = nullptr;
}

Rsa512Keypair& Rsa512Keypair::operator=(Rsa512Keypair&& other) noexcept {
    if (this != &other) {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

std::optional<Rsa512Keypair> Rsa512Keypair::generate() {
    BN_CTX* ctx = BN_CTX_new();
    if (!ctx) return std::nullopt;

    auto cleanup = [&](BIGNUM* p, BIGNUM* q, BIGNUM* p1, BIGNUM* q1, BIGNUM* phi, BIGNUM* gcd) {
        BN_clear_free(p);
        BN_clear_free(q);
        BN_clear_free(p1);
        BN_clear_free(q1);
        BN_clear_free(phi);
        BN_free(gcd);
        BN_CTX_free(ctx);
    };

    BIGNUM* p = BN_new();
    BIGNUM* q = BN_new();
    BIGNUM* p1 = BN_new();
    BIGNUM* q1 = BN_new();
    BIGNUM* phi = BN_new();
    BIGNUM* gcd = BN_new();
    auto* impl = new Impl();
    impl->n = BN_new();
    impl->e = BN_new();
    impl->d = BN_new();

    if (!p || !q || !p1 || !q1 || !phi || !gcd || !impl->n || !impl->e || !impl->d) {
        delete impl;
        cleanup(p, q, p1, q1, phi, gcd);
        return std::nullopt;
    }

    BN_set_word(impl->e, 65537u);

    bool ok = false;
    for (int attempt = 0; attempt < 32; ++attempt) {
        // Generate two 256-bit primes with top two bits set so p*q is guaranteed 512 bits (MSB >= 0x80).
        if (!BN_generate_prime_ex2(p, 256, 0, nullptr, nullptr, nullptr, ctx)) continue;
        if (!BN_generate_prime_ex2(q, 256, 0, nullptr, nullptr, nullptr, ctx)) continue;
        if (BN_cmp(p, q) == 0) continue;

        if (!BN_mul(impl->n, p, q, ctx)) continue;
        if (BN_num_bits(impl->n) != 512) continue;

        if (!BN_sub(p1, p, BN_value_one())) continue;
        if (!BN_sub(q1, q, BN_value_one())) continue;
        if (!BN_mul(phi, p1, q1, ctx)) continue;
        if (!BN_gcd(gcd, impl->e, phi, ctx)) continue;
        if (!BN_is_one(gcd)) continue;

        if (!BN_mod_inverse(impl->d, impl->e, phi, ctx)) continue;
        ok = true;
        break;
    }

    cleanup(p, q, p1, q1, phi, gcd);
    if (!ok) {
        delete impl;
        return std::nullopt;
    }

    Rsa512Keypair kp;
    kp.impl_ = impl;
    return kp;
}

std::array<uint8_t, 64> Rsa512Keypair::modulus_be() const {
    std::array<uint8_t, 64> out{};
    if (impl_ && impl_->n) {
        BN_bn2binpad(impl_->n, out.data(), static_cast<int>(out.size()));
    }
    return out;
}

std::vector<uint8_t> Rsa512Keypair::build_gearup_pubkey_body() const {
    // Matches gearup_booster.exe SessionKeyService @ 0x6b081d:
    //   0x00 || n_64_be || random_padding(10..59 bytes, each in [0, 99]).
    uint8_t rlen = 0;
    random_bytes(std::span<uint8_t>(&rlen, 1));
    std::size_t pad_len = 10u + (rlen % 50u);

    std::vector<uint8_t> body;
    body.reserve(1u + 64u + pad_len);
    body.push_back(0x00u);
    auto mod = modulus_be();
    body.insert(body.end(), mod.begin(), mod.end());

    std::vector<uint8_t> pad(pad_len);
    random_bytes(pad);
    for (uint8_t& b : pad) {
        b = static_cast<uint8_t>(b % 100u);
    }
    body.insert(body.end(), pad.begin(), pad.end());
    return body;
}

std::optional<std::vector<uint8_t>> Rsa512Keypair::decrypt_pkcs1_v15(
    std::span<const uint8_t> ciphertext) const {
    if (!impl_ || !impl_->n || !impl_->d || ciphertext.empty() || ciphertext.size() > 64) {
        return std::nullopt;
    }

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* c = BN_bin2bn(ciphertext.data(), static_cast<int>(ciphertext.size()), nullptr);
    BIGNUM* m = BN_new();
    if (!ctx || !c || !m) {
        BN_free(c);
        BN_clear_free(m);
        BN_CTX_free(ctx);
        return std::nullopt;
    }

    bool ok = (BN_cmp(c, impl_->n) < 0) && (BN_mod_exp(m, c, impl_->d, impl_->n, ctx) == 1);
    std::array<uint8_t, 64> em{};
    if (ok) {
        ok = (BN_bn2binpad(m, em.data(), static_cast<int>(em.size())) == 64);
    }

    BN_free(c);
    BN_clear_free(m);
    BN_CTX_free(ctx);

    if (!ok) return std::nullopt;
    if (em[0] != 0x00u || em[1] != 0x02u) return std::nullopt;

    std::size_t sep = 2;
    while (sep < em.size() && em[sep] != 0x00u) {
        ++sep;
    }
    // RFC 8017 PKCS#1 v1.5 requires at least 8 non-zero padding bytes before 0x00 separator.
    if (sep < 10 || sep >= em.size()) {
        return std::nullopt;
    }
    return std::vector<uint8_t>(em.begin() + static_cast<std::ptrdiff_t>(sep + 1), em.end());
}

std::optional<std::vector<uint8_t>> Rsa512Keypair::encrypt_pkcs1_v15(
    std::span<const uint8_t> plaintext) const {
    if (!impl_ || !impl_->n || !impl_->e || plaintext.size() > 53) {
        return std::nullopt;
    }

    std::array<uint8_t, 64> em{};
    em[0] = 0x00u;
    em[1] = 0x02u;
    std::size_t ps_len = 64u - 3u - plaintext.size();
    for (std::size_t i = 0; i < ps_len; ++i) {
        uint8_t b = 0;
        while (b == 0) {
            if (!random_bytes(std::span<uint8_t>(&b, 1))) return std::nullopt;
        }
        em[2 + i] = b;
    }
    em[2 + ps_len] = 0x00u;
    std::memcpy(em.data() + 3 + ps_len, plaintext.data(), plaintext.size());

    BN_CTX* ctx = BN_CTX_new();
    BIGNUM* m = BN_bin2bn(em.data(), static_cast<int>(em.size()), nullptr);
    BIGNUM* c = BN_new();
    if (!ctx || !m || !c) {
        BN_clear_free(m);
        BN_free(c);
        BN_CTX_free(ctx);
        return std::nullopt;
    }

    bool ok = (BN_mod_exp(c, m, impl_->e, impl_->n, ctx) == 1);
    std::vector<uint8_t> out(64);
    if (ok) {
        ok = (BN_bn2binpad(c, out.data(), 64) == 64);
    }

    BN_clear_free(m);
    BN_free(c);
    BN_CTX_free(ctx);
    if (!ok) return std::nullopt;
    return out;
}

void xor_in_place(std::span<uint8_t> data, uint8_t key_byte) noexcept {
    if (key_byte == 0) return;
    for (uint8_t& b : data) {
        b ^= key_byte;
    }
}

std::optional<std::vector<uint8_t>> zlib_decompress(std::span<const uint8_t> compressed,
                                                    std::size_t max_output) {
    if (compressed.empty()) return std::vector<uint8_t>{};

    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return std::nullopt;

    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(compressed.data()));
    zs.avail_in = static_cast<uInt>(compressed.size());

    std::vector<uint8_t> out;
    std::array<uint8_t, 8192> chunk{};
    int ret = Z_OK;
    while (ret == Z_OK) {
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        ret = inflate(&zs, Z_NO_FLUSH);
        std::size_t produced = chunk.size() - zs.avail_out;
        if (out.size() + produced > max_output) {
            inflateEnd(&zs);
            return std::nullopt;
        }
        out.insert(out.end(), chunk.data(), chunk.data() + produced);
    }

    inflateEnd(&zs);
    if (ret != Z_STREAM_END) return std::nullopt;
    return out;
}

std::optional<std::vector<uint8_t>> zlib_compress(std::span<const uint8_t> raw) {
    uLongf bound = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> out(bound);
    uLongf dest_len = bound;
    int ret = compress2(out.data(), &dest_len, raw.data(), static_cast<uLong>(raw.size()),
                        Z_DEFAULT_COMPRESSION);
    if (ret != Z_OK) return std::nullopt;
    out.resize(dest_len);
    return out;
}

bool random_bytes(std::span<uint8_t> out) noexcept {
    if (out.empty()) return true;
    return RAND_bytes(out.data(), static_cast<int>(out.size())) == 1;
}

}  // namespace gearup::crypto
