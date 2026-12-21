// External modules: manifests, approvals, the registry and hook delivery.
// Process handling lives in modules_process.cpp.
#include "dlcore/modules.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/protocols/sites.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <span>
#include <sstream>

namespace dlcore::modules {

namespace {

constexpr std::array<std::string_view, 2> kKinds{"resolver", "hook"};
constexpr std::array<std::string_view, 2> kEvents{"completed", "failed"};
constexpr std::array<std::string_view, 2> kSchemes{"http", "https"};
constexpr std::size_t kMaxCommandArgs = 32;
constexpr std::size_t kMaxArgBytes = 1024;
constexpr std::size_t kMaxHostPatterns = 64;
constexpr std::size_t kMaxCleanChars = 300;

template <std::size_t N>
bool one_of(const std::array<std::string_view, N>& set, std::string_view v) {
    return std::find(set.begin(), set.end(), v) != set.end();
}

bool contains(const std::vector<std::string>& list, std::string_view v) {
    return std::find(list.begin(), list.end(), v) != list.end();
}

std::string dq(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// Decode one UTF-8 code point at `i` (advancing it); invalid bytes yield U+FFFD.
char32_t next_code_point(std::string_view s, std::size_t& i) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    std::size_t len = 1;
    char32_t cp = 0xFFFD;
    if (b0 < 0x80) {
        cp = b0;
    } else if ((b0 & 0xE0) == 0xC0) {
        len = 2;
        cp = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        len = 3;
        cp = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        len = 4;
        cp = b0 & 0x07;
    } else {
        ++i;
        return 0xFFFD;
    }
    if (i + len > s.size()) {
        ++i;
        return 0xFFFD;
    }
    for (std::size_t k = 1; k < len; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0) != 0x80) {
            ++i;
            return 0xFFFD;
        }
        cp = (cp << 6) | (b & 0x3F);
    }
    i += len;
    return cp;
}

constexpr bool is_control(char32_t cp) noexcept {
    return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F);
}

bool has_control(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        if (is_control(next_code_point(s, i))) return true;
    }
    return false;
}

Result<void> check_text(std::string_view field, std::string_view value, std::size_t max) {
    if (trim_ascii(value).empty() || value.size() > max || has_control(value)) {
        return Result<void>::err(std::string(field) + " must be 1-" + std::to_string(max) +
                                 " printable characters");
    }
    return Result<void>::ok();
}

bool valid_host_pattern(std::string_view p) {
    const std::string_view host = p.starts_with("*.") ? p.substr(2) : p;
    if (host.empty() || host.size() > 253) return false;
    if (host.front() == '.' || host.back() == '.' || host.find("..") != std::string_view::npos) {
        return false;
    }
    return std::all_of(host.begin(), host.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
    });
}

// ---- strict JSON field readers -------------------------------------------

using Fields = json::Object;

Result<std::string> want_string(const json::Value& v, std::string_view field) {
    if (const auto s = v.as_string()) return Result<std::string>::ok(std::string(*s));
    return Result<std::string>::err("invalid module.json: " + std::string(field) + " must be a string");
}

Result<std::vector<std::string>> want_strings(const json::Value& v, std::string_view field) {
    const auto* arr = v.as_array();
    if (!arr) {
        return Result<std::vector<std::string>>::err("invalid module.json: " + std::string(field) +
                                                     " must be a list of strings");
    }
    std::vector<std::string> out;
    for (const auto& item : *arr) {
        const auto s = item.as_string();
        if (!s) {
            return Result<std::vector<std::string>>::err("invalid module.json: " + std::string(field) +
                                                         " must be a list of strings");
        }
        out.emplace_back(*s);
    }
    return Result<std::vector<std::string>>::ok(std::move(out));
}

std::optional<std::uint64_t> want_integer(const json::Value& v) {
    if (std::holds_alternative<std::uint64_t>(v.data)) return std::get<std::uint64_t>(v.data);
    if (const auto* i = std::get_if<std::int64_t>(&v.data); i && *i >= 0) {
        return static_cast<std::uint64_t>(*i);
    }
    return std::nullopt;
}

