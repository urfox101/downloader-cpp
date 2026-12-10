#include "dlcore/checksum.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#endif

namespace dlcore {

namespace {

inline std::uint32_t load_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void store_le32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFU);
}

inline std::uint32_t load_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void store_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
    p[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

inline std::uint64_t load_le64(const std::uint8_t* p) noexcept {
    return static_cast<std::uint64_t>(load_le32(p)) |
           (static_cast<std::uint64_t>(load_le32(p + 4)) << 32);
}

inline void store_le64(std::uint8_t* p, std::uint64_t v) noexcept {
    store_le32(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFULL));
    store_le32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

inline std::uint64_t load_be64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(load_be32(p)) << 32) |
           static_cast<std::uint64_t>(load_be32(p + 4));
}

inline void store_be64(std::uint8_t* p, std::uint64_t v) noexcept {
    store_be32(p, static_cast<std::uint32_t>(v >> 32));
    store_be32(p + 4, static_cast<std::uint32_t>(v & 0xFFFFFFFFULL));
}

bool is_hex_string(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) return false;
    }
    return true;
}

}  // namespace

// ================= MD5 (RFC 1321) =================
Md5Hasher::Md5Hasher() noexcept
    : state_{0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U} {}

void Md5Hasher::transform(const std::uint8_t block[64]) noexcept {
    static constexpr std::array<std::uint32_t, 64> kK{
        0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU, 0xf57c0fafU, 0x4787c62aU,
        0xa8304613U, 0xfd469501U, 0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
        0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U, 0xf61e2562U, 0xc040b340U,
        0x265e5a51U, 0xe9b6c7aaU, 0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
        0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU, 0xa9e3e905U, 0xfcefa3f8U,
        0x676f02d9U, 0x8d2a4c8aU, 0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
        0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U, 0x289b7ec6U, 0xeaa127faU,
        0xd4ef3085U, 0x04881d05U, 0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
        0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U, 0x655b59c3U, 0x8f0ccc92U,
        0xffeff47dU, 0x85845dd1U, 0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
        0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U,
    };
    static constexpr std::array<int, 64> kS{
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };
    std::array<std::uint32_t, 16> m{};
    for (std::size_t i = 0; i < 16; ++i) {
        m[i] = load_le32(block + i * 4);
    }
    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    for (std::size_t i = 0; i < 64; ++i) {
        std::uint32_t f = 0;
        std::size_t g = 0;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) % 16;
        }
        const std::uint32_t tmp = d;
        d = c;
        c = b;
        b = b + std::rotl(a + f + kK[i] + m[g], kS[i]);
        a = tmp;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
}

void Md5Hasher::update(std::span<const std::uint8_t> data) noexcept {
    count_ += data.size();
    std::size_t offset = 0;
    if (buf_len_ > 0) {
        const std::size_t take = std::min(64 - buf_len_, data.size());
        std::memcpy(buf_.data() + buf_len_, data.data(), take);
        buf_len_ += take;
        offset += take;
        if (buf_len_ == 64) {
            transform(buf_.data());
            buf_len_ = 0;
        }
    }
    while (offset + 64 <= data.size()) {
        transform(data.data() + offset);
        offset += 64;
    }
    if (offset < data.size()) {
        buf_len_ = data.size() - offset;
        std::memcpy(buf_.data(), data.data() + offset, buf_len_);
    }
}

std::array<std::uint8_t, 16> Md5Hasher::finalize() noexcept {
    const std::uint64_t bit_len = count_ * 8ULL;
    buf_[buf_len_++] = 0x80U;
    if (buf_len_ > 56) {
        std::memset(buf_.data() + buf_len_, 0, 64 - buf_len_);
        transform(buf_.data());
        buf_len_ = 0;
    }
    std::memset(buf_.data() + buf_len_, 0, 56 - buf_len_);
    store_le64(buf_.data() + 56, bit_len);
    transform(buf_.data());

    std::array<std::uint8_t, 16> out{};
    for (std::size_t i = 0; i < 4; ++i) {
        store_le32(out.data() + i * 4, state_[i]);
    }
    return out;
}

// ================= SHA-1 (FIPS 180-4) =================
Sha1Hasher::Sha1Hasher() noexcept
    : state_{0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U} {}

