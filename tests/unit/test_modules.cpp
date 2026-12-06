// Unit tests for external modules (manifest checks, approvals, the process runner,
// resolver results, hooks, header scoping and the Manager integration).
// argv[1]: path of dlx-module-example, argv[2]: path of dlx.
#include "dlcore/manager.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/segments.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
using namespace dlcore;

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define EXPECT(x) expect((x), #x, __LINE__)

fs::path g_example;
fs::path g_dlx;

#ifdef _WIN32
const char* const kExe = ".exe";
#else
const char* const kExe = "";
#endif

class TempDir {
public:
    explicit TempDir(std::string_view tag) {
        path_ = fs::temp_directory_path() /
                ("dlcore-modules-" + std::string(tag) + "-" + generate_random_hex(6));
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

void write_file(const fs::path& p, std::string_view content) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << content;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream oss;
    oss << in.rdbuf();
    return oss.str();
}

json::Value base_manifest(std::string_view id) {
    json::Object m;
    m["schema"] = 1;
    m["id"] = id;
    m["name"] = "Example";
    m["version"] = "1.0.0";
    m["kinds"] = json::Array{"resolver", "hook"};
    json::Object match;
    match["schemes"] = json::Array{"https"};
    match["hosts"] = json::Array{"example.com", "*.example.org"};
    m["match"] = std::move(match);
    m["command"] = json::Array{"tool.exe", "--stdio"};
    m["timeout_ms"] = 10000;
    m["events"] = json::Array{"completed", "failed"};
    return json::Value(std::move(m));
}

void set_field(json::Value& v, const std::string& key, json::Value value) {
    std::get<json::Object>(v.data)[key] = std::move(value);
}

// Write <root>/<id>/module.json (and an empty tool.exe) and return the folder.
fs::path module_folder(const fs::path& root, std::string_view id, const json::Value& manifest) {
    const fs::path dir = root / std::string(id);
    fs::create_directories(dir);
    write_file(dir / "tool.exe", "");
    write_file(dir / "module.json", json::dump_compact(manifest));
    return dir;
}

Result<modules::CheckedModule> checked(const fs::path& root, const json::Value& manifest) {
    const auto* id = manifest.get("id");
    const std::string name = (id && id->as_string()) ? std::string(*id->as_string()) : "x";
    const fs::path dir = module_folder(root, name, manifest);
    return modules::check_manifest(dir, read_file(dir / "module.json"));
}

// A runnable module folder whose program is a copy of dlx-module-example.
fs::path example_module(const fs::path& root, std::string_view id, const std::vector<std::string>& args,
                        std::uint64_t timeout_ms = 10000,
                        std::vector<std::string> kinds = {"resolver", "hook"}) {
    const fs::path dir = root / std::string(id);
    fs::create_directories(dir);
    const fs::path program = dir / (std::string("dlx-module-example") + kExe);
    std::error_code ec;
    if (!fs::exists(program)) fs::copy_file(g_example, program, ec);
    json::Value m = base_manifest(id);
    json::Array cmd{"dlx-module-example"};
    for (const auto& a : args) cmd.emplace_back(a);
    set_field(m, "command", std::move(cmd));
    set_field(m, "timeout_ms", static_cast<std::uint64_t>(timeout_ms));
    json::Array k;
    for (const auto& s : kinds) k.emplace_back(s);
    set_field(m, "kinds", std::move(k));
    write_file(dir / "module.json", json::dump_compact(m));
    return dir;
}

ModuleSettings approve_all(const fs::path& root) {
    ModuleSettings s;
    s.enabled = true;
    for (const auto& info : modules::list_modules(s, root)) {
        if (!info.builtin && !info.sha256.empty()) s.approved[info.id] = info.sha256;
    }
    return s;
}

bool contains_text(std::string_view hay, std::string_view needle) {
    return hay.find(needle) != std::string_view::npos;
}

// ---------------------------------------------------------------------------

void test_settings() {
    ModuleSettings s;
    EXPECT(!s.validate());
    s.approved["example-resolver"] = std::string(64, 'a');
    EXPECT(!s.validate());
    s.approved["Bad"] = std::string(64, 'a');
    EXPECT(s.validate().has_value());
    s.approved.erase("Bad");
    s.approved[std::string(41, 'x')] = std::string(64, 'a');
    EXPECT(s.validate().has_value());
    s.approved.erase(std::string(41, 'x'));
    s.approved["ok"] = std::string(64, 'A');
    EXPECT(s.validate().has_value());
    s.approved["ok"] = std::string(63, 'a');
    EXPECT(s.validate().has_value());

    // Round trip, and a settings.json from before modules loads with modules off.
    Settings full = Settings::defaults();
    full.modules.enabled = true;
    full.modules.approved["alpha"] = std::string(64, 'b');
    const Settings back = Settings::from_json(full.to_json());
    EXPECT(back.modules == full.modules);
    const auto old = json::parse(R"({"language":"en","max_concurrent":2})");
    EXPECT(old.value.has_value());
    const Settings legacy = Settings::from_json(*old.value);
    EXPECT(!legacy.modules.enabled && legacy.modules.approved.empty());
    EXPECT(legacy.max_concurrent == 2);
    // Malformed approvals are dropped (which only ever revokes).
    const auto bad = json::parse(R"({"modules":{"enabled":true,"approved":{"Bad":"x","good":")" +
                                 std::string(64, 'c') + R"("}}})");
    const Settings dropped = Settings::from_json(*bad.value);
    EXPECT(dropped.modules.enabled && dropped.modules.approved.size() == 1);
    EXPECT(dropped.modules.approved.contains("good"));
}

