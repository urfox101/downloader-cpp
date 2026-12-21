// Property tests for the stateful and parsing layers of dlcore: task persistence and path safety,
// settings, schedule, URL helpers, credential scoping (build_sources) and the bencode / torrent
// parser. See test_properties.cpp for the verdict vocabulary (PROVED / EXHAUSTIVE / RANDOM /
// COUNTEREXAMPLE) and proptest.hpp for the runner.
#include "proptest.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/json.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/protocols/torrent.hpp"
#include "dlcore/segments.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <fstream>
#include <set>

using namespace dlcore;
using pt::Rng;
using dlcore::protocols::torrent::parse_torrent_bytes;

namespace {

constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();

bool valid_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        std::size_t len = b0 < 0x80 ? 1 : (b0 & 0xE0) == 0xC0 ? 2 : (b0 & 0xF0) == 0xE0 ? 3 : (b0 & 0xF8) == 0xF0 ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += len;
    }
    return true;
}

// ------------------------------------------------------------------------- task ---

void test_validate_headers() {
    struct Case {
        HeaderList h;
        [[nodiscard]] std::string describe() const {
            std::string s = std::to_string(h.size()) + " headers";
            for (const auto& [k, v] : h) s += " [" + pt::escape(k) + ": " + pt::escape(v.substr(0, 20)) + "]";
            return s;
        }
    };
    auto oracle = [](const HeaderList& h) {
        if (h.size() > 16) return false;
        std::size_t bytes = 0;
        static const std::set<std::string> kForbidden{"cookie", "authorization", "host", "range", "if-range", "content-length"};
        for (const auto& [k, v] : h) {
            if (k.empty()) return false;
            for (unsigned char c : k) {
                if (!(std::isalnum(c) || std::strchr("!#$%&'*+-.^_`|~", c))) return false;
            }
            for (unsigned char c : v) {
                if (c == '\r' || c == '\n' || c == 0) return false;
            }
            if (kForbidden.count(to_lower_ascii(k))) return false;
            bytes += k.size() + v.size();
            if (bytes > 4096) return false;
        }
        return true;
    };
    pt::for_all("validate_headers == oracle", [](Rng& r) {
        Case c;
        static const std::vector<std::string> kNames{"X-Api-Key", "Accept", "x-custom", "Cookie", "AUTHORIZATION", "Host", "Range",
                                                     "If-Range", "Content-Length", "X Bad", "X:Bad", "", "User-Agent"};
        for (std::size_t n = r.below(r.chance(1, 20) ? 20 : 5); n > 0; --n) {
            std::string name = r.chance(2, 3) ? kNames[r.below(kNames.size())] : pt::gen_from(r, "abcXYZ-_.!#$%&'*+^`|~09", 8);
            std::string value = r.chance(1, 10) ? pt::gen_bytes(r, 10) : pt::gen_ascii(r, r.chance(1, 30) ? 3000 : 20);
            if (r.chance(1, 15)) value += "\r\nInjected: 1";
            c.h.emplace_back(std::move(name), std::move(value));
        }
        return c;
    }, [&](const Case& c) -> std::string {
        const bool got = validate_headers(c.h).is_ok();
        const bool want = oracle(c.h);
        if (got == want) return {};
        return std::string("validate_headers ") + (got ? "accepted" : "rejected") + " a list the oracle " + (want ? "accepts" : "rejects");
    }, 3.0);
    PT_CHECK(validate_headers({{"X-Custom", "123"}}).is_ok());
    PT_CHECK(validate_headers({{"Cookie", "a=b"}}).is_err());
    PT_CHECK(validate_headers({{"X-Bad", "val\r\nInjected: 1"}}).is_err());
}

void test_task_basics() {
    pt::for_all("append_log bounded", [](Rng& r) { return r.in(0, 400); }, [](const std::uint64_t& n) -> std::string {
        Task t;
        for (std::uint64_t i = 0; i < n; ++i) {
            t.append_log(std::to_string(i));
            if (t.log.size() > 100) return "log exceeded the bound of 100";
        }
        if (n > 0 && t.log.back() != std::to_string(n - 1)) return "newest entry missing";
        return {};
    }, 0.2);
    pt::for_all("downloaded == sum for consistent segments", [](Rng& r) {
        std::vector<Seg> segs;
        std::uint64_t cursor = 0;
        for (std::size_t n = r.below(8); n > 0; --n) {
            const std::uint64_t len = r.in(0, 1ULL << 40);
            Seg s = Seg::make(cursor, cursor + len);
            s.pos = s.start + r.in(0, len);
            segs.push_back(s);
            cursor += len;
        }
        return segs;
    }, [](const std::vector<Seg>& segs) -> std::string {
        Task t;
        t.segments = segs;
        std::uint64_t sum = 0;
        for (const auto& s : segs) sum += s.pos - s.start;
        return t.downloaded() == sum ? std::string() : "downloaded() != sum";
    }, 0.5);
}

