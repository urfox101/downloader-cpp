#include "dlcore/manager.hpp"
#include "dlcore/protocols/sites.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <sstream>

namespace dlcore {

std::optional<HeaderList> headers_from_json(const json::Value& v) {
    HeaderList out;
    if (const auto* obj = v.as_object()) {
        for (const auto& [name, value] : *obj) {
            const auto s = value.as_string();
            if (!s) return std::nullopt;
            out.emplace_back(name, std::string(*s));
        }
        return out;
    }
    if (const auto* arr = v.as_array()) {
        for (const auto& pair : *arr) {
            const auto* p = pair.as_array();
            if (!p || p->size() != 2) return std::nullopt;
            const auto name = (*p)[0].as_string();
            const auto value = (*p)[1].as_string();
            if (!name || !value) return std::nullopt;
            out.emplace_back(std::string(*name), std::string(*value));
        }
        return out;
    }
    return std::nullopt;
}

json::Value task_to_json(const Task& t, bool for_export) {
    json::Object obj;
    obj["id"] = t.id;
    obj["url"] = t.url;
    obj["kind"] = static_cast<std::uint64_t>(t.kind);
    obj["dir"] = t.dir.string();
    obj["file_name"] = t.file_name;
    if (t.total) obj["total"] = *t.total;
    if (t.etag) obj["etag"] = *t.etag;
    if (t.last_modified) obj["last_modified"] = *t.last_modified;
    obj["resumable"] = t.resumable;
    obj["status"] = static_cast<std::uint64_t>(t.status);
    obj["connections"] = static_cast<std::uint64_t>(t.connections);
    obj["speed_limit"] = t.speed_limit;
    obj["priority"] = static_cast<std::int64_t>(t.priority);
    obj["category"] = static_cast<std::int64_t>(t.category);
    obj["added"] = t.added;
    obj["conflict"] = static_cast<std::uint64_t>(t.conflict);
    obj["had_cookie"] = t.had_cookie;
    if (t.referer) obj["referer"] = *t.referer;
    if (t.suggested_name) obj["suggested_name"] = *t.suggested_name;
    if (t.user_agent) obj["user_agent"] = *t.user_agent;
    if (t.checksum) {
        json::Object cs;
        cs["algo"] = std::string(algo_name(t.checksum->algo));
        cs["expected"] = t.checksum->expected;
        cs["source"] = t.checksum->source;
        obj["checksum"] = std::move(cs);
    }
    if (!t.mirrors.empty()) {
        json::Array ms;
        for (const auto& m : t.mirrors) ms.emplace_back(m);
        obj["mirrors"] = std::move(ms);
    }
    if (!t.headers.empty()) {
        json::Array hs;
        for (const auto& [k, v] : t.headers) {
            json::Array pair;
            pair.emplace_back(k);
            pair.emplace_back(v);
            hs.emplace_back(std::move(pair));
        }
        obj["headers"] = std::move(hs);
    }

    // Never persist or export cookie, authorization, final_url, resolved_url, module_headers, module_mirrors
    if (!for_export) {
        if (t.error) obj["error"] = *t.error;
        json::Array segs;
        for (const auto& s : t.segments) {
            json::Object so;
            so["start"] = s.start;
            so["pos"] = s.pos;
            so["end"] = s.end;
            segs.emplace_back(std::move(so));
        }
        obj["segments"] = std::move(segs);
    }
    return json::Value(std::move(obj));
}

namespace {

template <typename Int>
void append_int(std::string& out, Int v) {
    char buf[24];
    const auto res = std::to_chars(buf, buf + sizeof(buf), v);
    out.append(buf, static_cast<std::size_t>(res.ptr - buf));
}

}  // namespace

// Writes exactly json::dump_compact(task_to_json(t, false)) without building the
// json::Value tree (about 50 heap nodes per task). Keys must stay in the sorted order
// std::map gives task_to_json, with the same value types: a field added to one must
// be added to the other.
void append_task_state_json(std::string& out, const Task& t) {
    bool first = true;
    auto key = [&](std::string_view k) {
        if (!first) out.push_back(',');
        first = false;
        out.push_back('"');
        out.append(k);
        out.append("\":");
    };
    auto str = [&](std::string_view s) { json::append_quoted(out, s); };
    auto boolean = [&](bool b) { out.append(b ? "true" : "false"); };

    out.push_back('{');
    key("added");
    append_int(out, t.added);
    key("category");
    append_int(out, static_cast<std::int64_t>(t.category));
    if (t.checksum) {
        key("checksum");
        out.append("{\"algo\":");
        str(algo_name(t.checksum->algo));
        out.append(",\"expected\":");
        str(t.checksum->expected);
        out.append(",\"source\":");
        str(t.checksum->source);
        out.push_back('}');
    }
    key("conflict");
    append_int(out, static_cast<std::uint64_t>(t.conflict));
    key("connections");
    append_int(out, static_cast<std::uint64_t>(t.connections));
    key("dir");
    str(t.dir.string());
    if (t.error) {
        key("error");
        str(*t.error);
    }
    if (t.etag) {
        key("etag");
        str(*t.etag);
    }
    key("file_name");
    str(t.file_name);
    key("had_cookie");
    boolean(t.had_cookie);
    if (!t.headers.empty()) {
        key("headers");
        out.push_back('[');
        for (std::size_t i = 0; i < t.headers.size(); ++i) {
            if (i > 0) out.push_back(',');
            out.push_back('[');
            str(t.headers[i].first);
            out.push_back(',');
            str(t.headers[i].second);
            out.push_back(']');
        }
        out.push_back(']');
    }
    key("id");
    append_int(out, t.id);
    key("kind");
    append_int(out, static_cast<std::uint64_t>(t.kind));
    if (t.last_modified) {
        key("last_modified");
        str(*t.last_modified);
    }
    if (!t.mirrors.empty()) {
        key("mirrors");
        out.push_back('[');
        for (std::size_t i = 0; i < t.mirrors.size(); ++i) {
            if (i > 0) out.push_back(',');
            str(t.mirrors[i]);
        }
        out.push_back(']');
    }
    key("priority");
    append_int(out, static_cast<std::int64_t>(t.priority));
    if (t.referer) {
        key("referer");
        str(*t.referer);
    }
    key("resumable");
    boolean(t.resumable);
    key("segments");
    out.push_back('[');
    for (std::size_t i = 0; i < t.segments.size(); ++i) {
        const Seg& s = t.segments[i];
        if (i > 0) out.push_back(',');
        out.append("{\"end\":");
        append_int(out, s.end);
        out.append(",\"pos\":");
        append_int(out, s.pos);
        out.append(",\"start\":");
        append_int(out, s.start);
        out.push_back('}');
    }
    out.push_back(']');
    key("speed_limit");
    append_int(out, t.speed_limit);
    key("status");
    append_int(out, static_cast<std::uint64_t>(t.status));
    if (t.suggested_name) {
        key("suggested_name");
        str(*t.suggested_name);
    }
    if (t.total) {
        key("total");
        append_int(out, *t.total);
    }
    key("url");
    str(t.url);
    if (t.user_agent) {
        key("user_agent");
        str(*t.user_agent);
    }
    out.push_back('}');
}

Task task_from_json(const json::Value& v) {
    Task t;
    if (!v.is_object()) return t;
    if (const auto* x = v.get("id"); x && x->as_u64()) t.id = *x->as_u64();
    if (const auto* x = v.get("url"); x && x->as_string()) t.url = std::string(*x->as_string());
    if (const auto* x = v.get("kind"); x && x->as_u64() && *x->as_u64() <= 2) {
        t.kind = static_cast<DownloadKind>(*x->as_u64());
    }
    // Text that is not valid UTF-8 cannot name a Windows directory (the conversion
    // throws); the task then has no directory and the caller supplies the default.
    if (const auto* x = v.get("dir"); x && x->as_string() && is_valid_utf8(*x->as_string())) {
        t.dir = path_from_utf8(*x->as_string());
    }
    if (const auto* x = v.get("file_name"); x && x->as_string()) t.file_name = std::string(*x->as_string());
    if (const auto* x = v.get("total"); x && x->as_u64()) t.total = *x->as_u64();
    if (const auto* x = v.get("etag"); x && x->as_string()) t.etag = std::string(*x->as_string());
    if (const auto* x = v.get("last_modified"); x && x->as_string()) t.last_modified = std::string(*x->as_string());
    if (const auto* x = v.get("resumable"); x && x->as_bool()) t.resumable = *x->as_bool();
    if (const auto* x = v.get("status"); x && x->as_u64() && *x->as_u64() <= 5) {
        t.status = static_cast<Status>(*x->as_u64());
    }
    if (const auto* x = v.get("connections"); x && x->as_u64()) {
        t.connections = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(*x->as_u64(), 1, 32));
    }
    if (const auto* x = v.get("speed_limit"); x && x->as_u64()) t.speed_limit = *x->as_u64();
    if (const auto* x = v.get("priority"); x && x->as_i64()) t.priority = static_cast<std::int32_t>(*x->as_i64());
    if (const auto* x = v.get("category"); x && x->as_i64() && *x->as_i64() >= 0 && *x->as_i64() <= 6) {
        t.category = static_cast<Category>(*x->as_i64());
    }
    if (const auto* x = v.get("added"); x && x->as_i64()) t.added = *x->as_i64();
    if (const auto* x = v.get("conflict"); x && x->as_u64() && *x->as_u64() <= 2) {
        t.conflict = static_cast<ConflictPolicy>(*x->as_u64());
    }
    if (const auto* x = v.get("had_cookie"); x && x->as_bool()) t.had_cookie = *x->as_bool();
    if (const auto* x = v.get("error"); x && x->as_string()) t.error = std::string(*x->as_string());
    if (const auto* x = v.get("referer"); x && x->as_string()) t.referer = std::string(*x->as_string());
    if (const auto* x = v.get("suggested_name"); x && x->as_string()) {
        t.suggested_name = std::string(*x->as_string());
    }
    if (const auto* x = v.get("user_agent"); x && x->as_string()) t.user_agent = std::string(*x->as_string());
    if (const auto* cs = v.get("checksum"); cs && cs->is_object()) {
        const auto* a = cs->get("algo");
        const auto* e = cs->get("expected");
        if (a && a->as_string() && e && e->as_string()) {
            if (const auto parsed_algo = parse_algo(*a->as_string())) {
                Checksum c{*parsed_algo, std::string(*e->as_string()), "user"};
                if (const auto* src = cs->get("source"); src && src->as_string()) {
                    c.source = std::string(*src->as_string());
                }
                t.checksum = std::move(c);
            }
        }
    }
    if (const auto* ms = v.get("mirrors"); ms && ms->as_array()) {
        for (const auto& m : *ms->as_array()) {
            if (m.as_string()) t.mirrors.emplace_back(*m.as_string());
        }
    }
    if (const auto* headers = v.get("headers")) {
        if (auto parsed = headers_from_json(*headers); parsed && validate_headers(*parsed)) {
            t.headers = std::move(*parsed);
        }
    }
    if (const auto* segs = v.get("segments"); segs && segs->as_array()) {
        for (const auto& sv : *segs->as_array()) {
            if (!sv.is_object()) continue;
            const auto* s = sv.get("start");
            const auto* p = sv.get("pos");
            const auto* e = sv.get("end");
            if (s && s->as_u64() && p && p->as_u64() && e && e->as_u64()) {
                t.segments.push_back(Seg{*s->as_u64(), *p->as_u64(), *e->as_u64(), false});
            }
        }
    }
    // Progress that does not tile the file cannot be resumed from; start over instead.
    // A completed task keeps whatever it recorded: its segments only feed the size shown.
    const bool finished = t.status == Status::Completed;
    if (!finished && t.total && !t.segments.empty() &&
        !verify_segment_layout(t.segments, *t.total)) {
        t.segments.clear();
        t.resumable = false;
    }
    if (!finished && !t.total) {
        t.resumable = false;
        if (t.segments.size() != 1 || t.segments.front().start != 0 ||
            t.segments.front().end != kUnknownEnd) {
            t.segments.clear();
        }
    }
    return t;
}

