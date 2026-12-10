// Property tests for the pure parts of dlcore: util, json, checksum, urls and header
// parsers, limiter, segments, task and settings.
//
// Verdict vocabulary used in the comments:
//   PROVED            a short argument from the code (cited by file:line) that also holds for
//                     all inputs, accompanied by a random test of the same statement.
//   EXHAUSTIVE(D)     checked for every element of the finite domain D (a proof for D).
//   RANDOM(n)         no counterexample in n seeded random cases (not a proof).
//   COUNTEREXAMPLE    registered with Suite::known_bug(); the test fails until the code is fixed.
//
// Regression tests for bugs that were fixed in the project's history are named
// "fixed.<commit>.<what>" and also run the original example explicitly.
#include "proptest.hpp"

#include "dlcore/category.hpp"
#include "dlcore/checksum.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/segments.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <atomic>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <thread>

using namespace dlcore;
using pt::Rng;

namespace {

constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();

// ------------------------------------------------------------------ helpers ---

bool valid_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        std::size_t len = 0;
        std::uint32_t cp = 0;
        std::uint32_t min = 0;
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        if ((b0 & 0xE0) == 0xC0) { len = 2; cp = b0 & 0x1F; min = 0x80; }
        else if ((b0 & 0xF0) == 0xE0) { len = 3; cp = b0 & 0x0F; min = 0x800; }
        else if ((b0 & 0xF8) == 0xF0) { len = 4; cp = b0 & 0x07; min = 0x10000; }
        else return false;
        if (i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k) {
            const auto b = static_cast<unsigned char>(s[i + k]);
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

// Test-side model of the documented repair: a byte that does not start a well-formed UTF-8
// sequence becomes U+FFFD, everything else is copied.
std::string repair_utf8(std::string_view s) {
    std::string out;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        const std::size_t len = b0 < 0x80 ? 1 : (b0 & 0xE0) == 0xC0 ? 2 : (b0 & 0xF0) == 0xE0 ? 3 : (b0 & 0xF8) == 0xF0 ? 4 : 0;
        if (len != 0 && i + len <= s.size() && valid_utf8(s.substr(i, len))) {
            out.append(s.substr(i, len));
            i += len;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

std::span<const std::uint8_t> bytes_of(std::string_view s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

// The device names of the Win32 "Naming Files, Paths, and Namespaces" page: CON, PRN, AUX, NUL,
// COM0-9, LPT0-9, COM/LPT with a superscript 1-3, plus CONIN$ and CONOUT$. Windows ignores
// trailing spaces of the stem ("NUL .txt" opens NUL). The oracle used to list only the
// classic 22 names; the product now rejects all of them, so the oracle checks all of them.
bool is_reserved_device(std::string_view name) {
    const auto dot = name.find('.');
    std::string stem = to_lower_ascii(name.substr(0, dot));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    static const std::set<std::string> kRes = [] {
        std::set<std::string> s{"con", "prn", "aux", "nul", "conin$", "conout$"};
        for (const char* p : {"com", "lpt"}) {
            for (char d = '0'; d <= '9'; ++d) s.insert(std::string(p) + d);
            for (const char* sup : {"\xC2\xB9", "\xC2\xB2", "\xC2\xB3"}) s.insert(std::string(p) + sup);
        }
        return s;
    }();
    return kRes.count(stem) != 0;
}

// A long name: where the length rules of sanitize_filename live.
std::string gen_long_name(Rng& r) {
    std::string s;
    const std::size_t n = static_cast<std::size_t>(r.in(150, 420));
    const bool utf8 = r.coin();
    while (s.size() < n) {
        switch (r.below(utf8 ? 6 : 5)) {
            case 0: s.push_back('.'); break;
            case 1: s.push_back(' '); break;
            case 5: pt::append_utf8(s, pt::gen_codepoint(r)); break;
            default: s.push_back(static_cast<char>('a' + r.below(26))); break;
        }
    }
    if (r.chance(1, 3)) s += "." + pt::gen_alnum(r, 20);
    return s;
}

std::string gen_any_name(Rng& r) {
    switch (r.below(4)) {
        case 0: return pt::gen_hostile_name(r);
        case 1: return gen_long_name(r);
        case 2: return pt::gen_text(r, 40);
        default: return pt::gen_utf8(r, 30, true);
    }
}

// ---------------------------------------------------------------- JSON values ---

using json::Value;

Value gen_json(Rng& r, int depth, bool allow_double) {
    const std::uint64_t kinds = depth <= 0 ? 6 : 8;
    switch (r.below(kinds)) {
        case 0: return Value(nullptr);
        case 1: return Value(r.coin());
        case 2: return Value(pt::gen_i64(r));
        case 3: return Value(pt::gen_u64(r));
        case 4:
            if (allow_double) {
                double d = 0;
                do {
                    const std::uint64_t bits = r.next();
                    std::memcpy(&d, &bits, sizeof d);
                } while (!std::isfinite(d));
                return Value(d);
            }
            return Value(pt::gen_u64(r));
        case 5: return Value(pt::gen_text(r, 20));
        case 6: {
            json::Array a;
            const std::size_t n = pt::gen_len(r, 4);
            for (std::size_t i = 0; i < n; ++i) a.push_back(gen_json(r, depth - 1, allow_double));
            return Value(std::move(a));
        }
        default: {
            json::Object o;
            const std::size_t n = pt::gen_len(r, 4);
            for (std::size_t i = 0; i < n; ++i) o[pt::gen_text(r, 8)] = gen_json(r, depth - 1, allow_double);
            return Value(std::move(o));
        }
    }
}

struct JsonCase {
    Value v;
    [[nodiscard]] std::string describe() const { return json::dump_compact(v); }
};

// Numeric-kind-insensitive structural equality: int64 >= 0 equals the same uint64 (the parser
// always produces uint64 for non-negative integers), so a round trip may change the kind.
bool jeq(const Value& a, const Value& b) {
    auto as_int = [](const Value& v, bool& neg, std::uint64_t& mag) {
        if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
            neg = *i < 0;
            mag = neg ? (~static_cast<std::uint64_t>(*i) + 1) : static_cast<std::uint64_t>(*i);
            return true;
        }
        if (const auto* u = std::get_if<std::uint64_t>(&v.data)) {
            neg = false;
            mag = *u;
            return true;
        }
        return false;
    };
    bool na = false, nb = false;
    std::uint64_t ma = 0, mb = 0;
    if (as_int(a, na, ma) && as_int(b, nb, mb)) return na == nb && ma == mb;
    if (a.data.index() != b.data.index()) return false;
    if (const auto* x = std::get_if<double>(&a.data)) {
        const double y = std::get<double>(b.data);
        return std::memcmp(x, &y, sizeof y) == 0;
    }
    if (const auto* x = a.as_array()) {
        const auto* y = b.as_array();
        if (x->size() != y->size()) return false;
        for (std::size_t i = 0; i < x->size(); ++i) {
            if (!jeq((*x)[i], (*y)[i])) return false;
        }
        return true;
    }
    if (const auto* x = a.as_object()) {
        const auto* y = b.as_object();
        if (x->size() != y->size()) return false;
        auto ia = x->begin();
        auto ib = y->begin();
        for (; ia != x->end(); ++ia, ++ib) {
            if (ia->first != ib->first || !jeq(ia->second, ib->second)) return false;
        }
        return true;
    }
    if (const auto* x = std::get_if<bool>(&a.data)) return *x == std::get<bool>(b.data);
    if (const auto* x = std::get_if<std::string>(&a.data)) return *x == std::get<std::string>(b.data);
    return true;  // both null
}

// ============================================================================ util ===

// sanitize_filename: the guarantees that DO hold.
// PROVED (src/core/util.cpp:201-208): every byte < 0x20, 0x7F and the nine Windows-reserved
// characters is replaced by '_' in the output loop, and a path component is cut at the last
// '/' or '\' before that, so no separator, ':' (alternate data streams, drive letters) or
// control character can survive. Lines 209-217 remove leading spaces / trailing dots and
// spaces and map "", "." and ".." to "download", so the result is never empty and never a
// dot name. Line 230 prefixes '_' to any device-name stem (CON, NUL.txt, ...). Together this
// means dir / sanitize_filename(x) is always a direct child of dir. Also RANDOM(400*3).
void test_sanitize_core_guarantees() {
    pt::for_all("sanitize safe", gen_any_name, [](const std::string& in) -> std::string {
        const std::string out = sanitize_filename(in);
        if (out.empty()) return "empty result";
        for (unsigned char c : out) {
            if (c < 0x20 || c == 0x7F || std::strchr("<>:\"/\\|?*", c)) return "forbidden character in output";
        }
        if (out == "." || out == "..") return "dot name";
        if (out.front() == ' ') return "leading space";
        if (is_reserved_device(out)) return "reserved device name: " + out;
        return {};
    }, 3.0);
}

void test_sanitize_dir_containment() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::path("base") / "downloads";
    pt::for_all("dir/sanitize(x) is a child of dir", gen_any_name, [&](const std::string& in) -> std::string {
        const std::string clean = sanitize_filename(in);
        if (!valid_utf8(clean)) return "output is not valid UTF-8";
        const fs::path p = dir / clean;
        if (p.parent_path().lexically_normal() != dir.lexically_normal()) return "escapes: " + p.string();
        if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return "rooted path";
        return {};
    }, 3.0);
    // Explicit hostile list: traversal, absolute, drive, UNC, ADS.
    for (const char* hostile : {"..", "../../etc/passwd", "..\\..\\Windows\\x", "C:\\Windows\\win.ini", "C:evil",
                                "\\\\server\\share\\x", "/abs/x", "a/../../b", "file.txt::$DATA", "NUL", "con.txt",
                                "COM1", "x:y"}) {
        const fs::path p = dir / sanitize_filename(hostile);
        PT_CHECK_MSG(p.parent_path().lexically_normal() == dir.lexically_normal(), hostile);
    }
}

// REGRESSION (was a COUNTEREXAMPLE): when a name was longer than 200 bytes and had no short
// extension, out.resize(200) could leave a trailing '.' or ' ' (the trailing-dot strip ran
// BEFORE the truncation). Windows removes trailing dots/spaces, so the file that was created
// was not the file whose name was recorded. truncate_file_name() now strips after cutting.
void test_trailing_dot_after_truncation() {
    const std::string example = std::string(199, 'a') + "." + std::string(100, 'b');
    const std::string out = sanitize_filename(example);
    PT_CHECK_MSG(out.empty() || (out.back() != '.' && out.back() != ' '), "example -> ..." << pt::escape(out.substr(190)));
    pt::for_all("no trailing dot/space", gen_long_name, [](const std::string& in) -> std::string {
        const std::string out = sanitize_filename(in);
        if (!out.empty() && (out.back() == '.' || out.back() == ' ')) return "trailing '" + std::string(1, out.back()) + "'";
        return {};
    }, 1.0);
}

// REGRESSION (was a COUNTEREXAMPLE): the '_' prefix for device names was added after the length
// cut, so a 200-byte reserved-name result grew to 201 bytes > kMaxFileNameBytes. Such a name is
// now cut to kMaxFileNameBytes - 1 before the prefix.
void test_length_after_device_prefix() {
    const std::string example = "con." + std::string(300, 'a');
    PT_CHECK_MSG(sanitize_filename(example).size() <= kMaxFileNameBytes, "size " << sanitize_filename(example).size());
    pt::for_all("bounded length", gen_any_name, [](const std::string& in) -> std::string {
        const std::string out = sanitize_filename(in);
        return out.size() <= kMaxFileNameBytes ? std::string() : "size " + std::to_string(out.size());
    }, 2.0);
}

// REGRESSION (was a COUNTEREXAMPLE): out.resize(kMaxFileNameBytes) and the extension splice cut
// at a byte offset, so a multi-byte UTF-8 character could be split and the resulting file name
// was not valid UTF-8 (it cannot be converted to a Windows wide path). Cuts are now made on a
// character boundary.
void test_truncation_keeps_utf8() {
    std::string example = "a";
    for (int i = 0; i < 150; ++i) example += "\xC3\xA9";  // 301 bytes
    PT_CHECK_MSG(valid_utf8(sanitize_filename(example)), "example not valid UTF-8 after truncation");
    pt::for_all("valid UTF-8 in -> valid UTF-8 out", [](Rng& r) {
        std::string s;
        const std::size_t n = static_cast<std::size_t>(r.in(60, 200));
        for (std::size_t i = 0; i < n; ++i) pt::append_utf8(s, pt::gen_codepoint(r));
        return s;
    }, [](const std::string& in) -> std::string {
        return valid_utf8(sanitize_filename(in)) ? std::string() : "output is not valid UTF-8";
    }, 1.0);
}

// REGRESSION (was a COUNTEREXAMPLE on Windows): sanitize_filename passed bytes >= 0x80 through
// unchanged, so a name such as "\xE3" (a server header in a legacy code page) came back as
// invalid UTF-8, and converting it to std::filesystem::path threw filesystem_error on Windows
// ("Cannot convert character sequence") from final_path(), part_path() and the engine's open of
// the part file. Each byte that is not part of well-formed UTF-8 now becomes '_'.
void test_sanitize_output_path_convertible() {
    auto converts = [](const std::string& out) {
        try {
            const std::filesystem::path p = std::filesystem::path("dl") / out;
            (void)p;
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    PT_CHECK_MSG(converts(sanitize_filename("\xE3")), "path(sanitize_filename(\"\\xE3\")) throws");
    PT_CHECK(sanitize_filename("a\xE3.txt") == "a_.txt");
    PT_CHECK(sanitize_filename("\xC3\xA9t\xC3\xA9.txt") == "\xC3\xA9t\xC3\xA9.txt");  // valid UTF-8 kept
    pt::for_all("output valid UTF-8 and convertible", [](Rng& r) { return r.coin() ? pt::gen_invalid_utf8(r, 30) : gen_any_name(r); },
                [&](const std::string& in) -> std::string {
                    const std::string out = sanitize_filename(in);
                    if (!valid_utf8(out)) return "output is not valid UTF-8";
                    return converts(out) ? std::string() : "path conversion throws";
                }, 2.0);
}

// Idempotence. REGRESSION for the same three reasons as above (truncation + device prefix).
void test_sanitize_idempotent() {
    const std::string example = std::string(199, 'a') + "." + std::string(100, 'b');
    PT_CHECK(sanitize_filename(sanitize_filename(example)) == sanitize_filename(example));
    pt::for_all("sanitize idempotent", gen_any_name, [](const std::string& in) -> std::string {
        const std::string once = sanitize_filename(in);
        const std::string twice = sanitize_filename(once);
        return once == twice ? std::string() : "sanitize(sanitize(x)) != sanitize(x): " + pt::escape(twice.substr(0, 40));
    }, 2.0);
}

void test_sanitize_idempotent_for_ordinary_names() {
    // The fixed point holds for every name that does not need truncation (EXHAUSTIVE over
    // the 128*128 two-byte names, then RANDOM for short strings).
    for (int a = 0; a < 128; ++a) {
        for (int b = 0; b < 128; ++b) {
            const std::string in{static_cast<char>(a), static_cast<char>(b)};
            const std::string once = sanitize_filename(in);
            if (sanitize_filename(once) != once) {
                pt::record_counterexample("two-byte names", in, "not idempotent");
                return;
            }
        }
    }
    pt::note_check();
    pt::for_all("short names idempotent", [](Rng& r) { return pt::gen_text(r, 60); },
                [](const std::string& in) -> std::string {
                    const std::string once = sanitize_filename(in);
                    return sanitize_filename(once) == once ? std::string() : "not idempotent";
                }, 2.0);
}

void test_sanitize_preserves_good_names() {
    pt::for_all("good names unchanged", [](Rng& r) {
        std::string s = pt::gen_alnum(r, 20);
        if (s.empty()) s = "x";
        if (r.coin()) s += "." + pt::gen_alnum(r, 4) + "e";
        if (r.chance(1, 3)) s += "-_()[] "[r.below(7)] + std::string("z");
        return s;
    }, [](const std::string& in) -> std::string {
        if (is_reserved_device(in)) return {};
        return sanitize_filename(in) == in ? std::string() : "changed to " + sanitize_filename(in);
    });
}

// Original example from the project's tests (tests/unit/test_core.cpp "evil:file?.exe").
void test_sanitize_known_examples() {
    PT_CHECK(sanitize_filename("../../evil:file?.exe") == "evil_file_.exe");
    PT_CHECK(sanitize_filename("CON.txt") == "_CON.txt");
    PT_CHECK(sanitize_filename("") == "download");
    PT_CHECK(sanitize_filename("...") == "download");
    PT_CHECK(sanitize_filename("a/b\\c") == "c");
}

// percent_encode_filename / percent_decode.
// PROVED (util.cpp:176-190, 158-174): encode maps every byte outside [A-Za-z0-9-_.~] to %HH with
// upper-case hex, and decode inverts exactly that mapping (`i + 2 < size` is the precise bound
// for the two hex digits at i+1, i+2). RANDOM(400) over arbitrary bytes.
void test_percent_roundtrip() {
    pt::for_all("decode(encode(x)) == x", [](Rng& r) { return pt::gen_bytes(r, 64); }, [](const std::string& in) -> std::string {
        const std::string enc = percent_encode_filename(in);
        for (unsigned char c : enc) {
            if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '%' || std::isxdigit(c))) {
                return "encoded output has a reserved character";
            }
        }
        return percent_decode(enc) == in ? std::string() : "round trip mismatch";
    });
    pt::for_all("decode total", [](Rng& r) { return pt::mutate(r, "a%41%zz%4%", 4) + pt::gen_bytes(r, 8); },
                [](const std::string& in) -> std::string {
                    const std::string d = percent_decode(in);
                    return d.size() <= in.size() ? std::string() : "decoding grew the string";
                });
    PT_CHECK(percent_decode("%41%4") == "A%4");
    PT_CHECK(percent_decode("%") == "%");
    PT_CHECK(percent_decode("%4") == "%4");
    PT_CHECK(percent_decode("%e2%82%ac") == "\xE2\x82\xAC");
}

// name_from_url: round trip for names that survive sanitising, and the safety guarantees for
// arbitrary text.
void test_name_from_url() {
    pt::for_all("name_from_url round trip", [](Rng& r) {
        std::string s = pt::gen_alnum(r, 12);
        if (s.empty()) s = "f";
        for (std::size_t i = r.below(3); i > 0; --i) s += ".- _~+"[r.below(6)] + pt::gen_alnum(r, 5);
        if (r.coin()) s += pt::gen_utf8(r, 3, false);
        if (r.chance(1, 4)) s += "\xC3\xA9";
        s += static_cast<char>('a' + r.below(26));
        return s;
    }, [](const std::string& name) -> std::string {
        if (is_reserved_device(name) || name.size() > kMaxFileNameBytes || sanitize_filename(name) != name) return {};
        for (const char* tail : {"", "?x=1&y=2", "#frag", "?q#f"}) {
            const std::string url = "https://host.example/dir/sub/" + percent_encode_filename(name) + tail;
            if (name_from_url(url) != name) return "got " + pt::escape(name_from_url(url)) + " for " + url;
        }
        return {};
    });
    pt::for_all("name_from_url safe on junk", [](Rng& r) { return pt::mutate(r, "http://h/a/b%2F..%5C..%2Fc.txt?x", 5) + pt::gen_text(r, 10); },
                [](const std::string& in) -> std::string {
                    const std::string out = name_from_url(in);
                    if (out.empty()) return "empty";
                    if (out.find_first_of("/\\:") != std::string::npos) return "separator in " + pt::escape(out);
                    return {};
                }, 2.0);
    PT_CHECK(name_from_url("http://h/") == "download");
    PT_CHECK(name_from_url("http://h") == "download");
    PT_CHECK(name_from_url("http://h/a%2F..%2Fb.txt") == "b.txt");
}

// name_from_disposition. PROVED (util.cpp:259-290 ends every path in sanitize_filename), so
// the result never contains a separator and is non-empty when present. RANDOM(400*2).
void test_disposition_safety() {
    pt::for_all("disposition safe", [](Rng& r) {
        std::string base = r.coin() ? "attachment; filename*=UTF-8''" : "attachment; filename=\"";
        return base + pt::gen_text(r, 24) + (r.coin() ? "\"" : "") + pt::gen_ascii(r, 6);
    }, [](const std::string& hdr) -> std::string {
        const auto n = name_from_disposition(hdr);
        if (!n) return {};
        if (n->empty()) return "empty name";
        if (n->find_first_of("/\\:") != std::string::npos) return "separator in " + pt::escape(*n);
        return {};
    }, 2.0);
    pt::for_all("disposition total on bytes", [](Rng& r) { return pt::gen_bytes(r, 64); }, [](const std::string& h) -> std::string {
        (void)name_from_disposition(h);
        return {};
    });
    // Both forms with plain safe names must round trip, filename* wins over filename.
    pt::for_all("disposition round trip", [](Rng& r) {
        std::string s = pt::gen_alnum(r, 10) + "x";
        if (r.coin()) s += ".bin";
        if (r.coin()) s += pt::gen_utf8(r, 3);
        return s;
    }, [](const std::string& name) -> std::string {
        if (name.find_first_of(";\"\\") != std::string::npos) return {};  // the ';' in quotes case is the known bug below
        const std::string sane = sanitize_filename(name);
        if (name_from_disposition("attachment; filename*=UTF-8''" + percent_encode_filename(name)) != sane) return "star form";
        if (name_from_disposition("attachment; filename=\"" + name + "\"") != sane) return "quoted form";
        if (name_from_disposition("attachment; filename=" + name) != sane) return "token form";
        if (name_from_disposition("inline; filename=\"zzz\"; filename*=UTF-8''" + percent_encode_filename(name)) != sane) return "star wins";
        return {};
    });
}

// REGRESSION (was a COUNTEREXAMPLE): the value was cut at the first ';' even inside a
// quoted-string (RFC 6266 allows ';' there), so filename="a;b.txt" was read as `"a`.
void test_disposition_semicolon_in_quotes() {
    const auto got = name_from_disposition("attachment; filename=\"a;b.txt\"");
    PT_CHECK_MSG(got && *got == "a;b.txt", "got " << (got ? *got : "<none>") << " expected a;b.txt");
    pt::for_all("quoted semicolon", [](Rng& r) { return pt::gen_alnum(r, 6) + ";" + pt::gen_alnum(r, 6) + "x"; },
                [](const std::string& name) -> std::string {
                    const auto n = name_from_disposition("attachment; filename=\"" + name + "\"");
                    return (n && *n == sanitize_filename(name)) ? std::string() : "got " + (n ? pt::escape(*n) : std::string("none"));
                });
}

// REGRESSION (was a COUNTEREXAMPLE): RFC 5987 ext-value is charset'[language]'value; only the
// empty-language form `''` was recognised, so UTF-8'en'name.txt kept its prefix.
void test_disposition_language_tag() {
    const auto got = name_from_disposition("attachment; filename*=UTF-8'en'report.pdf");
    PT_CHECK_MSG(got && *got == "report.pdf", "got " << (got ? *got : "<none>"));
    // Compared with sanitize_filename(name), not name: a generated "aux" comes back as "_aux".
    pt::for_all("lang tag", [](Rng& r) { return pt::gen_alnum(r, 8) + "x"; }, [](const std::string& name) -> std::string {
        const auto n = name_from_disposition("attachment; filename*=UTF-8'" + std::string("en") + "'" + percent_encode_filename(name));
        return (n && *n == sanitize_filename(name)) ? std::string() : "got " + (n ? pt::escape(*n) : std::string("none"));
    });
}

// RFC 6266 / 5987 details: quoted-pair escapes, filename* preferred in either order, the
// ISO-8859-1 charset, an unknown charset falling back to filename, case-insensitive names, and
// every result passing through sanitize_filename.
void test_disposition_rfc6266() {
    auto is = [](std::string_view hdr, std::string_view want) {
        const auto got = name_from_disposition(hdr);
        PT_CHECK_MSG(got && *got == want, pt::escape(std::string(hdr)) << " -> " << (got ? pt::escape(*got) : std::string("<none>")));
    };
    is(R"(attachment; filename="a\"b.txt")", "a_b.txt");          // '"' is not allowed in a Windows name
    is(R"(attachment; filename="a\\b.txt")", "b.txt");            // '\' is a separator
    is(R"(attachment; filename="x\yz.txt")", "xyz.txt");          // quoted-pair of an ordinary char
    is("attachment; filename*=UTF-8''%E2%82%AC.txt; filename=\"e.txt\"", "\xE2\x82\xAC.txt");
    is("attachment; filename=\"e.txt\"; filename*=UTF-8''%E2%82%AC.txt", "\xE2\x82\xAC.txt");
    is("attachment; FILENAME*=utf-8''r%C3%A9sum%C3%A9.pdf", "r\xC3\xA9sum\xC3\xA9.pdf");
    is("attachment; filename*=iso-8859-1'de'%E4rger.txt", "\xC3\xA4rger.txt");
    is("attachment; filename*=x-unknown''abc.txt; filename=\"fallback.txt\"", "fallback.txt");
    is("attachment; filename = \"spaced.txt\" ", "spaced.txt");
    is("attachment; filename*=UTF-8''..%2F..%2Fevil.txt", "evil.txt");
    is("attachment; filename=\"C:\\\\Windows\\\\x.dll\"", "x.dll");
    is("attachment; filename=\"file.txt:ads\"", "file.txt_ads");
    PT_CHECK(!name_from_disposition("attachment"));
    PT_CHECK(!name_from_disposition("attachment; filename=\"\""));
    PT_CHECK(!name_from_disposition("attachment; xfilename=\"a.txt\""));
    // Quoted round trip for any name: escape '"' and '\' as quoted-pairs.
    pt::for_all("quoted-string round trip", [](Rng& r) { return pt::gen_utf8(r, 20, true); }, [](const std::string& name) -> std::string {
        std::string q;
        for (char c : name) {
            if (c == '"' || c == '\\') q += '\\';
            q += c;
        }
        const auto n = name_from_disposition("attachment; filename=\"" + q + "\"; size=3");
        bool printable = !name.empty();
        for (unsigned char c : name) if (c < 0x20 || c == 0x7F) printable = false;
        if (!printable) return {};
        return (n && *n == sanitize_filename(name)) ? std::string() : "got " + (n ? pt::escape(*n) : std::string("none"));
    });
}

// human_size: total over all of uint64, never empty, exact below 1 KiB, and the displayed value
// is within 0.51% of the true size (precision rules at util.cpp:72) and monotone.
// EXHAUSTIVE for 0..70000 (monotone + error bound), RANDOM over edge-biased u64.
bool parse_human(const std::string& s, long double& value) {
    // "<number> <unit>"
    const auto sp = s.find(' ');
    if (sp == std::string::npos) return false;
    char* end = nullptr;
    const std::string num = s.substr(0, sp);
    const long double v = std::strtold(num.c_str(), &end);
    if (!end || *end != '\0') return false;
    const std::string unit = s.substr(sp + 1);
    static const std::map<std::string, int> kExp{{"B", 0}, {"KiB", 1}, {"MiB", 2}, {"GiB", 3}, {"TiB", 4}};
    const auto it = kExp.find(unit);
    if (it == kExp.end()) return false;
    value = v * std::pow(1024.0L, it->second);
    return true;
}

void test_human_size() {
    long double prev = -1;
    bool ok = true;
    for (std::uint64_t b = 0; b <= 70000 && ok; ++b) {
        long double v = 0;
        if (!parse_human(human_size(b), v)) { pt::record_counterexample("human_size 0..70000", b, "unparsable " + human_size(b)); ok = false; break; }
        if (v < prev) { pt::record_counterexample("human_size monotone", b, human_size(b) + " < previous"); ok = false; break; }
        if (b < 1024 && v != static_cast<long double>(b)) { pt::record_counterexample("exact below 1 KiB", b, human_size(b)); ok = false; break; }
        if (b > 0 && std::fabs(v - static_cast<long double>(b)) / static_cast<long double>(b) > 0.0051L) {
            pt::record_counterexample("relative error", b, human_size(b));
            ok = false;
            break;
        }
        prev = v;
    }
    pt::note_check();
    pt::for_all("human_size sorted pairs", [](Rng& r) { return std::make_pair(pt::gen_u64(r), pt::gen_u64(r)); },
                [](const std::pair<std::uint64_t, std::uint64_t>& p) -> std::string {
                    const auto lo = std::min(p.first, p.second);
                    const auto hi = std::max(p.first, p.second);
                    long double a = 0, b = 0;
                    if (!parse_human(human_size(lo), a) || !parse_human(human_size(hi), b)) return "unparsable";
                    if (a > b) return "not monotone: " + human_size(lo) + " > " + human_size(hi);
                    if (lo > 0 && std::fabs(a - static_cast<long double>(lo)) / static_cast<long double>(lo) > 0.0051L) {
                        return "error too large for " + human_size(lo);
                    }
                    return {};
                });
    PT_CHECK(human_size(0) == "0 B");
    PT_CHECK(human_size(kU64Max).find("TiB") != std::string::npos);
}

// REGRESSION (was a COUNTEREXAMPLE): parse_size had no TiB unit although human_size prints TiB,
// so a size printed by the app could not be typed back into a speed-limit field. The largest
// sizes print as "16777216 TiB" (2^64 after rounding), which parse_size reads as UINT64_MAX.
void test_parse_size_accepts_human_size() {
    const auto got = parse_size(human_size(3ULL << 40));
    PT_CHECK_MSG(got.has_value(), "parse_size(\"" << human_size(3ULL << 40) << "\") is nullopt");
    pt::for_all("parse(human_size(x)) ~ x", [](Rng& r) { return pt::gen_u64(r) >> r.below(30); }, [](const std::uint64_t& x) -> std::string {
        const auto p = parse_size(human_size(x));
        if (!p) return "nullopt for " + human_size(x);
        const long double rel = x ? std::fabs(static_cast<long double>(*p) - static_cast<long double>(x)) / static_cast<long double>(x) : 0.0L;
        return rel <= 0.0051L ? std::string() : "value differs for " + human_size(x);
    });
}

void test_human_eta() {
    // EXHAUSTIVE over 0..400000 s: exact component structure and monotone reconstruction.
    auto parse_eta = [](const std::string& s, std::uint64_t& secs, std::uint64_t& granularity) {
        unsigned long long a = 0, b = 0;
        char tail[8] = {};
        if (std::sscanf(s.c_str(), "%llus%7s", &a, tail) == 1 && s.back() == 's' && s.find('m') == std::string::npos) {
            secs = a; granularity = 1; return true;
        }
        if (std::sscanf(s.c_str(), "%llum %llus", &a, &b) == 2) { secs = a * 60 + b; granularity = 1; return b < 60 && a < 60; }
        if (std::sscanf(s.c_str(), "%lluh %llum", &a, &b) == 2) { secs = a * 3600 + b * 60; granularity = 60; return b < 60; }
        return false;
    };
    std::uint64_t prev = 0;
    for (std::uint64_t s = 0; s <= 400000; ++s) {
        std::uint64_t rec = 0, gran = 0;
        const std::string txt = human_eta(s);
        if (!parse_eta(txt, rec, gran) || rec > s || s - rec >= gran || rec < prev) {
            pt::record_counterexample("human_eta 0..400000", s, txt);
            return;
        }
        prev = rec;
    }
    pt::note_check();
    pt::for_all("human_eta total", [](Rng& r) { return pt::gen_u64(r); }, [&](const std::uint64_t& s) -> std::string {
        std::uint64_t rec = 0, gran = 0;
        const std::string txt = human_eta(s);
        if (!parse_eta(txt, rec, gran)) return "unparsable " + txt;
        return (rec <= s && s - rec < gran) ? std::string() : "wrong value " + txt;
    });
}

// parse_size. Scaled suffixes are exact for integers below 2^20 (double arithmetic is exact
// there); arbitrary text never crashes, never yields a negative or non-finite result.
void test_parse_size_suffixes() {
    pt::for_all("parse_size suffix", [](Rng& r) { return std::make_tuple(r.below(1U << 20), r.below(4), r.below(4)); },
                [](const std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>& t) -> std::string {
                    const auto [n, unit, spacing] = t;
                    static const char* kSuf[4][3] = {{"", "b", "B"}, {"k", "KB", "kib"}, {"m", "MB", "MiB"}, {"g", "GB", "gib"}};
                    static const std::uint64_t kMul[4] = {1, 1ULL << 10, 1ULL << 20, 1ULL << 30};
                    const std::string sp(spacing, ' ');
                    for (const char* suf : kSuf[unit]) {
                        const auto p = parse_size(sp + std::to_string(n) + sp + suf + sp);
                        if (!p || *p != n * kMul[unit]) return "mismatch for suffix '" + std::string(suf) + "'";
                    }
                    return {};
                });
    pt::for_all("parse_size junk", [](Rng& r) { return pt::mutate(r, "12.5 MiB", 4) + pt::gen_text(r, 6); },
                [](const std::string& s) -> std::string {
                    (void)parse_size(s);
                    return {};
                }, 2.0);
    PT_CHECK(!parse_size("-5"));
    PT_CHECK(!parse_size("1e5"));
    PT_CHECK(!parse_size("."));
    PT_CHECK(!parse_size("5 xb"));
    PT_CHECK(parse_size("0.5K") == 512);
}

// REGRESSION (was a COUNTEREXAMPLE): the number went through double and std::llround (a signed
// 64-bit result), so integers above 2^53 lost precision and values in [2^63, 2^64) overflowed
// llround: parse_size("18446744073709551615") returned 9223372036854775808. The integer part is
// now read exactly and every overflow is rejected.
void test_parse_size_large_integers() {
    PT_CHECK(!parse_size("18446744073709551616"));
    PT_CHECK(!parse_size("16777217 TiB"));
    PT_CHECK(!parse_size("16777216.5 TiB"));
    PT_CHECK(parse_size("16777216 TiB") == kU64Max);
    PT_CHECK(parse_size("16777215 TiB") == kU64Max - ((1ULL << 40) - 1));
    PT_CHECK(!parse_size("17179869185 GiB"));
    PT_CHECK(parse_size("17179869184 GiB") == kU64Max);
    PT_CHECK(parse_size("3 TiB") == 3ULL << 40);
    PT_CHECK(parse_size("2t") == 2ULL << 40);
    PT_CHECK(parse_size("1.5 TB/s") == 3ULL << 39);
    PT_CHECK(parse_size("512 KiB/s") == 512ULL << 10);
    PT_CHECK(parse_size(".5k") == 512);
    PT_CHECK(!parse_size("5 KiB/"));
    PT_CHECK(!parse_size("5 PiB"));
    PT_CHECK(!parse_size("1..5"));
    pt::for_all("unit-scaled u64 exact or rejected", [](Rng& r) { return std::make_pair(pt::gen_u64(r) >> r.below(64), r.below(5)); },
                [](const std::pair<std::uint64_t, std::uint64_t>& p) -> std::string {
                    static const char* kUnits[5] = {"", " KiB", " MiB", " GiB", " TiB"};
                    const unsigned shift = static_cast<unsigned>(p.second * 10);
                    const auto got = parse_size(std::to_string(p.first) + kUnits[p.second]);
                    const bool fits = shift == 0 || p.first <= (kU64Max >> shift);
                    const bool is_2_64 = shift != 0 && p.first == (kU64Max >> shift) + 1;
                    if (fits) return got == (p.first << shift) ? std::string() : "wrong value";
                    if (is_2_64) return got == kU64Max ? std::string() : "2^64 not saturated";
                    return got ? "overflow accepted" : std::string();
                });
    const auto big = parse_size("18446744073709551615");
    PT_CHECK_MSG(!big || *big == kU64Max, "parse_size(2^64-1) = " << (big ? *big : 0));
    const auto odd = parse_size("9007199254740993");
    PT_CHECK_MSG(!odd || *odd == 9007199254740993ULL, "parse_size(2^53+1) = " << (odd ? *odd : 0));
    pt::for_all("plain integers", [](Rng& r) { return pt::gen_u64(r); }, [](const std::uint64_t& n) -> std::string {
        const auto p = parse_size(std::to_string(n));
        if (p && *p != n) return "returned " + std::to_string(*p);  // nullopt is acceptable, a wrong value is not
        return {};
    });
}

void test_misc_util() {
    pt::for_all("trim/lower", [](Rng& r) { return pt::gen_text(r, 30); }, [](const std::string& s) -> std::string {
        const std::string t = trim_ascii(s);
        if (!t.empty() && (std::isspace(static_cast<unsigned char>(t.front())) || std::isspace(static_cast<unsigned char>(t.back())))) return "not trimmed";
        if (trim_ascii(t) != t) return "trim not idempotent";
        if (s.find(t) == std::string::npos) return "trim result is not a substring";
        const std::string l = to_lower_ascii(s);
        if (l.size() != s.size()) return "lower changed length";
        for (std::size_t i = 0; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            const unsigned char want = (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
            if (static_cast<unsigned char>(l[i]) != want) return "lower changed a non-ASCII-letter byte";
        }
        return to_lower_ascii(l) == l ? std::string() : "lower not idempotent";
    });
    pt::for_all("constant_time_equal == ==", [](Rng& r) {
        std::string a = pt::gen_bytes(r, 12);
        std::string b = r.coin() ? a : pt::mutate(r, a, 1);
        return std::make_pair(a, b);
    }, [](const std::pair<std::string, std::string>& p) -> std::string {
        return constant_time_equal(p.first, p.second) == (p.first == p.second) ? std::string() : "disagrees with ==";
    });
    PT_CHECK(fnv1a64("") == 0xcbf29ce484222325ULL);
    PT_CHECK(fnv1a64("a") == 0xaf63dc4c8601ec8cULL);
    PT_CHECK(fnv1a64("foobar") == 0x85944171f73967e8ULL);
    // error_code is total and always inside the documented set; exit codes follow.
    pt::for_all("error_code", [](Rng& r) { return pt::mutate(r, "http 403 file exists: timeout invalid", 4); }, [](const std::string& m) -> std::string {
        static const std::set<std::string_view> kCodes{"conflict", "duplicate", "verify", "disk", "module", "auth", "http", "network", "invalid", "interrupted", "error"};
        const auto code = error_code(m);
        if (!kCodes.count(code)) return "unknown code";
        const int ec = exit_code_for_error(code);
        return (ec == 1 || ec == 2 || ec == 3 || ec == 4 || ec == 5 || ec == 6 || ec == 7 || ec == 130) ? std::string() : "bad exit code";
    });
    const auto h = generate_random_hex(16);
    PT_CHECK(h.size() == 32);
    PT_CHECK(generate_random_hex(16) != h);
}

// validate_source: the accepted set is whitespace/control-free, has one of six schemes and a
// non-empty authority without credentials (util.cpp:408-439). RANDOM, with explicit oracles.
void test_validate_source() {
    pt::for_all("validate_source accepts good", [](Rng& r) {
        static const std::vector<std::string> kSchemes{"http", "https", "ftp", "HTTP", "Rtsp", "mms", "mmsh"};
        return r.pick(kSchemes) + "://" + pt::gen_from(r, "abcdefghijklmnopqrstuvwxyz0123456789.-", 20) + "x" +
               (r.coin() ? ":" + std::to_string(r.in(1, 65535)) : "") + (r.coin() ? "/" + pt::gen_from(r, "abc/def%20?=&#.", 20) : "");
    }, [](const std::string& u) -> std::string {
        return validate_source(u).is_ok() ? std::string() : "rejected " + validate_source(u).error();
    });
    pt::for_all("validate_source rejects bad", [](Rng& r) -> std::string {
        switch (r.below(5)) {
            case 0: return "http://us@er@host/x" + pt::gen_alnum(r, 3);
            case 1: return "http://host/ pa th";
            case 2: return "gopher://host/" + pt::gen_alnum(r, 3);
            case 3: return "http://host/\x01";
            default: return "file:///etc/passwd";
        }
    }, [](const std::string& u) -> std::string {
        return validate_source(u).is_err() ? std::string() : "accepted";
    });
    pt::for_all("validate_source total", [](Rng& r) { return pt::gen_bytes(r, 40); }, [](const std::string& u) -> std::string {
        const auto v = validate_source(u);
        if (v.is_ok()) {
            for (unsigned char c : u) if (std::isspace(c) || c < 0x20 || c == 0x7F) return "accepted control/space";
        }
        return {};
    });
    PT_CHECK(validate_source("magnet:?xt=urn:btih:abc").is_ok());
    PT_CHECK(validate_source("https://user:pass@example.com/a").is_err());
}

// REGRESSION (was a COUNTEREXAMPLE): validate_source accepted "http://:80/" and "http://h:70000/"
// although parse_url rejects them, so the add succeeded and the download failed later; and it
// rejected "http://host?next=a@b" because the authority was cut at '/' only (not at '?' or '#').
void test_validate_source_agrees_with_parse_url() {
    for (const char* u : {"http://:80/", "http://h:70000/", "http://h:/x", "http://[::1/"}) {
        PT_CHECK_MSG(validate_source(u).is_err() || parse_url(u).has_value(), "validate_source ok but parse_url fails: " << u);
    }
    PT_CHECK_MSG(validate_source("http://example.com?next=a@b.c").is_ok(), "valid URL with '@' in the query was rejected");
    PT_CHECK(validate_source("http://example.com#a@b").is_ok());
    PT_CHECK(validate_source("http://u@example.com/").is_err());
    pt::for_all("http(s) accepted => parse_url ok", [](Rng& r) {
        return std::string(r.coin() ? "http://" : "https://") + pt::mutate(r, "h.example:8080/p?q=a@b#f", 3);
    }, [](const std::string& u) -> std::string {
        return (validate_source(u).is_err() || parse_url(u).has_value()) ? std::string() : "validate_source ok but parse_url fails";
    }, 2.0);
}

// is_valid_utf8 / utf8_sequence_length / to_valid_utf8 / path_from_utf8 against the test-side
// oracles valid_utf8 and repair_utf8. RANDOM(400*2) + the boundary cases of RFC 3629.
void test_utf8_helpers() {
    pt::for_all("utf8 helpers == oracle", [](Rng& r) { return r.coin() ? pt::gen_invalid_utf8(r, 12) : pt::gen_utf8(r, 12, true); },
                [](const std::string& s) -> std::string {
                    if (is_valid_utf8(s) != valid_utf8(s)) return "is_valid_utf8 disagrees";
                    if (to_valid_utf8(s) != repair_utf8(s)) return "to_valid_utf8 disagrees";
                    if (!valid_utf8(to_valid_utf8(s))) return "repair is not valid";
                    if (valid_utf8(s) && to_valid_utf8(s) != s) return "valid text changed";
                    try {
                        const auto p = path_from_utf8(s);
                        if (valid_utf8(s) && p.u8string() != std::u8string(s.begin(), s.end())) return "path text changed";
                    } catch (const std::exception&) {
                        return "path_from_utf8 threw";
                    }
                    return {};
                }, 2.0);
    for (const char* bad : {"\xC0\x80", "\xC1\xBF", "\xE0\x9F\xBF", "\xED\xA0\x80", "\xED\xBF\xBF", "\xF0\x8F\xBF\xBF", "\xF4\x90\x80\x80",
                            "\xF5\x80\x80\x80", "\xFF", "\x80", "\xE2\x82"}) {
        PT_CHECK_MSG(!is_valid_utf8(bad) && utf8_sequence_length(bad, 0) == 0, pt::escape(bad));
    }
    for (const char* good : {"\x7F", "\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF"}) {
        PT_CHECK_MSG(is_valid_utf8(good) && utf8_sequence_length(good, 0) == std::strlen(good), pt::escape(good));
    }
}

// unique_name: every candidate is at most kMaxFileNameBytes, valid UTF-8, its own sanitize image
// (Task::display_name() sanitises again and must name the file that was checked), and free.
void test_unique_name_bounded(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const fs::path dir = root / "unique";
    fs::create_directories(dir);
    pt::for_all("unique_name bounded and free", [](Rng& r) { return gen_any_name(r); }, [&](const std::string& in) -> std::string {
        const std::string clean = sanitize_filename(in);
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        // A file that cannot be created (a long name in a deep temp directory exceeds
        // MAX_PATH) ends the uniqueness part of the case; the name checks still ran.
        auto create = [&](const std::string& name) {
            { std::ofstream(dir / name) << "x"; }
            return fs::exists(dir / name, ec);
        };
        if (!create(clean)) return {};
        std::string prev;
        for (int i = 0; i < 3; ++i) {
            const std::string u = unique_name(dir, in);
            if (u.size() > kMaxFileNameBytes) return "too long: " + std::to_string(u.size());
            if (!valid_utf8(u)) return "not valid UTF-8";
            if (sanitize_filename(u) != u) return "not a sanitize fixed point: " + pt::escape(u.substr(0, 40));
            if (fs::exists(dir / u)) return "name is taken";
            if (u == prev) return "same name twice";
            prev = u;
            if (!create(u)) return {};
        }
        return {};
    }, 0.5);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// ============================================================================ json ===

// The value dump() actually encodes: every string and key with its ill-formed UTF-8 bytes
// replaced by U+FFFD (json.hpp documents this). Keys that collide after the repair keep the
// last value in map order, as the parser's insert_or_assign does.
Value canon_json(const Value& v) {
    if (const auto s = v.as_string()) return Value(repair_utf8(*s));
    if (const auto* a = v.as_array()) {
        json::Array out;
        for (const auto& x : *a) out.push_back(canon_json(x));
        return Value(std::move(out));
    }
    if (const auto* o = v.as_object()) {
        json::Object out;
        for (const auto& [k, x] : *o) out[repair_utf8(k)] = canon_json(x);
        return Value(std::move(out));
    }
    return v;
}

bool all_strings_valid(const Value& v) {
    if (const auto s = v.as_string()) return valid_utf8(*s);
    if (const auto* a = v.as_array()) {
        for (const auto& x : *a) if (!all_strings_valid(x)) return false;
    }
    if (const auto* o = v.as_object()) {
        for (const auto& [k, x] : *o) if (!valid_utf8(k) || !all_strings_valid(x)) return false;
    }
    return true;
}

// RANDOM(400*3): parse(dump(v)) == canon(v) for every value. PROVED structurally: dump_impl
// emits each container with explicit delimiters, escape_string escapes '"', '\\' and < 0x20,
// copies well-formed UTF-8 and writes U+FFFD for any other byte, and the parser's string loop
// copies unescaped (necessarily valid) bytes verbatim. So valid UTF-8 strings round trip byte
// for byte (canon(v) == v), and a string with invalid UTF-8 comes back repaired.
// The expectation used to be parse(dump(v)) == v for invalid UTF-8 too; that is no longer
// wanted: dump() then wrote text that is not JSON (RFC 8259 8.1), which strict readers such as
// the browser extension reject.
void test_json_roundtrip() {
    auto gen = [](Rng& r) { return JsonCase{gen_json(r, 4, false)}; };
    pt::for_all("parse(dump_compact(v)) == canon(v)", gen, [](const JsonCase& c) -> std::string {
        const auto p = json::parse(json::dump_compact(c.v));
        if (!p) return "parse failed: " + p.error;
        if (all_strings_valid(c.v) && !jeq(*p.value, c.v)) return "valid UTF-8 value changed";
        return jeq(*p.value, canon_json(c.v)) ? std::string() : "value changed: " + json::dump_compact(*p.value);
    }, 3.0);
    pt::for_all("parse(dump_pretty(v)) == canon(v)", gen, [](const JsonCase& c) -> std::string {
        const auto p = json::parse(json::dump_pretty(c.v, 1 + static_cast<int>(c.v.data.index() % 4)));
        if (!p) return "parse failed: " + p.error;
        return jeq(*p.value, canon_json(c.v)) ? std::string() : "value changed";
    }, 2.0);
    pt::for_all("dump idempotent through parse", gen, [](const JsonCase& c) -> std::string {
        // dump(v) == dump(canon(v)) and canon is a fixed point, so one cycle is the identity.
        const std::string d1 = json::dump_compact(c.v);
        const auto p = json::parse(d1);
        if (!p) return "dump not parseable";
        const std::string d2 = json::dump_compact(*p.value);
        if (d2 != json::dump_compact(canon_json(c.v))) return "dump(parse(dump(v))) != dump(canon(v))";
        if (all_strings_valid(c.v) && d2 != d1) return "dump(parse(dump(v))) != dump(v)";
        return {};
    });
    // Original examples.
    const auto p = json::parse(R"({"a":1,"b":[true,null,"hi\u0020there"]})");
    PT_CHECK(p && p.value->get("a")->as_u64() == 1);
}

// Numbers: every uint64 / int64 round-trips as an integer, exactly (json.cpp:186-198 uses
// std::from_chars into the exact type).
void test_json_integers() {
    pt::for_all("u64", [](Rng& r) { return pt::gen_u64(r); }, [](const std::uint64_t& n) -> std::string {
        const auto p = json::parse(std::to_string(n));
        return (p && p.value->as_u64() == n) ? std::string() : "u64 mismatch";
    });
    pt::for_all("i64", [](Rng& r) { return pt::gen_i64(r); }, [](const std::int64_t& n) -> std::string {
        const auto p = json::parse(std::to_string(n));
        if (!p) return "parse failed";
        return jeq(*p.value, Value(n)) ? std::string() : "i64 mismatch";
    });
    PT_CHECK(json::parse("-9223372036854775808").value->as_i64() == std::numeric_limits<std::int64_t>::min());
    PT_CHECK(!json::parse("18446744073709551616"));
    PT_CHECK(!json::parse("-9223372036854775809"));
    PT_CHECK(!json::parse("-"));
}

// REGRESSION (was a COUNTEREXAMPLE): dump used setprecision(15), but a double needs 17 significant
// digits to round-trip, so 0.1 + 0.2 was written as 0.3. Some denormals also dumped to text that
// std::stod rejected with out_of_range, so the output could not be parsed back. dump now writes
// the shortest round-trip form (std::to_chars), with ".0" when that form looks like an integer
// (an integral double above 2^64 would otherwise not parse at all, and -0 would come back as 0).
void test_json_double_round_trip() {
    const double d = 0.1 + 0.2;
    const auto p = json::parse(json::dump_compact(Value(d)));
    PT_CHECK_MSG(p && p.value->as_f64() == d, "0.1+0.2 dumped as " << json::dump_compact(Value(d)));
    PT_CHECK(json::dump_compact(Value(0.5)) == "0.5");
    PT_CHECK(json::dump_compact(Value(3.0)) == "3.0");
    PT_CHECK(json::dump_compact(Value(-0.0)) == "-0.0");
    PT_CHECK(json::dump_compact(Value(1e300)) == "1e+300");
    PT_CHECK(json::dump_compact(Value(std::numeric_limits<double>::infinity())) == "null");
    // Every number an older version wrote (std::ostream, precision 15) still parses.
    for (const char* old : {"0.3", "1e+20", "1.5e-07", "-0", "3", "123456789012345", "4.94065645841247e-324"}) {
        PT_CHECK_MSG(json::parse(old).value.has_value(), "old output rejected: " << old);
    }
    pt::for_all("finite double round trip", [](Rng& r) { return JsonCase{gen_json(r, 0, true)}; }, [](const JsonCase& c) -> std::string {
        const auto* d = std::get_if<double>(&c.v.data);
        if (!d) return {};
        const auto p = json::parse(json::dump_compact(c.v));
        if (!p) return "dumped text does not parse: " + json::dump_compact(c.v);
        const auto back = p.value->as_f64();
        return (back && std::memcmp(&*back, d, sizeof *d) == 0) ? std::string() : "changed to " + json::dump_compact(*p.value);
    }, 2.0);
}

// The parser never crashes or hangs: arbitrary bytes, mutated documents, every prefix.
// RANDOM(400*2) + EXHAUSTIVE over all strict prefixes of the sampled container documents.
void test_json_total() {
    pt::for_all("parse arbitrary bytes", [](Rng& r) { return pt::gen_bytes(r, 80); }, [](const std::string& s) -> std::string {
        (void)json::parse(s);
        return {};
    }, 2.0);
    pt::for_all("parse mutated documents", [](Rng& r) { return pt::mutate(r, json::dump_compact(gen_json(r, 3, false)), 4); },
                [](const std::string& s) -> std::string {
                    const auto p = json::parse(s);
                    if (p) {
                        // anything accepted must survive a dump/parse cycle
                        const auto q = json::parse(json::dump_compact(*p.value));
                        if (!q) return "accepted value cannot be re-serialised and parsed";
                    }
                    return {};
                }, 2.0);
    pt::for_all("strict prefixes of containers fail", [](Rng& r) {
        Value v = r.coin() ? Value(json::Array{gen_json(r, 2, false), gen_json(r, 2, false)})
                           : Value(json::Object{{"k", gen_json(r, 2, false)}, {"j", gen_json(r, 2, false)}});
        return JsonCase{std::move(v)};
    }, [](const JsonCase& c) -> std::string {
        const std::string doc = json::dump_compact(c.v);
        for (std::size_t n = 0; n < doc.size(); ++n) {
            if (json::parse(std::string_view(doc).substr(0, n))) return "accepted a truncation of length " + std::to_string(n);
        }
        return {};
    }, 0.5);
}

void test_json_depth() {
    // The depth guard rejects before recursion can blow the stack (json.cpp:47). Nesting of
    // N arrays is accepted iff N <= max_depth + 1 (the innermost empty array never recurses).
    for (std::size_t n : {1U, 10U, 63U, 64U, 65U, 66U, 100U, 5000U, 200000U, 2000000U}) {
        std::string doc(n, '[');
        doc += std::string(n, ']');
        const auto p = json::parse(doc);
        const bool want = n <= 65;
        PT_CHECK_MSG(static_cast<bool>(p) == want, "nesting " << n << (want ? " should parse" : " should be rejected"));
        const auto unterminated = json::parse(std::string(n, '['));
        PT_CHECK_MSG(!unterminated, "unterminated nesting " << n);
        const auto objs = json::parse([&] { std::string s; for (std::size_t i = 0; i < n; ++i) s += "{\"a\":"; return s; }());
        PT_CHECK(!objs);
    }
    pt::for_all("custom max_depth", [](Rng& r) { return std::make_pair(r.in(0, 20), r.in(1, 40)); },
                [](const std::pair<std::uint64_t, std::uint64_t>& p) -> std::string {
                    std::string doc(p.second, '[');
                    doc += std::string(p.second, ']');
                    const bool accepted = static_cast<bool>(json::parse(doc, static_cast<std::size_t>(p.first)));
                    return accepted == (p.second <= p.first + 1) ? std::string() : "depth rule violated";
                });
}

void test_json_strings() {
    // Bad escapes, raw control characters and short \u escapes are rejected (json.cpp:117-156).
    pt::for_all("bad escape rejected", [](Rng& r) { return static_cast<char>(r.below(256)); }, [](const char& c) -> std::string {
        if (std::strchr("\"\\/bfnrtu", c) && c != 0) return {};
        const std::string doc = std::string("\"\\") + c + "\"";
        return json::parse(doc) ? "accepted bad escape" : std::string();
    });
    for (int c = 0; c < 0x20; ++c) {
        PT_CHECK_MSG(!json::parse(std::string("\"a") + static_cast<char>(c) + "b\""), "raw control " << c << " accepted");
    }
    for (const char* s : {"\"\\u\"", "\"\\u1\"", "\"\\u12\"", "\"\\u123\"", "\"\\u12g4\"", "\"\\ud800\\u0041\"", "\"\\ud800\\"}) {
        PT_CHECK_MSG(!json::parse(s) || std::strcmp(s, "\"\\ud800\\u0041\"") == 0, "malformed escape accepted: " << s);
    }
    // \uXXXX for non-surrogates decodes to the matching UTF-8; surrogate pairs combine.
    pt::for_all("\\u escapes", [](Rng& r) { return static_cast<std::uint32_t>(r.in(1, 0x10FFFF)); }, [](const std::uint32_t& cp) -> std::string {
        if (cp >= 0xD800 && cp <= 0xDFFF) return {};
        std::string esc = "\"";
        char buf[16];
        if (cp >= 0x10000) {
            const std::uint32_t v = cp - 0x10000;
            std::snprintf(buf, sizeof buf, "\\u%04x\\u%04X", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF));
        } else {
            std::snprintf(buf, sizeof buf, "\\u%04x", cp);
        }
        esc += buf;
        esc += "\"";
        std::string want;
        pt::append_utf8(want, cp);
        const auto p = json::parse(esc);
        return (p && p.value->as_string() == want) ? std::string() : "wrong decode of " + esc;
    });
}

// REGRESSION (was a COUNTEREXAMPLE): a high surrogate with no following \u escape, and any lone
// low surrogate, were passed to append_utf8 as code points U+D800..U+DFFF, producing the 3-byte
// CESU form ED A0 80, which is not valid UTF-8. A lone surrogate now decodes to U+FFFD (it is
// valid JSON grammar, so rejecting it would refuse documents other writers produce), and a high
// surrogate followed by an escape that is not a low surrogate leaves that escape to be decoded
// on its own.
void test_json_lone_surrogate() {
    const auto p = json::parse("\"\\ud800\"");
    PT_CHECK_MSG(!p || valid_utf8(*p.value->as_string()), "\\ud800 decoded to invalid UTF-8");
    auto decodes_to = [](const char* doc, std::string_view want) {
        const auto q = json::parse(doc);
        PT_CHECK_MSG(q && q.value->as_string() && *q.value->as_string() == want, doc);
    };
    decodes_to("\"\\ud800\"", "\xEF\xBF\xBD");
    decodes_to("\"\\udc00x\"", "\xEF\xBF\xBDx");
    decodes_to("\"\\ud800\\u0041\"", "\xEF\xBF\xBD" "A");
    decodes_to("\"\\ud800\\ud800\\udc00\"", "\xEF\xBF\xBD\xF0\x90\x80\x80");
    decodes_to("\"\\ud83d\\ude00\"", "\xF0\x9F\x98\x80");
    pt::for_all("valid JSON text -> valid UTF-8 strings", [](Rng& r) {
        std::string s = "\"";
        for (std::size_t i = r.below(6); i > 0; --i) {
            char b[16];
            std::snprintf(b, sizeof b, "\\u%04x", static_cast<unsigned>(r.in(0xD800, 0xDFFF)));
            s += b;
        }
        return s + "\"";
    }, [](const std::string& doc) -> std::string {
        const auto p = json::parse(doc);
        if (!p) return {};
        return valid_utf8(*p.value->as_string()) ? std::string() : "decoded to invalid UTF-8";
    });
}

// REGRESSION (was a COUNTEREXAMPLE): the serialiser copied string bytes >= 0x20 unchanged, so a
// std::string holding invalid UTF-8 (a file name from a server header, say) was emitted as
// invalid JSON text which strict clients (browsers' Response.json(), the Chrome extension)
// reject. Such bytes are now written as U+FFFD, in dump_*() and append_quoted() alike.
void test_json_dump_invalid_utf8() {
    const std::string out = json::dump_compact(Value(std::string("bad\xFF.txt")));
    PT_CHECK_MSG(valid_utf8(out), "dump_compact emitted invalid UTF-8: " << pt::escape(out));
    PT_CHECK(out == "\"bad\xEF\xBF\xBD.txt\"");
    pt::for_all("dump output is valid UTF-8", [](Rng& r) { return pt::gen_invalid_utf8(r, 6); }, [](const std::string& s) -> std::string {
        const std::string d = json::dump_compact(Value(s));
        if (!valid_utf8(d)) return "dump_compact emitted invalid UTF-8";
        std::string q;
        json::append_quoted(q, s);
        if (q != d) return "append_quoted differs from dump_compact";
        const auto p = json::parse(d);
        if (!p || !p.value->as_string() || *p.value->as_string() != repair_utf8(s)) return "does not read back as the repaired string";
        return {};
    });
}

// The parser never returns invalid UTF-8: overlongs, surrogates encoded in UTF-8, code points
// above U+10FFFF, stray continuation bytes and truncated sequences inside a string decode to
// U+FFFD, one per byte, exactly as dump() repairs them. They are not rejected, because older
// versions wrote such bytes unchanged into downloads.json and those queues must still load.
void test_json_repairs_invalid_utf8() {
    for (const char* bad : {"\xFF", "\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\x80", "\xE2\x82", "a\xE2\x82\xAC\xE2"}) {
        const auto p = json::parse("\"" + std::string(bad) + "\"");
        PT_CHECK_MSG(p && p.value->as_string() && *p.value->as_string() == repair_utf8(bad), "wrong repair of " << pt::escape(bad));
    }
    const auto k = json::parse("{\"\xFE\":1}");
    PT_CHECK(k && k.value->get("\xEF\xBF\xBD") != nullptr);
    pt::for_all("parse(string) == repair(string)", [](Rng& r) { return r.coin() ? pt::gen_invalid_utf8(r, 8) : pt::gen_utf8(r, 8, true); },
                [](const std::string& s) -> std::string {
                    std::string doc = "\"";
                    std::string want;
                    for (char c : s) {
                        if (static_cast<unsigned char>(c) < 0x20) continue;
                        if (c == '"' || c == '\\') doc += '\\';
                        doc += c;
                        want += c;
                    }
                    doc += '"';
                    const auto p = json::parse(doc);
                    if (!p || !p.value->as_string()) return "rejected";
                    if (!valid_utf8(*p.value->as_string())) return "returned invalid UTF-8";
                    return *p.value->as_string() == repair_utf8(want) ? std::string() : "repair differs from the model";
                });
}

// REGRESSION (was a COUNTEREXAMPLE): the number token was scanned permissively and handed to
// std::stod / from_chars, which accepted "01", "1.", "-.5" and "1e" (stod stopped at the 'e' and
// the rest of the token was ignored), none of which are JSON. The scanner now follows the
// RFC 8259 grammar exactly.
void test_json_strict_numbers() {
    for (const char* bad : {"01", "1.", "-.5", "1e", "1e+", "00", "-01", "1.e3"}) {
        PT_CHECK_MSG(!json::parse(bad), "accepted non-JSON number " << bad);
    }
    for (const char* good : {"0", "-0", "1", "1.5", "1e5", "1E-5", "0.5e+3", "-12.25"}) {
        PT_CHECK_MSG(json::parse(good).value.has_value(), "rejected JSON number " << good);
    }
    pt::for_all("number grammar", [](Rng& r) { return pt::gen_from(r, "0123456789.eE+-", 8); }, [](const std::string& tok) -> std::string {
        // RFC 8259: -? (0 | [1-9][0-9]*) (. [0-9]+)? ([eE] [+-]? [0-9]+)?
        std::size_t i = 0;
        bool valid = true;
        if (i < tok.size() && tok[i] == '-') ++i;
        if (i < tok.size() && tok[i] == '0') ++i;
        else if (i < tok.size() && tok[i] >= '1' && tok[i] <= '9') { while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i]))) ++i; }
        else valid = false;
        if (valid && i < tok.size() && tok[i] == '.') {
            ++i;
            const std::size_t s = i;
            while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i]))) ++i;
            if (i == s) valid = false;
        }
        if (valid && i < tok.size() && (tok[i] == 'e' || tok[i] == 'E')) {
            ++i;
            if (i < tok.size() && (tok[i] == '+' || tok[i] == '-')) ++i;
            const std::size_t s = i;
            while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i]))) ++i;
            if (i == s) valid = false;
        }
        if (i != tok.size()) valid = false;
        const bool parsed = json::parse(tok).value.has_value();
        // Overflowing integers/exponents may be rejected even when the grammar is valid.
        if (valid && !parsed) return {};
        return (valid == parsed) ? std::string() : "grammar says " + std::string(valid ? "valid" : "invalid") + ", parser disagrees";
    }, 2.0);
}