Result<Manifest> parse_manifest(std::string_view bytes) {
    using R = Result<Manifest>;
    const auto parsed = json::parse(bytes);
    if (!parsed) return R::err("invalid module.json: " + parsed.error);
    const Fields* obj = parsed.value->as_object();
    if (!obj) return R::err("invalid module.json: expected an object");
    static constexpr std::array<std::string_view, 9> kKnown{
        "schema", "id", "name", "version", "kinds", "match", "command", "timeout_ms", "events"};
    for (const auto& [key, _] : *obj) {
        if (!one_of(kKnown, key)) {
            return R::err("invalid module.json: unknown field `" + key + "`");
        }
    }
    for (const std::string_view req : {"schema", "id", "name", "version", "kinds", "command"}) {
        if (!obj->contains(req)) return R::err("invalid module.json: missing field `" + std::string(req) + "`");
    }
    Manifest m;
    const auto schema = want_integer(*parsed.value->get("schema"));
    if (!schema) return R::err("invalid module.json: schema must be a number");
    m.schema = *schema;
    auto id = want_string(*parsed.value->get("id"), "id");
    if (!id) return R::err(id.error());
    m.id = std::move(id).value();
    auto name = want_string(*parsed.value->get("name"), "name");
    if (!name) return R::err(name.error());
    m.name = std::move(name).value();
    auto version = want_string(*parsed.value->get("version"), "version");
    if (!version) return R::err(version.error());
    m.version = std::move(version).value();
    auto kinds = want_strings(*parsed.value->get("kinds"), "kinds");
    if (!kinds) return R::err(kinds.error());
    m.kinds = std::move(kinds).value();
    auto command = want_strings(*parsed.value->get("command"), "command");
    if (!command) return R::err(command.error());
    m.command = std::move(command).value();
    if (const auto* match = parsed.value->get("match"); match && !match->is_null()) {
        const Fields* mo = match->as_object();
        if (!mo) return R::err("invalid module.json: match must be an object");
        for (const auto& [key, value] : *mo) {
            if (key != "schemes" && key != "hosts") {
                return R::err("invalid module.json: unknown field `" + key + "` in match");
            }
            auto list = want_strings(value, "match." + key);
            if (!list) return R::err(list.error());
            (key == "schemes" ? m.schemes : m.hosts) = std::move(list).value();
        }
    }
    if (const auto* t = parsed.value->get("timeout_ms"); t && !t->is_null()) {
        const auto ms = want_integer(*t);
        if (!ms) return R::err("invalid module.json: timeout_ms must be a number");
        m.timeout_ms = *ms;
    }
    if (const auto* e = parsed.value->get("events"); e && !e->is_null()) {
        auto events = want_strings(*e, "events");
        if (!events) return R::err(events.error());
        m.events = std::move(events).value();
    }
    return R::ok(std::move(m));
}

std::filesystem::path from_utf8(std::string_view s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

bool is_parent_component(const std::filesystem::path& p) {
    return std::any_of(p.begin(), p.end(), [](const std::filesystem::path& c) { return c == ".."; });
}

bool path_starts_with(const std::filesystem::path& path, const std::filesystem::path& root) {
    auto pi = path.begin();
    for (auto ri = root.begin(); ri != root.end(); ++ri, ++pi) {
        if (ri->empty()) continue;  // trailing separator
        if (pi == path.end() || *pi != *ri) return false;
    }
    return true;
}

// command[0] is a bare file name inside the module folder or an absolute path.
Result<std::filesystem::path> check_command(const std::filesystem::path& dir,
                                            const std::vector<std::string>& command) {
    using R = Result<std::filesystem::path>;
    if (command.empty()) return R::err("command must not be empty");
    if (command.size() > kMaxCommandArgs) return R::err("command: at most 32 arguments");
    for (const auto& arg : command) {
        if (arg.size() > kMaxArgBytes || arg.find('\0') != std::string::npos) {
            return R::err("command: arguments must be under 1 KiB and contain no NUL");
        }
    }
    const std::string& first = command.front();
    const std::filesystem::path path = from_utf8(first);
    if (first.empty() || is_parent_component(path)) return R::err("command[0] must not contain \"..\"");
    std::filesystem::path candidate;
    if (path.is_absolute()) {
        candidate = path;
    } else {
        if (first.find_first_of("/\\:") != std::string::npos || first == ".") {
            return R::err("command[0] must be a file name inside the module folder or an absolute path");
        }
        candidate = dir / path;
#ifdef _WIN32
        std::error_code ec;
        if (!std::filesystem::is_regular_file(candidate, ec) && !path.has_extension()) {
            candidate = dir / from_utf8(first + ".exe");
        }
#endif
    }
    std::error_code ec;
    const auto program = std::filesystem::canonical(candidate, ec);
    if (ec) return R::err("command[0] " + dq(first) + " not found: " + ec.message());
    if (!std::filesystem::is_regular_file(program, ec)) {
        return R::err("command[0] " + dq(first) + " is not a file");
    }
    if (!path.is_absolute()) {
        const auto root = std::filesystem::canonical(dir, ec);
        if (ec) return R::err(ec.message());
        if (!path_starts_with(program, root)) {
            return R::err("command[0] " + dq(first) + " points outside the module folder");
        }
    }
    return R::ok(program);
}

std::string folder_name(const std::filesystem::path& dir) {
    auto name = dir.filename();
    if (name.empty()) name = dir.parent_path().filename();
    const auto u8 = name.u8string();
    return std::string(u8.begin(), u8.end());
}

std::string path_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

json::Array to_array(const std::vector<std::string>& list) {
    json::Array out;
    for (const auto& s : list) out.emplace_back(s);
    return out;
}

std::string lower_extension(std::string_view url) {
    const auto cut = url.find_first_of("?#");
    std::string_view path = url.substr(0, cut);
    if (const auto scheme = path.find("://"); scheme != std::string_view::npos) {
        path = path.substr(scheme + 3);
        const auto slash = path.find('/');
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash);
    }
    const auto last = path.rfind('/');
    const std::string_view name = last == std::string_view::npos ? path : path.substr(last + 1);
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= name.size()) return {};
    return to_lower_ascii(name.substr(dot + 1));
}