json::Value snapshot_to_json(const Snapshot& s) {
    json::Object obj;
    obj["id"] = s.id;
    obj["url"] = s.url;
    obj["name"] = s.name;
    obj["path"] = s.path.string();
    if (s.total) obj["total"] = *s.total;
    else obj["total"] = nullptr;
    obj["downloaded"] = s.downloaded;
    obj["speed"] = s.speed;
    if (s.eta) obj["eta"] = *s.eta;
    else obj["eta"] = nullptr;
    obj["status"] = std::string(status_name(s.status));
    obj["category"] = std::string(category_folder(s.category));
    if (s.error) obj["error"] = *s.error;
    obj["connections"] = static_cast<std::uint64_t>(s.connections);
    obj["active_connections"] = static_cast<std::uint64_t>(s.active_connections);
    obj["speed_limit"] = s.speed_limit;
    obj["priority"] = static_cast<std::int64_t>(s.priority);
    obj["resumable"] = s.resumable;
    if (s.verification) {
        json::Object vo;
        vo["state"] = std::string(verify_state_name(s.verification->state));
        if (s.verification->algo) vo["algo"] = std::string(algo_name(*s.verification->algo));
        vo["expected"] = s.verification->expected;
        vo["actual"] = s.verification->actual;
        vo["source"] = s.verification->source;
        obj["verification"] = std::move(vo);
    }
    return json::Value(std::move(obj));
}