void Sha1Hasher::transform(const std::uint8_t block[64]) noexcept {
    std::array<std::uint32_t, 80> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 80; ++i) {
        w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    for (std::size_t i = 0; i < 80; ++i) {
        std::uint32_t f = 0;
        std::uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999U;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        const std::uint32_t temp = std::rotl(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = std::rotl(b, 30);
        b = a;
        a = temp;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
}

void Sha1Hasher::update(std::span<const std::uint8_t> data) noexcept {
    count_ += data.size();
    std::size_t offset = 0;
    if (buf_len_ > 0) {
        const std::size_t take = std::min(64 - buf_len_, data.size());
        std::memcpy(buf_.data() + buf_len_, data.data(), take);
        buf_len_ += take;
        offset += take;
        if (buf_len_ == 64) {
            transform(buf_.data());
            buf_len_ = 0;
        }
    }
    while (offset + 64 <= data.size()) {
        transform(data.data() + offset);
        offset += 64;
    }
    if (offset < data.size()) {
        buf_len_ = data.size() - offset;
        std::memcpy(buf_.data(), data.data() + offset, buf_len_);
    }
}

std::array<std::uint8_t, 20> Sha1Hasher::finalize() noexcept {
    const std::uint64_t bit_len = count_ * 8ULL;
    buf_[buf_len_++] = 0x80U;
    if (buf_len_ > 56) {
        std::memset(buf_.data() + buf_len_, 0, 64 - buf_len_);
        transform(buf_.data());
        buf_len_ = 0;
    }
    std::memset(buf_.data() + buf_len_, 0, 56 - buf_len_);
    store_be64(buf_.data() + 56, bit_len);
    transform(buf_.data());

    std::array<std::uint8_t, 20> out{};
    for (std::size_t i = 0; i < 5; ++i) {
        store_be32(out.data() + i * 4, state_[i]);
    }
    return out;
}

// ================= SHA-256 (FIPS 180-4) =================
Sha256Hasher::Sha256Hasher() noexcept
    : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
             0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U} {}

void Sha256Hasher::transform(const std::uint8_t block[64]) noexcept {
    static constexpr std::array<std::uint32_t, 64> kK{
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U,
        0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U,
        0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
        0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
        0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU,
        0x5b9cca4fU, 0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t S1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + S1 + ch + kK[i] + w[i];
        const std::uint32_t S0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
    state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha256Hasher::update(std::span<const std::uint8_t> data) noexcept {
    count_ += data.size();
    std::size_t offset = 0;
    if (buf_len_ > 0) {
        const std::size_t take = std::min(64 - buf_len_, data.size());
        std::memcpy(buf_.data() + buf_len_, data.data(), take);
        buf_len_ += take;
        offset += take;
        if (buf_len_ == 64) {
            transform(buf_.data());
            buf_len_ = 0;
        }
    }
    while (offset + 64 <= data.size()) {
        transform(data.data() + offset);
        offset += 64;
    }
    if (offset < data.size()) {
        buf_len_ = data.size() - offset;
        std::memcpy(buf_.data(), data.data() + offset, buf_len_);
    }
}

std::array<std::uint8_t, 32> Sha256Hasher::finalize() noexcept {
    const std::uint64_t bit_len = count_ * 8ULL;
    buf_[buf_len_++] = 0x80U;
    if (buf_len_ > 56) {
        std::memset(buf_.data() + buf_len_, 0, 64 - buf_len_);
        transform(buf_.data());
        buf_len_ = 0;
    }
    std::memset(buf_.data() + buf_len_, 0, 56 - buf_len_);
    store_be64(buf_.data() + 56, bit_len);
    transform(buf_.data());

    std::array<std::uint8_t, 32> out{};
    for (std::size_t i = 0; i < 8; ++i) {
        store_be32(out.data() + i * 4, state_[i]);
    }
    return out;
}

// ================= SHA-512 (FIPS 180-4) =================
Sha512Hasher::Sha512Hasher() noexcept
    : state_{0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
             0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
             0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL} {}

void Sha512Hasher::transform(const std::uint8_t block[128]) noexcept {
    static constexpr std::array<std::uint64_t, 80> kK{
        0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
        0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
        0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
        0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
        0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
        0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
        0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
        0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
        0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
        0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
        0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
        0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
        0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
        0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
        0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
        0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
        0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
        0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
        0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
        0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
    };
    std::array<std::uint64_t, 80> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = load_be64(block + i * 8);
    }
    for (std::size_t i = 16; i < 80; ++i) {
        const std::uint64_t s0 = std::rotr(w[i - 15], 1) ^ std::rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
        const std::uint64_t s1 = std::rotr(w[i - 2], 19) ^ std::rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint64_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    std::uint64_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (std::size_t i = 0; i < 80; ++i) {
        const std::uint64_t S1 = std::rotr(e, 14) ^ std::rotr(e, 18) ^ std::rotr(e, 41);
        const std::uint64_t ch = (e & f) ^ (~e & g);
        const std::uint64_t temp1 = h + S1 + ch + kK[i] + w[i];
        const std::uint64_t S0 = std::rotr(a, 28) ^ std::rotr(a, 34) ^ std::rotr(a, 39);
        const std::uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint64_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
    state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha512Hasher::update(std::span<const std::uint8_t> data) noexcept {
    const std::uint64_t old_low = total_low_;
    total_low_ += data.size();
    if (total_low_ < old_low) ++total_high_;

    std::size_t offset = 0;
    if (buf_len_ > 0) {
        const std::size_t take = std::min(128 - buf_len_, data.size());
        std::memcpy(buf_.data() + buf_len_, data.data(), take);
        buf_len_ += take;
        offset += take;
        if (buf_len_ == 128) {
            transform(buf_.data());
            buf_len_ = 0;
        }
    }
    while (offset + 128 <= data.size()) {
        transform(data.data() + offset);
        offset += 128;
    }
    if (offset < data.size()) {
        buf_len_ = data.size() - offset;
        std::memcpy(buf_.data(), data.data() + offset, buf_len_);
    }
}

std::array<std::uint8_t, 64> Sha512Hasher::finalize() noexcept {
    const std::uint64_t bits_high = (total_high_ << 3) | (total_low_ >> 61);
    const std::uint64_t bits_low = total_low_ << 3;
    buf_[buf_len_++] = 0x80U;
    if (buf_len_ > 112) {
        std::memset(buf_.data() + buf_len_, 0, 128 - buf_len_);
        transform(buf_.data());
        buf_len_ = 0;
    }
    std::memset(buf_.data() + buf_len_, 0, 112 - buf_len_);
    store_be64(buf_.data() + 112, bits_high);
    store_be64(buf_.data() + 120, bits_low);
    transform(buf_.data());

    std::array<std::uint8_t, 64> out{};
    for (std::size_t i = 0; i < 8; ++i) {
        store_be64(out.data() + i * 8, state_[i]);
    }
    return out;
}

// ================= BLAKE2b-512 (RFC 7693) =================
namespace {
inline constexpr std::array<std::uint64_t, 8> kBlake2bIv{
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};
inline constexpr std::uint8_t kBlake2bSigma[12][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
};
}  // namespace

Blake2b512Hasher::Blake2b512Hasher() noexcept : h_(kBlake2bIv) {
    h_[0] ^= 0x01010040ULL;  // digest_len=64, key_len=0, fanout=1, depth=1
}

void Blake2b512Hasher::compress(const std::uint8_t block[128], bool is_last) noexcept {
    std::array<std::uint64_t, 16> m{};
    for (std::size_t i = 0; i < 16; ++i) {
        m[i] = load_le64(block + i * 8);
    }
    // The working vector lives in named locals so the compiler keeps it in registers;
    // indexing a std::array through a lambda forced it through memory on every step.
    std::uint64_t v0 = h_[0], v1 = h_[1], v2 = h_[2], v3 = h_[3];
    std::uint64_t v4 = h_[4], v5 = h_[5], v6 = h_[6], v7 = h_[7];
    std::uint64_t v8 = kBlake2bIv[0], v9 = kBlake2bIv[1], v10 = kBlake2bIv[2], v11 = kBlake2bIv[3];
    std::uint64_t v12 = kBlake2bIv[4] ^ t0_, v13 = kBlake2bIv[5] ^ t1_;
    std::uint64_t v14 = is_last ? ~kBlake2bIv[6] : kBlake2bIv[6], v15 = kBlake2bIv[7];
#define DLCORE_B2_G(a, b, c, d, x, y)        \
    do {                                     \
        a = a + b + (x);                     \
        d = std::rotr(d ^ a, 32);            \
        c = c + d;                           \
        b = std::rotr(b ^ c, 24);            \
        a = a + b + (y);                     \
        d = std::rotr(d ^ a, 16);            \
        c = c + d;                           \
        b = std::rotr(b ^ c, 63);            \
    } while (false)
    for (std::size_t r = 0; r < 12; ++r) {
        const auto& s = kBlake2bSigma[r];
        DLCORE_B2_G(v0, v4, v8, v12, m[s[0]], m[s[1]]);
        DLCORE_B2_G(v1, v5, v9, v13, m[s[2]], m[s[3]]);
        DLCORE_B2_G(v2, v6, v10, v14, m[s[4]], m[s[5]]);
        DLCORE_B2_G(v3, v7, v11, v15, m[s[6]], m[s[7]]);
        DLCORE_B2_G(v0, v5, v10, v15, m[s[8]], m[s[9]]);
        DLCORE_B2_G(v1, v6, v11, v12, m[s[10]], m[s[11]]);
        DLCORE_B2_G(v2, v7, v8, v13, m[s[12]], m[s[13]]);
        DLCORE_B2_G(v3, v4, v9, v14, m[s[14]], m[s[15]]);
    }
#undef DLCORE_B2_G
    h_[0] ^= v0 ^ v8;
    h_[1] ^= v1 ^ v9;
    h_[2] ^= v2 ^ v10;
    h_[3] ^= v3 ^ v11;
    h_[4] ^= v4 ^ v12;
    h_[5] ^= v5 ^ v13;
    h_[6] ^= v6 ^ v14;
    h_[7] ^= v7 ^ v15;
}

void Blake2b512Hasher::update(std::span<const std::uint8_t> data) noexcept {
    if (data.empty()) return;
    std::size_t offset = 0;
    // A block is compressed only once more input follows it: the final block must
    // be compressed by finalize() with the last-block flag.
    if (buf_len_ > 0 || data.size() <= 128) {
        const std::size_t take = std::min(128 - buf_len_, data.size());
        std::memcpy(buf_.data() + buf_len_, data.data(), take);
        buf_len_ += take;
        offset = take;
        if (offset == data.size()) return;
        t0_ += 128;
        if (t0_ < 128) ++t1_;
        compress(buf_.data(), false);
        buf_len_ = 0;
    }
    while (data.size() - offset > 128) {
        t0_ += 128;
        if (t0_ < 128) ++t1_;
        compress(data.data() + offset, false);
        offset += 128;
    }
    const std::size_t rest = data.size() - offset;
    std::memcpy(buf_.data(), data.data() + offset, rest);
    buf_len_ = rest;
}

std::array<std::uint8_t, 64> Blake2b512Hasher::finalize() noexcept {
    t0_ += buf_len_;
    if (t0_ < buf_len_) ++t1_;
    if (buf_len_ < 128) {
        std::memset(buf_.data() + buf_len_, 0, 128 - buf_len_);
    }
    compress(buf_.data(), true);
    std::array<std::uint8_t, 64> out{};
    for (std::size_t i = 0; i < 8; ++i) {
        store_le64(out.data() + i * 8, h_[i]);
    }
    return out;
}

// ================= Helpers & Parsers =================
std::string to_hex_lower(std::span<const std::uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> base64_decode(std::string_view input) {
    auto decode_char = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    std::vector<std::uint8_t> out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : input) {
        if (std::isspace(c) || c == '=') continue;
        const int v = decode_char(c);
        if (v < 0) return std::nullopt;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFFU));
        }
    }
    return out;
}

std::optional<HashAlgo> parse_algo(std::string_view s) {
    const std::string lower = to_lower_ascii(trim_ascii(s));
    if (lower == "md5") return HashAlgo::Md5;
    if (lower == "sha1" || lower == "sha-1") return HashAlgo::Sha1;
    if (lower == "sha256" || lower == "sha-256") return HashAlgo::Sha256;
    if (lower == "sha512" || lower == "sha-512") return HashAlgo::Sha512;
    if (lower == "b2" || lower == "blake2" || lower == "blake2b" || lower == "blake2b-512" || lower == "blake2b512") {
        return HashAlgo::Blake2b;
    }
    return std::nullopt;
}

std::optional<HashAlgo> algo_from_file_name(std::string_view name) {
    const std::string lower = to_lower_ascii(name);
    if (lower.find("sha512") != std::string::npos) return HashAlgo::Sha512;
    if (lower.find("sha256") != std::string::npos) return HashAlgo::Sha256;
    if (lower.find("blake2") != std::string::npos || lower.find("b2sum") != std::string::npos ||
        lower.ends_with(".b2")) return HashAlgo::Blake2b;
    if (lower.find("sha1") != std::string::npos) return HashAlgo::Sha1;
    if (lower.find("md5") != std::string::npos) return HashAlgo::Md5;
    return std::nullopt;
}

std::optional<Checksum> Checksum::guess(std::string_view input) {
    std::string s = trim_ascii(input);
    if (s.empty()) return std::nullopt;
    std::optional<HashAlgo> explicit_algo;
    if (const auto colon = s.find(':'); colon != std::string::npos) {
        explicit_algo = parse_algo(std::string_view(s).substr(0, colon));
        if (!explicit_algo) return std::nullopt;
        s = trim_ascii(std::string_view(s).substr(colon + 1));
    }
    if (!is_hex_string(s)) return std::nullopt;
    const std::string hex = to_lower_ascii(s);
    if (explicit_algo) {
        if (hex.size() != algo_hex_len(*explicit_algo)) return std::nullopt;
        return Checksum{*explicit_algo, hex, "user"};
    }
    switch (hex.size()) {
        case 32: return Checksum{HashAlgo::Md5, hex, "user"};
        case 40: return Checksum{HashAlgo::Sha1, hex, "user"};
        case 64: return Checksum{HashAlgo::Sha256, hex, "user"};
        case 128: return Checksum{HashAlgo::Sha512, hex, "user"};
        default: return std::nullopt;
    }
}

namespace {

// Platform hash backend: CNG (bcrypt) on Windows, OpenSSL EVP elsewhere. Both use
// the CPU's SHA extensions where present and are several times faster than the
// portable hashers above, which remain the fallback when the backend is unavailable.
#ifdef _WIN32

LPCWSTR cng_algorithm_id(HashAlgo algo) noexcept {
    switch (algo) {
        case HashAlgo::Md5: return BCRYPT_MD5_ALGORITHM;
        case HashAlgo::Sha1: return BCRYPT_SHA1_ALGORITHM;
        case HashAlgo::Sha256: return BCRYPT_SHA256_ALGORITHM;
        case HashAlgo::Sha512: return BCRYPT_SHA512_ALGORITHM;
        case HashAlgo::Blake2b: return nullptr;  // not provided by CNG
    }
    return nullptr;
}

// Algorithm providers are expensive to open and safe to share between threads, so
// each is opened once and kept for the life of the process.
BCRYPT_ALG_HANDLE cng_provider(HashAlgo algo) noexcept {
    static std::array<std::once_flag, 5> once;
    static std::array<BCRYPT_ALG_HANDLE, 5> handles{};
    const auto idx = static_cast<std::size_t>(algo);
    if (idx >= handles.size()) return nullptr;
    std::call_once(once[idx], [&] {
        const LPCWSTR id = cng_algorithm_id(algo);
        BCRYPT_ALG_HANDLE h = nullptr;
        if (id && BCryptOpenAlgorithmProvider(&h, id, nullptr, 0) >= 0) handles[idx] = h;
    });
    return handles[idx];
}

class NativeHasher {
public:
    explicit NativeHasher(HashAlgo algo) noexcept {
        if (const auto alg = cng_provider(algo)) {
            if (BCryptCreateHash(alg, &hash_, nullptr, 0, nullptr, 0, 0) < 0) hash_ = nullptr;
        }
    }
    ~NativeHasher() noexcept {
        if (hash_) BCryptDestroyHash(hash_);
    }
    NativeHasher(const NativeHasher&) = delete;
    NativeHasher& operator=(const NativeHasher&) = delete;

    [[nodiscard]] bool ok() const noexcept { return hash_ != nullptr && !failed_; }

    void update(std::span<const std::uint8_t> data) noexcept {
        while (!data.empty() && ok()) {
            const std::size_t n = std::min<std::size_t>(data.size(), 1U << 30);
            if (BCryptHashData(hash_, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(n), 0) < 0) {
                failed_ = true;
            }
            data = data.subspan(n);
        }
    }

    [[nodiscard]] std::optional<std::string> finalize(std::size_t digest_len) noexcept {
        std::array<std::uint8_t, 64> out{};
        if (!ok() || digest_len > out.size() ||
            BCryptFinishHash(hash_, out.data(), static_cast<ULONG>(digest_len), 0) < 0) {
            return std::nullopt;
        }
        return to_hex_lower(std::span<const std::uint8_t>(out.data(), digest_len));
    }

private:
    BCRYPT_HASH_HANDLE hash_{nullptr};
    bool failed_{false};
};

#else

const EVP_MD* evp_digest(HashAlgo algo) noexcept {
    switch (algo) {
        case HashAlgo::Md5: return EVP_md5();
        case HashAlgo::Sha1: return EVP_sha1();
        case HashAlgo::Sha256: return EVP_sha256();
        case HashAlgo::Sha512: return EVP_sha512();
        case HashAlgo::Blake2b:
#ifndef OPENSSL_NO_BLAKE2
            return EVP_blake2b512();
#else
            return nullptr;
#endif
    }
    return nullptr;
}

class NativeHasher {
public:
    explicit NativeHasher(HashAlgo algo) noexcept : ctx_(EVP_MD_CTX_new()) {
        const EVP_MD* md = evp_digest(algo);
        // Init fails for MD5 under a FIPS-only provider; the portable hasher takes over.
        if (!ctx_ || !md || EVP_DigestInit_ex(ctx_, md, nullptr) != 1) failed_ = true;
    }
    ~NativeHasher() noexcept {
        if (ctx_) EVP_MD_CTX_free(ctx_);
    }
    NativeHasher(const NativeHasher&) = delete;
    NativeHasher& operator=(const NativeHasher&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ctx_ != nullptr && !failed_; }

    void update(std::span<const std::uint8_t> data) noexcept {
        if (ok() && !data.empty() && EVP_DigestUpdate(ctx_, data.data(), data.size()) != 1) {
            failed_ = true;
        }
    }

    [[nodiscard]] std::optional<std::string> finalize(std::size_t digest_len) noexcept {
        std::array<std::uint8_t, EVP_MAX_MD_SIZE> out{};
        unsigned int len = 0;
        if (!ok() || EVP_DigestFinal_ex(ctx_, out.data(), &len) != 1 || len != digest_len) {
            return std::nullopt;
        }
        return to_hex_lower(std::span<const std::uint8_t>(out.data(), len));
    }

private:
    EVP_MD_CTX* ctx_{nullptr};
    bool failed_{false};
};

#endif

}  // namespace

std::string hash_bytes(std::span<const std::uint8_t> data, HashAlgo algo) {
    {
        NativeHasher native(algo);
        if (native.ok()) {
            native.update(data);
            if (auto hex = native.finalize(algo_hex_len(algo) / 2)) return std::move(*hex);
        }
    }
    switch (algo) {
        case HashAlgo::Md5: {
            Md5Hasher h;
            h.update(data);
            const auto d = h.finalize();
            return to_hex_lower(d);
        }
        case HashAlgo::Sha1: {
            Sha1Hasher h;
            h.update(data);
            const auto d = h.finalize();
            return to_hex_lower(d);
        }
        case HashAlgo::Sha256: {
            Sha256Hasher h;
            h.update(data);
            const auto d = h.finalize();
            return to_hex_lower(d);
        }
        case HashAlgo::Sha512: {
            Sha512Hasher h;
            h.update(data);
            const auto d = h.finalize();
            return to_hex_lower(d);
        }
        case HashAlgo::Blake2b: {
            Blake2b512Hasher h;
            h.update(data);
            const auto d = h.finalize();
            return to_hex_lower(d);
        }
    }
    return {};
}

Result<std::string> hash_file(
    const std::filesystem::path& path,
    HashAlgo algo,
    std::atomic<std::uint64_t>* progress) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return Result<std::string>::err("cannot open file for hashing: " + path.string());
    }
    std::vector<std::uint8_t> buf(1024 * 1024);
    auto feed = [&](auto& hasher) -> bool {
        std::uint64_t done = 0;
        while (in) {
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            const auto n = static_cast<std::size_t>(in.gcount());
            if (n > 0) {
                hasher.update(std::span<const std::uint8_t>(buf.data(), n));
                done += n;
                if (progress) progress->store(done, std::memory_order_relaxed);
            }
        }
        return !in.bad();
    };
    {
        NativeHasher native(algo);
        if (native.ok()) {
            if (!feed(native)) {
                return Result<std::string>::err("read error while hashing: " + path.string());
            }
            if (auto hex = native.finalize(algo_hex_len(algo) / 2)) {
                return Result<std::string>::ok(std::move(*hex));
            }
            // The backend failed part-way: hash again with the portable implementation.
            in.clear();
            in.seekg(0);
            if (!in) return Result<std::string>::err("read error while hashing: " + path.string());
        }
    }
    auto run = [&](auto& hasher) -> Result<std::string> {
        if (!feed(hasher)) {
            return Result<std::string>::err("read error while hashing: " + path.string());
        }
        const auto digest = hasher.finalize();
        return Result<std::string>::ok(to_hex_lower(digest));
    };
    switch (algo) {
        case HashAlgo::Md5: { Md5Hasher h; return run(h); }
        case HashAlgo::Sha1: { Sha1Hasher h; return run(h); }
        case HashAlgo::Sha256: { Sha256Hasher h; return run(h); }
        case HashAlgo::Sha512: { Sha512Hasher h; return run(h); }
        case HashAlgo::Blake2b: { Blake2b512Hasher h; return run(h); }
    }
    return Result<std::string>::err("unknown hash algorithm");
}