// REGRESSION (was a COUNTEREXAMPLE, severity: data loss): while file_name was empty the name came
// from suggested_name verbatim, and final_path()/part_path() joined it to `dir`. suggested_name is
// filled from the remote API ("name"), the browser extension ("filename") and queue imports, none of
// which sanitised it. "../../victim.txt" or an absolute path escaped `dir`; Manager::remove(id, true)
// deleted final_path(), i.e. an arbitrary file the user account can write. display_name() now
// sanitises file_name and suggested_name, so the same holds for a hostile name loaded from a
// queue file (task_from_json) as for one set directly.
void test_task_path_containment() {
    namespace fs = std::filesystem;
    Task t;
    t.dir = fs::path("base") / "dl";
    t.url = "http://h/x";
    t.suggested_name = "../../victim.txt";
    PT_CHECK_MSG(t.final_path().parent_path().lexically_normal() == t.dir.lexically_normal(), "final_path = " << t.final_path().string());
    pt::for_all("final_path inside dir", [](Rng& r) { return pt::gen_hostile_name(r); }, [](const std::string& name) -> std::string {
        Task t;
        t.dir = std::filesystem::path("base") / "dl";
        t.url = "http://h/x";
        t.suggested_name = name;
        for (const auto& p : {t.final_path(), t.part_path()}) {
            if (p.parent_path().lexically_normal() != t.dir.lexically_normal()) return "escapes to " + p.string();
        }
        return {};
    });
    pt::for_all("queue-file names stay inside dir", [](Rng& r) { return pt::gen_hostile_name(r); }, [](const std::string& name) -> std::string {
        // A downloads.json entry as an attacker (or an imported queue) could write it.
        json::Object o;
        o["id"] = std::uint64_t{7};
        o["url"] = std::string("http://h/x");
        o["dir"] = std::string("base/dl");
        o["file_name"] = name;
        o["suggested_name"] = name;
        Task t = task_from_json(json::Value(std::move(o)));
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& p : {t.final_path(), t.part_path()}) {
                if (p.parent_path().lexically_normal() != t.dir.lexically_normal()) return "escapes to " + p.string();
            }
            t.file_name.clear();  // second pass: the name comes from suggested_name
        }
        return {};
    });
    for (const char* hostile : {"C:\\Windows\\win.ini", "\\\\server\\share\\x", "/etc/passwd", "a.txt:stream", "D:x", "..", "CON"}) {
        Task t;
        t.dir = std::filesystem::path("base") / "dl";
        t.url = "http://h/x";
        t.file_name = hostile;
        PT_CHECK_MSG(t.final_path().parent_path().lexically_normal() == t.dir.lexically_normal(), hostile << " -> " << t.final_path().string());
    }
}

struct TaskCase {
    Task t;
    [[nodiscard]] std::string describe() const { return "task id=" + std::to_string(t.id) + " url=" + pt::escape(t.url); }
};

TaskCase gen_task(Rng& r) {
    TaskCase c;
    Task& t = c.t;
    t.id = r.in(1, 1ULL << 40);
    t.url = pt::gen_text(r, 30);
    t.kind = static_cast<DownloadKind>(r.below(3));
    t.dir = std::filesystem::path("dl") / pt::gen_alnum(r, 8);
    t.file_name = pt::gen_text(r, 12);
    if (r.coin()) t.total = pt::gen_u64(r);
    if (r.coin()) t.etag = pt::gen_text(r, 10);
    t.resumable = r.coin();
    t.status = static_cast<Status>(r.below(6));
    t.connections = static_cast<std::uint32_t>(r.in(1, 32));
    t.speed_limit = pt::gen_u64(r);
    t.priority = static_cast<std::int32_t>(r.in(0, 100));
    t.category = static_cast<Category>(r.below(7));
    t.added = static_cast<std::int64_t>(r.in(0, 1ULL << 40));
    t.conflict = static_cast<ConflictPolicy>(r.below(3));
    if (r.coin()) t.referer = pt::gen_text(r, 20);
    if (r.coin()) t.suggested_name = pt::gen_text(r, 20);
    for (std::size_t n = r.below(4); n > 0; --n) t.mirrors.push_back(pt::gen_text(r, 20));
    std::uint64_t cur = 0;
    for (std::size_t n = r.below(5); n > 0; --n) {
        const std::uint64_t len = r.in(0, 1ULL << 33);
        Seg s{cur, cur + r.in(0, len), cur + len, false};
        t.segments.push_back(s);
        cur += len;
    }
    return c;
}

std::string diff_tasks(const Task& a, const Task& b) {
    if (a.id != b.id) return "id";
    if (a.url != b.url) return "url";
    if (a.kind != b.kind) return "kind";
    if (a.dir != b.dir) return "dir";
    if (a.file_name != b.file_name) return "file_name";
    if (a.total != b.total || a.etag != b.etag) return "total/etag";
    if (a.resumable != b.resumable || a.status != b.status || a.connections != b.connections) return "resumable/status/connections";
    if (a.speed_limit != b.speed_limit || a.priority != b.priority || a.category != b.category) return "speed_limit/priority/category";
    if (a.added != b.added || a.conflict != b.conflict) return "added/conflict";
    if (a.referer != b.referer || a.suggested_name != b.suggested_name) return "referer/suggested_name";
    if (a.mirrors != b.mirrors) return "mirrors";
    if (a.segments.size() != b.segments.size()) return "segment count";
    for (std::size_t i = 0; i < a.segments.size(); ++i) {
        const auto& x = a.segments[i];
        const auto& y = b.segments[i];
        if (x.start != y.start || x.pos != y.pos || x.end != y.end) return "segment " + std::to_string(i);
    }
    return {};
}

