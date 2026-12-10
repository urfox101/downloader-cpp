// proptest.hpp - a tiny, dependency-free, header-only property-testing helper.
//
//  * Deterministic: a seeded xoshiro256** PRNG (seeded through splitmix64). The default
//    seed is fixed, so CI is reproducible. Override it with DLX_PROPTEST_SEED=<n|0xhex>.
//    DLX_PROPTEST_CASES=<n> sets the base number of random cases per property (default 400).
//  * Every property gets its own stream derived from (seed, test name, property name), so
//    adding a test never changes the inputs of another one.
//  * for_all() prints the seed, the case number and the (shrunk, for strings) failing input.
//  * Known bugs: Suite::known_bug() registers a test that is EXPECTED to fail. The runner
//    reports it as "KNOWN BUG" and stays green; if the test unexpectedly passes the run
//    FAILS ("UNEXPECTED PASS"), so the case gets promoted to a normal test once fixed.
//  * Suite::isolated()/isolated_known_bug() run a case in a child process (the test
//    executable re-executes itself with --child NAME) with a timeout and a memory limit, so
//    a crash, hang or runaway allocation in the code under test cannot take the suite down.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include <atomic>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace pt {

// ------------------------------------------------------------------------ PRNG ---

inline std::uint64_t splitmix64(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

inline std::uint64_t fnv1a(std::string_view s) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

class Rng {
public:
    explicit Rng(std::uint64_t seed = 1) noexcept {
        std::uint64_t sm = seed;
        for (auto& w : s_) w = splitmix64(sm);
    }

    std::uint64_t next() noexcept {
        const std::uint64_t result = rotl(s_[1] * 5, 7) * 9;
        const std::uint64_t t = s_[1] << 17;
        s_[2] ^= s_[0];
        s_[3] ^= s_[1];
        s_[1] ^= s_[2];
        s_[0] ^= s_[3];
        s_[2] ^= t;
        s_[3] = rotl(s_[3], 45);
        return result;
    }

    // Uniform in [0, n) (n > 0), without modulo bias.
    std::uint64_t below(std::uint64_t n) noexcept {
        if (n <= 1) return 0;
        const std::uint64_t limit = (~0ULL) - ((~0ULL) % n) - 1;  // largest multiple of n minus 1
        std::uint64_t v = next();
        while (v > limit) v = next();
        return v % n;
    }

    // Uniform in [lo, hi].
    std::uint64_t in(std::uint64_t lo, std::uint64_t hi) noexcept {
        if (hi <= lo) return lo;
        if (hi - lo == ~0ULL) return next();
        return lo + below(hi - lo + 1);
    }

    // true with probability num/den.
    bool chance(std::uint64_t num, std::uint64_t den) noexcept { return below(den) < num; }
    bool coin() noexcept { return (next() & 1U) != 0; }

    template <class T>
    const T& pick(const std::vector<T>& v) noexcept {
        return v[static_cast<std::size_t>(below(v.size()))];
    }
    template <class T, std::size_t N>
    const T& pick(const std::array<T, N>& v) noexcept {
        return v[static_cast<std::size_t>(below(N))];
    }

private:
    static constexpr std::uint64_t rotl(std::uint64_t x, int k) noexcept {
        return (x << k) | (x >> (64 - k));
    }
    std::uint64_t s_[4]{};
};

// ----------------------------------------------------------------- configuration ---

struct Config {
    std::uint64_t seed{0x5EED0D1CE5EED5ULL};
    std::uint64_t cases{400};
    bool quiet{false};
    std::string filter;
};

inline std::optional<std::uint64_t> env_u64(const char* name) {
    const char* v = std::getenv(name);
    if (!v || !*v) return std::nullopt;
    char* end = nullptr;
    const unsigned long long x = std::strtoull(v, &end, 0);
    if (end == v) return std::nullopt;
    return static_cast<std::uint64_t>(x);
}

inline Config& config() {
    static Config c = [] {
        Config k;
        if (const auto s = env_u64("DLX_PROPTEST_SEED")) k.seed = *s;
        if (const auto n = env_u64("DLX_PROPTEST_CASES"); n && *n > 0) k.cases = *n;
        return k;
    }();
    return c;
}

// ------------------------------------------------------------- per-case bookkeeping ---

struct CaseState {
    std::string name;
    std::size_t checks{0};
    std::size_t failures{0};
    std::vector<std::string> messages;  // first few failure messages
};

inline CaseState*& current_case() {
    static thread_local CaseState* c = nullptr;
    return c;
}

// The process-global case (set by the runner); worker threads started by a test report
// into it through record_failure_global().
inline CaseState*& global_case() {
    static CaseState* c = nullptr;
    return c;
}

inline std::string& case_name_prefix() {
    static std::string s;
    return s;
}

inline void record_failure(const std::string& msg) {
    CaseState* c = current_case() ? current_case() : global_case();
    if (!c) {
        std::cerr << "FAILURE outside a case: " << msg << '\n';
        return;
    }
    ++c->failures;
    if (c->messages.size() < 3) c->messages.push_back(msg);
}

inline void note_check() {
    CaseState* c = current_case() ? current_case() : global_case();
    if (c) ++c->checks;
}

template <class... A>
std::string cat(A&&... a) {
    std::ostringstream o;
    (o << ... << a);
    return o.str();
}

#define PT_CHECK(cond)                                                                     \
    do {                                                                                   \
        ::pt::note_check();                                                                \
        if (!(cond)) ::pt::record_failure(std::string("check failed: " #cond " (line ") + \
                                          std::to_string(__LINE__) + ")");                 \
    } while (0)

struct MsgBuilder {
    std::ostringstream o;
    template <class T>
    MsgBuilder& operator<<(const T& v) {
        o << v;
        return *this;
    }
    [[nodiscard]] std::string str() const { return o.str(); }
};

#define PT_CHECK_MSG(cond, ...)                                                           \
    do {                                                                                   \
        ::pt::note_check();                                                                \
        if (!(cond))                                                                       \
            ::pt::record_failure(std::string("check failed: " #cond " (line ") +          \
                                 std::to_string(__LINE__) + "): " + (::pt::MsgBuilder() << __VA_ARGS__).str()); \
    } while (0)

// ------------------------------------------------------------------- describing ---

inline std::string escape(std::string_view s, std::size_t max_len = 160) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = "\"";
    std::size_t n = 0;
    for (unsigned char c : s) {
        if (n++ >= max_len) {
            out += "...(" + std::to_string(s.size()) + " bytes)";
            break;
        }
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20 && c < 0x7F) {
            out.push_back(static_cast<char>(c));
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else {
            out += "\\x";
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    out.push_back('"');
    return out;
}

template <class T>
std::string describe(const T& v);

template <class T, class = void>
struct HasDescribe : std::false_type {};
template <class T>
struct HasDescribe<T, std::void_t<decltype(std::declval<const T&>().describe())>> : std::true_type {};

template <class T>
struct IsVector : std::false_type {};
template <class T, class A>
struct IsVector<std::vector<T, A>> : std::true_type {};
template <class T>
struct IsTuple : std::false_type {};
template <class... T>
struct IsTuple<std::tuple<T...>> : std::true_type {};
template <class A, class B>
struct IsTuple<std::pair<A, B>> : std::true_type {};

template <class T>
std::string describe(const T& v) {
    if constexpr (HasDescribe<T>::value) {
        return v.describe();
    } else if constexpr (std::is_same_v<T, bool>) {
        return v ? "true" : "false";
    } else if constexpr (std::is_integral_v<T>) {
        std::string s = std::to_string(v);
        if constexpr (std::is_unsigned_v<T>) {
            if (v > 0xFFFF) {
                char buf[32];
                std::snprintf(buf, sizeof buf, " (0x%llx)", static_cast<unsigned long long>(v));
                s += buf;
            }
        }
        return s;
    } else if constexpr (std::is_floating_point_v<T>) {
        std::ostringstream o;
        o.precision(17);
        o << v;
        return o.str();
    } else if constexpr (std::is_convertible_v<const T&, std::string_view>) {
        return escape(std::string_view(v));
    } else if constexpr (IsVector<T>::value) {
        std::string s = "[";
        std::size_t i = 0;
        for (const auto& e : v) {
            if (i++) s += ", ";
            if (i > 12) {
                s += "...(" + std::to_string(v.size()) + " items)";
                break;
            }
            s += describe(e);
        }
        return s + "]";
    } else if constexpr (IsTuple<T>::value) {
        std::string s = "(";
        std::size_t i = 0;
        std::apply([&](const auto&... e) { ((s += (i++ ? ", " : "") + describe(e)), ...); }, v);
        return s + ")";
    } else {
        return "<value>";
    }
}

// ------------------------------------------------------------------- generators ---

// Integers biased toward the values where arithmetic goes wrong.
inline std::uint64_t gen_u64(Rng& r) {
    switch (r.below(10)) {
        case 0: return r.below(17);
        case 1: return 1ULL << r.below(64);
        case 2: return (1ULL << r.below(64)) - 1;
        case 3: return (1ULL << r.below(64)) + r.below(3) - 1;  // 2^k - 1, 2^k, 2^k + 1
        case 4: return ~0ULL - r.below(5);
        case 5: return 0x7FFFFFFFFFFFFFFFULL + r.below(5) - 2;
        case 6: return r.below(1ULL << (1 + r.below(40)));
        case 7: return 0xFFFFFFFFULL + r.below(5) - 2;
        default: return r.next();
    }
}

inline std::int64_t gen_i64(Rng& r) {
    const std::uint64_t u = gen_u64(r);
    return static_cast<std::int64_t>(r.coin() ? u : (~u + 1));
}

// A size/length with a small bias to 0 and the limit.
inline std::size_t gen_len(Rng& r, std::size_t max) {
    switch (r.below(8)) {
        case 0: return 0;
        case 1: return std::min<std::size_t>(max, 1);
        case 2: return max;
        default: return static_cast<std::size_t>(r.in(0, max));
    }
}

inline std::string gen_bytes(Rng& r, std::size_t max_len = 64) {
    std::string s(gen_len(r, max_len), '\0');
    for (auto& c : s) c = static_cast<char>(r.below(256));
    return s;
}

inline std::string gen_from(Rng& r, std::string_view alphabet, std::size_t max_len = 32) {
    std::string s(gen_len(r, max_len), '\0');
    for (auto& c : s) c = alphabet[static_cast<std::size_t>(r.below(alphabet.size()))];
    return s;
}

inline std::string gen_ascii(Rng& r, std::size_t max_len = 32) {
    std::string s(gen_len(r, max_len), '\0');
    for (auto& c : s) c = static_cast<char>(0x20 + r.below(0x5F));
    return s;
}

inline std::string gen_alnum(Rng& r, std::size_t max_len = 16) {
    return gen_from(r, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", max_len);
}

inline std::string gen_hex(Rng& r, std::size_t len) {
    std::string s(len, '0');
    for (auto& c : s) c = "0123456789abcdef"[r.below(16)];
    return s;
}

inline void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline std::uint32_t gen_codepoint(Rng& r) {
    switch (r.below(6)) {
        case 0: return static_cast<std::uint32_t>(r.in(0x20, 0x7E));
        case 1: return static_cast<std::uint32_t>(r.in(0x80, 0x7FF));
        case 2: return static_cast<std::uint32_t>(r.in(0x800, 0xD7FF));
        case 3: return static_cast<std::uint32_t>(r.in(0xE000, 0xFFFD));
        case 4: return static_cast<std::uint32_t>(r.in(0x10000, 0x10FFFF));
        default: return static_cast<std::uint32_t>(r.in(0x4E00, 0x9FFF));  // CJK
    }
}

// Well-formed UTF-8 (no surrogates, no overlongs), including controls and NUL when
// `with_controls` is set.
inline std::string gen_utf8(Rng& r, std::size_t max_chars = 24, bool with_controls = false) {
    std::string s;
    const std::size_t n = gen_len(r, max_chars);
    for (std::size_t i = 0; i < n; ++i) {
        if (with_controls && r.chance(1, 8)) {
            append_utf8(s, static_cast<std::uint32_t>(r.below(0x20)));
        } else {
            append_utf8(s, gen_codepoint(r));
        }
    }
    return s;
}

// Deliberately malformed UTF-8: truncated sequences, stray continuation bytes, overlong
// forms, UTF-16 surrogates, code points above U+10FFFF, 0xFE/0xFF.
inline std::string gen_invalid_utf8(Rng& r, std::size_t max_items = 12) {
    static const std::vector<std::string> kBad{
        "\x80", "\xBF", "\xC0\x80", "\xC1\xBF", "\xC2", "\xE0\x80\x80", "\xE0\x9F\xBF",
        "\xED\xA0\x80", "\xED\xBF\xBF", "\xF0\x80\x80\x80", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80",
        "\xF8\x88\x80\x80\x80", "\xFE", "\xFF", "\xE2\x82", "\xF0\x9F\x98", "\xC3(", "\xA0\xA1",
        "\xC1\x81", "\xE0\x81\x81",
    };
    std::string s;
    const std::size_t n = gen_len(r, max_items);
    for (std::size_t i = 0; i < n; ++i) {
        if (r.chance(2, 3)) s += r.pick(kBad);
        else append_utf8(s, gen_codepoint(r));
    }
    return s;
}

// Mix of valid and invalid UTF-8 and ASCII.
inline std::string gen_text(Rng& r, std::size_t max_len = 24) {
    switch (r.below(5)) {
        case 0: return gen_ascii(r, max_len);
        case 1: return gen_utf8(r, max_len, true);
        case 2: return gen_invalid_utf8(r, max_len);
        case 3: return gen_bytes(r, max_len);
        default: return gen_utf8(r, max_len, false);
    }
}

// Strings that are hostile as file names / path components.
inline std::string gen_hostile_name(Rng& r) {
    static const std::vector<std::string> kAtoms{
        "..", ".", "...", "/", "\\", "../", "..\\", "C:", "c:\\", "\\\\server\\share\\", "//host/x",
        "CON", "con", "PRN", "AUX", "NUL", "nul", "COM1", "com9", "LPT1", "lpt9", "CONIN$", "CONOUT$",
        "a:b", "x::$DATA", ":stream", "file.", "file ", " lead", "trail ", "a.b.c", ".hidden",
        "%2e%2e", "%2F", "%5c", "?", "*", "\"", "<", ">", "|", "\x01", "\x1f", "\x7f", "~1", "NUL.txt",
        "aux.tar.gz", " ", "\t", "\xE2\x80\xAE", "\xC3\xA9", "\xF0\x9F\x98\x80", "name", "x", "A",
    };
    std::string s;
    const std::size_t n = 1 + static_cast<std::size_t>(r.below(5));
    for (std::size_t i = 0; i < n; ++i) {
        if (r.chance(3, 4)) s += r.pick(kAtoms);
        else s += gen_alnum(r, 6);
    }
    if (r.chance(1, 12)) s += std::string(static_cast<std::size_t>(r.in(150, 400)), 'a');
    if (r.chance(1, 20)) s += "." + gen_alnum(r, 20);
    return s;
}

// Random byte-level mutation of a seed string: flip, insert, delete, truncate, duplicate.
inline std::string mutate(Rng& r, std::string s, std::size_t rounds = 3) {
    for (std::size_t i = 0; i < rounds; ++i) {
        switch (r.below(6)) {
            case 0:
                if (!s.empty()) s[static_cast<std::size_t>(r.below(s.size()))] = static_cast<char>(r.below(256));
                break;
            case 1:
                s.insert(static_cast<std::size_t>(r.below(s.size() + 1)), 1, static_cast<char>(r.below(256)));
                break;
            case 2:
                if (!s.empty()) s.erase(static_cast<std::size_t>(r.below(s.size())), 1);
                break;
            case 3:
                s.resize(static_cast<std::size_t>(r.below(s.size() + 1)));
                break;
            case 4:
                if (!s.empty()) {
                    const std::size_t a = static_cast<std::size_t>(r.below(s.size()));
                    const std::size_t len = static_cast<std::size_t>(r.below(s.size() - a + 1));
                    s.insert(a, s.substr(a, len));
                }
                break;
            default:
                s.insert(static_cast<std::size_t>(r.below(s.size() + 1)), r.pick(std::vector<std::string>{
                             "\"", "\\", "{", "}", "[", "]", ",", ":", "\r\n", "\\u", "%", "e", "0", "-", "9999999999999999999999"}));
                break;
        }
    }
    return s;
}

// ------------------------------------------------------------------------ runner ---

template <class T>
bool eval_prop(const std::function<std::string(const T&)>& prop, const T& input, std::string& msg) {
    try {
        msg = prop(input);
    } catch (const std::exception& e) {
        msg = std::string("exception: ") + e.what();
    } catch (...) {
        msg = "unknown exception";
    }
    return msg.empty();
}

// Greedy delta-debugging style shrinker for string inputs.
inline std::string shrink_string(std::string s, const std::function<bool(const std::string&)>& fails) {
    std::size_t budget = 3000;
    bool progress = true;
    while (progress && budget > 0) {
        progress = false;
        for (std::size_t chunk = std::max<std::size_t>(1, s.size() / 2); chunk >= 1; chunk /= 2) {
            for (std::size_t i = 0; i + chunk <= s.size() && budget > 0;) {
                std::string t = s;
                t.erase(i, chunk);
                --budget;
                if (fails(t)) {
                    s = std::move(t);
                    progress = true;
                } else {
                    i += chunk;
                }
            }
            if (chunk == 1) break;
        }
        // Simplify bytes toward 'a'.
        for (std::size_t i = 0; i < s.size() && budget > 0; ++i) {
            if (s[i] == 'a') continue;
            std::string t = s;
            t[i] = 'a';
            --budget;
            if (fails(t)) {
                s = std::move(t);
                progress = true;
            }
        }
    }
    return s;
}

namespace detail {
inline std::string to_msg(bool ok) { return ok ? std::string() : std::string("property returned false"); }
inline std::string to_msg(const std::string& s) { return s; }
inline std::string to_msg(std::string&& s) { return std::move(s); }
}  // namespace detail

// Runs `prop` on `n` generated inputs. `prop` returns bool (true = holds) or std::string
// (empty = holds, otherwise a message). `weight` scales the base case count (use < 1 for
// expensive properties). Stops at the first failing case and reports it.
template <class Gen, class Prop>
void for_all(std::string_view name, Gen gen, Prop prop, double weight = 1.0) {
    using T = std::decay_t<decltype(gen(std::declval<Rng&>()))>;
    std::function<std::string(const T&)> wrapped = [&](const T& v) { return detail::to_msg(prop(v)); };

    const auto& cfg = config();
    const std::uint64_t n =
        std::max<std::uint64_t>(1, static_cast<std::uint64_t>(static_cast<double>(cfg.cases) * weight));
    const std::string stream_name =
        (current_case() ? current_case()->name : std::string()) + "/" + std::string(name);
    Rng master(cfg.seed ^ fnv1a(stream_name));
    for (std::uint64_t i = 0; i < n; ++i) {
        const std::uint64_t case_seed = master.next();
        Rng r(case_seed);
        T input = gen(r);
        std::string msg;
        note_check();
        if (eval_prop<T>(wrapped, input, msg)) continue;

        std::string shown;
        if constexpr (std::is_same_v<T, std::string>) {
            const std::string small = shrink_string(input, [&](const std::string& t) {
                std::string m;
                return !eval_prop<T>(wrapped, t, m);
            });
            std::string m2;
            (void)eval_prop<T>(wrapped, small, m2);
            shown = describe(small) + " (shrunk from " + std::to_string(input.size()) + " bytes)";
            if (!m2.empty()) msg = m2;
        } else {
            shown = describe(input);
        }
        char hdr[160];
        std::snprintf(hdr, sizeof hdr, "property '%.60s' failed: seed=0x%llx case=%llu/%llu (case seed 0x%llx)",
                      std::string(name).c_str(), static_cast<unsigned long long>(cfg.seed),
                      static_cast<unsigned long long>(i), static_cast<unsigned long long>(n),
                      static_cast<unsigned long long>(case_seed));
        record_failure(std::string(hdr) + "\n      input: " + shown + "\n      " + msg);
        return;
    }
}

// Exhaustive check helper: counts as one check; reports the first violating input.
template <class T>
void record_counterexample(std::string_view what, const T& input, const std::string& msg) {
    record_failure("exhaustive check '" + std::string(what) + "' failed\n      input: " + describe(input) +
                   "\n      " + msg);
}

// ------------------------------------------------------------------ temp directory ---

class TempDir {
public:
    explicit TempDir(std::string_view tag) {
        static std::atomic_uint counter{0};
        std::uint64_t seed =
            static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
            (static_cast<std::uint64_t>(counter.fetch_add(1)) << 48) ^ pid() ^ fnv1a(tag);
        char suffix[32];
        std::snprintf(suffix, sizeof suffix, "%08llx", static_cast<unsigned long long>(splitmix64(seed) & 0xFFFFFFFFULL));
        path_ = std::filesystem::temp_directory_path() / ("dlx-prop-" + std::string(tag) + "-" + suffix);
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    static std::uint64_t pid() noexcept {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<std::uint64_t>(getpid());
#endif
    }
    std::filesystem::path path_;
};

// ------------------------------------------------------------------ child process ---

struct ChildResult {
    bool started{false};
    bool timed_out{false};
    int exit_code{-1};      // valid when exited normally
    int signal{0};          // POSIX: terminating signal
    std::string describe() const {
        if (!started) return "could not start child process";
        if (timed_out) return "child timed out (hang)";
        if (signal) return "child killed by signal " + std::to_string(signal);
        if (exit_code != 0 && (static_cast<unsigned>(exit_code) >= 0xC0000000U)) {
            char b[48];
            std::snprintf(b, sizeof b, "child crashed (NTSTATUS 0x%08X)", static_cast<unsigned>(exit_code));
            return b;
        }
        return "child exited with code " + std::to_string(exit_code);
    }
    [[nodiscard]] bool ok() const noexcept { return started && !timed_out && signal == 0 && exit_code == 0; }
};

inline std::string self_path(const char* argv0) {
#ifdef _WIN32
    (void)argv0;
    char buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameA(nullptr, buf, static_cast<DWORD>(sizeof buf));
    return std::string(buf, n);
#else
    std::error_code ec;
    const auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) return p.string();
    return argv0 ? argv0 : "";
#endif
}

inline ChildResult run_child(const std::string& exe, const std::vector<std::string>& args,
                             unsigned timeout_ms, std::size_t memory_limit_bytes) {
    ChildResult res;
#ifdef _WIN32
    std::string cmd = "\"" + exe + "\"";
    for (const auto& a : args) cmd += " \"" + a + "\"";
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        info.ProcessMemoryLimit = memory_limit_bytes;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof info);
    }
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        if (job) CloseHandle(job);
        return res;
    }
    res.started = true;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    const DWORD w = WaitForSingleObject(pi.hProcess, timeout_ms);
    if (w == WAIT_TIMEOUT) {
        res.timed_out = true;
        TerminateProcess(pi.hProcess, 99);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    res.exit_code = static_cast<int>(code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
#else
    std::vector<std::string> argv_store{exe};
    argv_store.insert(argv_store.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : argv_store) argv.push_back(a.data());
    argv.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) return res;
    if (pid == 0) {
        rlimit lim{};
        lim.rlim_cur = lim.rlim_max = static_cast<rlim_t>(memory_limit_bytes);
        setrlimit(RLIMIT_AS, &lim);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    res.started = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int status = 0;
    while (true) {
        const pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            res.timed_out = true;
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) res.signal = WTERMSIG(status);
#endif
    return res;
}

// ------------------------------------------------------------------------- Suite ---

class Suite {
public:
    enum class Kind { Normal, KnownBug, Isolated, IsolatedKnownBug };

    struct Entry {
        std::string name;
        std::function<void()> fn;
        Kind kind{Kind::Normal};
        unsigned timeout_ms{10000};
        std::string note;
    };

    void test(std::string name, std::function<void()> fn) {
        entries_.push_back({std::move(name), std::move(fn), Kind::Normal, 0, {}});
    }
    // Expected to FAIL today. `note` names the defect (file:line and one-line summary).
    void known_bug(std::string name, std::string note, std::function<void()> fn) {
        entries_.push_back({std::move(name), std::move(fn), Kind::KnownBug, 0, std::move(note)});
    }
    // Registers a known bug only when `applies`, a normal test otherwise (platform-specific bugs).
    void known_bug_if(bool applies, std::string name, std::string note, std::function<void()> fn) {
        if (applies) known_bug(std::move(name), std::move(note), std::move(fn));
        else test(std::move(name), std::move(fn));
    }
    // Runs in a child process: a crash, hang or memory blow-up is a failure of this case only.
    void isolated(std::string name, unsigned timeout_ms, std::function<void()> fn) {
        entries_.push_back({std::move(name), std::move(fn), Kind::Isolated, timeout_ms, {}});
    }
    void isolated_known_bug(std::string name, std::string note, unsigned timeout_ms, std::function<void()> fn) {
        entries_.push_back({std::move(name), std::move(fn), Kind::IsolatedKnownBug, timeout_ms, std::move(note)});
    }

    int run(int argc, char** argv, std::string_view suite_name) {
        std::string child_name;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--child" && i + 1 < argc) child_name = argv[++i];
            else if (a == "--filter" && i + 1 < argc) config().filter = argv[++i];
            else if (a == "--list") list_only_ = true;
            else if (a == "--quiet") config().quiet = true;
            else extra_args_.push_back(a);
        }
#ifdef _WIN32
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
        if (!child_name.empty()) return run_child_mode(child_name);
        if (list_only_) {
            for (const auto& e : entries_) std::cout << e.name << '\n';
            return 0;
        }

        std::cout << "[" << suite_name << "] seed=0x" << std::hex << config().seed << std::dec
                  << " cases=" << config().cases << " (DLX_PROPTEST_SEED / DLX_PROPTEST_CASES)\n";
        const std::string exe = self_path(argc > 0 ? argv[0] : nullptr);
        std::size_t passed = 0, known = 0, failed = 0, checks = 0;
        std::vector<std::string> failed_names, known_names;
        const auto t_all = std::chrono::steady_clock::now();

        for (const auto& e : entries_) {
            if (!config().filter.empty() && e.name.find(config().filter) == std::string::npos) continue;
            const auto t0 = std::chrono::steady_clock::now();
            CaseState st;
            st.name = e.name;
            bool observed_failure = false;
            std::string child_note;

            if (e.kind == Kind::Isolated || e.kind == Kind::IsolatedKnownBug) {
                std::vector<std::string> args{"--child", e.name};
                const ChildResult cr = run_child(exe, args, e.timeout_ms, 768ULL * 1024 * 1024);
                observed_failure = !cr.ok();
                if (observed_failure) child_note = cr.describe();
            } else {
                execute(e, st);
                observed_failure = st.failures > 0;
                checks += st.checks;
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0).count();

            const bool expect_fail = e.kind == Kind::KnownBug || e.kind == Kind::IsolatedKnownBug;
            std::string status;
            if (!expect_fail && !observed_failure) {
                ++passed;
                status = "ok";
            } else if (!expect_fail) {
                ++failed;
                failed_names.push_back(e.name);
                status = "FAIL";
            } else if (observed_failure) {
                ++known;
                known_names.push_back(e.name);
                status = "KNOWN BUG";
            } else {
                ++failed;
                failed_names.push_back(e.name + " (unexpected pass)");
                status = "UNEXPECTED PASS";
            }
            if (!(config().quiet && status == "ok")) {
                std::cout << "  [" << status << "] " << e.name << " (" << ms << " ms, " << st.checks << " checks)\n";
            }
            if (status == "KNOWN BUG") {
                std::cout << "      known defect: " << e.note << '\n';
                if (!child_note.empty()) std::cout << "      observed: " << child_note << '\n';
                if (!st.messages.empty()) std::cout << "      first counterexample: " << st.messages.front() << '\n';
            } else if (status == "FAIL") {
                if (!child_note.empty()) std::cout << "      " << child_note << '\n';
                for (const auto& m : st.messages) std::cout << "      " << m << '\n';
            } else if (status == "UNEXPECTED PASS") {
                std::cout << "      this case is registered as a known bug (" << e.note
                          << ") but passed: the bug is fixed; move it to a normal test().\n";
            }
        }
        const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - t_all).count();
        std::cout << "[" << suite_name << "] " << passed << " passed, " << known << " known bug(s), " << failed
                  << " failed; " << checks << " checks in " << total_ms << " ms\n";
        for (const auto& n : failed_names) std::cout << "  FAILED: " << n << '\n';
        return failed == 0 ? 0 : 1;
    }

    [[nodiscard]] const std::vector<std::string>& extra_args() const noexcept { return extra_args_; }

private:
    static void execute(const Entry& e, CaseState& st) {
        current_case() = &st;
        global_case() = &st;
        try {
            e.fn();
        } catch (const std::exception& ex) {
            record_failure(std::string("uncaught exception: ") + ex.what());
        } catch (...) {
            record_failure("uncaught non-standard exception");
        }
        current_case() = nullptr;
        global_case() = nullptr;
    }

    int run_child_mode(const std::string& name) {
        for (const auto& e : entries_) {
            if (e.name != name) continue;
            CaseState st;
            st.name = e.name;
            execute(e, st);
            for (const auto& m : st.messages) std::cerr << "      " << m << '\n';
            return st.failures == 0 ? 0 : 1;
        }
        std::cerr << "unknown case " << name << '\n';
        return 2;
    }

    std::vector<Entry> entries_;
    std::vector<std::string> extra_args_;
    bool list_only_{false};
};

}  // namespace pt