// REGRESSION (was a COUNTEREXAMPLE): the numeric accessors cast without range checks.
// as_u64() on a double >= 2^64 (e.g. parse("1e30")) was an out-of-range float-to-integer
// conversion (undefined behaviour); as_i64() on a uint64 > INT64_MAX wrapped to a negative number.
// Both were reachable from file content (task_from_json reads "total", "added", ...). Out of
// range now gives nullopt.
void test_json_accessors_range_checked() {
    const auto big = json::parse("1e30");
    PT_CHECK(big.value.has_value());
    const auto u = big.value->as_u64();
    PT_CHECK_MSG(!u || *u == kU64Max, "as_u64(1e30) = " << (u ? *u : 0) << " (garbage instead of nullopt/saturation)");
    const auto w = Value(std::uint64_t{1} << 63).as_i64();
    PT_CHECK_MSG(!w || *w >= 0, "as_i64(2^63) = " << (w ? *w : 0));
    PT_CHECK(!Value(1e30).as_u64() && !Value(-1e30).as_i64() && !Value(18446744073709551616.0).as_u64());
    PT_CHECK(!Value(std::nan("")).as_u64() && !Value(std::nan("")).as_i64());
    PT_CHECK(Value(-9223372036854775808.0).as_i64() == std::numeric_limits<std::int64_t>::min());
    PT_CHECK(!Value(9223372036854775808.0).as_i64());
    PT_CHECK(Value(42.9).as_u64() == 42U && Value(-1.5).as_i64() == -1);
    PT_CHECK(Value(std::uint64_t{1} << 63).as_u64() == (std::uint64_t{1} << 63));
    pt::for_all("as_i64 sign", [](Rng& r) { return pt::gen_u64(r); }, [](const std::uint64_t& n) -> std::string {
        const auto i = Value(n).as_i64();
        if (n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) && i && *i < 0) return "wrapped to negative";
        return {};
    });
}