// RANDOM(400): task_from_json(parse(dump(task_to_json(t)))) == t for the persisted state, and no
// secret (cookie, authorization, module data) ever reaches the JSON (verified through the same path).
void test_task_json_roundtrip() {
    pt::for_all("task json round trip", [](Rng& r) { return gen_task(r); }, [](const TaskCase& c) -> std::string {
        const std::string text = json::dump_compact(task_to_json(c.t, false));
        if (!valid_utf8(text)) return "dump is not valid UTF-8";
        const auto parsed = json::parse(text);
        if (!parsed) return "dump not parseable";
        const Task back = task_from_json(*parsed.value);
        // JSON text is UTF-8: a string field with ill-formed bytes is written with U+FFFD in
        // their place (json.hpp), so it comes back repaired; valid fields come back unchanged.
        // (This test used to expect invalid bytes to survive, i.e. the invalid JSON text.)
        Task want = c.t;
        want.url = to_valid_utf8(want.url);
        want.file_name = to_valid_utf8(want.file_name);
        if (want.etag) want.etag = to_valid_utf8(*want.etag);
        if (want.referer) want.referer = to_valid_utf8(*want.referer);
        if (want.suggested_name) want.suggested_name = to_valid_utf8(*want.suggested_name);
        for (auto& m : want.mirrors) m = to_valid_utf8(m);
        // Loading drops progress that cannot be resumed from (see task_from_json): ranges
        // that do not tile a known total, and any state for an unknown total other than
        // the single open-ended stream. A completed task is loaded as recorded.
        if (want.status != Status::Completed) {
            if (want.total && !want.segments.empty() &&
                !verify_segment_layout(want.segments, *want.total)) {
                want.segments.clear();
                want.resumable = false;
            }
            if (!want.total) {
                want.resumable = false;
                if (want.segments.size() != 1 || want.segments.front().start != 0 ||
                    want.segments.front().end != kUnknownEnd) {
                    want.segments.clear();
                }
            }
        }
        if (const auto d = diff_tasks(want, back); !d.empty()) return "state: " + d;
        return {};
    }, 2.0);
    // The queue writer (save_now) must emit exactly dump_compact(task_to_json(t)), including the
    // U+FFFD repair of invalid UTF-8 (both go through json::append_quoted / escape_string).
    pt::for_all("append_task_state_json == dump_compact(task_to_json)", [](Rng& r) { return gen_task(r); }, [](const TaskCase& c) -> std::string {
        std::string fast;
        append_task_state_json(fast, c.t);
        return fast == json::dump_compact(task_to_json(c.t, false)) ? std::string() : "the two queue writers differ";
    }, 2.0);
    pt::for_all("secrets not persisted", [](Rng& r) { return gen_task(r); }, [](const TaskCase& c) -> std::string {
        Task t = c.t;
        t.cookie = "SECRETCOOKIE";
        t.authorization = "SECRETAUTH";
        t.resolved_url = "http://SECRETRESOLVED/";
        t.module_headers.emplace_back("X-Mod", "SECRETMODULE");
        t.module_mirrors.push_back("http://SECRETMIRROR/");
        for (const bool for_export : {false, true}) {
            const std::string text = json::dump_compact(task_to_json(t, for_export));
            if (text.find("SECRET") != std::string::npos) return "a secret leaked into the JSON";
        }
        return {};
    }, 0.5);
}

// ---------------------------------------------------------------------- settings ---

Settings gen_settings(Rng& r) {
    Settings s = Settings::defaults();
    s.language = r.coin() ? "zh-TW" : "en";
    s.download_dir = std::filesystem::path("dl") / pt::gen_alnum(r, 8);
    s.max_concurrent = static_cast<std::uint32_t>(r.in(1, 64));
    s.max_connections = static_cast<std::uint32_t>(r.in(1, 32));
    s.global_limit = pt::gen_u64(r);
    s.per_download_limit = pt::gen_u64(r);
    s.proxy = r.coin() ? "" : "http://" + pt::gen_alnum(r, 8) + ":3128";
    s.schedule.enabled = r.coin();
    s.schedule.start = "02:00";
    s.schedule.stop = "07:30";
    s.conflict = static_cast<ConflictPolicy>(r.below(3));
    s.remote.enabled = r.coin();
    s.remote.token = pt::gen_alnum(r, 40);
    s.remote.bind = "127.0.0.1:" + std::to_string(r.in(1024, 65535));
    s.retries = static_cast<std::uint32_t>(r.in(0, 20));
    s.category_folders = r.coin();
    s.watch_clipboard = r.coin();
    s.clipboard_auto_download = r.coin();
    s.launch_at_login = r.coin();
    s.auto_verify = r.coin();
    if (r.coin()) s.language = pt::gen_utf8(r, 6, false);
    if (r.coin()) s.download_dir = path_from_utf8("dl/\xC3\xA9t\xC3\xA9-" + pt::gen_alnum(r, 4) + "x");
    s.traffic_mode = static_cast<TrafficMode>(r.below(4));
    s.traffic_presets = {pt::gen_u64(r), pt::gen_u64(r), pt::gen_u64(r)};
    for (std::size_t n = r.below(3); n > 0; --n) {
        FolderRule fr;
        for (std::size_t k = r.below(4); k > 0; --k) fr.extensions.push_back(pt::gen_alnum(r, 4) + "x");
        fr.folder = path_from_utf8("rules/" + pt::gen_utf8(r, 6, false) + "f");
        s.folder_rules.push_back(std::move(fr));
    }
    s.modules.enabled = r.coin();
    if (r.coin()) s.modules.approved["mod-" + pt::gen_from(r, "abcxyz019-", 5)] = std::string(64, 'a');
    return s;
}

struct SettingsCase {
    Settings s;
    [[nodiscard]] std::string describe() const { return "settings(conc=" + std::to_string(s.max_concurrent) + ")"; }
};