// settings.json as it is; a file that exists but does not parse is never overwritten.
Result<Settings> load_settings_file(const std::filesystem::path& settings_json) {
    std::error_code ec;
    if (!std::filesystem::exists(settings_json, ec)) return Result<Settings>::ok(Settings::defaults());
    std::ifstream in(settings_json, std::ios::binary);
    std::ostringstream oss;
    oss << in.rdbuf();
    const auto parsed = json::parse(oss.str());
    if (!in || !parsed) {
        return Result<Settings>::err(path_utf8(settings_json) + ": cannot read settings: " + parsed.error);
    }
    return Result<Settings>::ok(Settings::from_json(*parsed.value));
}

}  // namespace

// ---------------------------------------------------------------------------

std::chrono::milliseconds CheckedModule::timeout() const noexcept {
    return std::chrono::milliseconds(manifest.timeout_ms.value_or(kDefaultTimeoutMs));
}

bool CheckedModule::has_kind(std::string_view kind) const noexcept {
    return contains(manifest.kinds, kind);
}

bool CheckedModule::subscribes(std::string_view event) const noexcept {
    return has_kind("hook") && contains(manifest.events, event);
}

bool CheckedModule::claims(const ParsedUrl& url) const {
    if (url.host.empty()) return false;
    const std::string host = to_lower_ascii(url.host);
    const std::string scheme = to_lower_ascii(url.scheme);
    return contains(manifest.schemes, scheme) &&
           std::any_of(manifest.hosts.begin(), manifest.hosts.end(),
                       [&](const std::string& p) { return host_matches(p, host); });
}

bool valid_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 40) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}

