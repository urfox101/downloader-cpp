#include "dlcore/util.hpp"
#include "dlcore/category.hpp"
#include "dlcore/http_client.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <random>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cwchar>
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
    // <digits>[.<digits>] or .<digits>, optional spaces, optional unit. The integer part is
    // read exactly (not through a double), so every uint64 value round-trips; the
    // fraction is scaled separately and rounded to the nearest byte.
    const std::string s = trim_ascii(input);
    const std::string_view sv(s);
    std::size_t pos = 0;
    while (pos < sv.size() && std::isdigit(static_cast<unsigned char>(sv[pos]))) ++pos;
    const std::string_view int_digits = sv.substr(0, pos);
    std::string_view frac_digits;
    if (pos < sv.size() && sv[pos] == '.') {
        const std::size_t frac_start = ++pos;
        while (pos < sv.size() && std::isdigit(static_cast<unsigned char>(sv[pos]))) ++pos;
        frac_digits = sv.substr(frac_start, pos - frac_start);
    }
    if (int_digits.empty() && frac_digits.empty()) return std::nullopt;

    std::uint64_t whole = 0;
    if (!int_digits.empty()) {
        const auto [ptr, ec] =
            std::from_chars(int_digits.data(), int_digits.data() + int_digits.size(), whole);
        if (ec != std::errc() || ptr != int_digits.data() + int_digits.size()) return std::nullopt;
    }

    // Units: what the speed fields accept, plus everything human_size() prints.
    // "", "b", and for x in k, m, g, t: x, xb, xib, each optionally followed by "/s".
    const std::string suffix = to_lower_ascii(trim_ascii(sv.substr(pos)));
    unsigned shift = 0;
    if (!suffix.empty() && suffix != "b") {
        std::string_view unit = suffix;
        if (unit.ends_with("/s")) unit.remove_suffix(2);
        if (unit.size() == 3 && unit.substr(1) == "ib") {
            unit = unit.substr(0, 1);
        } else if (unit.size() == 2 && unit[1] == 'b') {
            unit = unit.substr(0, 1);
        }
        if (unit == "k") shift = 10;
        else if (unit == "m") shift = 20;
        else if (unit == "g") shift = 30;
        else if (unit == "t") shift = 40;
        else return std::nullopt;
    }

    // Overflow is rejected, with one exception: a value with a unit that comes to exactly
    // 2^64 bytes is read as UINT64_MAX. human_size() rounds the largest sizes up to that
    // ("16777216 TiB"), and its output must parse.
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    if (shift > 0 && whole == (kMax >> shift) + 1) {
        const bool zero_frac = frac_digits.find_first_not_of('0') == std::string_view::npos;
        return zero_frac ? std::optional<std::uint64_t>(kMax) : std::nullopt;
    }
    if (shift > 0 && whole > (kMax >> shift)) return std::nullopt;
    std::uint64_t total = whole << shift;
    if (!frac_digits.empty()) {
        // 0.<frac> * 2^shift < 2^40, so a double holds it with an error far below 1 byte;
        // digits past the 20th cannot change the result and could only underflow.
        const std::string frac_text = "0." + std::string(frac_digits.substr(0, 20));
        double frac = 0.0;
        const auto [ptr, ec] =
            std::from_chars(frac_text.data(), frac_text.data() + frac_text.size(), frac);
        if (ec != std::errc() || ptr != frac_text.data() + frac_text.size()) return std::nullopt;
        const auto extra = static_cast<std::uint64_t>(
            std::llround(std::ldexp(frac, static_cast<int>(shift))));
        if (extra > kMax - total) {
            if (extra - (kMax - total) == 1) return kMax;  // exactly 2^64 after rounding
            return std::nullopt;
        }
        total += extra;
    }
    return total;
}