std::string diff_settings(const Settings& a, const Settings& b) {
    if (a.language != b.language) return "language";
    if (a.download_dir != b.download_dir) return "download_dir";
    if (a.max_concurrent != b.max_concurrent || a.max_connections != b.max_connections) return "concurrency";
    if (a.global_limit != b.global_limit || a.per_download_limit != b.per_download_limit) return "limits";
    if (a.proxy != b.proxy) return "proxy";
    if (a.schedule.enabled != b.schedule.enabled || a.schedule.start != b.schedule.start || a.schedule.stop != b.schedule.stop) return "schedule";
    if (a.conflict != b.conflict) return "conflict";
    if (a.remote.enabled != b.remote.enabled || a.remote.token != b.remote.token || a.remote.bind != b.remote.bind) return "remote";
    if (a.retries != b.retries) return "retries";
    if (a.category_folders != b.category_folders || a.watch_clipboard != b.watch_clipboard ||
        a.clipboard_auto_download != b.clipboard_auto_download || a.launch_at_login != b.launch_at_login ||
        a.auto_verify != b.auto_verify) return "flags";
    if (a.traffic_mode != b.traffic_mode) return "traffic_mode";
    if (a.traffic_presets != b.traffic_presets) return "traffic_presets";
    if (a.folder_rules.size() != b.folder_rules.size()) return "folder_rules count";
    for (std::size_t i = 0; i < a.folder_rules.size(); ++i) {
        if (a.folder_rules[i].extensions != b.folder_rules[i].extensions || a.folder_rules[i].folder != b.folder_rules[i].folder) return "folder_rules";
    }
    // site_rules is in-memory only by design (nothing sets or reads it yet), so it is not compared.
    if (!(a.modules == b.modules)) return "modules";
    return {};
}

void test_settings_roundtrip(const std::filesystem::path& tmp) {
    pt::for_all("settings round trip through a file", [](Rng& r) { return SettingsCase{gen_settings(r)}; }, [&](const SettingsCase& c) -> std::string {
        const auto f = tmp / "settings.json";
        if (!c.s.save(f).is_ok()) return "save failed";
        const auto d = diff_settings(c.s, Settings::load(f));
        return d.empty() ? std::string() : "load(save(s)) differs in " + d;
    }, 0.25);
    pt::for_all("settings load total and clamped", [](Rng& r) { return pt::mutate(r, json::dump_compact(Settings::defaults().to_json()), 5); },
                [&](const std::string& text) -> std::string {
                    const auto f = tmp / "junk.json";
                    { std::ofstream(f, std::ios::binary | std::ios::trunc).write(text.data(), static_cast<std::streamsize>(text.size())); }
                    Settings s;
                    try {
                        s = Settings::load(f);
                    } catch (const std::exception& e) {
                        return std::string("load threw: ") + e.what();
                    }
                    if (s.max_concurrent < 1 || s.max_concurrent > 64 || s.max_connections < 1 || s.max_connections > 32) return "limits outside clamps";
                    return {};
                }, 0.25);
}

// REGRESSION (was a COUNTEREXAMPLE): to_json wrote traffic_mode but from_json never read it, and
// traffic_presets / folder_rules were not serialised at all, so the user's traffic mode and
// presets (both set in the settings dialog) were silently lost on every restart. site_rules is
// still not persisted, by design: nothing in the app sets or reads it yet. folder_rules is
// written only when non-empty, so ordinary settings files gain only the traffic_presets key, and
// a file from an older version (no such keys) loads exactly as before.
void test_settings_fields_kept(const std::filesystem::path& tmp) {
    Settings s = Settings::defaults();
    s.traffic_mode = TrafficMode::Low;
    const auto f = tmp / "settings2.json";
    PT_CHECK(s.save(f).is_ok());
    const Settings back = Settings::load(f);
    PT_CHECK_MSG(back.traffic_mode == TrafficMode::Low, "traffic_mode lost on save/load");
    // Old files: no traffic_presets / folder_rules, out-of-range or partial values.
    const auto old = tmp / "old.json";
    { std::ofstream(old, std::ios::binary | std::ios::trunc) << R"({"language":"en","traffic_mode":9,"traffic_presets":[1,2],"max_concurrent":4})"; }
    const Settings o = Settings::load(old);
    PT_CHECK(o.language == "en" && o.max_concurrent == 4);
    PT_CHECK(o.traffic_mode == Settings::defaults().traffic_mode);
    PT_CHECK(o.traffic_presets == Settings::defaults().traffic_presets);
    PT_CHECK(o.folder_rules.empty());
    // A rule set round trips, and to_json(load(save(s))) == to_json(s).
    Settings r = Settings::defaults();
    r.folder_rules.push_back(FolderRule{{"mp4", "mkv"}, std::filesystem::path("D:/Videos")});
    r.traffic_presets = {1, 2, 3};
    PT_CHECK(r.save(f).is_ok());
    PT_CHECK(json::dump_compact(Settings::load(f).to_json()) == json::dump_compact(r.to_json()));
}

// A settings file that does not parse degrades to the defaults; the file is left in place
// (modules.cpp refuses to overwrite such a file) and a copy is kept as settings.json.corrupt.
void test_settings_corrupt_file_preserved(const std::filesystem::path& tmp) {
    const auto dir = tmp / "corrupt";
    std::filesystem::create_directories(dir);
    const auto f = dir / "settings.json";
    const std::string junk = "{\"language\":\"en\", oops";
    { std::ofstream(f, std::ios::binary | std::ios::trunc) << junk; }
    const Settings s = Settings::load(f);
    PT_CHECK(s.language == Settings::defaults().language);
    auto read = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    PT_CHECK_MSG(read(f) == junk, "the damaged settings file was changed");
    auto backup = f;
    backup += ".corrupt";
    PT_CHECK_MSG(read(backup) == junk, "no .corrupt copy of the damaged settings file");
    // A file that is not a JSON object is treated the same way.
    { std::ofstream(f, std::ios::binary | std::ios::trunc) << "[1,2]"; }
    PT_CHECK(Settings::load(f).language == Settings::defaults().language);
    PT_CHECK(read(backup) == "[1,2]");
    // Invalid UTF-8 inside a string is not corruption: it reads as U+FFFD (json.hpp).
    { std::ofstream(f, std::ios::binary | std::ios::trunc) << "{\"language\":\"\xFF\"}"; }
    PT_CHECK(Settings::load(f).language == "\xEF\xBF\xBD");
}

