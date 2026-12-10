#include "dlcore/segments.hpp"
#include "dlcore/http_client.hpp"

#include <algorithm>
#include <unordered_set>

namespace dlcore {

std::vector<Seg> plan_segments(std::uint64_t total, std::uint32_t conns) {
    if (total == 0) {
        return {};
    }
    const std::uint32_t capped = std::clamp(conns, 1U, kMaxConnections);
    const std::uint64_t max_by_size = std::max<std::uint64_t>(1ULL, total / kMinSplitBytes);
    const std::uint32_t count =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(capped, max_by_size));
    const std::uint64_t chunk = total / count;

    std::vector<Seg> segs;
    segs.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint64_t start = chunk * i;
        const std::uint64_t end = (i + 1 == count) ? total : (chunk * (i + 1));
        segs.push_back(Seg::make(start, end));
    }
    return segs;
}

std::optional<std::size_t> claim_segment(std::vector<Seg>& segs, bool can_split) {
    // 1. Prefer first idle unfinished segment
    for (std::size_t i = 0; i < segs.size(); ++i) {
        if (!segs[i].busy && !segs[i].done()) {
            segs[i].busy = true;
            return i;
        }
    }
    if (!can_split) return std::nullopt;

    // 2. Dynamic work-stealing: split the busy segment with the largest remaining bytes
    std::optional<std::size_t> victim;
    std::uint64_t best_rem = 0;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        if (segs[i].busy && segs[i].end != kUnknownEnd) {
            const std::uint64_t rem = segs[i].remaining();
            if (rem >= best_rem) {
                best_rem = rem;
                victim = i;
            }
        }
    }
    if (!victim || best_rem < 2 * kMinSplitBytes) {
        return std::nullopt;
    }

    auto& v = segs[*victim];
    const std::uint64_t mid = v.pos + best_rem / 2;
    const std::uint64_t old_end = v.end;
    v.end = mid;

    Seg stolen = Seg::make(mid, old_end);
    stolen.busy = true;
    segs.push_back(stolen);
    return segs.size() - 1;
}

Result<void> verify_segment_layout(const std::vector<Seg>& segs, std::uint64_t total) {
    if (total == 0) {
        // An empty known-size plan, or the single stream that ended at an empty EOF.
        if (segs.empty() || (segs.size() == 1 && segs.front().start == 0 &&
                             segs.front().pos == 0 && segs.front().end == 0)) {
            return Result<void>::ok();
        }
        return Result<void>::err("invalid segment for empty file");
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    ranges.reserve(segs.size());
    for (const auto& s : segs) {
        if (s.start >= s.end || s.end > total || s.pos < s.start || s.pos > s.end) {
            return Result<void>::err("invalid segment bounds");
        }
        ranges.emplace_back(s.start, s.end);
    }
    std::sort(ranges.begin(), ranges.end());
    std::uint64_t covered = 0;
    for (const auto& [start, end] : ranges) {
        if (start != covered) return Result<void>::err("gap or overlap in segments");
        covered = end;
    }
    if (covered != total) return Result<void>::err("segments do not cover full file size");
    return Result<void>::ok();
}

Result<void> verify_segment_coverage(const std::vector<Seg>& segs, std::uint64_t total) {
    for (const auto& s : segs) {
        if (s.pos != s.end) return Result<void>::err("incomplete segment detected");
    }
    return verify_segment_layout(segs, total);
}

bool mirror_worthy(std::string_view err) noexcept {
    const std::string lower = to_lower_ascii(err);
    if (lower.find("http 401") != std::string::npos ||
        lower.find("http 403") != std::string::npos ||
        lower.find("http 407") != std::string::npos ||
        lower.find("file exists:") != std::string::npos ||
        lower.find("not enough disk space") != std::string::npos ||
        lower.find("verification failed") != std::string::npos ||
        lower.find("google drive:") != std::string::npos ||
        lower.find("cancelled") != std::string::npos ||
        lower.find("file changed on the server") != std::string::npos) {
        return false;
    }
    return true;
}

std::vector<Source> build_sources(const Task& task) {
    std::vector<Source> sources;
    const std::string primary_url = task.resolved_url.value_or(task.url);
    const auto orig_parsed = parse_url(task.url);
    const auto eff_parsed = parse_url(primary_url);

    Source primary;
    primary.url = primary_url;
    primary.user_agent = task.user_agent;
    primary.referer = task.referer;
    if (orig_parsed && eff_parsed && same_origin(*orig_parsed, *eff_parsed)) {
        primary.cookie = task.cookie;
        primary.authorization = task.authorization;
    }
    // Module headers only travel with the URL the module chose (and its origin), and
    // replace user headers of the same name there.
    const HeaderList no_module_headers;
    const HeaderList& module_headers = task.resolved_url ? task.module_headers : no_module_headers;
    auto with_module_headers = [&](HeaderList base) {
        if (module_headers.empty()) return base;
        std::erase_if(base, [&](const auto& h) {
            return std::any_of(module_headers.begin(), module_headers.end(), [&](const auto& m) {
                return to_lower_ascii(m.first) == to_lower_ascii(h.first);
            });
        });
        base.insert(base.end(), module_headers.begin(), module_headers.end());
        return base;
    };
    primary.headers = with_module_headers(task.headers);
    sources.push_back(std::move(primary));

    std::unordered_set<std::string> seen;
    seen.insert(primary_url);
    seen.insert(task.url);

    auto append_mirrors = [&](const std::vector<std::string>& list) {
        for (const auto& m : list) {
            if (sources.size() >= 1 + kMaxMirrors) break;
            if (!seen.insert(m).second) continue;
            const auto mp = parse_url(m);
            if (!mp || (mp->scheme != "http" && mp->scheme != "https")) continue;
            if (!mp->userinfo.empty()) continue;

            Source s;
            s.url = m;
            s.user_agent = task.user_agent;  // User-Agent goes everywhere
            if (orig_parsed && same_origin(*orig_parsed, *mp)) {
                s.cookie = task.cookie;
                s.authorization = task.authorization;
            }
            if (eff_parsed && same_origin(*eff_parsed, *mp)) {
                s.referer = task.referer;
                s.headers = task.headers;
            }
            if (task.resolved_url && eff_parsed && same_origin(*eff_parsed, *mp)) {
                s.headers = with_module_headers(s.headers);
            }
            s.mirror = sources.size();  // 1-based mirror index
            sources.push_back(std::move(s));
        }
    };

    append_mirrors(task.mirrors);
    // Resolver (and site resolver) mirrors come after the user's own, only with a resolved URL.
    if (task.resolved_url) append_mirrors(task.module_mirrors);
    return sources;
}

}  // namespace dlcore