Result<void> verify_file_checksum(const std::filesystem::path& path, const Checksum& expected) {
    auto actual = hash_file(path, expected.algo);
    if (!actual) return Result<void>::err(actual.error());
    if (to_lower_ascii(actual.value()) != to_lower_ascii(expected.expected)) {
        return Result<void>::err(
            "verification failed: checksum mismatch (" + std::string(algo_name(expected.algo)) +
            " expected " + expected.expected + ", got " + actual.value() + ")");
    }
    return Result<void>::ok();
}

std::optional<Checksum> find_in_checksum_list(
    std::string_view text,
    std::string_view file_name,
    std::optional<HashAlgo> hint,
    bool single_file) {
    std::string_view base = file_name;
    if (const auto s = base.find_last_of("/\\"); s != std::string_view::npos) {
        base = base.substr(s + 1);
    }

    auto infer_algo = [&](std::size_t hex_len, std::optional<HashAlgo> line_algo) -> std::optional<HashAlgo> {
        if (line_algo) {
            return algo_hex_len(*line_algo) == hex_len ? line_algo : std::nullopt;
        }
        if (hint && algo_hex_len(*hint) == hex_len) return hint;
        switch (hex_len) {
            case 32: return HashAlgo::Md5;
            case 40: return HashAlgo::Sha1;
            case 64: return HashAlgo::Sha256;
            case 128: return HashAlgo::Sha512;
            default: return std::nullopt;
        }
    };

    auto match_name = [&](std::string_view candidate) -> bool {
        while (!candidate.empty() && (candidate.front() == '*' || candidate.front() == ' ')) {
            candidate.remove_prefix(1);
        }
        if (candidate.starts_with("./")) candidate.remove_prefix(2);
        if (candidate == base) return true;
        if (const auto s = candidate.find_last_of("/\\"); s != std::string_view::npos) {
            return candidate.substr(s + 1) == base;
        }
        return false;
    };

    std::size_t pos = 0;
    std::optional<Checksum> best;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const auto line_raw = (nl == std::string_view::npos)
                                  ? text.substr(pos)
                                  : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        const std::string line = trim_ascii(line_raw);
        if (line.empty() || line.front() == '#') continue;

        // BSD format: ALGO (filename) = HEX
        if (const auto lp = line.find('('); lp != std::string::npos) {
            const auto rp = line.find(") =", lp);
            if (rp != std::string::npos) {
                const auto algo = parse_algo(std::string_view(line).substr(0, lp));
                const std::string fname = trim_ascii(std::string_view(line).substr(lp + 1, rp - lp - 1));
                const std::string hex = to_lower_ascii(trim_ascii(std::string_view(line).substr(rp + 3)));
                if (is_hex_string(hex) && (single_file || match_name(fname))) {
                    if (const auto resolved = infer_algo(hex.size(), algo)) {
                        if (!best || algo_strength(*resolved) > algo_strength(best->algo)) {
                            best = Checksum{*resolved, hex, "checksum-file"};
                        }
                    }
                }
                continue;
            }
        }

        // GNU format: HEX  [*]filename (or single bare HEX if single_file)
        const auto sp = line.find_first_of(" \t");
        if (sp == std::string::npos) {
            if (single_file && is_hex_string(line)) {
                const std::string hex = to_lower_ascii(line);
                if (const auto resolved = infer_algo(hex.size(), std::nullopt)) {
                    if (!best || algo_strength(*resolved) > algo_strength(best->algo)) {
                        best = Checksum{*resolved, hex, "checksum-file"};
                    }
                }
            }
            continue;
        }
        const std::string tok1 = to_lower_ascii(line.substr(0, sp));
        const std::string rest = trim_ascii(std::string_view(line).substr(sp + 1));
        if (is_hex_string(tok1) && (single_file || match_name(rest))) {
            if (const auto resolved = infer_algo(tok1.size(), std::nullopt)) {
                if (!best || algo_strength(*resolved) > algo_strength(best->algo)) {
                    best = Checksum{*resolved, tok1, "checksum-file"};
                }
            }
        }
    }
    return best;
}