// REGRESSION (was a COUNTEREXAMPLE on Windows, severity: crash): from_json built
// std::filesystem::path from the raw JSON string, so a settings.json whose download_dir held
// bytes that are not UTF-8, e.g. {"download_dir":"\xD6"}, made Settings::load throw
// std::filesystem::filesystem_error ("Cannot convert character sequence"), which nothing caught:
// the application died at startup. The parser now reads such bytes as U+FFFD (json.hpp), and
// from_json checks the text before converting it through path_from_utf8, so a Value built in
// memory with such text keeps the default directory.
void test_settings_load_does_not_throw(const std::filesystem::path& tmp) {
    const auto f = tmp / "bad_dir.json";
    { std::ofstream(f, std::ios::binary | std::ios::trunc) << "{\"download_dir\":\"\xD6\"}"; }
    bool threw = false;
    try {
        (void)Settings::load(f);
    } catch (const std::exception&) {
        threw = true;
    }
    PT_CHECK_MSG(!threw, "Settings::load threw on a settings file with an unconvertible download_dir");
    // from_json on a Value built in memory (no parser in between) is safe as well.
    json::Object rule;
    rule["folder"] = std::string("\xE3");
    rule["extensions"] = json::Array{};
    json::Object o;
    o["download_dir"] = std::string("\xD6");
    o["folder_rules"] = json::Array{json::Value(std::move(rule))};
    threw = false;
    try {
        const Settings s = Settings::from_json(json::Value(std::move(o)));
        PT_CHECK(s.download_dir == Settings::defaults().download_dir && s.folder_rules.empty());
    } catch (const std::exception&) {
        threw = true;
    }
    PT_CHECK_MSG(!threw, "Settings::from_json threw on an unconvertible directory");
}

// EXHAUSTIVE: Schedule::parse_hm over every 5-character string on the alphabet {0-9 : space + -}
// (14^5 = 537,824) against the grammar HH:MM with h < 24, m < 60; Schedule::allows over all
// 1440 x 1440 (start, stop) pairs at the four boundary minutes against the half-open cyclic window.
void test_schedule_exhaustive() {
    const std::string alphabet = "0123456789: +-";
    std::string s(5, '0');
    std::size_t count = 0;
    std::vector<std::size_t> idx(5, 0);
    while (true) {
        for (std::size_t i = 0; i < 5; ++i) s[i] = alphabet[idx[i]];
        const bool shape = std::isdigit(static_cast<unsigned char>(s[0])) && std::isdigit(static_cast<unsigned char>(s[1])) && s[2] == ':' &&
                           std::isdigit(static_cast<unsigned char>(s[3])) && std::isdigit(static_cast<unsigned char>(s[4]));
        std::optional<std::uint32_t> want;
        if (shape) {
            const std::uint32_t h = static_cast<std::uint32_t>((s[0] - '0') * 10 + (s[1] - '0'));
            const std::uint32_t m = static_cast<std::uint32_t>((s[3] - '0') * 10 + (s[4] - '0'));
            if (h < 24 && m < 60) want = h * 60 + m;
        }
        if (Schedule::parse_hm(s) != want) {
            pt::record_counterexample("parse_hm", s, "parse_hm disagrees with the HH:MM grammar");
            return;
        }
        ++count;
        std::size_t k = 0;
        while (k < 5 && ++idx[k] == alphabet.size()) idx[k++] = 0;
        if (k == 5) break;
    }
    PT_CHECK(count == 537824);
    std::vector<std::string> text(1440);
    for (std::uint32_t m = 0; m < 1440; ++m) {
        char b[8];
        std::snprintf(b, sizeof b, "%02u:%02u", m / 60, m % 60);
        text[m] = b;
    }
    Schedule sch;
    sch.enabled = true;
    for (std::uint32_t a = 0; a < 1440; ++a) {
        for (std::uint32_t b = 0; b < 1440; ++b) {
            sch.start = text[a];
            sch.stop = text[b];
            for (const std::uint32_t m : {(a + 1439) % 1440, a, (b + 1439) % 1440, b}) {
                const bool want = a == b ? true : (a < b ? (m >= a && m < b) : (m >= a || m < b));
                if (sch.allows(m) != want) {
                    pt::record_counterexample("allows", std::make_tuple(a, b, m), "disagrees with the cyclic window");
                    return;
                }
            }
        }
    }
    pt::note_check();
}

// ----------------------------------------------------------------------- urls ---

struct UrlCase {
    std::string text;
    std::string scheme, host, path;
    std::optional<std::uint16_t> port;
    [[nodiscard]] std::string describe() const { return pt::escape(text); }
};

UrlCase gen_url(Rng& r) {
    UrlCase u;
    static const std::vector<std::string> kSchemes{"http", "https", "ftp", "HTTP", "Https"};
    const std::string raw_scheme = kSchemes[r.below(kSchemes.size())];
    u.scheme = to_lower_ascii(raw_scheme);
    u.host = to_lower_ascii(pt::gen_from(r, "abcdefghijklmnopqrstuvwxyz0123456789-", 8)) + "x." + pt::gen_from(r, "abcdefghijklmnopqrstuvwxyz", 3) + "y";
    if (r.coin()) u.port = static_cast<std::uint16_t>(r.in(1, 65535));
    u.path = "/";
    for (std::size_t n = r.below(4); n > 0; --n) u.path += pt::gen_from(r, "abcXYZ019-._~%=", 6) + (r.coin() ? "/" : "");
    u.text = raw_scheme + "://" + u.host + (u.port ? ":" + std::to_string(*u.port) : "") + u.path;
    return u;
}

