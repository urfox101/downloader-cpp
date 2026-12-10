#include "dlcore/task.hpp"

#include <algorithm>
#include <array>

namespace dlcore {

namespace {

bool is_tchar(unsigned char c) noexcept {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return true;
    }
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'':
        case '*': case '+': case '-': case '.': case '^': case '_':
        case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool is_forbidden_header(std::string_view name_lower) noexcept {
    static constexpr std::array<std::string_view, 6> kForbidden{
        "cookie", "authorization", "host", "range", "if-range", "content-length",
    };
    return std::find(kForbidden.begin(), kForbidden.end(), name_lower) != kForbidden.end();
}

}  // namespace

void Task::append_log(std::string message) {
    if (log.size() >= kMaxTaskLogEntries) {
        log.erase(log.begin());
    }
    log.push_back(std::move(message));
}

std::uint64_t Task::downloaded() const noexcept {
    std::uint64_t sum = 0;
    for (const auto& s : segments) {
        if (s.pos > s.start) {
            sum += (s.pos - s.start);
        }
    }
    return sum;
}

std::string Task::display_name() const {
    // Every source of a name (server headers, the remote API, the browser extension, an
    // imported or persisted queue, a resolver module) is untrusted, and final_path(),
    // part_path() and Manager::remove(id, true) join this to `dir`: the result must be a
    // single path component. sanitize_filename is idempotent, so names the engine has
    // already resolved come back unchanged.
    if (!file_name.empty()) return sanitize_filename(file_name);
    if (suggested_name && !suggested_name->empty()) return sanitize_filename(*suggested_name);
    return name_from_url(url);
}

std::filesystem::path Task::final_path() const {
    return dir / display_name();
}

std::filesystem::path Task::part_path() const {
    return dir / (display_name() + ".part");
}

Result<void> validate_headers(const HeaderList& headers) {
    if (headers.size() > kMaxCustomHeaders) {
        return Result<void>::err("invalid headers: maximum 16 custom headers allowed");
    }
    std::size_t total_bytes = 0;
    for (const auto& [k, v] : headers) {
        if (k.empty()) {
            return Result<void>::err("invalid header: empty name");
        }
        for (unsigned char c : k) {
            if (!is_tchar(c)) {
                return Result<void>::err("invalid header name: " + k);
            }
        }
        for (unsigned char c : v) {
            if (c == '\r' || c == '\n' || c == '\0') {
                return Result<void>::err("invalid header value: control character in " + k);
            }
        }
        const std::string lower = to_lower_ascii(k);
        if (is_forbidden_header(lower)) {
            return Result<void>::err("invalid header: forbidden header '" + k + "'");
        }
        total_bytes += k.size() + v.size();
        if (total_bytes > kMaxCustomHeaderBytes) {
            return Result<void>::err("invalid headers: total size exceeds 4096 bytes");
        }
    }
    return Result<void>::ok();
}

std::string_view status_name(Status s) noexcept {
    switch (s) {
        case Status::Queued: return "queued";
        case Status::Downloading: return "downloading";
        case Status::Paused: return "paused";
        case Status::Verifying: return "verifying";
        case Status::Completed: return "completed";
        case Status::Error: return "error";
    }
    return "unknown";
}

std::string_view verify_state_name(VerifyState s) noexcept {
    switch (s) {
        case VerifyState::Verifying: return "verifying";
        case VerifyState::Verified: return "verified";
        case VerifyState::Failed: return "failed";
        case VerifyState::NoChecksum: return "no_checksum";
        case VerifyState::Unverified: return "unverified";
    }
    return "unknown";
}

}  // namespace dlcore