// ========================================================================= checksum ===

std::string hash_chunked(std::string_view data, HashAlgo algo, const std::vector<std::size_t>& cuts) {
    auto feed = [&](auto& h) {
        std::size_t pos = 0;
        for (std::size_t c : cuts) {
            h.update(bytes_of(data.substr(pos, c)));
            pos = std::min(data.size(), pos + c);
        }
        h.update(bytes_of(data.substr(pos)));
        return to_hex_lower(h.finalize());
    };
    switch (algo) {
        case HashAlgo::Md5: { Md5Hasher h; return feed(h); }
        case HashAlgo::Sha1: { Sha1Hasher h; return feed(h); }
        case HashAlgo::Sha256: { Sha256Hasher h; return feed(h); }
        case HashAlgo::Sha512: { Sha512Hasher h; return feed(h); }
        case HashAlgo::Blake2b: { Blake2b512Hasher h; return feed(h); }
    }
    return {};
}

constexpr std::array<HashAlgo, 5> kAlgos{HashAlgo::Md5, HashAlgo::Sha1, HashAlgo::Sha256, HashAlgo::Sha512, HashAlgo::Blake2b};

// Published vectors (RFC 1321, FIPS 180-4, RFC 7693 / reference implementations), cross-checked
// with Python's hashlib. EXHAUSTIVE over the listed messages.
void test_hash_vectors() {
    struct V { HashAlgo a; std::string msg; const char* hex; };
    const std::vector<V> v{
        {HashAlgo::Md5, "", "d41d8cd98f00b204e9800998ecf8427e"},
        {HashAlgo::Md5, "abc", "900150983cd24fb0d6963f7d28e17f72"},
        {HashAlgo::Md5, std::string(1000000, 'a'), "7707d6ae4e027c70eea2a935c2296f21"},
        {HashAlgo::Sha1, "", "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
        {HashAlgo::Sha1, "abc", "a9993e364706816aba3e25717850c26c9cd0d89d"},
        {HashAlgo::Sha1, std::string(1000000, 'a'), "34aa973cd4c4daa4f61eeb2bdbad27316534016f"},
        {HashAlgo::Sha256, "", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {HashAlgo::Sha256, "abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {HashAlgo::Sha256, std::string(1000000, 'a'), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"},
        {HashAlgo::Sha512, "", "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"},
        {HashAlgo::Sha512, "abc", "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"},
        {HashAlgo::Sha512, std::string(1000000, 'a'), "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b"},
        {HashAlgo::Blake2b, "", "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce"},
        {HashAlgo::Blake2b, "abc", "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"},
        {HashAlgo::Blake2b, std::string(1000000, 'a'), "98fb3efb7206fd19ebf69b6f312cf7b64e3b94dbe1a17107913975a793f177e1d077609d7fba363cbba00d05f7aa4e4fa8715d6428104c0a75643b0ff3fd3eaf"},
    };
    for (const auto& t : v) {
        PT_CHECK_MSG(hash_bytes(bytes_of(t.msg), t.a) == t.hex, algo_name(t.a) << " vector of length " << t.msg.size());
    }
    // A digest-of-digests over all message lengths 0..300 (every padding / block-boundary case,
    // including 55/56/63/64/111/112/127/128) against Python hashlib: EXHAUSTIVE for lengths <= 300.
    const std::map<HashAlgo, std::string> kAll{
        {HashAlgo::Md5, "cb441f7270246a6108bd418c9a9c94d1"},
        {HashAlgo::Sha1, "c44708630cb6a370222a6d8a841c64643e74e6b7"},
        {HashAlgo::Sha256, "9ab015b3431ba48c0f99e81c5bb7d903f6bfea343d7d7b190120d07cc51e653b"},
        {HashAlgo::Sha512, "d9e6ab72cc6d282b4abb690efb709ca87e9c910998ad8ed92fc741f3e2e755e32c7e6b38c2b99407f51b9466a7d024b021a8638e1be3b978aefad997256cf0f6"},
        {HashAlgo::Blake2b, "a8a9ca587a69f351e986aaf969c25274ad86ace670952379e324ff65a4f5e048ec397c9e3e7af34fb90dc05204906115bdadf5705b7566f6a38ece9c83560d3f"},
    };
    for (const auto algo : kAlgos) {
        std::string all;
        for (std::size_t len = 0; len <= 300; ++len) {
            std::string m(len, '\0');
            for (std::size_t i = 0; i < len; ++i) m[i] = static_cast<char>((i * 7 + 3) & 0xFF);
            all += hash_bytes(bytes_of(m), algo);
        }
        PT_CHECK_MSG(hash_bytes(bytes_of(all), algo) == kAll.at(algo), algo_name(algo) << " digest-of-digests over lengths 0..300");
    }
}

// Incremental == one-shot for every chunking (including empty chunks, 1-byte chunks and cuts
// at block boundaries). RANDOM(400*5). PROVED structurally for the buffering logic.
void test_hash_chunking() {
    struct Case {
        std::string data;
        std::vector<std::size_t> cuts;
        [[nodiscard]] std::string describe() const { return "len=" + std::to_string(data.size()) + " cuts=" + pt::describe(cuts); }
    };
    pt::for_all("chunked == one-shot", [](Rng& r) {
        Case c;
        static const std::size_t kLens[] = {0, 1, 55, 56, 57, 63, 64, 65, 111, 112, 113, 119, 120, 127, 128, 129, 191, 192, 255, 256, 257};
        c.data = pt::gen_bytes(r, r.coin() ? 700 : 40);
        if (r.chance(1, 2)) c.data.resize(kLens[r.below(std::size(kLens))], static_cast<char>(r.below(256)));
        for (std::size_t n = r.below(12); n > 0; --n) c.cuts.push_back(static_cast<std::size_t>(r.chance(1, 4) ? 0 : (r.chance(1, 2) ? r.in(1, 3) : r.in(1, 150))));
        return c;
    }, [](const Case& c) -> std::string {
        for (const auto algo : kAlgos) {
            const std::string want = hash_bytes(bytes_of(c.data), algo);
            if (hash_chunked(c.data, algo, c.cuts) != want) return std::string("mismatch for ") + std::string(algo_name(algo));
            if (hash_chunked(c.data, algo, std::vector<std::size_t>(c.data.size(), 1)) != want) return std::string("byte-wise mismatch for ") + std::string(algo_name(algo));
            if (want.size() != algo_hex_len(algo)) return "digest length != algo_hex_len";
        }
        return {};
    }, 1.0);
}

void test_hash_file(const std::filesystem::path& tmp) {
    namespace fs = std::filesystem;
    const fs::path f = tmp / "hash.bin";
    pt::for_all("hash_file == hash_bytes", [](Rng& r) {
        static const std::size_t kSizes[] = {0, 1, 1048575, 1048576, 1048577, 2097152};
        std::string s = pt::gen_bytes(r, 5000);
        if (r.chance(1, 8)) {
            const std::size_t n = kSizes[r.below(std::size(kSizes))];
            s.assign(n, static_cast<char>(r.below(256)));
        }
        return s;
    }, [&](const std::string& data) -> std::string {
        { std::ofstream(f, std::ios::binary | std::ios::trunc).write(data.data(), static_cast<std::streamsize>(data.size())); }
        const HashAlgo algo = kAlgos[data.size() % kAlgos.size()];
        std::atomic<std::uint64_t> progress{0};
        const auto h = hash_file(f, algo, &progress);
        if (!h) return "hash_file failed: " + h.error();
        if (h.value() != hash_bytes(bytes_of(data), algo)) return "digest mismatch";
        if (!data.empty() && progress.load() != data.size()) return "progress != size";
        // verify_file_checksum accepts expected hex in any case, and rejects a one-nibble change.
        std::string upper = h.value();
        for (auto& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!verify_file_checksum(f, Checksum{algo, upper, "t"})) return "uppercase expected rejected";
        std::string bad = h.value();
        bad[0] = bad[0] == '0' ? '1' : '0';
        if (verify_file_checksum(f, Checksum{algo, bad, "t"})) return "wrong checksum accepted";
        return {};
    }, 0.1);
    PT_CHECK(!hash_file(tmp / "missing", HashAlgo::Md5));
}

std::string b64_encode(std::string_view in, bool url, bool pad) {
    const char* tbl = url ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
                          : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const std::uint32_t v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) | static_cast<unsigned char>(in[i + 2]);
        for (int s = 18; s >= 0; s -= 6) out.push_back(tbl[(v >> s) & 63]);
    }
    if (in.size() - i == 1) {
        const std::uint32_t v = static_cast<unsigned char>(in[i]) << 16;
        out.push_back(tbl[(v >> 18) & 63]);
        out.push_back(tbl[(v >> 12) & 63]);
        if (pad) out += "==";
    } else if (in.size() - i == 2) {
        const std::uint32_t v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8);
        out.push_back(tbl[(v >> 18) & 63]);
        out.push_back(tbl[(v >> 12) & 63]);
        out.push_back(tbl[(v >> 6) & 63]);
        if (pad) out += "=";
    }
    return out;
}