void test_parse_url_and_origin() {
    pt::for_all("parse_url fields", gen_url, [](const UrlCase& c) -> std::string {
        const auto p = parse_url(c.text);
        if (!p) return "rejected a well-formed URL";
        if (p->scheme != c.scheme || p->host != c.host || p->port != c.port || p->path != c.path) return "field mismatch";
        const auto q = parse_url(p->to_string());
        if (!q || q->scheme != p->scheme || q->host != p->host || q->port != p->port || q->path != p->path) return "parse(to_string(u)) != u";
        if (!same_origin(*p, *q)) return "same_origin not reflexive";
        return {};
    }, 2.0);
    pt::for_all("parse_url total", [](Rng& r) { return pt::mutate(r, gen_url(r).text, 4); }, [](const std::string& s) -> std::string {
        const auto p = parse_url(s);
        if (p && (p->host.empty() || p->scheme.empty())) return "accepted an empty host or scheme";
        return {};
    }, 3.0);
    PT_CHECK(same_origin(*parse_url("http://Example.COM/a"), *parse_url("http://example.com:80/b")));
    PT_CHECK(same_origin(*parse_url("https://h"), *parse_url("https://h:443/")));
    PT_CHECK(!same_origin(*parse_url("https://h"), *parse_url("http://h")));
    PT_CHECK(!same_origin(*parse_url("http://h:8080"), *parse_url("http://h")));
}

void test_content_range() {
    pt::for_all("Content-Range round trip", [](Rng& r) {
        std::array<std::uint64_t, 3> v{pt::gen_u64(r), pt::gen_u64(r), pt::gen_u64(r)};
        std::sort(v.begin(), v.end());
        if (v[2] == v[1]) {
            if (v[2] == kU64Max) --v[1]; else ++v[2];
        }
        return std::make_tuple(v[0], v[1], v[2]);
    }, [](const std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>& t) -> std::string {
        const auto [s, e, total] = t;
        const auto a = parse_content_range("bytes " + std::to_string(s) + "-" + std::to_string(e) + "/" + std::to_string(total));
        if (!a || a->start != s || a->end != e || a->total != total) return "mismatch with total";
        const auto b = parse_content_range("bytes " + std::to_string(s) + "-" + std::to_string(e) + "/*");
        if (!b || b->start != s || b->end != e || b->total) return "mismatch with '*' total";
        return {};
    });
    pt::for_all("Content-Range total on junk", [](Rng& r) { return pt::mutate(r, "bytes 0-99/1000", 3) + pt::gen_text(r, 4); }, [](const std::string& h) -> std::string {
        const auto p = parse_content_range(h);
        return (p && p->start > p->end) ? "start > end accepted" : std::string();
    }, 2.0);
    PT_CHECK(!parse_content_range("bytes */1000"));
    PT_CHECK(!parse_content_range("bytes 9-1/20"));
    PT_CHECK(!parse_content_range("items 0-1/2"));
}

// REGRESSION (was a COUNTEREXAMPLE): the complete length was not compared to the range, so
// "bytes 5-9/7" (last byte 9 of a 7 byte representation) was accepted. RFC 9110 14.4 requires
// last-pos < complete-length. (The engine now also checks each ranged response's Content-Range
// against the requested range and the probed size; see test_properties_engine.)
void test_content_range_total_above_last_pos() {
    for (const char* h : {"bytes 5-9/7", "bytes 0-0/0", "bytes 0-1000/10"}) {
        const auto p = parse_content_range(h);
        PT_CHECK_MSG(!p || !p->total || p->end < *p->total, h << " accepted with total <= last-pos");
    }
}

// ------------------------------------------------------------------ github / sites ---