bool valid_sha256(std::string_view hash) noexcept {
    if (hash.size() != 64) return false;
    return std::all_of(hash.begin(), hash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool host_matches(std::string_view pattern, std::string_view host) noexcept {
    if (pattern.starts_with("*.")) {
        const std::string_view suffix = pattern.substr(2);
        return host.size() > suffix.size() + 1 && host.ends_with(suffix) &&
               host[host.size() - suffix.size() - 1] == '.';
    }
    return pattern == host;
}

std::string sha256_hex(std::string_view bytes) {
    Sha256Hasher h;
    h.update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    const auto digest = h.finalize();
    return to_hex_lower(digest);
}

Result<std::string> read_manifest(const std::filesystem::path& module_dir) {
    using R = Result<std::string>;
    const auto path = module_dir / "module.json";
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::exists(status)) {
        return R::err("cannot read module.json: " + (ec ? ec.message() : std::string("not found")));
    }
    if (!std::filesystem::is_regular_file(status)) return R::err("module.json is not a file");
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return R::err("cannot read module.json: " + ec.message());
    if (size > kMaxManifestBytes) return R::err("module.json is larger than 64 KiB");
    std::ifstream in(path, std::ios::binary);
    if (!in) return R::err("cannot read module.json: open failed");
    std::string bytes(kMaxManifestBytes + 1, '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    if (bytes.size() > kMaxManifestBytes) return R::err("module.json is larger than 64 KiB");
    return R::ok(std::move(bytes));
}

Result<CheckedModule> check_manifest(const std::filesystem::path& module_dir, std::string_view bytes) {
    using R = Result<CheckedModule>;
    auto parsed = parse_manifest(bytes);
    if (!parsed) return R::err(parsed.error());
    Manifest m = std::move(parsed).value();
    if (m.schema != 1) return R::err("unsupported schema " + std::to_string(m.schema) + "; expected 1");
    if (!valid_id(m.id)) return R::err("id must be 1-40 characters a-z, 0-9 or -");
    const std::string folder = folder_name(module_dir);
    if (folder != m.id) return R::err("id " + dq(m.id) + " does not match its folder " + dq(folder));
    if (auto r = check_text("name", m.name, 80); !r) return R::err(r.error());
    if (auto r = check_text("version", m.version, 40); !r) return R::err(r.error());
    if (m.kinds.empty()) return R::err("kinds must list \"resolver\" and/or \"hook\"");
    for (const auto& kind : m.kinds) {
        if (!one_of(kKinds, kind)) return R::err("unknown kind " + dq(kind) + "; use \"resolver\" or \"hook\"");
    }
    for (const auto& scheme : m.schemes) {
        if (!one_of(kSchemes, scheme)) {
            return R::err("match.schemes: " + dq(scheme) + " is not \"http\" or \"https\"");
        }
    }
    if (m.hosts.size() > kMaxHostPatterns) return R::err("match.hosts: at most 64 patterns");
    for (const auto& host : m.hosts) {
        if (!valid_host_pattern(host)) {
            return R::err("match.hosts: " + dq(host) +
                          " must be a lowercase host name, optionally starting with *.");
        }
    }
    if (contains(m.kinds, "resolver") && (m.schemes.empty() || m.hosts.empty())) {
        return R::err("a resolver needs match.schemes and match.hosts");
    }
    for (const auto& event : m.events) {
        if (!one_of(kEvents, event)) {
            return R::err("unknown event " + dq(event) + "; use \"completed\" or \"failed\"");
        }
    }
    if (contains(m.kinds, "hook") && m.events.empty()) return R::err("a hook needs events");
    if (m.timeout_ms && (*m.timeout_ms < 1 || *m.timeout_ms > kMaxTimeoutMs)) {
        return R::err("timeout_ms must be 1-" + std::to_string(kMaxTimeoutMs));
    }
    auto program = check_command(module_dir, m.command);
    if (!program) return R::err(program.error());
    CheckedModule c;
    c.manifest = std::move(m);
    c.program = std::move(program).value();
    c.dir = module_dir;
    c.sha256 = sha256_hex(bytes);
    return R::ok(std::move(c));
}

Result<ManifestSummary> inspect_manifest(const std::filesystem::path& modules_dir, std::string_view id) {
    using R = Result<ManifestSummary>;
    const std::string sid(id);
    if (!valid_id(id)) return R::err("module " + sid + ": invalid id");
    const auto folder = modules_dir / from_utf8(sid);
    auto bytes = read_manifest(folder);
    if (!bytes) return R::err("module " + sid + ": " + bytes.error());
    auto checked = check_manifest(folder, bytes.value());
    if (!checked) return R::err("module " + sid + ": " + checked.error());
    CheckedModule c = std::move(checked).value();
    ManifestSummary s;
    s.id = std::move(c.manifest.id);
    s.name = std::move(c.manifest.name);
    s.version = std::move(c.manifest.version);
    s.kinds = std::move(c.manifest.kinds);
    s.command = std::move(c.manifest.command);
    s.program = std::move(c.program);
    s.sha256 = std::move(c.sha256);
    return R::ok(std::move(s));
}

json::Value summary_to_json(const ManifestSummary& s) {
    json::Object o;
    o["id"] = s.id;
    o["name"] = s.name;
    o["version"] = s.version;
    o["kinds"] = to_array(s.kinds);
    o["command"] = to_array(s.command);
    o["program"] = path_utf8(s.program);
    o["sha256"] = s.sha256;
    return json::Value(std::move(o));
}

std::filesystem::path modules_dir_for(const std::filesystem::path& state_dir) {
    return state_dir / "modules";
}

std::filesystem::path modules_dir() {
    return modules_dir_for(default_state_dir());
}

// ---------------------------------------------------------------------------

namespace {

std::vector<ModuleInfo> builtin_infos() {
    struct B {
        std::string_view id;
        std::string_view name;
    };
    static constexpr std::array<B, 4> kBuiltin{{
        {"media", "HLS / RTSP / MMS / web media"},
        {"ftp", "FTP"},
        {"torrent", "BitTorrent / magnet"},
        {"metalink", "Metalink"},
    }};
    std::vector<ModuleInfo> out;
    for (const auto& b : kBuiltin) {
        ModuleInfo i;
        i.id = std::string(b.id);
        i.name = std::string(b.name);
        i.version = std::string(kAppVersion);
        i.builtin = true;
        i.kinds = {"protocol"};
        i.approved = true;
        i.enabled = true;
        i.runnable = true;
        out.push_back(std::move(i));
    }
    return out;
}

struct Scan {
    std::vector<ModuleInfo> infos;
    std::vector<CheckedModule> runnable;
};

Scan scan(const ModuleSettings& settings, const std::filesystem::path& dir) {
    Scan out;
    out.infos = builtin_infos();
    std::vector<std::filesystem::path> folders;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code tec;
        if (it->is_directory(tec)) folders.push_back(it->path());
    }
    std::sort(folders.begin(), folders.end());
    if (folders.size() > kMaxModules) folders.resize(kMaxModules);
    for (const auto& folder : folders) {
        ModuleInfo info;
        info.id = folder_name(folder);
        info.enabled = settings.enabled;
        auto bytes = read_manifest(folder);
        std::optional<CheckedModule> checked;
        if (bytes) {
            info.sha256 = sha256_hex(bytes.value());
            auto c = check_manifest(folder, bytes.value());
            if (c) checked = std::move(c).value();
            else info.problem = c.error();
        } else {
            info.problem = bytes.error();
        }
        const auto stored = settings.approved.find(info.id);
        info.approved = !info.sha256.empty() && stored != settings.approved.end() && stored->second == info.sha256;
        if (checked && stored != settings.approved.end() && !info.approved) {
            info.problem = std::string(kChangedProblem);
        }
        if (checked) {
            info.name = checked->manifest.name;
            info.version = checked->manifest.version;
            info.kinds = checked->manifest.kinds;
        } else {
            info.name = info.id;
        }
        info.runnable = settings.enabled && info.approved && checked.has_value();
        if (info.runnable) out.runnable.push_back(std::move(*checked));
        out.infos.push_back(std::move(info));
    }
    return out;
}

}  // namespace

std::vector<ModuleInfo> list_modules(const ModuleSettings& settings, const std::filesystem::path& dir) {
    return scan(settings, dir).infos;
}

json::Value module_info_to_json(const ModuleInfo& info) {
    json::Object o;
    o["id"] = info.id;
    o["name"] = info.name;
    o["version"] = info.version;
    o["builtin"] = info.builtin;
    o["kinds"] = to_array(info.kinds);
    o["approved"] = info.approved;
    o["enabled"] = info.enabled;
    o["runnable"] = info.runnable;
    o["error"] = info.problem ? json::Value(*info.problem) : json::Value(nullptr);
    o["manifest_sha256"] = info.sha256;
    return json::Value(std::move(o));
}

json::Value module_list_to_json(const std::vector<ModuleInfo>& list) {
    json::Array arr;
    for (const auto& i : list) arr.push_back(module_info_to_json(i));
    return json::Value(std::move(arr));
}

Result<ManifestSummary> approve(ModuleSettings& settings, const std::filesystem::path& dir,
                                std::string_view id, std::optional<std::string_view> expected_sha256) {
    using R = Result<ManifestSummary>;
    if (expected_sha256) {
        const std::string want = to_lower_ascii(trim_ascii(*expected_sha256));
        if (!valid_sha256(want)) {
            return R::err("module " + std::string(id) + ": invalid --sha256: expected 64 hex characters");
        }
        auto summary = inspect_manifest(dir, id);
        if (!summary) return summary;
        if (summary.value().sha256 != want) {
            return R::err("module " + std::string(id) + ": module.json has sha256 " + summary.value().sha256 +
                          ", not " + want + "; it was not approved");
        }
        settings.approved[std::string(id)] = summary.value().sha256;
        return summary;
    }
    auto summary = inspect_manifest(dir, id);
    if (!summary) return summary;
    settings.approved[std::string(id)] = summary.value().sha256;
    return summary;
}

Result<bool> revoke(ModuleSettings& settings, std::string_view id) {
    if (!valid_id(id)) return Result<bool>::err("module " + std::string(id) + ": invalid id");
    const auto it = settings.approved.find(id);
    if (it == settings.approved.end()) return Result<bool>::ok(false);
    settings.approved.erase(it);
    return Result<bool>::ok(true);
}

void set_enabled(ModuleSettings& settings, bool enabled) noexcept {
    settings.enabled = enabled;
}

Result<ManifestSummary> approve_in_file(const std::filesystem::path& settings_json,
                                        const std::filesystem::path& dir, std::string_view id,
                                        std::optional<std::string_view> expected_sha256) {
    auto loaded = load_settings_file(settings_json);
    if (!loaded) return Result<ManifestSummary>::err(loaded.error());
    Settings s = std::move(loaded).value();
    auto summary = approve(s.modules, dir, id, expected_sha256);
    if (!summary) return summary;
    if (auto saved = s.save(settings_json); !saved) return Result<ManifestSummary>::err(saved.error());
    return summary;
}

Result<bool> revoke_in_file(const std::filesystem::path& settings_json, std::string_view id) {
    auto loaded = load_settings_file(settings_json);
    if (!loaded) return Result<bool>::err(loaded.error());
    Settings s = std::move(loaded).value();
    auto removed = revoke(s.modules, id);
    if (!removed || !removed.value()) return removed;
    if (auto saved = s.save(settings_json); !saved) return Result<bool>::err(saved.error());
    return removed;
}

Result<void> set_enabled_in_file(const std::filesystem::path& settings_json, bool enabled) {
    auto loaded = load_settings_file(settings_json);
    if (!loaded) return Result<void>::err(loaded.error());
    Settings s = std::move(loaded).value();
    set_enabled(s.modules, enabled);
    return s.save(settings_json);
}

// ---------------------------------------------------------------------------

bool builtin_protocol_handles(std::string_view url, DownloadKind kind) {
    if (kind == DownloadKind::Video || kind == DownloadKind::Audio) return true;
    const std::string_view trimmed = url;
    const std::string lower = to_lower_ascii(trimmed.substr(0, std::min<std::size_t>(trimmed.size(), 16)));
    if (lower.starts_with("magnet:")) return true;
    for (const std::string_view s : {"ftp://", "rtsp://", "mms://", "mmsh://", "mmst://"}) {
        if (lower.starts_with(s)) return true;
    }
    const std::string ext = lower_extension(url);
    if (ext == "torrent" || ext == "metalink" || ext == "meta4" || ext == "m3u8") return true;
    return protocols::sites::youtube_video_id(url).has_value() || protocols::sites::x_status_id(url).has_value() ||
           protocols::sites::facebook_reel_id(url).has_value() || protocols::sites::threads_link_code(url).has_value();
}

Result<void> check_output_url(std::string_view url) {
    const auto parsed = parse_url(url);
    if (!parsed || parsed->host.empty()) return Result<void>::err("returned an invalid URL " + dq(url));
    const std::string scheme = to_lower_ascii(parsed->scheme);
    if (scheme != "http" && scheme != "https") {
        return Result<void>::err("returned a " + scheme + " URL; only http(s) is allowed");
    }
    if (auto v = validate_source(url); !v) return Result<void>::err("returned an unusable URL: " + v.error());
    if (!parsed->userinfo.empty()) {
        return Result<void>::err("returned an unusable URL: embedded credentials are not allowed");
    }
    if (builtin_protocol_handles(url, DownloadKind::Auto)) {
        return Result<void>::err("returned a URL that needs a protocol module");
    }
    return Result<void>::ok();
}

std::string clean_text(std::string_view text) {
    std::string out;
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size() && count < kMaxCleanChars; ++count) {
        const std::size_t start = i;
        const char32_t cp = next_code_point(text, i);
        if (is_control(cp)) {
            out.push_back(' ');
        } else if (cp == 0xFFFD && !(i - start == 3 && text.substr(start, 3) == "\xEF\xBF\xBD")) {
            out += "\xEF\xBF\xBD";
        } else {
            out.append(text.substr(start, i - start));
        }
    }
    return trim_ascii(out);
}