Manager::Manager(std::filesystem::path state_dir, std::shared_ptr<IHttpClient> http)
    : state_dir_(std::move(state_dir)),
      http_(http ? std::move(http) : std::shared_ptr<IHttpClient>(make_native_http_client())),
      settings_(Settings::load(state_dir_ / "settings.json")),
      global_limiter_(std::make_shared<RateLimiter>(settings_.effective_global_limit())) {
    std::error_code ec;
    std::filesystem::create_directories(state_dir_, ec);
    modules_ = modules::Registry::load(settings_.modules, modules::modules_dir_for(state_dir_));
    load_tasks();
    ticker_ = std::jthread([this](std::stop_token st) { tick_loop(st); });
}

Manager::~Manager() noexcept {
    shutdown();
}

void Manager::set_on_change(std::function<void()> cb) {
    std::lock_guard lock(cb_mu_);
    on_change_ = std::move(cb);
}

void Manager::notify_change() {
    std::function<void()> cb;
    {
        std::lock_guard lock(cb_mu_);
        cb = on_change_;
    }
    if (cb) cb();
}

void Manager::load_tasks() {
    const auto path = state_dir_ / "downloads.json";
    std::ifstream in(path);
    if (!in) return;
    std::ostringstream oss;
    oss << in.rdbuf();
    const auto parsed = json::parse(oss.str());
    if (!parsed || !parsed.value->is_array()) {
        std::error_code ec;
        std::filesystem::rename(path, path.string() + ".corrupt", ec);
        return;
    }
    std::uint64_t max_id = 0;
    for (const auto& item : *parsed.value->as_array()) {
        Task t = task_from_json(item);
        if (t.url.empty()) continue;
        if (t.status == Status::Downloading || t.status == Status::Verifying) {
            t.status = Status::Queued;
        }
        // Never resolve a download against the working directory.
        if (t.dir.empty()) t.dir = settings_.download_dir;
        max_id = std::max(max_id, t.id);
        auto e = std::make_unique<Entry>();
        e->task = std::make_shared<Task>(std::move(t));
        e->task_mu = std::make_shared<std::mutex>();
        e->limiter = std::make_shared<RateLimiter>(e->task->speed_limit);
        e->last_bytes = e->task->downloaded();
        entries_.push_back(std::move(e));
    }
    next_id_.store(max_id + 1, std::memory_order_relaxed);
}