void test_github_repo_urls() {
    using namespace protocols::sites;
    // Original examples from the feature (c9a4a21).
    PT_CHECK(github_repo_ref("https://github.com/octo/repo/tree/refs/heads/main")->ref_namespace == "refs/heads/");
    PT_CHECK(github_repo_ref("https://github.com/octo/repo/releases/tag/v1%2Brc")->ref == "v1+rc");
    PT_CHECK(!github_repo_ref("https://github.com/octo/repo/tree/release%2F..%2Fmain"));
    pt::for_all("github_repo_ref never accepts hostile forms", [](Rng& r) {
        static const std::vector<std::string> kBad{
            "http://github.com/o/r", "https://github.com.evil.com/o/r", "https://evil.com/github.com/o/r", "https://who@github.com/o/r",
            "https://github.com:8443/o/r", "https://github.com/o/r/tree/../x", "https://github.com/o/../r",
            "https://github.com/o/r/tree/a%2F..%2Fb", "https://github.com/o/r/tree/bad%0Aref", "https://github.com//o/r",
            "https://github.com/o/r/tree/a b", "https://github.com/o/r/tree/x.lock", "https://github.com/o/r/tree/a@{b",
            "https://github.com/o/r/tree/a~b", "https://github.com/o/r/tree/a:b", "https://github.com/issues/r"};
        return r.coin() ? kBad[r.below(kBad.size())] : pt::mutate(r, "https://github.com/octo/repo/tree/main", 3);
    }, [](const std::string& url) -> std::string {
        const auto g = github_repo_ref(url);
        if (!g) return {};
        if (g->owner.empty() || g->repo.empty() || g->owner == ".." || g->repo == ".." || g->owner == "." || g->repo == ".") return "dot owner/repo accepted";
        for (const std::string* s : {&g->owner, &g->repo}) {
            for (unsigned char c : *s) {
                if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return "unsafe character in owner/repo";
            }
        }
        if (g->ref) {
            const std::string& ref = *g->ref;
            if (ref.empty() || ref.find("..") != std::string::npos) return "unsafe ref " + ref;
            for (unsigned char c : ref) {
                if (c <= 0x20 || c == 0x7F || std::strchr("~^:?*[\\", c)) return "illegal ref character";
            }
        }
        const auto parsed = parse_url(url);
        if (!parsed || parsed->host != "github.com" || parsed->scheme != "https" || !parsed->userinfo.empty()) return "accepted a non-github.com origin";
        return {};
    }, 3.0);
    pt::for_all("site id parsers total", [](Rng& r) { return pt::mutate(r, "https://www.youtube.com/watch?v=dQw4w9WgXcQ", 4); }, [](const std::string& u) -> std::string {
        (void)youtube_video_id(u);
        (void)x_status_id(u);
        (void)facebook_reel_id(u);
        (void)threads_link_code(u);
        (void)github_repo_ref(u);
        return {};
    }, 2.0);
    pt::for_all("youtube ids", [](Rng& r) { return pt::gen_from(r, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_", 11); }, [](const std::string& id) -> std::string {
        if (id.size() != 11) return {};
        for (const std::string& url : {"https://www.youtube.com/watch?v=" + id + "&t=5", "https://youtu.be/" + id + "?si=x"}) {
            if (youtube_video_id(url) != id) return "not recognised: " + url;
        }
        if (youtube_video_id("https://evil.example/watch?v=" + id)) return "foreign host accepted";
        return {};
    });
}

// build_sources credential scoping (54cef54 and earlier). RANDOM(400): cookie and authorization only
// on sources whose origin equals the ORIGINAL url's origin; module headers/mirrors never used without a
// resolved URL; at most 1 + kMaxMirrors distinct sources; mirrors are plain http(s) without userinfo.
void test_build_sources() {
    struct Case {
        Task t;
        [[nodiscard]] std::string describe() const { return "url=" + t.url + " resolved=" + t.resolved_url.value_or("-") + " mirrors=" + std::to_string(t.mirrors.size()); }
    };
    pt::for_all("build_sources scoping", [](Rng& r) {
        Case c;
        static const std::vector<std::string> kHosts{"a.example", "A.EXAMPLE", "b.example", "cdn.a.example", "a.example:8443", "evil.test"};
        auto url = [&] {
            std::string u = (r.chance(1, 5) ? "http://" : "https://") + kHosts[r.below(kHosts.size())] + "/" + pt::gen_alnum(r, 4);
            if (r.chance(1, 12)) u = "https://user@" + u.substr(u.find("//") + 2);
            if (r.chance(1, 12)) u = "ftp://a.example/x";
            return u;
        };
        c.t.url = "https://a.example/start";
        if (r.coin()) c.t.resolved_url = url();
        c.t.cookie = "SESSION=secret";
        c.t.authorization = "Bearer secret";
        c.t.module_headers = {{"X-Mod", "m"}};
        for (std::size_t n = r.below(12); n > 0; --n) c.t.mirrors.push_back(url());
        for (std::size_t n = r.below(12); n > 0; --n) c.t.module_mirrors.push_back(url());
        return c;
    }, [](const Case& c) -> std::string {
        const auto sources = build_sources(c.t);
        if (sources.empty() || sources.size() > 1 + kMaxMirrors) return "wrong number of sources";
        const std::string primary = c.t.resolved_url.value_or(c.t.url);
        if (sources[0].url != primary) return "primary source wrong";
        const auto orig = parse_url(c.t.url);
        std::set<std::string> seen;
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const Source& s = sources[i];
            if (!seen.insert(s.url).second) return "duplicate source";
            const auto u = parse_url(s.url);
            if (!u) return "unparsable source " + s.url;
            if (i > 0 && u->scheme != "http" && u->scheme != "https") return "non-http mirror";
            if (i > 0 && !u->userinfo.empty()) return "mirror with credentials";
            if ((s.cookie || s.authorization) && !(orig && same_origin(*orig, *u))) return "credentials sent to a different origin: " + s.url;
            if (!c.t.resolved_url) {
                for (const auto& h : s.headers) {
                    if (h.first == "X-Mod") return "module headers used without a resolved URL";
                }
            }
        }
        return {};
    }, 2.0);
    for (const char* e : {"HTTP 401", "http 403", "http 407", "file exists: x", "not enough disk space", "verification failed", "google drive: x", "cancelled"}) {
        PT_CHECK_MSG(!mirror_worthy(e), e);
    }
    PT_CHECK(mirror_worthy("network error: timeout"));
}

// -------------------------------------------------------------------- torrent ---