// ---------------------------------------------------------------------------

std::string HookEvent::to_line() const {
    json::Object o;
    o["v"] = 1;
    o["op"] = "event";
    o["event"] = event;
    o["id"] = id;
    o["url"] = url;
    o["path"] = path_utf8(path);
    o["size"] = size ? json::Value(*size) : json::Value(nullptr);
    o["error"] = error ? json::Value(*error) : json::Value(nullptr);
    return json::dump_compact(json::Value(std::move(o)));
}

std::optional<HookEvent> HookEvent::completed(const Task& task) {
    HookEvent e;
    e.event = "completed";
    e.id = task.id;
    e.url = task.url;
    e.path = task.final_path();
    e.size = task.total;
    return e;
}

std::optional<HookEvent> HookEvent::failed(const Task& task, std::string error) {
    HookEvent e;
    e.event = "failed";
    e.id = task.id;
    e.url = task.url;
    // Never point at a pre-existing file the task did not create.
    if (!error.starts_with("file exists:") && !task.file_name.empty()) e.path = task.final_path();
    e.size = task.total;
    e.error = std::move(error);
    return e;
}

std::shared_ptr<const Registry> Registry::load(const ModuleSettings& settings,
                                               const std::filesystem::path& dir) {
    auto s = scan(settings, dir);
    auto r = std::make_shared<Registry>();
    r->infos_ = std::move(s.infos);
    r->runnable_ = std::move(s.runnable);
    return r;
}