void test_checksum_parsers() {
    pt::for_all("base64 round trip", [](Rng& r) { return pt::gen_bytes(r, 70); }, [](const std::string& data) -> std::string {
        for (const bool url : {false, true}) {
            for (const bool pad : {false, true}) {
                const auto d = base64_decode(b64_encode(data, url, pad));
                if (!d || std::string(d->begin(), d->end()) != data) return "mismatch";
            }
        }
        return {};
    });
    pt::for_all("base64 rejects bad chars", [](Rng& r) { return b64_encode(pt::gen_bytes(r, 20), false, true) + "!"; },
                [](const std::string& s) -> std::string { return base64_decode(s) ? "accepted '!'" : std::string(); });
    pt::for_all("Checksum::guess accepts valid hex", [](Rng& r) {
        const std::size_t kLens[] = {32, 40, 64, 128};
        std::string h = pt::gen_hex(r, kLens[r.below(4)]);
        if (r.coin()) for (auto& c : h) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return h;
    }, [](const std::string& hex) -> std::string {
        const std::string pad = "  " + hex + "\t\n";
        const auto g = Checksum::guess(pad);
        if (!g) return "rejected valid hex";
        if (g->expected != to_lower_ascii(hex)) return "not lower-cased";
        if (algo_hex_len(g->algo) != hex.size()) return "wrong algorithm for length";
        for (const auto algo : kAlgos) {
            const std::string name = std::string(algo_name(algo)) + ":";
            const auto e = Checksum::guess(name + hex);
            if ((algo_hex_len(algo) == hex.size()) != e.has_value()) return "explicit algo/length check wrong for " + name;
        }
        return {};
    });
    pt::for_all("Checksum::guess rejects junk", [](Rng& r) {
        std::string h = pt::gen_hex(r, 64);
        switch (r.below(4)) {
            case 0: h[r.below(64)] = 'g'; break;
            case 1: h.pop_back(); break;
            case 2: h += "0"; break;
            default: h = "nosuchalgo:" + h; break;
        }
        return h;
    }, [](const std::string& s) -> std::string { return Checksum::guess(s) ? "accepted " + s : std::string(); });
    // algo helpers: EXHAUSTIVE over the 5 enum values.
    for (const auto a : kAlgos) {
        PT_CHECK(parse_algo(algo_name(a)) == a);
        PT_CHECK(algo_hex_len(a) == hash_bytes({}, a).size());
    }
    // Content-MD5 / Digest / x-goog-hash / ETag.
    pt::for_all("header checksums", [](Rng& r) { return pt::gen_bytes(r, 64); }, [](const std::string& data) -> std::string {
        const std::string md5_raw = [&] { Md5Hasher h; h.update(bytes_of(data)); const auto d = h.finalize(); return std::string(d.begin(), d.end()); }();
        const std::string sha_raw = [&] { Sha256Hasher h; h.update(bytes_of(data)); const auto d = h.finalize(); return std::string(d.begin(), d.end()); }();
        const std::string md5_hex = hash_bytes(bytes_of(data), HashAlgo::Md5);
        const std::string sha_hex = hash_bytes(bytes_of(data), HashAlgo::Sha256);
        auto cs = checksums_from_headers({{"Content-MD5", b64_encode(md5_raw, false, true)}}, true);
        if (cs.size() != 1 || cs[0].expected != md5_hex || cs[0].algo != HashAlgo::Md5) return "Content-MD5";
        if (!checksums_from_headers({{"Content-MD5", b64_encode(md5_raw, false, true)}}, false).empty()) return "Content-MD5 used for a partial body";
        cs = checksums_from_headers({{"Digest", "sha-256=" + b64_encode(sha_raw, false, true) + ", md5=" + b64_encode(md5_raw, false, true)}}, true);
        if (cs.size() != 2) return "Digest list";
        cs = checksums_from_headers({{"Repr-Digest", "sha-256=:" + b64_encode(sha_raw, false, true) + ":"}}, false);
        if (cs.size() != 1 || cs[0].expected != sha_hex) return "Repr-Digest structured form";
        cs = checksums_from_headers({{"x-goog-hash", "crc32c=AAAAAA==, md5=" + b64_encode(md5_raw, false, true)}}, false);
        if (cs.size() != 1 || cs[0].expected != md5_hex) return "x-goog-hash";
        if (!checksums_from_headers({{"Content-MD5", b64_encode(sha_raw, false, true)}}, true).empty()) return "wrong-length digest accepted";
        const auto e = etag_md5("\"" + md5_hex + "\"");
        if (!e || e->expected != md5_hex) return "etag";
        if (etag_md5("W/\"" + md5_hex + "\"")) return "weak etag accepted";
        if (etag_md5("\"" + md5_hex + "0\"")) return "33-char etag accepted";
        return {};
    });
}