Settings Manager::settings() const {
    std::lock_guard lock(settings_mu_);
    return settings_;
}

std::optional<std::string> Manager::set_settings(Settings s) {
    s.modules = synced_modules(s.modules.enabled);
    return apply_settings(std::move(s));
}

std::optional<std::string> Manager::apply_settings(Settings s) {
    if (auto err = s.validate()) return err;
    {
        std::lock_guard lock(settings_mu_);
        settings_ = std::move(s);
        global_limiter_->set_rate(settings_.effective_global_limit());
        (void)settings_.save(state_dir_ / "settings.json");
    }
    reload_modules();
    dispatch();
    notify_change();
    return std::nullopt;
}

ModuleSettings Manager::synced_modules(std::optional<bool> enabled) const {
    ModuleSettings m = settings().modules;
    const bool wish = enabled.value_or(m.enabled);
    const auto path = state_dir_ / "settings.json";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        m.enabled = wish;
        return m;
    }
    const ModuleSettings disk = Settings::load(path).modules;
    std::erase_if(m.approved, [&](const auto& kv) {
        const auto it = disk.approved.find(kv.first);
        return it == disk.approved.end() || it->second != kv.second;
    });
    // The app writes settings.json itself, so a difference means an outside change.
    m.enabled = (disk.enabled != m.enabled && !disk.enabled) ? false : wish;
    return m;
}

void Manager::reload_modules() {
    auto registry = modules::Registry::load(settings().modules, modules::modules_dir_for(state_dir_));
    std::lock_guard lock(modules_mu_);
    modules_ = std::move(registry);
}

std::shared_ptr<const modules::Registry> Manager::module_registry() const {
    std::lock_guard lock(modules_mu_);
    return modules_;
}

std::vector<modules::ModuleInfo> Manager::modules() {
    reload_modules();
    return module_registry()->list();
}

std::filesystem::path Manager::modules_dir() const {
    return modules::modules_dir_for(state_dir_);
}

Result<modules::ManifestSummary> Manager::approve_module(
    std::string_view id, std::optional<std::string_view> expected_sha256) {
    Settings s = settings();
    s.modules = synced_modules(std::nullopt);
    auto summary = modules::approve(s.modules, modules_dir(), id, expected_sha256);
    if (!summary) return summary;
    if (auto err = apply_settings(std::move(s))) return Result<modules::ManifestSummary>::err(*err);
    return summary;
}