void test_host_patterns() {
    using modules::host_matches;
    EXPECT(host_matches("example.com", "example.com"));
    EXPECT(!host_matches("example.com", "a.example.com"));
    EXPECT(host_matches("*.example.com", "a.example.com"));
    EXPECT(host_matches("*.example.com", "a.b.example.com"));
    EXPECT(!host_matches("*.example.com", "example.com"));
    EXPECT(!host_matches("*.example.com", "aexample.com"));
}

void test_valid_manifest() {
    TempDir root("valid");
    auto c = checked(root.path(), base_manifest("example-resolver"));
    EXPECT(c.is_ok());
    if (!c) {
        std::cerr << "  " << c.error() << '\n';
        return;
    }
    EXPECT(c.value().manifest.id == "example-resolver");
    EXPECT(c.value().program.filename() == "tool.exe");
    EXPECT(c.value().sha256 == modules::sha256_hex(read_file(root.path() / "example-resolver" / "module.json")));
    EXPECT(c.value().timeout().count() == 10000);
    EXPECT(c.value().claims(*parse_url("https://example.com/a")));
    EXPECT(c.value().claims(*parse_url("https://cdn.EXAMPLE.org/a")));
    EXPECT(!c.value().claims(*parse_url("http://example.com/a")));
    EXPECT(!c.value().claims(*parse_url("https://example.org/a")));
    EXPECT(!c.value().claims(*parse_url("https://badexample.com/a")));
    // Absolute program paths are allowed; hooks need no match block.
    json::Value hook = base_manifest("hook-only");
    set_field(hook, "kinds", json::Array{"hook"});
    set_field(hook, "match", json::Object{});
    const auto program_u8 = c.value().program.u8string();
    set_field(hook, "command", json::Array{std::string(program_u8.begin(), program_u8.end())});
    auto h = checked(root.path(), hook);
    EXPECT(h.is_ok());
    if (!h) std::cerr << "  " << h.error() << '\n';
    // The SHA-256 is of the exact bytes.
    EXPECT(modules::sha256_hex("abc") ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void test_invalid_manifests() {
    TempDir root("invalid");
    write_file(root.path() / "outside.exe", "");
    const auto outside_u8 = (root.path() / "example-resolver" / ".." / "outside.exe").u8string();
    json::Object paths_match;
    paths_match["schemes"] = json::Array{"https"};
    paths_match["hosts"] = json::Array{"x"};
    paths_match["paths"] = json::Array{"/"};
    auto match = [](json::Array schemes, json::Array hosts) {
        json::Object o;
        o["schemes"] = std::move(schemes);
        o["hosts"] = std::move(hosts);
        return json::Value(std::move(o));
    };
    const std::vector<std::pair<std::string, json::Value>> cases{
        {"schema", 2},
        {"name", ""},
        {"version", "1\n2"},
        {"kinds", json::Array{}},
        {"kinds", json::Array{"downloader"}},
        {"match", match({"ftp"}, {"example.com"})},
        {"match", match({"https"}, {"Example.com"})},
        {"match", match({"https"}, {"a/b"})},
        {"match", match({"https"}, {})},
        {"match", json::Value(paths_match)},
        {"events", json::Array{}},
        {"events", json::Array{"started"}},
        {"timeout_ms", 0},
        {"timeout_ms", 60001},
        {"command", json::Array{}},
        {"command", json::Array{"missing.exe"}},
        {"command", json::Array{"../outside.exe"}},
        {"command", json::Array{"sub/tool.exe"}},
        {"command", json::Array{"sub\\tool.exe"}},
        {"command", json::Array{"C:tool.exe"}},
        {"command", json::Array{std::string(outside_u8.begin(), outside_u8.end())}},
        {"command", json::Array{"tool.exe", std::string("a\0b", 3)}},
        {"unexpected", true},
    };
    for (const auto& [field, value] : cases) {
        json::Value m = base_manifest("example-resolver");
        set_field(m, field, value);
        const bool rejected = checked(root.path(), m).is_err();
        if (!rejected) std::cerr << "  accepted bad " << field << " = " << json::dump_compact(value) << '\n';
        EXPECT(rejected);
    }
    const fs::path dir = module_folder(root.path(), "folder-name", base_manifest("other-id"));
    const auto err = modules::check_manifest(dir, read_file(dir / "module.json"));
    EXPECT(err.is_err() && contains_text(err.error(), "does not match"));
    EXPECT(checked(root.path(), base_manifest("Bad")).is_err());
    EXPECT(modules::check_manifest(root.path(), "not json").is_err());
    // Size cap.
    const fs::path big = root.path() / "big";
    write_file(big / "module.json", std::string(modules::kMaxManifestBytes + 1, ' '));
    const auto r = modules::read_manifest(big);
    EXPECT(r.is_err() && contains_text(r.error(), "64 KiB"));
}

void test_approvals() {
    TempDir root("approve");
    module_folder(root.path(), "alpha", base_manifest("alpha"));
    module_folder(root.path(), "beta", base_manifest("beta"));
    json::Object broken;
    broken["schema"] = 1;
    module_folder(root.path(), "gamma", json::Value(broken));

    const auto alpha = modules::inspect_manifest(root.path(), "alpha");
    EXPECT(alpha.is_ok());
    const auto gamma = modules::inspect_manifest(root.path(), "gamma");
    EXPECT(gamma.is_err() && gamma.error().starts_with("module gamma: "));
    EXPECT(modules::inspect_manifest(root.path(), "missing").is_err());
    EXPECT(modules::inspect_manifest(root.path(), "../alpha").is_err());

    ModuleSettings settings;
    settings.enabled = true;
    settings.approved["alpha"] = alpha.value().sha256;
    settings.approved["beta"] = std::string(64, '0');
    auto info = [](const std::vector<modules::ModuleInfo>& list, std::string_view id) {
        for (const auto& i : list) {
            if (i.id == id) return i;
        }
        return modules::ModuleInfo{};
    };
    auto reg = modules::Registry::load(settings, root.path());
    EXPECT(reg->list().size() == 4 + 3);
    EXPECT(reg->list().front().builtin && reg->list().front().id == "media");
    EXPECT(info(reg->list(), "alpha").approved && !info(reg->list(), "alpha").problem);
    EXPECT(info(reg->list(), "alpha").sha256 == alpha.value().sha256);
    EXPECT(!info(reg->list(), "beta").approved);
    EXPECT(info(reg->list(), "beta").problem.value_or("").find("changed") != std::string::npos);
    EXPECT(info(reg->list(), "gamma").problem.has_value() && !info(reg->list(), "gamma").approved);
    EXPECT(reg->runnable().size() == 1 && reg->runnable()[0].manifest.id == "alpha");

    settings.enabled = false;
    reg = modules::Registry::load(settings, root.path());
    EXPECT(info(reg->list(), "alpha").approved && reg->runnable().empty());
    EXPECT(!info(reg->list(), "alpha").runnable);

    // Editing the manifest revokes it.
    settings.enabled = true;
    json::Value edited = base_manifest("alpha");
    set_field(edited, "version", "1.0.1");
    module_folder(root.path(), "alpha", edited);
    reg = modules::Registry::load(settings, root.path());
    EXPECT(!info(reg->list(), "alpha").approved && reg->runnable().empty());

    // approve / revoke / enable on ModuleSettings.
    ModuleSettings fresh;
    auto ok = modules::approve(fresh, root.path(), "alpha");
    EXPECT(ok.is_ok() && fresh.approved.at("alpha") == ok.value().sha256);
    EXPECT(modules::approve(fresh, root.path(), "beta", std::string(64, 'f')).is_err());
    EXPECT(!fresh.approved.contains("beta"));
    const auto beta_sha = modules::inspect_manifest(root.path(), "beta").value().sha256;
    std::string upper = beta_sha;
    for (auto& ch : upper) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    EXPECT(modules::approve(fresh, root.path(), "beta", upper).is_ok());
    EXPECT(fresh.approved.at("beta") == beta_sha);
    EXPECT(modules::approve(fresh, root.path(), "gamma").is_err());
    EXPECT(modules::revoke(fresh, "beta").value());
    EXPECT(!modules::revoke(fresh, "beta").value());
    EXPECT(modules::revoke(fresh, "../x").is_err());
    modules::set_enabled(fresh, true);
    EXPECT(fresh.enabled);

    // File helpers keep the other settings.
    TempDir state_root("approve-state");
    const fs::path sj = state_root.path() / "settings.json";
    Settings base = Settings::defaults();
    base.max_concurrent = 7;
    EXPECT(base.save(sj).is_ok());
    EXPECT(modules::set_enabled_in_file(sj, true).is_ok());
    EXPECT(modules::approve_in_file(sj, root.path(), "alpha").is_ok());
    Settings loaded = Settings::load(sj);
    EXPECT(loaded.max_concurrent == 7 && loaded.modules.enabled && loaded.modules.approved.contains("alpha"));
    EXPECT(modules::revoke_in_file(sj, "alpha").value());
    EXPECT(!Settings::load(sj).modules.approved.contains("alpha"));
    write_file(sj, "{not json");
    EXPECT(modules::set_enabled_in_file(sj, false).is_err());
    EXPECT(read_file(sj) == "{not json");

    const auto j = modules::module_list_to_json(modules::list_modules(settings, root.path()));
    EXPECT(j.as_array() && j.as_array()->size() == 7);
    EXPECT(contains_text(json::dump_compact(j), "\"manifest_sha256\""));
}

void test_output_urls() {
    using modules::check_output_url;
    EXPECT(check_output_url("https://cdn.example.com/a.zip").is_ok());
    EXPECT(check_output_url("ftp://example.com/a.zip").is_err());
    EXPECT(check_output_url("https://example.com/a.torrent").is_err());
    EXPECT(check_output_url("https://example.com/a.m3u8?x=1").is_err());
    EXPECT(check_output_url("https://u:p@example.com/a").is_err());
    EXPECT(check_output_url("file:///C:/a.zip").is_err());
    EXPECT(check_output_url("not a url").is_err());
    EXPECT(modules::clean_text(" a\nb\x07 ") == "a b");
    EXPECT(modules::clean_text(std::string(500, 'x')).size() == 300);
    EXPECT(modules::clean_text("\xE4\xB8\xAD\xE6\x96\x87") == "\xE4\xB8\xAD\xE6\x96\x87");
    EXPECT(modules::builtin_protocol_handles("magnet:?xt=urn:btih:abc", DownloadKind::Auto));
    EXPECT(modules::builtin_protocol_handles("ftp://h/x", DownloadKind::Auto));
    EXPECT(modules::builtin_protocol_handles("https://h/x.metalink", DownloadKind::Auto));
    EXPECT(modules::builtin_protocol_handles("https://h/x", DownloadKind::Video));
    EXPECT(modules::builtin_protocol_handles("https://www.youtube.com/watch?v=dQw4w9WgXcQ", DownloadKind::Auto));
    EXPECT(!modules::builtin_protocol_handles("https://h/x.zip", DownloadKind::Auto));
}

Result<void> run_prepare(const modules::Registry& reg, Task& t, std::stop_token stop = {}) {
    std::mutex mu;
    return reg.prepare(t, mu, stop);
}

void test_resolver_process() {
    TempDir root("resolve");
    example_module(root.path(), "a-resolver",
                   {"--base", "https://cdn.example.net/files/", "--header", "X-Token: abc", "--filename",
                    "named.zip", "--mirror", "https://mirror.example.net/file.zip", "--log", "requests.log"});
    const ModuleSettings settings = approve_all(root.path());
    const auto reg = modules::Registry::load(settings, root.path());
    EXPECT(reg->runnable().size() == 1);

    Task t;
    t.url = "https://example.com/get/file.zip?x=1";
    t.referer = "https://example.com/page";
    t.headers = {{"x-token", "user"}, {"X-Other", "1"}};
    const auto r = run_prepare(*reg, t);
    EXPECT(r.is_ok());
    if (!r) std::cerr << "  " << r.error() << '\n';
    EXPECT(t.resolved_url == "https://cdn.example.net/files/file.zip");
    EXPECT(t.module_headers.size() == 1 && t.module_headers[0].first == "X-Token" &&
           t.module_headers[0].second == "abc");
    EXPECT(t.module_mirrors.size() == 1 && t.module_mirrors[0] == "https://mirror.example.net/file.zip");
    EXPECT(t.suggested_name == "named.zip");
    EXPECT(t.module == "a-resolver");
    EXPECT(t.headers.size() == 2);  // user headers untouched
    const std::string log = read_file(root.path() / "a-resolver" / "requests.log");
    EXPECT(contains_text(log, "\"op\":\"resolve\""));
    EXPECT(contains_text(log, "\"referer\":\"https://example.com/page\""));
    EXPECT(contains_text(log, "\"v\":1"));

    // Never persisted or exported.
    const std::string saved = json::dump_compact(task_to_json(t, false));
    EXPECT(!contains_text(saved, "cdn.example.net") && !contains_text(saved, "abc") &&
           !contains_text(saved, "mirror.example.net"));

    // Header scoping: module headers only to the resolved origin, overriding user headers there.
    t.mirrors = {"https://example.com/user-mirror.zip", "https://cdn.example.net/other.zip"};
    const auto sources = build_sources(t);
    EXPECT(sources.size() == 4);
    auto header = [](const Source& s, std::string_view name) -> std::optional<std::string> {
        std::optional<std::string> found;
        int count = 0;
        for (const auto& [k, v] : s.headers) {
            if (to_lower_ascii(k) == to_lower_ascii(name)) {
                found = v;
                ++count;
            }
        }
        if (count > 1) return std::string("<duplicate>");
        return found;
    };
    if (sources.size() == 4) {
        EXPECT(sources[0].url == "https://cdn.example.net/files/file.zip");
        EXPECT(header(sources[0], "X-Token") == "abc");
        EXPECT(header(sources[0], "X-Other") == "1");
        EXPECT(sources[1].url == "https://example.com/user-mirror.zip");  // the user's mirrors first
        EXPECT(!header(sources[1], "X-Token"));
        EXPECT(sources[2].url == "https://cdn.example.net/other.zip");
        EXPECT(header(sources[2], "X-Token") == "abc");
        EXPECT(sources[3].url == "https://mirror.example.net/file.zip");  // module mirror last
        EXPECT(!header(sources[3], "X-Token"));
    }
    // Without a resolved URL, module headers and mirrors are never used.
    Task plain = t;
    plain.resolved_url.reset();
    const auto plain_sources = build_sources(plain);
    EXPECT(plain_sources.size() == 3);
    EXPECT(!header(plain_sources[0], "X-Token").has_value() || header(plain_sources[0], "X-Token") == "user");

    // Non-matching host / scheme / built-in protocol links are left alone.
    for (const char* url : {"https://other.com/a.zip", "http://example.com/a.zip", "https://example.com/a.torrent"}) {
        Task u;
        u.url = url;
        EXPECT(run_prepare(*reg, u).is_ok() && !u.resolved_url);
    }
    // Disabled modules never run.
    ModuleSettings off = settings;
    off.enabled = false;
    Task d;
    d.url = "https://example.com/a.zip";
    EXPECT(run_prepare(*modules::Registry::load(off, root.path()), d).is_ok() && !d.resolved_url);
    // A user-given name wins over the module's.
    Task named;
    named.url = "https://example.com/a.zip";
    named.suggested_name = "mine.zip";
    EXPECT(run_prepare(*reg, named).is_ok() && named.suggested_name == "mine.zip");
}

void expect_module_error(const fs::path& root, std::string_view id, const std::vector<std::string>& args,
                         std::string_view needle, std::uint64_t timeout_ms = 10000) {
    example_module(root, id, args, timeout_ms);
    const auto reg = modules::Registry::load(approve_all(root), root);
    Task t;
    t.url = "https://example.com/a.zip";
    const auto r = run_prepare(*reg, t);
    const bool ok = r.is_err() && r.error().starts_with("module " + std::string(id) + ": ") &&
                    contains_text(r.error(), needle);
    if (!ok) std::cerr << "  " << id << ": " << (r ? std::string("ok") : r.error()) << '\n';
    EXPECT(ok);
    if (r.is_err()) {
        EXPECT(error_code(r.error()) == "module");
        EXPECT(exit_code_for_error(error_code(r.error())) == 7);
    }
    EXPECT(!t.resolved_url);
    std::error_code ec;
    fs::remove_all(root / std::string(id), ec);
}

void test_resolver_failures() {
    TempDir root("fail");
    expect_module_error(root.path(), "refuses", {"--fail", "no download\there"}, "no download here");
    expect_module_error(root.path(), "garbage", {"--garbage"}, "not a JSON response");
    expect_module_error(root.path(), "flood", {"--flood"}, "larger than 64 KiB");
    expect_module_error(root.path(), "bad-url", {"--base", "ftp://example.com/"}, "only http(s)");
    expect_module_error(root.path(), "bad-header", {"--base", "https://cdn.example.net/", "--header", "Cookie: a"},
                        "forbidden header");
    expect_module_error(root.path(), "no-base", {}, "no --base configured");
    const auto t0 = std::chrono::steady_clock::now();
    expect_module_error(root.path(), "sleeper", {"--sleep"}, "timed out after 500 ms", 500);
    EXPECT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(8));

    // skip leaves the link unchanged.
    example_module(root.path(), "skipper", {"--skip"});
    auto reg = modules::Registry::load(approve_all(root.path()), root.path());
    Task t;
    t.url = "https://example.com/a.zip";
    EXPECT(run_prepare(*reg, t).is_ok() && !t.resolved_url && !t.log.empty());

    // A module.json edited after loading is refused right before the start.
    json::Value edited = base_manifest("skipper");
    set_field(edited, "command", json::Array{"dlx-module-example", "--skip", "--log", "x.log"});
    write_file(root.path() / "skipper" / "module.json", json::dump_compact(edited));
    Task t2;
    t2.url = "https://example.com/a.zip";
    const auto changed = run_prepare(*reg, t2);
    EXPECT(changed.is_err() && contains_text(changed.error(), "changed since it was approved"));
    EXPECT(!fs::exists(root.path() / "skipper" / "x.log"));
    std::error_code ec;
    fs::remove_all(root.path() / "skipper", ec);

    // Cancel stops a running resolver promptly without an error.
    example_module(root.path(), "slow", {"--sleep"}, 60000);
    reg = modules::Registry::load(approve_all(root.path()), root.path());
    std::stop_source cancel;
    Task t3;
    t3.url = "https://example.com/a.zip";
    std::jthread canceller([&cancel](std::stop_token) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        cancel.request_stop();
    });
    const auto c0 = std::chrono::steady_clock::now();
    const auto cancelled = run_prepare(*reg, t3, cancel.get_token());
    EXPECT(cancelled.is_ok() && !t3.resolved_url);
    EXPECT(std::chrono::steady_clock::now() - c0 < std::chrono::seconds(8));
}

