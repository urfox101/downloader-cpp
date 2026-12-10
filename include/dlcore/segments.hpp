#pragma once

#include "dlcore/checksum.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dlcore {

inline constexpr std::uint64_t kMinSplitBytes = 256ULL * 1024ULL;
inline constexpr std::uint32_t kMaxConnections = 32U;
inline constexpr std::size_t kMaxMirrors = 8;

struct ProbeResult {
    std::optional<std::uint64_t> total;
    bool range{false};
    std::optional<std::string> etag;
    std::optional<std::string> last_modified;
    std::optional<std::string> disposition_name;
    std::string final_url;
    std::vector<Checksum> header_checksums;
};

[[nodiscard]] std::vector<Seg> plan_segments(std::uint64_t total, std::uint32_t conns);
[[nodiscard]] std::optional<std::size_t> claim_segment(
    std::vector<Seg>& segs, bool can_split);
// Segments tile [0, total) exactly, each with start <= pos <= end.
[[nodiscard]] Result<void> verify_segment_layout(
    const std::vector<Seg>& segs, std::uint64_t total);
[[nodiscard]] Result<void> verify_segment_coverage(
    const std::vector<Seg>& segs, std::uint64_t total);

struct Source {
    std::string url;
    std::optional<std::string> referer;
    std::optional<std::string> cookie;
    std::optional<std::string> authorization;
    std::optional<std::string> user_agent;
    HeaderList headers;
    std::optional<std::size_t> mirror;  // 1-based; nullopt for primary
};

[[nodiscard]] bool mirror_worthy(std::string_view err) noexcept;
[[nodiscard]] std::vector<Source> build_sources(const Task& task);
[[nodiscard]] constexpr bool mirror_accepts(
    std::optional<std::uint64_t> task_total,
    bool has_resumable_partial,
    const ProbeResult& probe) noexcept {
    // R1: when total size is known, mirror must match exactly
    if (task_total.has_value()) {
        if (!probe.total.has_value() || *probe.total != *task_total) {
            return false;
        }
    }
    // R2: resumable partial requires range support
    if (has_resumable_partial && !probe.range) {
        return false;
    }
    // R3: otherwise accepted
    return true;
}

}  // namespace dlcore