Result<void> Manager::revoke_module(std::string_view id) {
    Settings s = settings();
    s.modules = synced_modules(std::nullopt);
    if (auto r = modules::revoke(s.modules, id); !r) return Result<void>::err(r.error());
    if (auto err = apply_settings(std::move(s))) return Result<void>::err(*err);
    return Result<void>::ok();
}

Result<void> Manager::set_modules_enabled(bool enabled) {
    Settings s = settings();
    s.modules = synced_modules(enabled);
    if (auto err = apply_settings(std::move(s))) return Result<void>::err(*err);
    return Result<void>::ok();
}

bool Manager::has_unfinished_url_locked(const std::string& url) const {
    for (const auto& e : entries_) {
        std::lock_guard tl(*e->task_mu);
        if (e->task->url == url && e->task->status != Status::Completed) return true;
    }
    return false;
}

Result<std::uint64_t> Manager::try_add(NewDownload d) {
    auto added = add_entry(std::move(d), settings(), nullptr);
    if (!added) return added;
    dispatch();
    save_now();
    notify_change();
    return added;
}

Result<std::uint64_t> Manager::add_entry(NewDownload d, const Settings& cfg, UrlIndex* index) {
    if (auto v = validate_source(d.url); !v) {
        return Result<std::uint64_t>::err(v.error());
    }
    if (auto h = validate_headers(d.headers); !h) {
        return Result<std::uint64_t>::err(h.error());
    }
    // These four become request header lines verbatim ("Referer: <value>\r\n"), so a CR
    // or LF would inject headers of the caller's choosing (IPC and the remote API pass
    // them through from their clients).
    for (const auto& [field, value] : {std::pair{"referer", &d.referer}, std::pair{"user agent", &d.user_agent},
                                       std::pair{"cookie", &d.cookie}, std::pair{"authorization", &d.authorization}}) {
        if (value->has_value() && (*value)->find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
            return Result<std::uint64_t>::err(std::string("invalid header value: control character in ") + field);
        }
    }

    const auto github_repo = protocols::sites::github_repo_ref(d.url);
    {
        std::lock_guard lock(entries_mu_);
        if (d.unique) {
            bool duplicate = false;
            if (index) {
                // Rebuild when another thread added or removed tasks since the last call.
                if (index->entry_count != entries_.size()) {
                    index->urls.clear();
                    for (const auto& e : entries_) {
                        std::lock_guard tl(*e->task_mu);
                        if (e->task->status != Status::Completed) index->urls.insert(e->task->url);
                    }
                    index->entry_count = entries_.size();
                }
                // A hit is confirmed by the exact scan: the task may have completed since.
                duplicate = index->urls.contains(d.url) && has_unfinished_url_locked(d.url);
            } else {
                duplicate = has_unfinished_url_locked(d.url);
            }
            if (duplicate) {
                return Result<std::uint64_t>::err("duplicate: download already exists for " + d.url);
            }
        }
        if (index) index->urls.insert(d.url);

        // Zero means the id space is used up (a loaded queue held UINT64_MAX): never wrap.
        if (next_id_.load(std::memory_order_relaxed) == 0) {
            return Result<std::uint64_t>::err("download ID space exhausted");
        }
        auto t = std::make_shared<Task>();
        t->id = next_id_.fetch_add(1, std::memory_order_relaxed);
        t->url = std::move(d.url);
        t->kind = d.kind;
        t->suggested_name = std::move(d.suggested_name);
        const std::string guess_name = t->suggested_name.value_or(
            github_repo ? github_repo->repo + ".zip" : name_from_url(t->url));
        t->category = github_repo ? Category::Archive : category_from_name(guess_name);
        t->dir = (d.dir && !d.dir->empty()) ? *d.dir : cfg.folder_for_name(guess_name, t->category);
        t->connections = std::clamp(d.connections.value_or(cfg.max_connections), 1U, 32U);
        t->speed_limit = d.speed_limit.value_or(cfg.per_download_limit);
        t->checksum = std::move(d.checksum);
        t->priority = d.priority;
        t->added = unix_timestamp_now();
        t->referer = std::move(d.referer);
        t->cookie = std::move(d.cookie);
        t->had_cookie = t->cookie.has_value() && !t->cookie->empty();
        t->authorization = std::move(d.authorization);
        t->headers = std::move(d.headers);
        t->user_agent = std::move(d.user_agent);
        t->mirrors = std::move(d.mirrors);
        t->checksum_urls = std::move(d.checksum_urls);
        t->conflict = d.conflict.value_or(cfg.conflict);
        t->status = d.start ? Status::Queued : Status::Paused;

        const std::uint64_t id = t->id;
        auto e = std::make_unique<Entry>();
        e->limiter = std::make_shared<RateLimiter>(t->speed_limit);
        e->task = std::move(t);
        e->task_mu = std::make_shared<std::mutex>();
        entries_.push_back(std::move(e));
        if (index) index->entry_count = entries_.size();
        return Result<std::uint64_t>::ok(id);
    }
}