bool wait_for_text(const fs::path& file, std::string_view needle, std::chrono::seconds limit) {
    const auto until = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < until) {
        if (contains_text(read_file(file), needle)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

void test_hooks() {
    TempDir root("hooks");
    example_module(root.path(), "hooker", {"--log", "events.log"}, 5000, {"hook"});
    // A hook-only module needs no match block; base_manifest has one, which is fine.
    const auto reg = modules::Registry::load(approve_all(root.path()), root.path());
    EXPECT(reg->hook_targets("completed").size() == 1);
    EXPECT(reg->hook_targets("failed").size() == 1);

    Task t;
    t.id = 12;
    t.url = "https://example.com/a.zip";
    t.dir = root.path();
    t.file_name = "a.zip";
    t.total = 1048576;
    const auto done = modules::HookEvent::completed(t);
    EXPECT(done.has_value());
    reg->notify_wait(*done, {});
    const std::string log = read_file(root.path() / "hooker" / "events.log");
    EXPECT(contains_text(log, "\"op\":\"event\"") && contains_text(log, "\"event\":\"completed\""));
    EXPECT(contains_text(log, "\"id\":12") && contains_text(log, "\"size\":1048576"));
    EXPECT(contains_text(log, "\"error\":null") && contains_text(log, "a.zip"));

    // A conflict failure never points at the pre-existing file.
    const auto conflict = modules::HookEvent::failed(t, "file exists: a.zip");
    EXPECT(conflict->path.empty() && conflict->error == "file exists: a.zip");
    EXPECT(contains_text(conflict->to_line(), "\"path\":\"\""));

    // Background delivery through the dispatcher.
    modules::HookDispatcher dispatcher;
    const auto failed = modules::HookEvent::failed(t, "http 404");
    EXPECT(dispatcher.notify(*reg, *failed) == 1);
    EXPECT(wait_for_text(root.path() / "hooker" / "events.log", "\"error\":\"http 404\"", std::chrono::seconds(15)));
    dispatcher.shutdown();
    EXPECT(dispatcher.notify(*reg, *failed) == 0);

    // A hook that never exits is killed at its timeout.
    example_module(root.path(), "stuck", {"--sleep"}, 300, {"hook"});
    const auto reg2 = modules::Registry::load(approve_all(root.path()), root.path());
    const auto t0 = std::chrono::steady_clock::now();
    reg2->notify_wait(*done, {});
    EXPECT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(8));
}

void test_manager() {
    TempDir root("manager");
    const fs::path state = root.path() / "state";
    fs::create_directories(state);
    example_module(modules::modules_dir_for(state), "mgr-resolver", {"--skip"});
    {
        Manager m(state);
        auto list = m.modules();
        EXPECT(list.size() == 5);
        EXPECT(!list.back().approved && !list.back().enabled);
        const auto sha = list.back().sha256;

        // Approvals never come from a settings form / remote API.
        Settings s = m.settings();
        s.modules.enabled = true;
        s.modules.approved["mgr-resolver"] = sha;
        EXPECT(!m.set_settings(s));
        EXPECT(m.settings().modules.enabled);
        EXPECT(m.settings().modules.approved.empty());

        EXPECT(m.approve_module("mgr-resolver", std::string(64, 'e')).is_err());
        const auto ok = m.approve_module("mgr-resolver");
        EXPECT(ok.is_ok() && ok.value().sha256 == sha);
        list = m.modules();
        EXPECT(list.back().approved && list.back().runnable && !list.back().problem);
        EXPECT(Settings::load(state / "settings.json").modules.approved.contains("mgr-resolver"));

        // A revocation made on disk by another tool wins over the in-memory approval.
        EXPECT(modules::revoke_in_file(state / "settings.json", "mgr-resolver").value());
        Settings again = m.settings();
        again.max_concurrent = 4;
        EXPECT(!m.set_settings(again));
        EXPECT(!m.settings().modules.approved.contains("mgr-resolver"));

        EXPECT(m.set_modules_enabled(false).is_ok());
        EXPECT(!m.settings().modules.enabled);
        EXPECT(m.approve_module("mgr-resolver").is_ok());
        EXPECT(m.revoke_module("mgr-resolver").is_ok());
        EXPECT(m.settings().modules.approved.empty());
        EXPECT(m.modules_dir() == modules::modules_dir_for(state));
        m.shutdown();
    }
}

int run_command(const std::string& cmd) {
#ifdef _WIN32
    // cmd.exe strips the outer quotes of /c "...", so wrap the whole line once more.
    return std::system(("\"" + cmd + "\"").c_str());
#else
    const int status = std::system(cmd.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

void set_env(const char* key, const std::string& value) {
#ifdef _WIN32
    _putenv_s(key, value.c_str());
#else
    setenv(key, value.c_str(), 1);
#endif
}

void test_dlx_modules_dir() {
    if (g_dlx.empty()) return;
    TempDir root("dlx");
    const fs::path state = root.path() / "state";
    fs::create_directories(state / "modules");
    fs::create_directories(root.path() / "elsewhere");
    set_env("DOWNLOADER_STATE_DIR", state.string());
    const std::string dlx = "\"" + g_dlx.string() + "\"";
    const std::string out = "\"" + (root.path() / "out").string() + "\"";
    // Any folder but <state dir>/modules is refused with exit 2.
    const int refused = run_command(dlx + " -q --modules-dir \"" + (root.path() / "elsewhere").string() +
                                    "\" -o " + out + " https://127.0.0.1:1/a.zip");
    EXPECT(refused == 2);
    // The real folder is accepted (the download then fails on the network: not exit 2).
    const int accepted = run_command(dlx + " -q --retries 0 --modules-dir \"" + (state / "modules").string() +
                                     "\" -o " + out + " http://127.0.0.1:1/a.zip");
    EXPECT(accepted != 2 && accepted != 0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_modules <dlx-module-example> [dlx]\n";
        return 2;
    }
    g_example = fs::absolute(argv[1]);
    if (argc >= 3) g_dlx = fs::absolute(argv[2]);

    test_settings();
    test_host_patterns();
    test_valid_manifest();
    test_invalid_manifests();
    test_approvals();
    test_output_urls();
    test_resolver_process();
    test_resolver_failures();
    test_hooks();
    test_manager();
    test_dlx_modules_dir();

    if (g_failures > 0) {
        std::cerr << g_failures << " unit_modules assertions failed.\n";
        return 1;
    }
    std::cout << "All unit_modules tests passed.\n";
    return 0;
}