std::span<const std::uint8_t> bytes_of(const std::string& s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

// A minimal single-file metainfo: d4:infod6:lengthi<L>e4:name1:a12:piece lengthi<P>e6:pieces<N>:<N bytes>ee
std::string make_torrent(std::uint64_t length, std::uint64_t piece_len, std::size_t hashes) {
    return "d4:infod6:lengthi" + std::to_string(length) + "e4:name1:a12:piece lengthi" + std::to_string(piece_len) + "e6:pieces" +
           std::to_string(hashes * 20) + ":" + std::string(hashes * 20, 'x') + "ee";
}

void test_torrent_parser_total() {
    // The well-formed document parses and reports what it was given.
    const auto ok = parse_torrent_bytes(bytes_of(make_torrent(40000, 16384, 3)));
    PT_CHECK(ok.is_ok());
    if (ok.is_ok()) {
        PT_CHECK(ok.value().total_length == 40000 && ok.value().piece_length == 16384 && ok.value().piece_hashes.size() == 3);
    }
    // Random mutations, including huge length prefixes (the digit runs used to be capped
    // because one of them hung the parser; see test_torrent_length_overflow).
    pt::for_all("parse_torrent_bytes total (mutations)", [](Rng& r) {
        std::string s = pt::mutate(r, make_torrent(r.in(0, 100000), r.in(1, 40000), r.below(8)), 6);
        if (r.chance(1, 4)) s.insert(static_cast<std::size_t>(r.below(s.size() + 1)), std::to_string(pt::gen_u64(r)) + ":");
        return s;
    }, [](const std::string& s) -> std::string {
        (void)parse_torrent_bytes(bytes_of(s));
        return {};
    }, 2.0);
}

// REGRESSION (was a COUNTEREXAMPLE): `pos_ + len > size` wrapped for a huge length prefix.
// "l18446744073709551595:" (22 bytes) made pos_ + len wrap back below size, so the element was
// "found" at the same offset again and the list loop never terminated while its vector grew
// without bound: a hang and then out-of-memory from a 22 byte input. The check is now
// `len > size - pos_`. Still run in a child process, so a regression fails instead of hanging.
void test_torrent_length_overflow() {
    const auto r = parse_torrent_bytes(bytes_of(std::string("l18446744073709551595:")));
    PT_CHECK(r.is_err());
    for (std::uint64_t k = 0; k < 64; ++k) {
        const std::string doc = "l" + std::to_string(kU64Max - k) + ":e";
        PT_CHECK_MSG(parse_torrent_bytes(bytes_of(doc)).is_err(), doc);
    }
}

// REGRESSION (was a COUNTEREXAMPLE, severity: heap overflow from remote input): total_length was
// not cross-checked against the pieces. A torrent that declared length 10 with piece length 16384
// but carried 2 piece hashes parsed "successfully"; download_from_peers sizes its buffer from
// total_length and copies one piece per hash, so the second piece landed past the end of the
// buffer. The parser now requires ceil(total / piece_length) hashes and sums file lengths with
// an overflow check, and download_from_peers repeats the checks for a TorrentMeta built elsewhere.
void test_torrent_piece_count_mismatch() {
    const auto r = parse_torrent_bytes(bytes_of(make_torrent(10, 16384, 2)));
    PT_CHECK_MSG(r.is_err(), "length 10, piece length 16384, 2 hashes was accepted");
    // The multi-file sum can also wrap: lengths 2^63-1, 2^63-1, 2 add up to 0.
    const std::string multi =
        "d4:infod5:filesld6:lengthi9223372036854775807e4:pathl1:aeed6:lengthi9223372036854775807e4:pathl1:beed6:lengthi2e4:pathl1:ceee"
        "4:name1:d12:piece lengthi16384e6:pieces0:ee";
    const auto m = parse_torrent_bytes(bytes_of(multi));
    PT_CHECK_MSG(m.is_err() || m.value().total_length >= 9223372036854775807ULL, "file lengths wrapped to " << (m.is_ok() ? m.value().total_length : 0));
    // EXHAUSTIVE over small shapes: accepted iff hashes == ceil(length / piece_length).
    for (std::uint64_t len = 0; len <= 70; ++len) {
        for (std::uint64_t plen = 1; plen <= 24; ++plen) {
            for (std::size_t h = 0; h <= 8; ++h) {
                const bool want = h == (len + plen - 1) / plen;
                if (parse_torrent_bytes(bytes_of(make_torrent(len, plen, h))).is_ok() != want) {
                    pt::record_counterexample("piece count", std::make_tuple(len, plen, h), want ? "rejected a consistent torrent" : "accepted an inconsistent torrent");
                    return;
                }
            }
        }
    }
    pt::note_check();
    PT_CHECK(parse_torrent_bytes(bytes_of(make_torrent(1ULL << 33, 1ULL << 32, 2))).is_err());  // piece length above 32 bits
    PT_CHECK(parse_torrent_bytes(bytes_of(make_torrent((1ULL << 32) - 1, (1ULL << 32) - 1, 1))).is_ok());
}

}  // namespace

int main(int argc, char** argv) {
    pt::TempDir tmp("system");
    pt::Suite s;
    s.test("task.validate_headers_oracle", test_validate_headers);
    s.test("task.basics", test_task_basics);
    s.test("task.final_path_stays_in_dir", test_task_path_containment);
    s.test("task.json_round_trip_and_no_secrets", test_task_json_roundtrip);
    s.test("settings.round_trip", [&] { test_settings_roundtrip(tmp.path()); });
    s.test("settings.no_field_dropped_on_save", [&] { test_settings_fields_kept(tmp.path()); });
    s.test("settings.corrupt_file_preserved", [&] { test_settings_corrupt_file_preserved(tmp.path()); });
    s.test("settings.load_does_not_throw_on_unconvertible_path", [&] { test_settings_load_does_not_throw(tmp.path()); });
    s.test("settings.schedule_exhaustive", test_schedule_exhaustive);
    s.test("http.parse_url_and_same_origin", test_parse_url_and_origin);
    s.test("http.content_range", test_content_range);
    s.test("http.content_range_total_above_last_pos", test_content_range_total_above_last_pos);
    s.test("sites.github_and_ids", test_github_repo_urls);
    s.test("segments.build_sources_credential_scoping", test_build_sources);
    s.test("torrent.parser_total_on_mutations", test_torrent_parser_total);
    s.isolated("torrent.bencode_length_overflow_rejected", 5000, test_torrent_length_overflow);
    s.test("torrent.piece_count_and_length_consistency", test_torrent_piece_count_mismatch);
    return s.run(argc, argv, "properties-system");
}