std::vector<Checksum> checksums_from_headers(const HeaderList& headers, bool full_body) {
    std::vector<Checksum> out;
    auto push_b64 = [&](HashAlgo algo, std::string_view b64, std::string src) {
        if (const auto raw = base64_decode(b64)) {
            if (raw->size() * 2 == algo_hex_len(algo)) {
                out.push_back(Checksum{algo, to_hex_lower(*raw), std::move(src)});
            }
        }
    };
    for (const auto& [k, v] : headers) {
        const std::string key = to_lower_ascii(k);
        if (key == "content-md5" && full_body) {
            push_b64(HashAlgo::Md5, trim_ascii(v), "header: Content-MD5");
        } else if (key == "digest" || key == "repr-digest") {
            std::size_t start = 0;
            while (start < v.size()) {
                const auto comma = v.find(',', start);
                const auto item = trim_ascii(
                    std::string_view(v).substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                start = (comma == std::string::npos) ? v.size() : comma + 1;
                const auto eq = item.find('=');
                if (eq == std::string::npos) continue;
                const auto algo = parse_algo(std::string_view(item).substr(0, eq));
                if (!algo) continue;
                std::string val = trim_ascii(std::string_view(item).substr(eq + 1));
                if (val.size() >= 2 && val.front() == ':' && val.back() == ':') {
                    val = val.substr(1, val.size() - 2);
                }
                push_b64(*algo, val, "header: " + k);
            }
        } else if (key == "x-goog-hash") {
            std::size_t start = 0;
            while (start < v.size()) {
                const auto comma = v.find(',', start);
                const auto item = trim_ascii(
                    std::string_view(v).substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                start = (comma == std::string::npos) ? v.size() : comma + 1;
                if (to_lower_ascii(item).starts_with("md5=")) {
                    push_b64(HashAlgo::Md5, std::string_view(item).substr(4), "header: x-goog-hash");
                }
            }
        }
    }
    return out;
}

std::optional<Checksum> etag_md5(std::string_view etag) {
    std::string s = trim_ascii(etag);
    if (s.starts_with("W/") || s.starts_with("w/")) return std::nullopt;
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = s.substr(1, s.size() - 2);
    }
    if (s.size() == 32 && is_hex_string(s)) {
        return Checksum{HashAlgo::Md5, to_lower_ascii(s), "ETag"};
    }
    return std::nullopt;
}

}  // namespace dlcore