void test_checksum_lists() {
    struct Case {
        std::vector<std::pair<std::string, std::string>> entries;  // name, hex
        std::size_t pick{0};
        int style{0};
        [[nodiscard]] std::string describe() const { return "entries=" + pt::describe(entries.size()) + " pick=" + std::to_string(pick) + " style=" + std::to_string(style); }
    };
    pt::for_all("find_in_checksum_list", [](Rng& r) {
        Case c;
        const std::size_t kLens[] = {32, 40, 64, 128};
        const std::size_t n = 1 + r.below(5);
        std::set<std::string> used;
        for (std::size_t i = 0; i < n; ++i) {
            std::string name = pt::gen_alnum(r, 8) + "x";
            if (r.coin()) name += " " + pt::gen_alnum(r, 4) + "y";
            name += "." + pt::gen_alnum(r, 3) + "z";
            if (!used.insert(name).second) continue;
            c.entries.emplace_back(name, pt::gen_hex(r, kLens[r.below(4)]));
        }
        c.pick = r.below(c.entries.size());
        c.style = static_cast<int>(r.below(4));
        return c;
    }, [](const Case& c) -> std::string {
        std::string text = "# checksums\n\n";
        for (const auto& [name, hex] : c.entries) {
            const std::string algo = hex.size() == 32 ? "MD5" : hex.size() == 40 ? "SHA1" : hex.size() == 64 ? "SHA256" : "SHA512";
            switch (c.style) {
                case 0: text += hex + "  " + name + "\n"; break;
                case 1: text += hex + " *" + name + "\r\n"; break;
                case 2: text += algo + " (" + name + ") = " + hex + "\n"; break;
                case 3: text += hex + "  ./sub/" + name + "\n"; break;
                default: text += hex + "  ./sub/" + name + "\n"; break;
            }
        }
        const auto& [name, hex] = c.entries[c.pick];
        const auto found = find_in_checksum_list(text, name, std::nullopt, false);
        if (!found) return "entry not found for " + name;
        if (found->expected != hex) return "wrong hash for " + name;
        if (algo_hex_len(found->algo) != hex.size()) return "wrong algorithm";
        if (find_in_checksum_list(text, "does-not-exist.bin", std::nullopt, false)) return "found a missing name";
        return {};
    });
    pt::for_all("find_in_checksum_list total", [](Rng& r) { return pt::mutate(r, "abc123  file.iso\nSHA256 (x) = 00\n", 6) + pt::gen_text(r, 20); },
                [](const std::string& s) -> std::string {
                    (void)find_in_checksum_list(s, "file.iso", std::nullopt, false);
                    (void)find_in_checksum_list(s, "file.iso", HashAlgo::Sha256, true);
                    return {};
                });
}


