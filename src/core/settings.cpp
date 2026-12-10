#include "dlcore/settings.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <ctime>
#include <fstream>
#include <sstream>

namespace dlcore {

std::optional<std::string> RemoteSettings::validate() const {
    if (!enabled) return std::nullopt;
    if (token.size() < 16 || token.size() > 512) {
        return "remote token must be between 16 and 512 visible ASCII characters";
    }
    for (unsigned char c : token) {
        if (c < 0x21 || c > 0x7E) {
            return "remote token must contain visible ASCII characters only";
        }
    }
    if (bind.empty() || bind.find(':') == std::string::npos) {
        return "remote bind address must be host:port";
    }
    return std::nullopt;
}

namespace {

bool valid_module_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 40) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}

bool valid_sha256_hex(std::string_view hash) noexcept {
    if (hash.size() != 64) return false;
    return std::all_of(hash.begin(), hash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

}  // namespace

std::optional<std::string> ModuleSettings::validate() const {
    for (const auto& [id, hash] : approved) {
        if (!valid_module_id(id)) {
            return "invalid module id \"" + id + "\": use 1-40 characters a-z, 0-9 or -";
        }
        if (!valid_sha256_hex(hash)) {
            return "invalid approval for module " + id + ": expected 64 lowercase hex characters";
        }
    }
    return std::nullopt;
}

std::optional<std::uint32_t> Schedule::parse_hm(std::string_view hhmm) noexcept {
    if (hhmm.size() != 5 || hhmm[2] != ':') return std::nullopt;
    std::uint32_t h = 0;
    std::uint32_t m = 0;
    const auto [p1, ec1] = std::from_chars(hhmm.data(), hhmm.data() + 2, h);
    const auto [p2, ec2] = std::from_chars(hhmm.data() + 3, hhmm.data() + 5, m);
    if (ec1 != std::errc() || p1 != hhmm.data() + 2 || ec2 != std::errc() || p2 != hhmm.data() + 5) {
        return std::nullopt;
    }
    if (h >= 24 || m >= 60) return std::nullopt;
    return h * 60 + m;
}

bool Schedule::valid() const noexcept {
    return parse_hm(start).has_value() && parse_hm(stop).has_value();
}

bool Schedule::allows(std::uint32_t minute_of_day) const noexcept {
    if (!enabled) return true;
    const auto a = parse_hm(start);
    const auto b = parse_hm(stop);
    if (!a || !b) return true;
    if (*a == *b) return true;
    if (*a < *b) return minute_of_day >= *a && minute_of_day < *b;
    return minute_of_day >= *a || minute_of_day < *b;
}

bool Schedule::allows_now() const {
    if (!enabled) return true;
    const std::time_t now = std::time(nullptr);
    std::tm local_tm{};
#ifdef _WIN32
    localtime_s(&local_tm, &now);
#else
    localtime_r(&now, &local_tm);
#endif
    const auto minute = static_cast<std::uint32_t>(local_tm.tm_hour * 60 + local_tm.tm_min);
    return allows(minute);
}

Settings Settings::defaults() {
    Settings s;
    s.download_dir = default_download_dir();
    return s;
}

std::optional<std::string> Settings::validate() const {
    if (max_concurrent < 1 || max_concurrent > 64) {
        return "max_concurrent must be between 1 and 64";
    }
    if (max_connections < 1 || max_connections > 32) {
        return "max_connections must be between 1 and 32";
    }
    if (schedule.enabled && !schedule.valid()) {
        return "invalid schedule time format (expected HH:MM)";
    }
    if (auto r = remote.validate()) return r;
    if (auto m = modules.validate()) return m;
    return std::nullopt;
}

std::uint64_t Settings::effective_global_limit() const noexcept {
    switch (traffic_mode) {
        case TrafficMode::Low: return traffic_presets[0];
        case TrafficMode::Medium: return traffic_presets[1];
        case TrafficMode::High: return traffic_presets[2];
        case TrafficMode::Custom: return global_limit;
    }
    return global_limit;
}

std::filesystem::path Settings::folder_for_name(std::string_view name, Category cat) const {
    const auto dot = name.rfind('.');
    if (dot != std::string_view::npos && dot + 1 < name.size()) {
        const std::string ext = to_lower_ascii(name.substr(dot + 1));
        for (const auto& rule : folder_rules) {
            for (const auto& rext : rule.extensions) {
                if (to_lower_ascii(rext) == ext && !rule.folder.empty()) {
                    return rule.folder;
                }
            }
        }
    }
    if (category_folders) {
        return download_dir / std::string(category_folder(cat));
    }
    return download_dir;
}

json::Value Settings::to_json() const {
    json::Object obj;
    obj["language"] = language;
    obj["download_dir"] = download_dir.string();
    obj["category_folders"] = category_folders;
    obj["max_concurrent"] = static_cast<std::uint64_t>(max_concurrent);
    obj["max_connections"] = static_cast<std::uint64_t>(max_connections);
    obj["global_limit"] = global_limit;
    obj["per_download_limit"] = per_download_limit;
    obj["retries"] = static_cast<std::uint64_t>(retries);
    obj["proxy"] = proxy;
    obj["watch_clipboard"] = watch_clipboard;
    obj["clipboard_auto_download"] = clipboard_auto_download;
    obj["launch_at_login"] = launch_at_login;
    obj["auto_verify"] = auto_verify;
    obj["traffic_mode"] = static_cast<std::uint64_t>(traffic_mode);
    json::Array presets;
    for (const auto p : traffic_presets) presets.emplace_back(p);
    obj["traffic_presets"] = std::move(presets);
    obj["conflict"] = static_cast<std::uint64_t>(conflict);
    // Written only when set, so settings files stay as they were for everyone else.
    // site_rules is not persisted: nothing reads or sets it yet.
    if (!folder_rules.empty()) {
        json::Array rules;
        for (const auto& rule : folder_rules) {
            json::Object r;
            json::Array exts;
            for (const auto& e : rule.extensions) exts.emplace_back(e);
            r["extensions"] = std::move(exts);
            r["folder"] = rule.folder.string();
            rules.emplace_back(std::move(r));
        }
        obj["folder_rules"] = std::move(rules);
    }

    json::Object sch;
    sch["enabled"] = schedule.enabled;
    sch["start"] = schedule.start;
    sch["stop"] = schedule.stop;
    obj["schedule"] = std::move(sch);

    json::Object rem;
    rem["enabled"] = remote.enabled;
    rem["bind"] = remote.bind;
    rem["token"] = remote.token;
    obj["remote"] = std::move(rem);

    json::Object mods;
    mods["enabled"] = modules.enabled;
    json::Object approved;
    for (const auto& [id, hash] : modules.approved) approved[id] = hash;
    mods["approved"] = std::move(approved);
    obj["modules"] = std::move(mods);

    return json::Value(std::move(obj));
}

Settings Settings::from_json(const json::Value& v) {
    Settings s = Settings::defaults();
    if (!v.is_object()) return s;
    if (const auto* x = v.get("language"); x && x->as_string()) s.language = std::string(*x->as_string());
    // A directory whose text is not valid UTF-8 (only a hand-edited or damaged file can
    // hold one) keeps the default instead of throwing from the path conversion.
    if (const auto* x = v.get("download_dir");
        x && x->as_string() && !x->as_string()->empty() && is_valid_utf8(*x->as_string())) {
        s.download_dir = path_from_utf8(*x->as_string());
    }
    if (const auto* x = v.get("category_folders"); x && x->as_bool()) s.category_folders = *x->as_bool();
    if (const auto* x = v.get("max_concurrent"); x && x->as_u64()) {
        s.max_concurrent = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(*x->as_u64(), 1, 64));
    }
    if (const auto* x = v.get("max_connections"); x && x->as_u64()) {
        s.max_connections = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(*x->as_u64(), 1, 32));
    }
    if (const auto* x = v.get("global_limit"); x && x->as_u64()) s.global_limit = *x->as_u64();
    if (const auto* x = v.get("per_download_limit"); x && x->as_u64()) s.per_download_limit = *x->as_u64();
    if (const auto* x = v.get("retries"); x && x->as_u64()) s.retries = static_cast<std::uint32_t>(*x->as_u64());
    if (const auto* x = v.get("proxy"); x && x->as_string()) s.proxy = std::string(*x->as_string());
    if (const auto* x = v.get("watch_clipboard"); x && x->as_bool()) s.watch_clipboard = *x->as_bool();
    if (const auto* x = v.get("clipboard_auto_download"); x && x->as_bool()) {
        s.clipboard_auto_download = *x->as_bool();
    }
    if (const auto* x = v.get("launch_at_login"); x && x->as_bool()) s.launch_at_login = *x->as_bool();
    if (const auto* x = v.get("auto_verify"); x && x->as_bool()) s.auto_verify = *x->as_bool();
    if (const auto* x = v.get("conflict"); x && x->as_u64() && *x->as_u64() <= 2) {
        s.conflict = static_cast<ConflictPolicy>(*x->as_u64());
    }
    if (const auto* x = v.get("traffic_mode"); x && x->as_u64() && *x->as_u64() <= 3) {
        s.traffic_mode = static_cast<TrafficMode>(*x->as_u64());
    }
    // All three presets or none: a partial list keeps the defaults.
    if (const auto* x = v.get("traffic_presets"); x && x->as_array() && x->as_array()->size() == 3) {
        const auto& arr = *x->as_array();
        if (arr[0].as_u64() && arr[1].as_u64() && arr[2].as_u64()) {
            s.traffic_presets = {*arr[0].as_u64(), *arr[1].as_u64(), *arr[2].as_u64()};
        }
    }
    if (const auto* x = v.get("folder_rules"); x && x->as_array()) {
        for (const auto& item : *x->as_array()) {
            const auto* folder = item.get("folder");
            const auto* exts = item.get("extensions");
            if (!folder || !folder->as_string() || folder->as_string()->empty() ||
                !is_valid_utf8(*folder->as_string()) || !exts || !exts->as_array()) {
                continue;
            }
            FolderRule rule;
            rule.folder = path_from_utf8(*folder->as_string());
            for (const auto& e : *exts->as_array()) {
                if (e.as_string()) rule.extensions.emplace_back(*e.as_string());
            }
            s.folder_rules.push_back(std::move(rule));
        }
    }
    if (const auto* sch = v.get("schedule"); sch && sch->is_object()) {
        if (const auto* e = sch->get("enabled"); e && e->as_bool()) s.schedule.enabled = *e->as_bool();
        if (const auto* st = sch->get("start"); st && st->as_string()) s.schedule.start = std::string(*st->as_string());
        if (const auto* sp = sch->get("stop"); sp && sp->as_string()) s.schedule.stop = std::string(*sp->as_string());
    }
    if (const auto* rem = v.get("remote"); rem && rem->is_object()) {
        if (const auto* e = rem->get("enabled"); e && e->as_bool()) s.remote.enabled = *e->as_bool();
        if (const auto* b = rem->get("bind"); b && b->as_string()) s.remote.bind = std::string(*b->as_string());
        if (const auto* t = rem->get("token"); t && t->as_string()) s.remote.token = std::string(*t->as_string());
    }
    // Absent in settings.json written before modules existed: modules stay off.
    if (const auto* mods = v.get("modules"); mods && mods->is_object()) {
        if (const auto* e = mods->get("enabled"); e && e->as_bool()) s.modules.enabled = *e->as_bool();
        if (const auto* ap = mods->get("approved"); ap && ap->as_object()) {
            for (const auto& [id, hash] : *ap->as_object()) {
                const auto h = hash.as_string();
                // A malformed entry is dropped, which only ever revokes.
                if (h && valid_module_id(id) && valid_sha256_hex(*h)) {
                    s.modules.approved.emplace(id, std::string(*h));
                }
            }
        }
    }
    return s;
}

Settings Settings::load(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return Settings::defaults();
    std::ostringstream oss;
    oss << in.rdbuf();
    in.close();
    const auto parsed = json::parse(oss.str());
    if (!parsed || !parsed.value->is_object()) {
        // A damaged file degrades to the defaults. The file itself is left in place (the
        // module commands refuse to overwrite a settings.json that does not parse) and a
        // copy is kept beside it, because the next save from the app replaces it.
        std::error_code ec;
        auto backup = path;
        backup += ".corrupt";
        std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing, ec);
        return Settings::defaults();
    }
    try {
        return Settings::from_json(*parsed.value);
    } catch (const std::exception&) {
        // from_json does not throw for any input it is known to receive; this keeps a
        // start-up from ending in std::terminate if that ever changes.
        return Settings::defaults();
    }
}

Result<void> Settings::save(const std::filesystem::path& path) const {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const auto tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return Result<void>::err("cannot write settings file: " + path.string());
        out << json::dump_pretty(to_json()) << '\n';
        out.flush();
        if (!out) return Result<void>::err("failed flushing settings file");
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (ec) return Result<void>::err("failed renaming settings file: " + ec.message());
    }
    return Result<void>::ok();
}

}  // namespace dlcore
