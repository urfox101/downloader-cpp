#include "dlcore/util.hpp"
#include "dlcore/category.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <random>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#else
#include <sys/statvfs.h>
#endif

namespace dlcore {

std::uint64_t fnv1a64(std::string_view data) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : data) {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string to_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string trim_ascii(std::string_view input) {
    std::size_t start = 0;
    while (start < input.size() && std::isspace(static_cast<unsigned char>(input[start]))) {
        ++start;
    }
    std::size_t end = input.size();
    while (end > start && std::isspace(static_cast<unsigned char>(input[end - 1]))) {
        --end;
    }
    return std::string(input.substr(start, end - start));
}

std::string human_size(std::uint64_t bytes) {
    static constexpr std::array<const char*, 5> kUnits{"B", "KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes);
    std::size_t idx = 0;
    while (value >= 1024.0 && idx + 1 < kUnits.size()) {
        value /= 1024.0;
        ++idx;
    }
    std::ostringstream oss;
    if (idx == 0) {
        oss << bytes << " B";
    } else {
        oss << std::fixed << std::setprecision(value >= 100.0 ? 0 : (value >= 10.0 ? 1 : 2))
            << value << ' ' << kUnits[idx];
    }
    return oss.str();
}

std::string human_eta(std::uint64_t secs) {
    if (secs < 60) {
        return std::to_string(secs) + "s";
    }
    const std::uint64_t mins = secs / 60;
    const std::uint64_t rem_s = secs % 60;
    if (mins < 60) {
        return std::to_string(mins) + "m " + std::to_string(rem_s) + "s";
    }
    const std::uint64_t hrs = mins / 60;
    const std::uint64_t rem_m = mins % 60;
    return std::to_string(hrs) + "h " + std::to_string(rem_m) + "m";
}

std::optional<std::uint64_t> parse_size(std::string_view input) {
    const std::string s = trim_ascii(input);
    if (s.empty()) return std::nullopt;
    std::size_t pos = 0;
    bool seen_dot = false;
    while (pos < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[pos]);
        if (std::isdigit(c)) {
            ++pos;
        } else if (c == '.' && !seen_dot) {
            seen_dot = true;
            ++pos;
        } else {
            break;
        }
    }
    if (pos == 0) return std::nullopt;
    double val = 0.0;
    try {
        val = std::stod(s.substr(0, pos));
    } catch (...) {
        return std::nullopt;
    }
    if (!std::isfinite(val) || val < 0.0) return std::nullopt;

    const std::string suffix = to_lower_ascii(trim_ascii(std::string_view(s).substr(pos)));
    double mult = 1.0;
    if (suffix.empty() || suffix == "b") {
        mult = 1.0;
    } else if (suffix == "k" || suffix == "kb" || suffix == "kib" || suffix == "k/s" || suffix == "kb/s") {
        mult = 1024.0;
    } else if (suffix == "m" || suffix == "mb" || suffix == "mib" || suffix == "m/s" || suffix == "mb/s") {
        mult = 1024.0 * 1024.0;
    } else if (suffix == "g" || suffix == "gb" || suffix == "gib" || suffix == "g/s" || suffix == "gb/s") {
        mult = 1024.0 * 1024.0 * 1024.0;
    } else {
        return std::nullopt;
    }
    const double scaled = val * mult;
    if (scaled > static_cast<double>(std::numeric_limits<std::uint64_t>::max())) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(std::llround(scaled));
}

namespace {

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool is_reserved_windows_name(std::string_view stem) {
    const std::string lower = to_lower_ascii(stem);
    static constexpr std::array<std::string_view, 22> kReserved{
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
    };
    return std::find(kReserved.begin(), kReserved.end(), lower) != kReserved.end();
}

}  // namespace

std::string percent_decode(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '%' && i + 2 < input.size()) {
            const int hi = hex_val(input[i + 1]);
            const int lo = hex_val(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}

std::string percent_encode_filename(std::string_view name) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string sanitize_filename(std::string_view name) {
    // Strip path components if any
    std::size_t slash = name.find_last_of("/\\");
    if (slash != std::string_view::npos) {
        name = name.substr(slash + 1);
    }
    std::string out;
    out.reserve(std::min(name.size(), kMaxFileNameBytes));
    for (unsigned char c : name) {
        if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    if (out.empty() || out == "." || out == "..") {
        return "download";
    }
    if (out.size() > kMaxFileNameBytes) {
        const auto dot = out.rfind('.');
        if (dot != std::string::npos && dot > 0 && out.size() - dot <= 16) {
            const std::string ext = out.substr(dot);
            out = out.substr(0, kMaxFileNameBytes - ext.size()) + ext;
        } else {
            out.resize(kMaxFileNameBytes);
        }
    }
    const auto dot = out.find('.');
    const std::string_view stem =
        (dot == std::string::npos) ? std::string_view(out) : std::string_view(out).substr(0, dot);
    if (is_reserved_windows_name(stem)) {
        out = "_" + out;
    }
    return out;
}

std::string name_from_url(std::string_view url) {
    auto stripped = url;
    if (const auto hash = stripped.find('#'); hash != std::string_view::npos) {
        stripped = stripped.substr(0, hash);
    }
    if (const auto q = stripped.find('?'); q != std::string_view::npos) {
        stripped = stripped.substr(0, q);
    }
    if (const auto scheme = stripped.find("://"); scheme != std::string_view::npos) {
        stripped = stripped.substr(scheme + 3);
        const auto slash = stripped.find('/');
        if (slash == std::string_view::npos) return "download";
        stripped = stripped.substr(slash + 1);
    }
    while (!stripped.empty() && stripped.back() == '/') {
        stripped.remove_suffix(1);
    }
    if (stripped.empty()) return "download";
    const auto last_slash = stripped.rfind('/');
    const auto tail = (last_slash == std::string_view::npos) ? stripped : stripped.substr(last_slash + 1);
    return sanitize_filename(percent_decode(tail));
}

std::optional<std::string> name_from_disposition(std::string_view header_value) {
    // Check filename*=UTF-8''... first, then filename="..."
    const std::string lower = to_lower_ascii(header_value);
    if (const auto pos = lower.find("filename*="); pos != std::string::npos) {
        std::string_view rest = header_value.substr(pos + 10);
        if (const auto semi = rest.find(';'); semi != std::string_view::npos) {
            rest = rest.substr(0, semi);
        }
        std::string val = trim_ascii(rest);
        if (const auto q2 = val.find("''"); q2 != std::string::npos) {
            val = val.substr(q2 + 2);
        }
        if (!val.empty() && val.front() == '"' && val.back() == '"' && val.size() >= 2) {
            val = val.substr(1, val.size() - 2);
        }
        val = sanitize_filename(percent_decode(val));
        if (!val.empty()) return val;
    }
    if (const auto pos = lower.find("filename="); pos != std::string::npos) {
        std::string_view rest = header_value.substr(pos + 9);
        if (const auto semi = rest.find(';'); semi != std::string_view::npos) {
            rest = rest.substr(0, semi);
        }
        std::string val = trim_ascii(rest);
        if (!val.empty() && val.front() == '"' && val.back() == '"' && val.size() >= 2) {
            val = val.substr(1, val.size() - 2);
        }
        val = sanitize_filename(val);
        if (!val.empty()) return val;
    }
    return std::nullopt;
}

std::string unique_name(const std::filesystem::path& dir, std::string_view name) {
    const std::string clean = sanitize_filename(name);
    auto exists_any = [&](const std::string& candidate) {
        std::error_code ec;
        const auto p = dir / candidate;
        const auto part = dir / (candidate + ".part");
        return std::filesystem::exists(p, ec) || std::filesystem::exists(part, ec);
    };
    if (!exists_any(clean)) {
        return clean;
    }
    const auto dot = clean.rfind('.');
    std::string stem = clean;
    std::string ext;
    if (dot != std::string::npos && dot > 0) {
        stem = clean.substr(0, dot);
        ext = clean.substr(dot);
    }
    for (int i = 1; i < 100000; ++i) {
        std::string candidate = stem + " (" + std::to_string(i) + ")" + ext;
        if (!exists_any(candidate)) {
            return candidate;
        }
    }
    return stem + "_" + generate_random_hex(4) + ext;
}

Result<std::string> resolve_conflict(
    const std::filesystem::path& dir, std::string_view name, ConflictPolicy policy) {
    const std::string clean = sanitize_filename(name);
    std::error_code ec;
    const auto target = dir / clean;
    const bool target_exists = std::filesystem::exists(target, ec);
    const bool part_exists = std::filesystem::exists(dir / (clean + ".part"), ec);

    if (policy == ConflictPolicy::Skip && target_exists) {
        return Result<std::string>::err("file exists: " + target.string());
    }
    if (policy == ConflictPolicy::Overwrite) {
        if (target_exists && std::filesystem::is_directory(target, ec)) {
            return Result<std::string>::ok(unique_name(dir, clean));
        }
        if (part_exists) {
            return Result<std::string>::ok(unique_name(dir, clean));
        }
        return Result<std::string>::ok(clean);
    }
    // Rename
    if (target_exists || part_exists) {
        return Result<std::string>::ok(unique_name(dir, clean));
    }
    return Result<std::string>::ok(clean);
}

std::optional<std::uint64_t> free_space(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::path probe = dir;
    while (!probe.empty() && !std::filesystem::exists(probe, ec)) {
        const auto parent = probe.parent_path();
        if (parent == probe) break;
        probe = parent;
    }
    if (probe.empty()) {
        probe = std::filesystem::current_path(ec);
    }
#ifdef _WIN32
    ULARGE_INTEGER avail{};
    const std::wstring wpath = probe.wstring();
    if (GetDiskFreeSpaceExW(wpath.c_str(), &avail, nullptr, nullptr) != 0) {
        return static_cast<std::uint64_t>(avail.QuadPart);
    }
    return std::nullopt;
#else
    struct statvfs st {};
    if (statvfs(probe.c_str(), &st) == 0 && st.f_blocks > 0 && st.f_frsize > 0) {
        return static_cast<std::uint64_t>(st.f_bavail) * static_cast<std::uint64_t>(st.f_frsize);
    }
    return std::nullopt;
#endif
}

#ifdef _WIN32
std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}
#endif

std::string_view error_code(std::string_view msg) noexcept {
    const std::string lower = to_lower_ascii(msg);
    if (lower.find("file exists:") != std::string::npos) return "conflict";
    if (lower.find("duplicate:") != std::string::npos) return "duplicate";
    if (lower.find("verification failed") != std::string::npos ||
        lower.find("checksum mismatch") != std::string::npos) return "verify";
    if (lower.find("not enough disk space") != std::string::npos) return "disk";
    if (lower.find("module ") != std::string::npos) return "module";
    if (lower.find("http 401") != std::string::npos || lower.find("http 403") != std::string::npos ||
        lower.find("authentication required") != std::string::npos ||
        lower.find("bad token") != std::string::npos) return "auth";
    if (lower.find("http ") != std::string::npos) return "http";
    if (lower.find("timeout") != std::string::npos || lower.find("connect") != std::string::npos ||
        lower.find("dns") != std::string::npos || lower.find("network") != std::string::npos ||
        lower.find("resolve") != std::string::npos) return "network";
    if (lower.find("invalid") != std::string::npos || lower.find("unsupported") != std::string::npos) {
        return "invalid";
    }
    if (lower.find("interrupted") != std::string::npos || lower.find("cancelled") != std::string::npos) {
        return "interrupted";
    }
    return "error";
}

int exit_code_for_error(std::string_view code) noexcept {
    if (code == "invalid") return 2;
    if (code == "network") return 3;
    if (code == "auth") return 4;
    if (code == "verify") return 5;
    if (code == "conflict" || code == "duplicate") return 6;
    if (code == "module") return 7;
    if (code == "interrupted") return 130;
    return 1;
}

Result<void> validate_source(std::string_view source) {
    if (source.empty()) {
        return Result<void>::err("invalid url: empty");
    }
    for (unsigned char c : source) {
        if (std::isspace(c) || c < 0x20 || c == 0x7F) {
            return Result<void>::err("invalid url: contains whitespace or control character");
        }
    }
    const auto scheme_end = source.find("://");
    if (scheme_end == std::string_view::npos) {
        if (source.starts_with("magnet:?")) {
            return Result<void>::ok();
        }
        return Result<void>::err("invalid url: missing scheme");
    }
    const std::string scheme = to_lower_ascii(source.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https" && scheme != "ftp" &&
        scheme != "rtsp" && scheme != "mms" && scheme != "mmsh") {
        return Result<void>::err("unsupported url scheme: " + scheme);
    }
    const auto rest = source.substr(scheme_end + 3);
    const auto slash = rest.find('/');
    const auto authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    if (authority.empty()) {
        return Result<void>::err("invalid url: missing host");
    }
    if (authority.find('@') != std::string_view::npos) {
        return Result<void>::err("invalid url: embedded credentials are not allowed");
    }
    return Result<void>::ok();
}

bool looks_like_url(std::string_view source) noexcept {
    return source.starts_with("http://") || source.starts_with("https://") ||
           source.starts_with("ftp://") || source.starts_with("magnet:?");
}

std::filesystem::path default_state_dir() {
    if (const char* env = std::getenv("DOWNLOADER_STATE_DIR"); env && *env) {
        return std::filesystem::path(env);
    }
#ifdef _WIN32
    if (const char* appdata = std::getenv("LOCALAPPDATA"); appdata && *appdata) {
        return std::filesystem::path(appdata) / "Downloader";
    }
    return std::filesystem::temp_directory_path() / "Downloader";
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / "downloader";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".config" / "downloader";
    }
    return std::filesystem::temp_directory_path() / "downloader";
#endif
}

std::filesystem::path default_download_dir() {
#ifdef _WIN32
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile) {
        return std::filesystem::path(profile) / "Downloads";
    }
    return std::filesystem::current_path();
#else
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / "Downloads";
    }
    return std::filesystem::current_path();