void Manager::start(std::uint64_t id) {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->id == id && status_is_startable(e->task->status)) {
                e->task->status = Status::Queued;
                e->task->error.reset();
            }
        }
    }
    dispatch();
    notify_change();
}

void Manager::pause(std::uint64_t id) {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->id == id) {
                if (e->task->status == Status::Queued) {
                    e->task->status = Status::Paused;
                } else if (e->task->status == Status::Downloading ||
                           e->task->status == Status::Verifying) {
                    e->cancel.request_stop();
                    e->task->status = Status::Paused;
                }
            }
        }
    }
    notify_change();
}

void Manager::start_all() {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (status_is_startable(e->task->status)) {
                e->task->status = Status::Queued;
                e->task->error.reset();
            }
        }
    }
    dispatch();
    notify_change();
}

void Manager::pause_all() {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (status_is_active(e->task->status)) {
                e->cancel.request_stop();
                e->task->status = Status::Paused;
            }
        }
    }
    notify_change();
}

void Manager::remove(std::uint64_t id, bool delete_file) {
    std::unique_ptr<Entry> removed;
    std::filesystem::path fpath;
    std::filesystem::path ppath;
    {
        std::lock_guard lock(entries_mu_);
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            std::lock_guard tl(*(*it)->task_mu);
            if ((*it)->task->id == id) {
                (*it)->cancel.request_stop();
                fpath = (*it)->task->final_path();
                ppath = (*it)->task->part_path();
                removed = std::move(*it);
                entries_.erase(it);
                break;
            }
        }
    }
    if (removed && removed->worker.joinable()) {
        removed->worker.join();
    }
    if (removed && delete_file) {
        std::error_code ec;
        std::filesystem::remove(fpath, ec);
        std::filesystem::remove(ppath, ec);
    }
    save_now();
    dispatch();
    notify_change();
}

std::size_t Manager::clear_completed() {
    std::size_t count = 0;
    {
        std::lock_guard lock(entries_mu_);
        auto it = std::remove_if(entries_.begin(), entries_.end(), [&](const auto& e) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->status == Status::Completed) {
                ++count;
                return true;
            }
            return false;
        });
        entries_.erase(it, entries_.end());
    }
    if (count > 0) {
        save_now();
        notify_change();
    }
    return count;
}

void Manager::set_priority(std::uint64_t id, std::int32_t priority) {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->id == id) {
                e->task->priority = priority;
                break;
            }
        }
    }
    notify_change();
}

void Manager::set_speed_limit(std::uint64_t id, std::uint64_t bps) {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->id == id) {
                e->task->speed_limit = bps;
                e->limiter->set_rate(bps);
                break;
            }
        }
    }
    notify_change();
}

void Manager::set_connections(std::uint64_t id, std::uint32_t count) {
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->id == id) {
                e->task->connections = std::clamp(count, 1U, 32U);
                break;
            }
        }
    }
    notify_change();
}

namespace {

// Caller holds entries_mu_ and the task's mutex. `cache` is the entry's PathCache
// (a template only because the type is private to Manager).
template <typename PathCache>
Snapshot make_snapshot(const Task& t, double speed, PathCache& cache) {
    Snapshot s;
    s.id = t.id;
    s.url = t.url;
    s.name = t.display_name();
    if (cache.name != s.name || cache.dir != t.dir.native()) {
        cache.dir = t.dir.native();
        cache.name = s.name;
        cache.path = t.dir / s.name;  // == t.final_path()
    }
    s.path = cache.path;
    s.total = t.total;
    s.downloaded = t.downloaded();
    s.speed = (t.status == Status::Downloading) ? speed : 0.0;
    if (s.total && s.speed > 1.0 && *s.total > s.downloaded) {
        s.eta = static_cast<std::uint64_t>(
            static_cast<double>(*s.total - s.downloaded) / s.speed);
    }
    s.status = t.status;
    s.category = t.category;
    s.error = t.error;
    s.segments.reserve(t.segments.size());
    for (const auto& seg : t.segments) {
        s.segments.emplace_back(seg.start, seg.pos, seg.end);
        if (seg.busy) ++s.active_connections;
    }
    s.connections = t.connections;
    s.speed_limit = t.speed_limit;
    s.priority = t.priority;
    s.resumable = t.resumable;
    s.verification = t.verification;
    if (t.total && *t.total > 0 && t.verify_done) {
        s.verify_progress = static_cast<float>(
            static_cast<double>(t.verify_done->load(std::memory_order_relaxed)) /
            static_cast<double>(*t.total));
    }
    s.kind = t.kind;
    s.log = t.log;
    return s;
}

}  // namespace