Result<void> Registry::prepare(Task& task, std::mutex& task_mu, std::stop_token stop) const {
    if (runnable_.empty()) return Result<void>::ok();
    std::string url;
    DownloadKind kind = DownloadKind::Auto;
    std::optional<std::string> referer;
    {
        std::lock_guard lock(task_mu);
        url = trim_ascii(task.url);
        kind = task.kind;
        referer = task.referer;
    }
    if (builtin_protocol_handles(url, kind)) return Result<void>::ok();
    const auto parsed = parse_url(url);
    if (!parsed) return Result<void>::ok();
    const auto it = std::find_if(runnable_.begin(), runnable_.end(), [&](const CheckedModule& m) {
        return m.has_kind("resolver") && m.claims(*parsed);
    });
    if (it == runnable_.end()) return Result<void>::ok();
    const CheckedModule& module = *it;
    const std::string& id = module.manifest.id;
    auto fail = [&](const std::string& e) { return Result<void>::err("module " + id + ": " + e); };

    json::Object req;
    req["v"] = 1;
    req["op"] = "resolve";
    req["url"] = url;
    req["referer"] = referer ? json::Value(*referer) : json::Value(nullptr);
    auto answer = call_module(module, json::dump_compact(json::Value(std::move(req))), stop);
    if (!answer) return fail(answer.error());
    if (!answer.value()) return Result<void>::ok();  // cancelled; the caller checks `stop`

    const std::string not_json = "answered with something that is not a JSON response";
    const auto doc = json::parse(*answer.value());
    if (!doc || !doc.value->is_object()) return fail(not_json);
    const json::Value& r = *doc.value;
    const auto* ok_v = r.get("ok");
    if (!ok_v || !ok_v->as_bool()) return fail(not_json);
    auto opt_string = [&](std::string_view key, std::optional<std::string>& out) {
        const auto* v = r.get(key);
        if (!v || v->is_null()) return true;
        if (!v->as_string()) return false;
        out = std::string(*v->as_string());
        return true;
    };
    std::optional<std::string> resolved_raw, filename_raw, error_raw;
    if (!opt_string("url", resolved_raw) || !opt_string("filename", filename_raw) ||
        !opt_string("error", error_raw)) {
        return fail(not_json);
    }
    bool skip = false;
    if (const auto* v = r.get("skip")) {
        if (!v->as_bool()) return fail(not_json);
        skip = *v->as_bool();
    }
    HeaderList added;
    if (const auto* v = r.get("headers")) {
        const auto* obj = v->as_object();
        if (!obj) return fail(not_json);
        for (const auto& [name, value] : *obj) {
            if (!value.as_string()) return fail(not_json);
            added.emplace_back(name, std::string(*value.as_string()));
        }
    }
    std::vector<std::string> mirrors;
    if (const auto* v = r.get("mirrors")) {
        const auto* arr = v->as_array();
        if (!arr) return fail(not_json);
        for (const auto& m : *arr) {
            if (!m.as_string()) return fail(not_json);
            mirrors.emplace_back(*m.as_string());
        }
    }

    if (!*ok_v->as_bool()) {
        const std::string why = error_raw ? clean_text(*error_raw) : std::string{};
        return fail(why.empty() ? "failed" : why);
    }
    if (skip) {
        std::lock_guard lock(task_mu);
        task.append_log("Module " + id + " left the link unchanged");
        return Result<void>::ok();
    }
    if (!resolved_raw) return fail("answered ok without a url");
    const std::string resolved = trim_ascii(*resolved_raw);
    if (auto c = check_output_url(resolved); !c) return fail(c.error());
    if (auto h = validate_headers(added); !h) return fail(h.error());
    if (mirrors.size() > kMaxResolverMirrors) {
        return fail("returned more than " + std::to_string(kMaxResolverMirrors) + " mirrors");
    }
    for (auto& m : mirrors) {
        m = trim_ascii(m);
        if (auto c = check_output_url(m); !c) return fail(c.error());
    }
    std::optional<std::string> filename;
    if (filename_raw) {
        auto f = sanitize_filename(*filename_raw);
        if (!f.empty()) filename = std::move(f);
    }

    std::lock_guard lock(task_mu);
    // The combined set sent to the resolved origin must pass the same limits.
    HeaderList combined;
    for (const auto& h : task.headers) {
        const bool replaced = std::any_of(added.begin(), added.end(), [&](const auto& a) {
            return to_lower_ascii(a.first) == to_lower_ascii(h.first);
        });
        if (!replaced) combined.push_back(h);
    }
    combined.insert(combined.end(), added.begin(), added.end());
    if (auto h = validate_headers(combined); !h) return fail(h.error());
    // Kept apart from the user's (persisted) headers so they never reach the original site.
    task.module_headers = std::move(added);
    // Never persisted and never merged into the user's mirrors: they end with this run.
    for (auto& m : mirrors) {
        if (!contains(task.module_mirrors, m)) task.module_mirrors.push_back(std::move(m));
    }
    task.resolved_url = resolved;
    task.module = id;
    if (!task.suggested_name) task.suggested_name = std::move(filename);
    task.append_log("Link resolved by module " + id + " " + module.manifest.version);
    return Result<void>::ok();
}

