#pragma once

#include "dlcore/util.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dlcore {

enum class HashAlgo : std::uint8_t {
    Md5 = 0,
    Sha1 = 1,
    Sha256 = 2,
    Sha512 = 3,
    Blake2b = 4,
};

using HeaderList = std::vector<std::pair<std::string, std::string>>;

[[nodiscard]] constexpr std::string_view algo_name(HashAlgo algo) noexcept {
    switch (algo) {
        case HashAlgo::Md5: return "MD5";
        case HashAlgo::Sha1: return "SHA-1";
        case HashAlgo::Sha256: return "SHA-256";
        case HashAlgo::Sha512: return "SHA-512";
        case HashAlgo::Blake2b: return "BLAKE2b-512";
    }
    return "SHA-256";
}

[[nodiscard]] constexpr std::size_t algo_hex_len(HashAlgo algo) noexcept {
    switch (algo) {
        case HashAlgo::Md5: return 32;
        case HashAlgo::Sha1: return 40;
        case HashAlgo::Sha256: return 64;
        case HashAlgo::Sha512: return 128;
        case HashAlgo::Blake2b: return 128;
    }
    return 64;
}

[[nodiscard]] constexpr std::uint8_t algo_strength(HashAlgo algo) noexcept {
    switch (algo) {
        case HashAlgo::Md5: return 1;
        case HashAlgo::Sha1: return 2;
        case HashAlgo::Sha256: return 3;
        case HashAlgo::Blake2b: return 4;
        case HashAlgo::Sha512: return 5;
    }
    return 0;
}

[[nodiscard]] std::optional<HashAlgo> parse_algo(std::string_view s);
[[nodiscard]] std::optional<HashAlgo> algo_from_file_name(std::string_view name);

struct Checksum {
    HashAlgo algo{HashAlgo::Sha256};
    std::string expected;  // lower-case hex
    std::string source;    // "user", URL, "header: ...", or "ETag"

    [[nodiscard]] static std::optional<Checksum> guess(std::string_view input);
};

// Pure C++20 zero-dependency streaming hashers
class Md5Hasher {
public:
    Md5Hasher() noexcept;
    void update(std::span<const std::uint8_t> data) noexcept;
    [[nodiscard]] std::array<std::uint8_t, 16> finalize() noexcept;

private:
    void transform(const std::uint8_t block[64]) noexcept;
    std::array<std::uint32_t, 4> state_{};
    std::uint64_t count_{0};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_{0};
};

class Sha1Hasher {
public:
    Sha1Hasher() noexcept;
    void update(std::span<const std::uint8_t> data) noexcept;
    [[nodiscard]] std::array<std::uint8_t, 20> finalize() noexcept;

private:
    void transform(const std::uint8_t block[64]) noexcept;
    std::array<std::uint32_t, 5> state_{};
    std::uint64_t count_{0};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_{0};
};

class Sha256Hasher {
public:
    Sha256Hasher() noexcept;
    void update(std::span<const std::uint8_t> data) noexcept;
    [[nodiscard]] std::array<std::uint8_t, 32> finalize() noexcept;

private:
    void transform(const std::uint8_t block[64]) noexcept;
    std::array<std::uint32_t, 8> state_{};
    std::uint64_t count_{0};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_{0};
};

class Sha512Hasher {
public:
    Sha512Hasher() noexcept;
    void update(std::span<const std::uint8_t> data) noexcept;
    [[nodiscard]] std::array<std::uint8_t, 64> finalize() noexcept;

private:
    void transform(const std::uint8_t block[128]) noexcept;
    std::array<std::uint64_t, 8> state_{};
    std::uint64_t total_low_{0};
    std::uint64_t total_high_{0};
    std::array<std::uint8_t, 128> buf_{};
    std::size_t buf_len_{0};
};

class Blake2b512Hasher {
public:
    Blake2b512Hasher() noexcept;
    void update(std::span<const std::uint8_t> data) noexcept;
    [[nodiscard]] std::array<std::uint8_t, 64> finalize() noexcept;

private:
    void compress(const std::uint8_t block[128], bool is_last) noexcept;
    std::array<std::uint64_t, 8> h_{};
    std::uint64_t t0_{0};
    std::uint64_t t1_{0};
    std::array<std::uint8_t, 128> buf_{};
    std::size_t buf_len_{0};
};

[[nodiscard]] std::string to_hex_lower(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::optional<std::vector<std::uint8_t>> base64_decode(std::string_view input);

[[nodiscard]] std::string hash_bytes(std::span<const std::uint8_t> data, HashAlgo algo);
[[nodiscard]] Result<std::string> hash_file(
    const std::filesystem::path& path,
    HashAlgo algo,
    std::atomic<std::uint64_t>* progress = nullptr);
[[nodiscard]] Result<void> verify_file_checksum(
    const std::filesystem::path& path, const Checksum& expected);

[[nodiscard]] std::optional<Checksum> find_in_checksum_list(
    std::string_view text,
    std::string_view file_name,
    std::optional<HashAlgo> hint,
    bool single_file);
[[nodiscard]] std::vector<Checksum> checksums_from_headers(
    const HeaderList& headers, bool full_body);
[[nodiscard]] std::optional<Checksum> etag_md5(std::string_view etag);

}  // namespace dlcore