std::vector<Snapshot> Manager::snapshots() const {
    std::vector<Snapshot> out;
    std::lock_guard lock(entries_mu_);
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
        std::lock_guard tl(*e->task_mu);
        out.push_back(make_snapshot(*e->task, e->speed, e->path_cache));
    }
    return out;
}

std::optional<Snapshot> Manager::snapshot(std::uint64_t id) const {
    // Builds only the requested snapshot instead of copying the whole queue.
    std::lock_guard lock(entries_mu_);
    for (const auto& e : entries_) {
        std::lock_guard tl(*e->task_mu);
        if (e->task->id == id) return make_snapshot(*e->task, e->speed, e->path_cache);
    }
    return std::nullopt;
}

std::string Manager::export_queue() const {
    json::Object root;
    root["schema"] = static_cast<std::uint64_t>(1);
    json::Array arr;
    {
        std::lock_guard lock(entries_mu_);
        for (const auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->status != Status::Completed) {
                arr.push_back(task_to_json(*e->task, true));
            }
        }
    }
    root["downloads"] = std::move(arr);
    return json::dump_pretty(json::Value(std::move(root)));
}

Result<ImportReport> Manager::import_queue(std::string_view json_text, bool start) {
    const auto parsed = json::parse(json_text);
    if (!parsed || !parsed.value->is_object()) {
        return Result<ImportReport>::err("invalid import JSON");
    }
    const auto* schema = parsed.value->get("schema");
    if (!schema || !schema->as_u64() || *schema->as_u64() != 1) {
        return Result<ImportReport>::err("unsupported import schema version");
    }
    const auto* dls = parsed.value->get("downloads");
    if (!dls || !dls->as_array()) {
        return Result<ImportReport>::err("missing downloads array");
    }
    if (dls->as_array()->size() > 10000) {
        return Result<ImportReport>::err("import exceeds 10,000 items limit");
    }
    // Each item used to go through try_add, which rewrote downloads.json and scanned the
    // whole queue for duplicates per item: quadratic in the queue size. The queue is now
    // saved once, after the last item, before this returns.
    const Settings cfg = settings();
    UrlIndex index;
    ImportReport rep;
    for (const auto& item : *dls->as_array()) {
        Task t = task_from_json(item);
        NewDownload nd;
        nd.url = t.url;
        nd.kind = t.kind;
        if (!t.dir.empty()) nd.dir = t.dir;
        nd.suggested_name = t.suggested_name;
        nd.connections = t.connections;
        nd.speed_limit = t.speed_limit;
        nd.checksum = t.checksum;
        nd.priority = t.priority;
        nd.referer = t.referer;
        nd.headers = t.headers;
        nd.user_agent = t.user_agent;
        nd.mirrors = t.mirrors;
        nd.conflict = t.conflict;
        nd.start = start;
        nd.unique = true;
        auto added = add_entry(std::move(nd), cfg, &index);
        if (added) {
            rep.added.push_back(added.value());
            // Started items are dispatched as they arrive, in the same order as before.
            if (start) dispatch();
        } else {
            rep.skipped.emplace_back(t.url, added.error());
        }
    }
    if (!rep.added.empty()) {
        save_now();
        notify_change();
    }
    return Result<ImportReport>::ok(std::move(rep));
}

void Manager::save_now() {
    std::lock_guard sl(save_mu_);
    std::string bytes;
    {
        std::lock_guard lock(entries_mu_);
        bytes.reserve(last_saved_bytes_.size() + 1024);
        bytes.push_back('[');
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            if (i > 0) bytes.push_back(',');
            std::lock_guard tl(*entries_[i]->task_mu);
            append_task_state_json(bytes, *entries_[i]->task);
        }
        bytes.push_back(']');
    }
    if (bytes == last_saved_bytes_) return;

    const auto path = state_dir_ / "downloads.json";
    const auto tmp = state_dir_ / "downloads.json.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) return;
    }
    // Never remove the existing queue file: a failed rename must leave it in place.
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (!ec) {
        last_saved_bytes_ = bytes;
    }
}