std::vector<const CheckedModule*> Registry::hook_targets(std::string_view event) const {
    std::vector<const CheckedModule*> out;
    for (const auto& m : runnable_) {
        if (m.subscribes(event)) out.push_back(&m);
    }
    return out;
}

void Registry::notify_wait(const HookEvent& event, std::stop_token stop) const {
    const auto targets = hook_targets(event.event);
    if (targets.empty()) return;
    const std::string line = event.to_line();
    std::vector<std::jthread> runs;
    runs.reserve(targets.size());
    for (const CheckedModule* m : targets) {
        // Hook output and failures are ignored by design.
        runs.emplace_back([m, &line, stop] { (void)deliver_event(*m, line, stop); });
    }
    for (auto& t : runs) t.join();
}

// ---------------------------------------------------------------------------

HookDispatcher::~HookDispatcher() {
    shutdown();
}

std::size_t HookDispatcher::notify(const Registry& registry, const HookEvent& event) {
    const auto targets = registry.hook_targets(event.event);
    if (targets.empty()) return 0;
    const std::string line = event.to_line();
    std::size_t queued = 0;
    {
        std::lock_guard lock(mu_);
        if (closed_) return 0;
        for (const CheckedModule* m : targets) {
            if (queue_.size() + running_ >= kMaxPendingHooks) break;  // later events are dropped
            queue_.push_back(Job{*m, line});
            ++queued;
        }
        const std::size_t wanted = std::min(kMaxConcurrentProcesses, queue_.size() + running_);
        while (workers_.size() < wanted) {
            workers_.emplace_back([this](std::stop_token st) { worker_loop(st); });
        }
    }
    cv_.notify_all();
    return queued;
}

void HookDispatcher::worker_loop(std::stop_token st) {
    while (true) {
        Job job;
        {
            std::unique_lock lock(mu_);
            if (!cv_.wait(lock, st, [this] { return !queue_.empty() || closed_; })) return;
            if (queue_.empty()) return;
            job = std::move(queue_.front());
            queue_.pop_front();
            ++running_;
        }
        (void)deliver_event(job.module, job.line, st);
        {
            std::lock_guard lock(mu_);
            --running_;
        }
    }
}

void HookDispatcher::shutdown() {
    std::vector<std::jthread> workers;
    {
        std::lock_guard lock(mu_);
        closed_ = true;
        queue_.clear();
        workers.swap(workers_);
    }
    cv_.notify_all();
    for (auto& w : workers) {
        w.request_stop();
        if (w.joinable()) w.join();
    }
}

}  // namespace dlcore::modules