namespace {

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool is_reserved_windows_name(std::string_view stem) {
    // Windows also ignores trailing spaces in the stem: "NUL .txt" is the device.
    while (!stem.empty() && stem.back() == ' ') stem.remove_suffix(1);
    if (stem.size() < 3 || stem.size() > 7) return false;  // the names below are 3-7 bytes
    const std::string lower = to_lower_ascii(stem);
    // COM/LPT with a superscript digit (UTF-8 C2 B9, C2 B2, C2 B3) are devices too.
    static constexpr std::array<std::string_view, 32> kReserved{
        "con", "prn", "aux", "nul", "conin$", "conout$",
        "com0", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt0", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
        "com\xC2\xB9", "com\xC2\xB2", "com\xC2\xB3", "lpt\xC2\xB9", "lpt\xC2\xB2", "lpt\xC2\xB3",
    };
    return std::find(kReserved.begin(), kReserved.end(), lower) != kReserved.end();
}

bool is_utf8_continuation(char c) noexcept {
    return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
}

void strip_trailing_dots_and_spaces(std::string& s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
}

// Cuts `name` (valid UTF-8) to at most `limit` bytes on a character boundary, keeping a
// short extension (up to 16 bytes, dot included) when there is one.
void truncate_file_name(std::string& name, std::size_t limit) {
    if (name.size() <= limit) return;
    std::string ext;
    if (const auto dot = name.rfind('.'); dot != std::string::npos && dot > 0 && name.size() - dot <= 16) {
        ext = name.substr(dot);
    }
    std::size_t cut = limit - ext.size();
    while (cut > 0 && is_utf8_continuation(name[cut])) --cut;
    name.resize(cut);
    name += ext;
    strip_trailing_dots_and_spaces(name);
}

}  // namespace

std::size_t utf8_sequence_length(std::string_view s, std::size_t i) noexcept {
    if (i >= s.size()) return 0;
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) return 1;
    std::size_t len = 0;
    std::uint32_t cp = 0;
    std::uint32_t min = 0;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        len = 2; cp = b0 & 0x1FU; min = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
        len = 3; cp = b0 & 0x0FU; min = 0x800;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        len = 4; cp = b0 & 0x07U; min = 0x10000;
    } else {
        return 0;
    }
    if (len > s.size() - i) return 0;
    for (std::size_t k = 1; k < len; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (b & 0x3FU);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return len;
}

bool is_valid_utf8(std::string_view s) noexcept {
    std::size_t i = 0;
    while (i < s.size()) {
        if (static_cast<unsigned char>(s[i]) < 0x80) {
            ++i;
            continue;
        }
        const std::size_t len = utf8_sequence_length(s, i);
        if (len == 0) return false;
        i += len;
    }
    return true;
}

std::string to_valid_utf8(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t len = utf8_sequence_length(s, i);
        if (len == 0) {
            out += "\xEF\xBF\xBD";
            ++i;
        } else {
            out.append(s.substr(i, len));
            i += len;
        }
    }
    return out;
}

std::filesystem::path path_from_utf8(std::string_view s) {
#ifdef _WIN32
    const std::string valid = is_valid_utf8(s) ? std::string(s) : to_valid_utf8(s);
    return std::filesystem::path(std::u8string(valid.begin(), valid.end()));
#else
    return std::filesystem::path(std::string(s));
#endif
}

std::vector<std::string> utf8_args(int argc, char** argv) {
    std::vector<std::string> out;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv != nullptr && wargc == argc) {
        for (int i = 0; i < wargc; ++i) {
            const int wlen = static_cast<int>(std::wcslen(wargv[i]));
            // Without WC_ERR_INVALID_CHARS a lone surrogate becomes U+FFFD, so the
            // result is always valid UTF-8.
            const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], wlen, nullptr, 0, nullptr, nullptr);
            std::string arg(static_cast<std::size_t>(std::max(n, 0)), '\0');
            if (n > 0) {
                WideCharToMultiByte(CP_UTF8, 0, wargv[i], wlen, arg.data(), n, nullptr, nullptr);
            }
            out.push_back(std::move(arg));
        }
        LocalFree(wargv);
        return out;
    }
    if (wargv != nullptr) LocalFree(wargv);