void Manager::dispatch() {
    if (shut_down_.load(std::memory_order_acquire)) return;
    const Settings cfg = settings();
    std::lock_guard lock(entries_mu_);

    // Reap finished workers
    std::size_t running = 0;
    for (auto& e : entries_) {
        if (e->finished->load(std::memory_order_acquire)) {
            if (e->worker.joinable()) e->worker.join();
        } else {
            ++running;
        }
    }

    if (!cfg.schedule.allows_now()) {
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            if (e->task->status == Status::Downloading) {
                e->cancel.request_stop();
                e->task->status = Status::Queued;
            }
        }
        return;
    }

    const std::size_t max_c = std::max<std::size_t>(1, cfg.max_concurrent);
    if (running >= max_c) return;

    // Collect queued candidates sorted by (-priority, id)
    std::vector<Entry*> candidates;
    for (auto& e : entries_) {
        if (!e->finished->load(std::memory_order_acquire)) continue;
        std::lock_guard tl(*e->task_mu);
        if (e->task->status == Status::Queued) {
            candidates.push_back(e.get());
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Entry* a, const Entry* b) {
        std::scoped_lock sl(*a->task_mu, *b->task_mu);
        if (a->task->priority != b->task->priority) return a->task->priority > b->task->priority;
        return a->task->id < b->task->id;
    });

    for (Entry* e : candidates) {
        if (running >= max_c) break;
        e->cancel = std::stop_source{};
        e->finished->store(false, std::memory_order_release);

        auto task_ptr = e->task;
        auto mu_ptr = e->task_mu;
        auto lim_ptr = e->limiter;
        auto fin_ptr = e->finished;
        EngineCtx ctx;
        ctx.http = http_;
        ctx.global_limiter = global_limiter_;
        ctx.task_limiter = lim_ptr;
        ctx.retries = cfg.retries;
        ctx.auto_verify = cfg.auto_verify;
        ctx.proxy = cfg.proxy;
        ctx.stop = e->cancel.get_token();
        ctx.modules = module_registry();

        e->worker = std::jthread([this, task_ptr, mu_ptr, fin_ptr, ctx]() {
            const Outcome outcome = download_task(*task_ptr, *mu_ptr, ctx);
            std::optional<modules::HookEvent> event;
            {
                std::lock_guard tl(*mu_ptr);
                if (outcome == Outcome::Completed) {
                    event = modules::HookEvent::completed(*task_ptr);
                } else if (outcome == Outcome::Failed) {
                    event = modules::HookEvent::failed(
                        *task_ptr, task_ptr->error.value_or("download failed"));
                }
            }
            // Hooks run in the background and cannot change or delay the download.
            if (event && ctx.modules) (void)hooks_.notify(*ctx.modules, *event);
            fin_ptr->store(true, std::memory_order_release);
            notify_change();
        });
        ++running;
    }
}

void Manager::tick(double dt) {
    bool any_active = false;
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            std::lock_guard tl(*e->task_mu);
            const std::uint64_t cur = e->task->downloaded();
            const std::uint64_t delta = cur > e->last_bytes ? (cur - e->last_bytes) : 0;
            e->last_bytes = cur;
            if (e->task->status == Status::Downloading) {
                any_active = true;
                const double inst = dt > 0.0 ? (static_cast<double>(delta) / dt) : 0.0;
                e->speed = (e->speed == 0.0) ? inst : (e->speed * 0.6 + inst * 0.4);
            } else {
                e->speed = 0.0;
            }
        }
    }
    dispatch();
    if (any_active) notify_change();
}

void Manager::tick_loop(std::stop_token st) {
    auto last = std::chrono::steady_clock::now();
    int save_ticks = 0;
    while (!st.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (st.stop_requested()) break;
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - last).count();
        last = now;
        tick(dt);
        if (++save_ticks >= 6) {
            save_ticks = 0;
            save_now();
        }
    }
}

void Manager::shutdown() {
    if (shut_down_.exchange(true, std::memory_order_acq_rel)) return;
    ticker_.request_stop();
    if (ticker_.joinable()) ticker_.join();

    std::vector<std::unique_ptr<Entry>> to_join;
    {
        std::lock_guard lock(entries_mu_);
        for (auto& e : entries_) {
            e->cancel.request_stop();
        }
        to_join.swap(entries_);
    }
    for (auto& e : to_join) {
        if (e->worker.joinable()) e->worker.join();
    }
    {
        std::lock_guard lock(entries_mu_);
        entries_.swap(to_join);
    }
    hooks_.shutdown();
    save_now();
}

}  // namespace dlcore