#endif
}

std::int64_t unix_timestamp_now() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string generate_random_hex(std::size_t num_bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device rd;
    std::mt19937_64 gen(
        (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd()));
    std::uniform_int_distribution<unsigned int> dist(0, 255);
    std::string out;
    out.reserve(num_bytes * 2);
    for (std::size_t i = 0; i < num_bytes; ++i) {
        const auto b = static_cast<std::uint8_t>(dist(gen));
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

bool constant_time_equal(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

Category category_from_name(std::string_view file_name) {
    const auto dot = file_name.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= file_name.size()) {
        return Category::Other;
    }
    const std::string ext = to_lower_ascii(file_name.substr(dot + 1));
    auto in = [&](std::initializer_list<std::string_view> list) {
        return std::find(list.begin(), list.end(), ext) != list.end();
    };
    if (in({"mp4", "mkv", "avi", "mov", "wmv", "flv", "webm", "m4v", "ts", "m2ts"})) {
        return Category::Video;
    }
    if (in({"mp3", "flac", "wav", "aac", "ogg", "opus", "m4a", "wma"})) {
        return Category::Audio;
    }
    if (in({"zip", "rar", "7z", "tar", "gz", "bz2", "xz", "zst", "tgz", "iso"})) {
        return Category::Archive;
    }
    if (in({"pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "txt", "md", "csv", "epub", "rtf"})) {
        return Category::Document;
    }
    if (in({"exe", "msi", "dmg", "pkg", "deb", "rpm", "appimage", "apk", "sh", "bat", "ps1"})) {
        return Category::Program;
    }
    if (in({"jpg", "jpeg", "png", "gif", "webp", "bmp", "svg", "ico", "tiff", "avif"})) {
        return Category::Image;
    }
    return Category::Other;
}

}  // namespace dlcore