#endif
    for (int i = 0; i < argc; ++i) out.emplace_back(argv[i] ? argv[i] : "");
    return out;
}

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
    out.reserve(name.size());
    for (std::size_t i = 0; i < name.size();) {
        // Copy the run of characters that need no change in one append (Task::display_name
        // sanitises on every snapshot, so the common already-clean name must be cheap).
        std::size_t j = i;
        while (j < name.size()) {
            const auto b = static_cast<unsigned char>(name[j]);
            if (b < 0x20 || b >= 0x7F || b == '<' || b == '>' || b == ':' || b == '"' || b == '/' ||
                b == '\\' || b == '|' || b == '?' || b == '*') {
                break;
            }
            ++j;
        }
        out.append(name.substr(i, j - i));
        i = j;
        if (i == name.size()) break;
        const auto c = static_cast<unsigned char>(name[i]);
        if (c >= 0x80) {
            // Ill-formed UTF-8 (a legacy code page, a cut sequence) cannot be converted to
            // a Windows path and is not valid JSON text either.
            const std::size_t len = utf8_sequence_length(name, i);
            if (len == 0) {
                out.push_back('_');
                ++i;
            } else {
                out.append(name.substr(i, len));
                i += len;
            }
            continue;
        }
        if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
        ++i;
    }
    strip_trailing_dots_and_spaces(out);
    const auto first = out.find_first_not_of(' ');
    out.erase(0, first == std::string::npos ? out.size() : first);
    // Truncation runs after the strip and strips again, so it can never leave a trailing
    // dot or space behind, and it cuts on a character boundary.
    truncate_file_name(out, kMaxFileNameBytes);
    if (out.empty() || out == "." || out == "..") {
        return "download";
    }
    const auto dot = out.find('.');
    const std::string_view stem =
        (dot == std::string::npos) ? std::string_view(out) : std::string_view(out).substr(0, dot);
    if (is_reserved_windows_name(stem)) {
        // Make room first, so the prefixed name still fits the limit.
        truncate_file_name(out, kMaxFileNameBytes - 1);
        out.insert(out.begin(), '_');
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

namespace {

// RFC 5987 / 8187 ext-value: charset "'" [ language ] "'" value-chars. UTF-8 and
// ISO-8859-1 are decoded (the two charsets the RFC requires); another charset yields
// nullopt so the caller falls back to the plain filename parameter. A value without the
// two quotes is taken as percent-encoded UTF-8, as before.
std::optional<std::string> decode_ext_value(std::string_view v) {
    const auto q1 = v.find('\'');
    const auto q2 = q1 == std::string_view::npos ? std::string_view::npos : v.find('\'', q1 + 1);
    if (q2 == std::string_view::npos) return percent_decode(v);
    const std::string charset = to_lower_ascii(v.substr(0, q1));
    const std::string bytes = percent_decode(v.substr(q2 + 1));
    if (charset.empty() || charset == "utf-8" || charset == "utf8") return bytes;
    if (charset == "iso-8859-1" || charset == "latin1" || charset == "us-ascii") {
        std::string out;
        out.reserve(bytes.size());
        for (const unsigned char c : bytes) {
            if (c < 0x80) {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back(static_cast<char>(0xC0 | (c >> 6)));
                out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
            }
        }
        return out;
    }
    return std::nullopt;
}

}  // namespace

std::optional<std::string> name_from_disposition(std::string_view header_value) {
    // RFC 6266: disposition-type *( ";" param ), param = token "=" ( token / quoted-string ),
    // filename* (RFC 8187 ext-value) preferred over filename. Parameters are split at ';'
    // outside quoted strings only. Lenient where servers commonly deviate: a missing
    // disposition type, unquoted values with spaces, an unterminated quoted string.
    std::optional<std::string> plain;
    std::optional<std::string> extended;
    std::size_t i = 0;
    const std::size_t n = header_value.size();
    auto skip_ws = [&] {
        while (i < n && (header_value[i] == ' ' || header_value[i] == '\t')) ++i;
    };
    while (i < n) {
        skip_ws();
        const std::size_t name_start = i;
        while (i < n && header_value[i] != '=' && header_value[i] != ';') ++i;
        const std::string name = to_lower_ascii(trim_ascii(header_value.substr(name_start, i - name_start)));
        if (i >= n || header_value[i] == ';') {  // the disposition type, or a bare token
            ++i;
            continue;
        }
        ++i;  // '='
        skip_ws();
        std::string value;
        if (i < n && header_value[i] == '"') {
            ++i;
            while (i < n && header_value[i] != '"') {
                if (header_value[i] == '\\' && i + 1 < n) ++i;  // quoted-pair
                value.push_back(header_value[i]);
                ++i;
            }
            if (i < n) ++i;  // closing quote
            while (i < n && header_value[i] != ';') ++i;
        } else {
            const std::size_t value_start = i;
            while (i < n && header_value[i] != ';') ++i;
            value = trim_ascii(header_value.substr(value_start, i - value_start));
        }
        if (i < n) ++i;  // ';'
        if (name == "filename*" && !extended) {
            if (auto decoded = decode_ext_value(value); decoded && !decoded->empty()) {
                extended = std::move(decoded);
            }
        } else if (name == "filename" && !plain && !value.empty()) {
            plain = std::move(value);
        }
    }
    if (extended) return sanitize_filename(*extended);
    if (plain) return sanitize_filename(*plain);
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
    // Candidates stay within kMaxFileNameBytes (the stem is shortened on a character
    // boundary), so each is its own sanitize_filename() image: Task::display_name()
    // sanitises again and must name the file that was checked here.
    auto make = [&](const std::string& suffix) {
        std::string head = stem;
        std::string tail = ext;
        if (head.size() + suffix.size() + tail.size() > kMaxFileNameBytes) {
            if (suffix.size() + tail.size() >= kMaxFileNameBytes / 2) {
                head = clean;  // an implausibly long "extension": treat it as part of the stem
                tail.clear();
            }
            std::size_t cut = kMaxFileNameBytes - suffix.size() - tail.size();
            if (cut < head.size()) {
                while (cut > 0 && (static_cast<unsigned char>(head[cut]) & 0xC0) == 0x80) --cut;
                head.resize(cut);
            }
        }
        return head + suffix + tail;
    };
    for (int i = 1; i < 100000; ++i) {
        std::string candidate = make(" (" + std::to_string(i) + ")");
        if (!exists_any(candidate)) {
            return candidate;
        }
    }
    return make("_" + generate_random_hex(4));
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
    // The authority ends at the first '/', '?' or '#' (RFC 3986 3.2), as in parse_url.
    const auto rest = source.substr(scheme_end + 3);
    const auto authority = rest.substr(0, rest.find_first_of("/?#"));
    if (authority.empty()) {
        return Result<void>::err("invalid url: missing host");
    }
    if (authority.find('@') != std::string_view::npos) {
        return Result<void>::err("invalid url: embedded credentials are not allowed");
    }
    // Accept exactly what the downloader can parse later (empty host, bad port, ...).
    if (!parse_url(source)) {
        return Result<void>::err("invalid url: bad host or port");
    }
    return Result<void>::ok();
}

bool looks_like_url(std::string_view source) noexcept {
    return source.starts_with("http://") || source.starts_with("https://") ||
           source.starts_with("ftp://") || source.starts_with("magnet:?");
}

std::filesystem::path default_state_dir() {
#ifdef _WIN32
    // The wide environment: getenv() returns ANSI code page bytes, which the UTF-8 path
    // conversion rejects (a profile folder with non-ASCII characters crashed the app).
    if (const wchar_t* env = _wgetenv(L"DOWNLOADER_STATE_DIR"); env && *env) {
        return std::filesystem::path(env);
    }
    if (const wchar_t* appdata = _wgetenv(L"LOCALAPPDATA"); appdata && *appdata) {
        return std::filesystem::path(appdata) / "Downloader";
    }
    return std::filesystem::temp_directory_path() / "Downloader";
#else
    if (const char* env = std::getenv("DOWNLOADER_STATE_DIR"); env && *env) {
        return std::filesystem::path(env);
    }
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
    if (const wchar_t* profile = _wgetenv(L"USERPROFILE"); profile && *profile) {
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