// ========================================================================== limiter ===

using Clock = std::chrono::steady_clock;

// Token-bucket bound. INVARIANT: after any sequence of reserve() calls, the bytes admitted by
// time T satisfy  B <= rate * T + burst + rate * wait  (debt is paid back by waiting), with
// burst = max(rate/8, 16384) (limiter.cpp:36-39). PROVED: tokens_ is capped at `burst` on
// every refill and only ever decreased by `bytes`; the returned wait is exactly -tokens_/rate.
// RANDOM(400) with the real clock: the left-hand side uses the time measured AFTER each call,
// which can only make the inequality weaker.
void test_limiter_bound() {
    struct Case {
        std::uint64_t rate;
        std::vector<std::uint64_t> sizes;
        [[nodiscard]] std::string describe() const { return "rate=" + std::to_string(rate) + " sizes=" + pt::describe(sizes); }
    };
    pt::for_all("limiter bound", [](Rng& r) {
        Case c;
        const std::uint64_t kRates[] = {1, 100, 1000, 65536, 1ULL << 20, 1ULL << 30, 1ULL << 40};
        c.rate = r.chance(1, 3) ? r.in(1, 1ULL << 34) : kRates[r.below(std::size(kRates))];
        for (std::size_t n = 1 + r.below(30); n > 0; --n) {
            c.sizes.push_back(r.chance(1, 8) ? 0 : (r.chance(1, 2) ? r.in(1, 4096) : r.in(1, std::min<std::uint64_t>(c.rate * 2, 1ULL << 24))));
        }
        return c;
    }, [](const Case& c) -> std::string {
        const auto t0 = Clock::now();
        RateLimiter lim(c.rate);
        long double total = 0;
        const long double burst = std::max<long double>(static_cast<long double>(c.rate) / 8.0L, 16384.0L);
        for (const auto bytes : c.sizes) {
            const auto w = lim.reserve(bytes);
            const auto t = Clock::now();
            if (w < RateLimiter::Duration::zero()) return "negative wait";
            if (bytes == 0) {
                if (w != RateLimiter::Duration::zero()) return "zero bytes waited";
                continue;  // reserve(0) is a no-op by design (limiter.cpp:27)
            }
            total += static_cast<long double>(bytes);
            const long double wait = std::chrono::duration<long double>(w).count();
            const long double elapsed = std::chrono::duration<long double>(t - t0).count();
            if (wait + elapsed + 1e-6L < (total - burst) / static_cast<long double>(c.rate)) {
                return "call with " + std::to_string(bytes) + " bytes, rate " + std::to_string(c.rate) + ": admitted " + std::to_string(static_cast<double>(total)) + " bytes too early (wait " + std::to_string(static_cast<double>(wait)) +
                       "s, elapsed " + std::to_string(static_cast<double>(elapsed)) + "s)";
            }
        }
        return {};
    });
    RateLimiter unlimited(0);
    PT_CHECK(unlimited.reserve(kU64Max) == RateLimiter::Duration::zero());
    PT_CHECK(unlimited.acquire(1ULL << 40));
}

