#pragma once

#include "dlcore/category.hpp"
#include "dlcore/checksum.hpp"
#include "dlcore/util.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dlcore {

enum class DownloadKind : std::uint8_t {
    Auto = 0,
    Video = 1,
    Audio = 2,
};

enum class Status : std::int32_t {
    Queued = 0,
    Downloading = 1,
    Paused = 2,
    Verifying = 3,
    Completed = 4,
    Error = 5,
};

// Queued, Downloading and Verifying tasks are in flight and can be paused;
// Paused and Error tasks can be started again.
[[nodiscard]] constexpr bool status_is_active(Status s) noexcept {
    return s == Status::Queued || s == Status::Downloading || s == Status::Verifying;
}
[[nodiscard]] constexpr bool status_is_startable(Status s) noexcept {
    return s == Status::Paused || s == Status::Error;
}

enum class VerifyState : std::uint8_t {
    Verifying = 0,
    Verified = 1,
    Failed = 2,
    NoChecksum = 3,
    Unverified = 4,
};

struct Verification {
    VerifyState state{VerifyState::Verifying};
    std::optional<HashAlgo> algo;
    std::string expected;
    std::string actual;
    std::string source;
    std::optional<std::string> signature;
    std::string note;
};

inline constexpr std::uint64_t kUnknownEnd = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::size_t kMaxTaskLogEntries = 100;
inline constexpr std::size_t kMaxCustomHeaders = 16;
inline constexpr std::size_t kMaxCustomHeaderBytes = 4096;

struct Seg {
    std::uint64_t start{0};
    std::uint64_t pos{0};
    std::uint64_t end{0};
    bool busy{false};  // transient, never persisted

    [[nodiscard]] static constexpr Seg make(std::uint64_t s, std::uint64_t e) noexcept {
        return Seg{s, s, e, false};
    }
    [[nodiscard]] constexpr bool done() const noexcept { return pos >= end; }
    [[nodiscard]] constexpr std::uint64_t remaining() const noexcept {
        return end > pos ? (end - pos) : 0;
    }
};

struct Task {
    std::uint64_t id{0};
    std::string url;
    DownloadKind kind{DownloadKind::Auto};
    std::filesystem::path dir;
    std::string file_name;
    std::optional<std::uint64_t> total;
    std::optional<std::string> etag;
    std::optional<std::string> last_modified;
    bool resumable{false};
    std::vector<Seg> segments;
    Status status{Status::Queued};
    std::uint32_t connections{8};
    std::uint64_t speed_limit{0};  // bytes/s, 0 = unlimited
    std::optional<Checksum> checksum;
    std::int32_t priority{0};
    Category category{Category::Other};
    std::int64_t added{0};
    std::optional<std::string> error;
    std::optional<std::string> referer;
    std::optional<std::string> suggested_name;
    std::vector<std::string> checksum_urls;
    std::vector<Checksum> header_checksums;
    std::optional<Verification> verification;
    bool had_cookie{false};
    std::vector<std::string> log;
    HeaderList headers;
    std::optional<std::string> user_agent;
    std::vector<std::string> mirrors;
    ConflictPolicy conflict{ConflictPolicy::Rename};
    std::optional<std::string> module;

    // Transient runtime-only fields (never persisted to disk or exported)
    std::optional<std::string> final_url;
    std::optional<std::string> cookie;
    std::optional<std::string> authorization;
    std::optional<std::string> resolved_url;
    HeaderList module_headers;
    std::vector<std::string> module_mirrors;
    std::shared_ptr<std::atomic<std::uint64_t>> verify_done{
        std::make_shared<std::atomic<std::uint64_t>>(0)};

    void append_log(std::string message);
    [[nodiscard]] std::uint64_t downloaded() const noexcept;
    [[nodiscard]] std::string display_name() const;
    [[nodiscard]] std::filesystem::path final_path() const;
    [[nodiscard]] std::filesystem::path part_path() const;
};

[[nodiscard]] Result<void> validate_headers(const HeaderList& headers);
[[nodiscard]] std::string_view status_name(Status s) noexcept;
[[nodiscard]] std::string_view verify_state_name(VerifyState s) noexcept;

}  // namespace dlcore