void test_limiter_burst_and_set_rate() {
    {
        RateLimiter lim(1'000'000);  // burst = 125000
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto w = lim.reserve(125'000 + 500'000);
        const double sec = std::chrono::duration<double>(w).count();
        PT_CHECK_MSG(sec >= 0.45 && sec <= 0.55, "wait " << sec << "s, expected ~0.5s (idle credit must be capped at the burst)");
    }
    {
        RateLimiter lim(1000);
        const auto big = lim.reserve(10'000'000);
        PT_CHECK(big > std::chrono::seconds(9000));
        lim.set_rate(1'000'000'000);
        const auto after = lim.reserve(1000);
        PT_CHECK_MSG(after < std::chrono::milliseconds(10), "debt survived set_rate");
        lim.set_rate(0);
        PT_CHECK(lim.rate() == 0);
        PT_CHECK(lim.reserve(1ULL << 50) == RateLimiter::Duration::zero());
    }
    {
        RateLimiter lim(2'000'000);
        const auto t0 = Clock::now();
        PT_CHECK(lim.acquire(100'000));
        PT_CHECK(lim.acquire(100'000));
        const double sec = std::chrono::duration<double>(Clock::now() - t0).count();
        PT_CHECK_MSG(sec >= 0.08 && sec < 2.0, "acquire took " << sec << "s");
    }
}

void test_limiter_cancel_and_concurrency() {
    {
        RateLimiter lim(1);
        std::stop_source ss;
        ss.request_stop();
        PT_CHECK(!lim.acquire(1, ss.get_token()));
    }
    {
        RateLimiter lim(1);
        std::stop_source ss;
        std::atomic<int> result{-1};
        std::thread t([&] { result = lim.acquire(1'000'000, ss.get_token()) ? 1 : 0; });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto t0 = Clock::now();
        ss.request_stop();
        t.join();
        PT_CHECK(result == 0);
        PT_CHECK(Clock::now() - t0 < std::chrono::seconds(2));
    }
    {
        RateLimiter fast(0), slow(1);
        std::stop_source ss;
        std::atomic<int> result{-1};
        std::thread t([&] { result = RateLimiter::acquire_dual(fast, slow, 100'000, ss.get_token()) ? 1 : 0; });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        ss.request_stop();
        t.join();
        PT_CHECK(result == 0);
    }
    {
        RateLimiter lim(1'000'000);
        std::atomic<bool> go{true};
        std::atomic<std::uint64_t> done{0};
        std::vector<std::thread> workers;
        for (int i = 0; i < 4; ++i) {
            workers.emplace_back([&] {
                while (go.load()) {
                    if (lim.acquire(100)) done.fetch_add(1);
                }
            });
        }
        Rng r(42);
        const std::uint64_t kRates[] = {0, 1'000'000'000, 50'000'000, 0, 123456789, 20'000'000};
        for (int i = 0; i < 3000; ++i) {
            lim.set_rate(kRates[r.below(std::size(kRates))]);
            if (i % 100 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        lim.set_rate(0);
        const auto t0 = Clock::now();
        while (done.load() < 1000 && Clock::now() - t0 < std::chrono::seconds(5)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        go = false;
        for (auto& t : workers) t.join();
        PT_CHECK_MSG(done.load() >= 1000, "workers made no progress after set_rate(0)");
        PT_CHECK(lim.rate() == 0);
    }
}

// REGRESSION (was a COUNTEREXAMPLE): set_rate() called cv_.notify_all() "to wake sleepers", but
// the wait predicate in sleep_cancellable only checked stop_requested(), so a woken thread went
// straight back to sleep for the remainder of its ORIGINAL wait. Raising or removing a limit
// while a worker was sleeping off a large debt had no effect until that sleep ended.
// Minimal input: rate 100 B/s, acquire(10000) (about 100 s), then set_rate(0) after 100 ms.
// The sleep now ends on a rate change and the bytes are charged again at the new rate; the
// same holds for acquire_dual when either limiter changes (the case the engine uses).
void test_limiter_set_rate_wakes_sleepers() {
    {
        // Raising the limit: 10000 B at 100 B/s (100 s) re-charged at 1 MB/s (10 ms).
        RateLimiter lim(100);
        std::stop_source safety;
        std::atomic<bool> done{false};
        std::thread t([&] {
            (void)lim.acquire(10000, safety.get_token());
            done = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        lim.set_rate(1'000'000);
        const auto t0 = Clock::now();
        while (!done.load() && Clock::now() - t0 < std::chrono::seconds(2)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const bool woke = done.load();
        safety.request_stop();
        t.join();
        PT_CHECK_MSG(woke, "a sleeper was not released by raising the rate within 2 s");
    }
    for (const bool change_global : {false, true}) {
        RateLimiter local(change_global ? 0 : 100), global(change_global ? 100 : 0);
        std::stop_source safety;
        std::atomic<int> result{-1};
        std::thread t([&] { result = RateLimiter::acquire_dual(local, global, 10000, safety.get_token()) ? 1 : 0; });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        (change_global ? global : local).set_rate(0);
        const auto t0 = Clock::now();
        while (result.load() < 0 && Clock::now() - t0 < std::chrono::seconds(2)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const int got = result.load();
        safety.request_stop();
        t.join();
        PT_CHECK_MSG(got == 1, "acquire_dual not released by set_rate(0) on the " << (change_global ? "global" : "local") << " limiter");
    }
    {
        // Lowering the limit is re-evaluated too: the sleeper keeps waiting.
        RateLimiter lim(1'000'000);
        (void)lim.reserve(200'000);  // a debt of about 0.18 s
        std::stop_source ss;
        std::atomic<bool> done{false};
        std::thread t([&] {
            (void)lim.acquire(200'000, ss.get_token());
            done = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        lim.set_rate(1000);  // now 200 s
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const bool finished_early = done.load();
        ss.request_stop();
        t.join();
        PT_CHECK_MSG(!finished_early, "lowering the rate did not lengthen the wait");
    }
    // The original minimal input.
    RateLimiter lim(100);
    std::stop_source safety;
    std::atomic<bool> done{false};
    std::thread t([&] {
        (void)lim.acquire(10000, safety.get_token());
        done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    lim.set_rate(0);
    const auto t0 = Clock::now();
    while (!done.load() && Clock::now() - t0 < std::chrono::seconds(2)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool woke = done.load();
    safety.request_stop();  // release the thread so the test can finish either way
    t.join();
    PT_CHECK_MSG(woke, "a sleeper was not woken by set_rate(0) within 2 s");
}

// REGRESSION (was a COUNTEREXAMPLE on x86): the wait was converted with duration_cast<nanoseconds>(
// duration<double>), which overflows (undefined behaviour; INT64_MIN on x86-64) once
// bytes/rate exceeds 9.2e9 s. reserve(2^63) at 1 byte/s returned a NEGATIVE wait. It now
// saturates at Duration::max(), and a sleeper on such a wait can still be stopped.
void test_limiter_overflow() {
    RateLimiter lim(1);
    const auto w = lim.reserve(1ULL << 63);
    PT_CHECK_MSG(w > RateLimiter::Duration::zero(), "reserve(2^63) at 1 B/s returned " << w.count() << " ns");
    PT_CHECK(w == RateLimiter::Duration::max());
    {
        RateLimiter huge(1);
        std::stop_source ss;
        std::atomic<int> result{-1};
        std::thread t([&] { result = huge.acquire(kU64Max, ss.get_token()) ? 1 : 0; });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        PT_CHECK_MSG(result.load() == -1, "a saturated wait returned at once");
        ss.request_stop();
        t.join();
        PT_CHECK(result.load() == 0);
    }
    pt::for_all("wait never negative", [](Rng& r) { return std::make_pair(r.in(1, 1000), pt::gen_u64(r)); },
                [](const std::pair<std::uint64_t, std::uint64_t>& p) -> std::string {
                    RateLimiter l(p.first);
                    return l.reserve(p.second) >= RateLimiter::Duration::zero() ? std::string() : "negative wait";
                });
}

// ========================================================================= segments ===

static_assert(Seg::make(3, 7).remaining() == 4 && !Seg::make(3, 7).done());
static_assert(Seg{5, 9, 9, false}.done() && Seg{5, 9, 9, false}.remaining() == 0);
static_assert(Seg{0, 10, 5, false}.remaining() == 0, "overshoot never wraps");
static_assert(algo_hex_len(HashAlgo::Md5) == 32 && algo_hex_len(HashAlgo::Sha1) == 40 && algo_hex_len(HashAlgo::Sha256) == 64 &&
              algo_hex_len(HashAlgo::Sha512) == 128 && algo_hex_len(HashAlgo::Blake2b) == 128);

constexpr bool mirror_accepts_matches_spec() {
    const std::optional<std::uint64_t> totals[] = {std::nullopt, 0, 1, 2};
    for (const auto& task_total : totals) {
        for (const bool partial : {false, true}) {
            for (const auto& probe_total : totals) {
                for (const bool range : {false, true}) {
                    ProbeResult p;
                    p.total = probe_total;
                    p.range = range;
                    const bool want = (!task_total || (probe_total && *probe_total == *task_total)) && (!partial || range);
                    if (mirror_accepts(task_total, partial, p) != want) return false;
                }
            }
        }
    }
    return true;
}
static_assert(mirror_accepts_matches_spec());

std::string check_tiling(const std::vector<Seg>& segs, std::uint64_t total) {
    std::vector<Seg> sorted = segs;
    std::sort(sorted.begin(), sorted.end(), [](const Seg& a, const Seg& b) { return a.start < b.start; });
    if (total == 0) return sorted.empty() ? std::string() : "segments for an empty file";
    if (sorted.empty()) return "no segments";
    std::uint64_t cursor = 0;
    for (const auto& s : sorted) {
        if (s.start != cursor) return "gap or overlap at " + std::to_string(cursor) + " (segment starts at " + std::to_string(s.start) + ")";
        if (s.end < s.start) return "inverted segment";
        if (s.pos < s.start || s.pos > s.end) return "pos outside [start,end]";
        cursor = s.end;
    }
    return cursor == total ? std::string() : "segments end at " + std::to_string(cursor) + " not " + std::to_string(total);
}

// plan_segments partitions [0,total). EXHAUSTIVE for total 0..600 x conns 0..40, RANDOM beyond.
void test_plan_segments() {
    for (std::uint64_t total = 0; total <= 600; ++total) {
        for (std::uint32_t conns = 0; conns <= 40; ++conns) {
            const auto segs = plan_segments(total, conns);
            const std::string bad = check_tiling(segs, total);
            if (!bad.empty() || (total > 0 && segs.size() != 1)) {
                pt::record_counterexample("plan_segments small", std::make_pair(total, conns), bad.empty() ? "unexpected count" : bad);
                return;
            }
        }
    }
    pt::note_check();
    pt::for_all("plan_segments", [](Rng& r) { return std::make_pair(pt::gen_u64(r), static_cast<std::uint32_t>(r.chance(1, 5) ? r.below(100) : (pt::gen_u64(r) & 0xFFFFFFFFULL))); },
                [](const std::pair<std::uint64_t, std::uint32_t>& p) -> std::string {
                    const auto [total, conns] = p;
                    const auto segs = plan_segments(total, conns);
                    const std::string bad = check_tiling(segs, total);
                    if (!bad.empty()) return bad;
                    if (total == 0) return {};
                    for (const auto& s : segs) {
                        if (s.start >= s.end) return "empty segment";
                        if (s.pos != s.start || s.busy) return "fresh segment not clean";
                        if (segs.size() > 1 && s.end - s.start < kMinSplitBytes) return "segment smaller than kMinSplitBytes";
                    }
                    if (segs.size() > std::max<std::uint32_t>(1, conns) || segs.size() > kMaxConnections) return "too many segments";
                    return {};
                }, 2.0);
}

// Work-stealing state machine.
void test_claim_segment_state_machine() {
    struct Case {
        std::uint64_t total;
        std::uint32_t conns;
        std::vector<std::array<std::uint64_t, 3>> ops;
        [[nodiscard]] std::string describe() const { return "total=" + std::to_string(total) + " conns=" + std::to_string(conns) + " ops=" + std::to_string(ops.size()); }
    };
    pt::for_all("claim_segment state machine", [](Rng& r) {
        Case c;
        const std::uint64_t kTotals[] = {1, kMinSplitBytes - 1, kMinSplitBytes, 2 * kMinSplitBytes, 4 * kMinSplitBytes + 3, 1ULL << 24, (1ULL << 26) + 12345};
        c.total = r.coin() ? kTotals[r.below(std::size(kTotals))] : r.in(1, 1ULL << 27);
        c.conns = static_cast<std::uint32_t>(r.in(0, 34));
        for (std::size_t n = 20 + r.below(80); n > 0; --n) c.ops.push_back({r.below(4), r.next(), r.next()});
        return c;
    }, [](const Case& c) -> std::string {
        auto segs = plan_segments(c.total, c.conns);
        std::vector<std::size_t> held;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> written;
        Task t;
        auto remaining_sum = [&] {
            std::uint64_t sum = 0;
            for (const auto& s : segs) sum += s.remaining();
            return sum;
        };
        auto verify = [&](const char* after) -> std::string {
            const std::string bad = check_tiling(segs, c.total);
            if (!bad.empty()) return std::string(after) + ": " + bad;
            t.segments = segs;
            std::uint64_t sum = 0;
            for (const auto& s : segs) sum += s.pos - s.start;
            if (t.downloaded() != sum || sum > c.total) return std::string(after) + ": downloaded() != sum(pos-start)";
            return {};
        };
        if (auto bad = verify("plan"); !bad.empty()) return bad;
        for (const auto& op : c.ops) {
            switch (op[0]) {
                case 0: case 1: {
                    const bool can_split = op[0] == 0;
                    const auto before_n = segs.size();
                    const auto before_rem = remaining_sum();
                    const auto claimed = claim_segment(segs, can_split);
                    if (!claimed) {
                        for (const auto& s : segs) {
                            if (!s.busy && !s.done()) return "claim returned nullopt but an idle unfinished segment exists";
                        }
                        break;
                    }
                    if (*claimed >= segs.size()) return "index out of range";
                    if (!segs[*claimed].busy || segs[*claimed].done()) return "claimed a finished or non-busy segment";
                    if (std::find(held.begin(), held.end(), *claimed) != held.end()) return "segment claimed twice";
                    held.push_back(*claimed);
                    if (segs.size() != before_n) {
                        if (!can_split || segs.size() != before_n + 1 || *claimed != before_n) return "unexpected growth";
                        if (remaining_sum() != before_rem) return "steal changed the remaining byte count";
                        const Seg& stolen = segs.back();
                        const Seg* victim = nullptr;
                        for (const auto& s : segs) if (&s != &stolen && s.end == stolen.start && s.busy) victim = &s;
                        if (!victim) return "stolen segment does not follow a busy victim";
                        if (stolen.end - stolen.start < kMinSplitBytes || victim->end - victim->pos < kMinSplitBytes) return "split halves smaller than kMinSplitBytes";
                    }
                    break;
                }
                case 2: {
                    if (held.empty()) break;
                    const std::size_t idx = held[static_cast<std::size_t>(op[1] % held.size())];
                    Seg& s = segs[idx];
                    const std::uint64_t amount = s.remaining() == 0 ? 0 : (op[2] % 3 == 0 ? s.remaining() : op[2] % (s.remaining() + 1));
                    if (amount) written.emplace_back(s.pos, s.pos + amount);
                    s.pos += amount;
                    break;
                }
                default: {
                    if (held.empty()) break;
                    const std::size_t k = static_cast<std::size_t>(op[1] % held.size());
                    segs[held[k]].busy = false;
                    held.erase(held.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
            if (auto bad = verify("op"); !bad.empty()) return bad;
        }
        for (auto idx : held) segs[idx].busy = false;
        for (std::size_t guard = 0; guard < 100000; ++guard) {
            const auto idx = claim_segment(segs, false);
            if (!idx) break;
            Seg& s = segs[*idx];
            if (s.end > s.pos) written.emplace_back(s.pos, s.end);
            s.pos = s.end;
            s.busy = false;
        }
        if (auto bad = verify("drain"); !bad.empty()) return bad;
        if (c.total > 0) {
            if (!verify_segment_coverage(segs, c.total).is_ok()) return "verify_segment_coverage rejected a finished download";
            std::sort(written.begin(), written.end());
            std::uint64_t cursor = 0;
            for (const auto& [a, b] : written) {
                if (a != cursor) return "byte range " + std::to_string(cursor) + " " + (a > cursor ? "never written" : "written twice");
                cursor = b;
            }
            if (cursor != c.total) return "writes end at " + std::to_string(cursor);
        }
        return {};
    }, 1.5);
    std::vector<Seg> unknown{Seg::make(0, kUnknownEnd)};
    PT_CHECK(claim_segment(unknown, true) == 0U);
    PT_CHECK(!claim_segment(unknown, true));
    PT_CHECK(unknown.size() == 1);
}

// verify_segment_coverage against an independent model. EXHAUSTIVE: totals 0..5, every list of
// up to 3 segments with start/end in 0..6, each finished or untouched.
void test_verify_segment_coverage_exhaustive() {
    struct Shape { std::uint64_t s, e; bool done; };
    std::vector<Shape> shapes;
    for (std::uint64_t s = 0; s <= 6; ++s) for (std::uint64_t e = s; e <= 6; ++e) for (const bool d : {true, false}) shapes.push_back({s, e, d});
    std::size_t checked = 0;
    for (std::uint64_t total = 0; total <= 5; ++total) {
        for (std::size_t n = 0; n <= 3; ++n) {
            std::vector<std::size_t> idx(n, 0);
            while (true) {
                std::vector<Seg> segs;
                bool all_done = true;
                std::vector<bool> covered(7, false);
                for (const auto i : idx) {
                    const Shape& sh = shapes[i];
                    Seg g{sh.s, sh.done ? sh.e : sh.s, sh.e, false};
                    if (g.pos < g.end) all_done = false;
                    for (std::uint64_t b = sh.s; b < sh.e; ++b) covered[static_cast<std::size_t>(b)] = true;
                    segs.push_back(g);
                }
                // Spec: every segment is finished and the ranges tile [0, total) exactly:
                // non-empty, inside the file, no gap and no overlap. An empty file is an
                // empty plan or the single empty stream.
                bool want = all_done;
                if (total == 0) {
                    if (!(segs.empty() || (segs.size() == 1 && segs[0].start == 0 && segs[0].end == 0))) want = false;
                } else {
                    std::vector<int> hits(7, 0);
                    for (const auto& g : segs) {
                        if (g.start >= g.end || g.end > total) want = false;
                        for (std::uint64_t b = g.start; b < g.end; ++b) ++hits[static_cast<std::size_t>(b)];
                    }
                    for (std::uint64_t b = 0; b < total; ++b) if (hits[static_cast<std::size_t>(b)] != 1) want = false;
                    (void)covered;
                }
                const bool got = verify_segment_coverage(segs, total).is_ok();
                ++checked;
                if (got != want) {
                    pt::record_counterexample("coverage", std::make_pair(total, segs.size()), "segments " + std::to_string(segs.size()) + ", expected " + (want ? "ok" : "error"));
                    return;
                }
                std::size_t k = 0;
                while (k < n && ++idx[k] == shapes.size()) idx[k++] = 0;
                if (k == n) break;
            }
        }
    }
    PT_CHECK(checked > 100000);
}

}  // namespace

int main(int argc, char** argv) {
    pt::TempDir tmp("core");
    pt::Suite s;
    s.test("util.sanitize_filename.core_guarantees", test_sanitize_core_guarantees);
    s.test("util.sanitize_filename.dir_containment", test_sanitize_dir_containment);
    s.test("util.sanitize_filename.examples", test_sanitize_known_examples);
    s.test("util.sanitize_filename.good_names_unchanged", test_sanitize_preserves_good_names);
    s.test("util.sanitize_filename.idempotent_short_names", test_sanitize_idempotent_for_ordinary_names);
    s.test("util.sanitize_filename.no_trailing_dot_after_truncation", test_trailing_dot_after_truncation);
    s.test("util.sanitize_filename.bounded_length_with_device_prefix", test_length_after_device_prefix);
    s.test("util.sanitize_filename.utf8_preserved_by_truncation", test_truncation_keeps_utf8);
    s.test("util.sanitize_filename.output_convertible_to_path", test_sanitize_output_path_convertible);
    s.test("util.sanitize_filename.idempotent", test_sanitize_idempotent);
    s.test("util.percent.round_trip", test_percent_roundtrip);
    s.test("util.name_from_url", test_name_from_url);
    s.test("util.name_from_disposition.safety_and_round_trip", test_disposition_safety);
    s.test("util.name_from_disposition.semicolon_in_quoted_string", test_disposition_semicolon_in_quotes);
    s.test("util.name_from_disposition.rfc5987_language_tag", test_disposition_language_tag);
    s.test("util.name_from_disposition.rfc6266", test_disposition_rfc6266);
    s.test("util.human_size", test_human_size);
    s.test("util.parse_size.accepts_human_size_output", test_parse_size_accepts_human_size);
    s.test("util.human_eta", test_human_eta);
    s.test("util.parse_size.suffixes_and_totality", test_parse_size_suffixes);
    s.test("util.parse_size.large_integers", test_parse_size_large_integers);
    s.test("util.misc", test_misc_util);
    s.test("util.validate_source", test_validate_source);
    s.test("util.validate_source.agrees_with_parse_url", test_validate_source_agrees_with_parse_url);
    s.test("util.utf8_helpers", test_utf8_helpers);
    s.test("util.unique_name_bounded", [&] { test_unique_name_bounded(tmp.path()); });

    s.test("json.round_trip", test_json_roundtrip);
    s.test("json.integers", test_json_integers);
    s.test("json.total_on_arbitrary_input", test_json_total);
    s.test("json.depth_guard", test_json_depth);
    s.test("json.strings_and_escapes", test_json_strings);
    s.test("json.double_round_trip", test_json_double_round_trip);
    s.test("json.lone_surrogate_yields_valid_utf8", test_json_lone_surrogate);
    s.test("json.dump_of_invalid_utf8_is_valid_json", test_json_dump_invalid_utf8);
    s.test("json.parse_repairs_invalid_utf8", test_json_repairs_invalid_utf8);
    s.test("json.number_grammar_is_strict", test_json_strict_numbers);
    s.test("json.accessors_range_checked", test_json_accessors_range_checked);

    s.test("checksum.published_vectors", test_hash_vectors);
    s.test("checksum.chunking_equals_one_shot", test_hash_chunking);
    s.test("checksum.hash_file_and_verify", [&] { test_hash_file(tmp.path()); });
    s.test("checksum.parsers", test_checksum_parsers);
    s.test("checksum.find_in_list", test_checksum_lists);

    s.test("limiter.token_bucket_bound", test_limiter_bound);
    s.test("limiter.burst_cap_and_set_rate", test_limiter_burst_and_set_rate);
    s.test("limiter.cancel_and_concurrent_set_rate", test_limiter_cancel_and_concurrency);
    s.test("limiter.reserve_overflow", test_limiter_overflow);
    s.test("limiter.set_rate_wakes_sleepers", test_limiter_set_rate_wakes_sleepers);
    s.test("segments.plan_partition", test_plan_segments);
    s.test("segments.claim_state_machine", test_claim_segment_state_machine);
    s.test("segments.coverage_exhaustive", test_verify_segment_coverage_exhaustive);
    return s.run(argc, argv, "properties-core");
}
