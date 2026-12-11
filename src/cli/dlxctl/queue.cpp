// dlxctl queue commands: the remote download API, --local and wait.
#include "dlxctl.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/task.hpp"

#include <fstream>
#include <sstream>
#include <thread>
#include <utility>

namespace dlxctl {

using namespace std::chrono_literals;

namespace {

std::optional<std::uint64_t> id_arg(const Parsed& p, std::string_view id) {
    const auto v = p.get(id);
    return v ? parse_number<std::uint64_t>(*v) : std::nullopt;
}

struct AddRequest {
    json::Object body;
    dlcore::NewDownload local;
};

// Validates `add` flags (shared by the remote and --local paths).
CliResult<AddRequest> build_add(const Parsed& p, bool local_start) {
    const auto fail = [](std::string msg) {
        return CliResult<AddRequest>::err({"invalid", std::move(msg)});
    };
    AddRequest out;
    const std::string url = *p.get("url");
    const bool video = p.has("video");
    const bool audio = p.has("audio");
    const char* kind = audio ? "Audio" : (video ? "Video" : "Auto");
    out.body["url"] = url;
    out.local.url = url;
    out.local.kind = audio ? dlcore::DownloadKind::Audio
                           : (video ? dlcore::DownloadKind::Video : dlcore::DownloadKind::Auto);
    if (const auto dir = p.get("dir")) {
        out.body["dir"] = *dir;
        out.local.dir = std::filesystem::path(*dir);
    } else {
        out.body["dir"] = nullptr;
    }
    out.body["start"] = !p.has("paused");
    out.local.start = local_start;
    out.body["kind"] = kind;
    if (p.has("unique")) {
        out.body["unique"] = true;
        out.local.unique = true;
    }
    if (const auto pr = p.get("priority")) {
        const auto n = parse_number<std::int32_t>(*pr);
        if (!n) return fail("invalid --priority value: " + *pr);
        out.body["priority"] = static_cast<std::int64_t>(*n);
        out.local.priority = *n;
    }
    if (const auto cs = p.get("checksum")) {
        auto guessed = dlcore::Checksum::guess(*cs);
        if (!guessed) {
            return fail(
                "--checksum must be a 32/40/64/128-character hex digest, optionally prefixed "
                "ALGO: or b2:");
        }
        out.body["checksum"] = *cs;
        out.local.checksum = std::move(*guessed);
    }
    if (const auto& raw_headers = p.all("header"); !raw_headers.empty()) {
        dlcore::HeaderList pairs;
        for (const auto& raw : raw_headers) {
            const auto colon = raw.find(':');
            if (colon == std::string::npos) {
                return fail("invalid header \"" + raw + "\": use NAME: VALUE");
            }
            std::string name = dlcore::trim_ascii(std::string_view(raw).substr(0, colon));
            if (name.empty()) return fail("invalid header \"" + raw + "\": the name is empty");
            pairs.emplace_back(std::move(name),
                               dlcore::trim_ascii(std::string_view(raw).substr(colon + 1)));
        }
        if (auto v = dlcore::validate_headers(pairs); !v) return fail(v.error());
        json::Array arr;
        for (const auto& [k, val] : pairs) arr.emplace_back(json::Array{k, val});
        out.body["headers"] = std::move(arr);
        out.local.headers = std::move(pairs);
    }
    if (const auto& mirrors = p.all("mirror"); !mirrors.empty()) {
        if (mirrors.size() > dlcore::kMaxMirrors) return fail("at most 8 --mirror URLs are allowed");
        json::Array arr;
        for (std::size_t i = 0; i < mirrors.size(); ++i) {
            const std::string m = dlcore::trim_ascii(mirrors[i]);
            const auto u = dlcore::parse_url(m);
            const std::string scheme = u ? dlcore::to_lower_ascii(u->scheme) : std::string();
            if (!u || (scheme != "http" && scheme != "https")) {
                return fail("mirror " + std::to_string(i + 1) + ": only http(s) URLs are allowed");
            }
            if (auto v = dlcore::validate_source(m); !v) {
                return fail("mirror " + std::to_string(i + 1) + ": " + v.error());
            }
            arr.emplace_back(m);
            out.local.mirrors.push_back(m);
        }
        out.body["mirrors"] = std::move(arr);
    }
    if (const auto oc = p.get("on-conflict")) {
        out.body["conflict"] = *oc;
        out.local.conflict = *oc == "skip"        ? dlcore::ConflictPolicy::Skip
                             : *oc == "overwrite" ? dlcore::ConflictPolicy::Overwrite
                                                  : dlcore::ConflictPolicy::Rename;
    }
    return CliResult<AddRequest>::ok(std::move(out));
}

CliResult<std::string> read_text_file(const std::string& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in) return CliResult<std::string>::err({"invalid", path + ": cannot open file"});
    std::ostringstream oss;
    oss << in.rdbuf();
    return CliResult<std::string>::ok(oss.str());
}

CliResult<void> write_text_file(const std::string& path, const std::string& text) {
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    out << text << '\n';
    out.flush();
    if (!out) return CliResult<void>::err({"error", path + ": cannot write file"});
    return CliResult<void>::ok();
}

}  // namespace

CliResult<Output> run_local(std::string_view cmd, const Globals& g, const Parsed& p) {
    dlcore::Manager mgr(g.state_dir());
    struct ShutdownGuard {
        dlcore::Manager& m;
        ~ShutdownGuard() { m.shutdown(); }
    } guard{mgr};

    if (cmd == "list") {
        json::Array arr;
        std::ostringstream human;
        const auto snaps = mgr.snapshots();
        for (const auto& s : snaps) {
            arr.push_back(dlcore::snapshot_to_json(s));
            human << "#" << s.id << " [" << dlcore::status_name(s.status) << "] " << s.name << " ("
                  << dlcore::human_size(s.downloaded);
            if (s.total) human << " / " << dlcore::human_size(*s.total);
            human << ")\n";
        }
        std::string text = snaps.empty() ? std::string("No downloads.") : human.str();
        if (!text.empty() && text.back() == '\n') text.pop_back();
        return CliResult<Output>::ok(make_output(json::Value(std::move(arr)), std::move(text)));
    }
    if (cmd == "add") {
        auto req = build_add(p, false);  // nothing runs locally: always queued paused
        if (!req) return CliResult<Output>::err(req.error());
        auto id = mgr.try_add(std::move(req.value().local));
        if (!id) return CliResult<Output>::err(error_from_message(id.error()));
        json::Object d;
        d["id"] = id.value();
        return CliResult<Output>::ok(
            make_output(json::Value(std::move(d)), "Added download #" + std::to_string(id.value())));
    }
    if (cmd == "export") {
        std::string exported = mgr.export_queue();
        if (const auto file = p.get("file")) {
            if (auto w = write_text_file(*file, exported); !w) return CliResult<Output>::err(w.error());
            return CliResult<Output>::ok(make_output(json::Value(*file), "Exported queue to " + *file));
        }
        json::Value data = parse_body(exported);
        return CliResult<Output>::ok(make_output(std::move(data), std::move(exported)));
    }
    // import
    auto text = read_text_file(*p.get("file"));
    if (!text) return CliResult<Output>::err(text.error());
    auto rep = mgr.import_queue(text.value(), p.has("start"));
    if (!rep) return CliResult<Output>::err({"invalid", rep.error()});
    json::Array added;
    for (const auto id : rep.value().added) added.emplace_back(id);
    json::Array skipped;
    for (const auto& [url, reason] : rep.value().skipped) {
        json::Object o;
        o["url"] = url;
        o["reason"] = reason;
        skipped.emplace_back(std::move(o));
    }
    json::Object d;
    d["added"] = std::move(added);
    d["skipped"] = std::move(skipped);
    return CliResult<Output>::ok(make_output(
        json::Value(std::move(d)),
        "Imported " + std::to_string(rep.value().added.size()) + " downloads (" +
            std::to_string(rep.value().skipped.size()) + " skipped)"));
}

CliResult<Output> run_wait(const Globals& g, const Parsed& p) {
    auto remote = remote_for(g);
    if (!remote) return CliResult<Output>::err(remote.error());
    std::vector<std::uint64_t> pending;
    for (const auto& s : p.all("ids")) {
        const auto id = parse_number<std::uint64_t>(s);
        if (!id) return CliResult<Output>::err({"invalid", "invalid download id: " + s});
        pending.push_back(*id);
    }
    std::optional<std::uint64_t> timeout_secs;
    if (const auto t = p.get("timeout")) {
        timeout_secs = parse_number<std::uint64_t>(*t);
        if (!timeout_secs) return CliResult<Output>::err({"invalid", "invalid --timeout value: " + *t});
    }
    const auto started = std::chrono::steady_clock::now();
    std::map<std::uint64_t, CliResult<std::string>> done;
    while (!pending.empty()) {
        std::vector<std::uint64_t> still;
        for (const auto id : pending) {
            auto text = call(remote.value(), "GET", "/downloads/" + std::to_string(id));
            if (!text) {
                done.insert_or_assign(id, CliResult<std::string>::err(text.error()));
                continue;
            }
            const json::Value snap = parse_body(text.value());
            std::string status;
            if (const auto* s = snap.get("status"); s != nullptr && s->as_string()) {
                status = std::string(*s->as_string());
            }
            const std::string lower = dlcore::to_lower_ascii(status);
            if (lower == "completed") {
                done.insert_or_assign(id, CliResult<std::string>::ok(status));
            } else if (lower == "error") {
                std::string message = "download failed";
                if (const auto* e = snap.get("error"); e != nullptr && e->as_string()) {
                    message = std::string(*e->as_string());
                }
                done.insert_or_assign(
                    id, CliResult<std::string>::err(error_from_message(std::move(message))));
            } else {
                still.push_back(id);
            }
        }
        if (still.empty()) break;
        if (timeout_secs &&
            std::chrono::steady_clock::now() - started >= std::chrono::seconds(*timeout_secs)) {
            for (const auto id : still) {
                done.insert_or_assign(
                    id, CliResult<std::string>::err(
                            {"timeout", "timed out waiting for download " + std::to_string(id)}));
            }
            break;
        }
        pending = std::move(still);
        std::this_thread::sleep_for(1s);
    }

    json::Array rows;
    std::string human;
    std::optional<CliError> worst;
    std::string failures;
    for (const auto& [id, res] : done) {
        if (res) {
            json::Object row;
            row["id"] = id;
            row["status"] = res.value();
            rows.emplace_back(std::move(row));
            human += std::to_string(id) + " " + res.value() + "\n";
            continue;
        }
        if (!worst || res.error().exit_code() > worst->exit_code()) worst = res.error();
        if (!failures.empty()) failures += "; ";
        failures += "#" + std::to_string(id) + ": " + res.error().message;
    }
    if (worst) return CliResult<Output>::err({worst->code, failures});
    if (!human.empty()) human.pop_back();
    return CliResult<Output>::ok(make_output(json::Value(std::move(rows)), std::move(human)));
}

CliResult<Output> run_remote(std::string_view cmd, const Globals& g, const Parsed& p) {
    // Remote commands with a single call.
    if (cmd == "list") return remote_simple(g, "GET", "/downloads");
    if (cmd == "start-all") return remote_simple(g, "POST", "/start-all");
    if (cmd == "pause-all") return remote_simple(g, "POST", "/pause-all");
    if (cmd == "status" || cmd == "start" || cmd == "pause" || cmd == "remove") {
        const auto id = id_arg(p, "id");
        if (!id) return CliResult<Output>::err({"invalid", "invalid download id: " + *p.get("id")});
        const std::string path = "/downloads/" + std::to_string(*id);
        if (cmd == "status") return remote_simple(g, "GET", path);
        if (cmd == "remove") return remote_simple(g, "DELETE", path);
        return remote_simple(g, "POST", path + "/" + std::string(cmd));
    }
    if (cmd == "add") {
        // A missing token is reported before invalid flags; the endpoint is parsed once.
        auto remote = remote_for(g);
        if (!remote) return CliResult<Output>::err(remote.error());
        auto req = build_add(p, true);
        if (!req) return CliResult<Output>::err(req.error());
        return remote_simple(remote.value(), "POST", "/downloads",
                             json::dump_compact(json::Value(std::move(req.value().body))));
    }
    if (cmd == "export") {
        auto out = remote_simple(g, "GET", "/export");
        if (!out) return out;
        if (const auto file = p.get("file")) {
            if (auto w = write_text_file(*file, out.value().human); !w) {
                return CliResult<Output>::err(w.error());
            }
            return CliResult<Output>::ok(make_output(json::Value(*file), "Exported queue to " + *file));
        }
        return out;
    }
    if (cmd == "import") {
        auto remote = remote_for(g);
        if (!remote) return CliResult<Output>::err(remote.error());
        const std::string file = *p.get("file");
        auto text = read_text_file(file);
        if (!text) return CliResult<Output>::err(text.error());
        if (const auto parsed = json::parse(text.value()); !parsed) {
            return CliResult<Output>::err({"invalid", file + ": " + parsed.error});
        }
        return remote_simple(remote.value(), "POST",
                             std::string("/import?start=") + (p.has("start") ? "1" : "0"),
                             std::move(text).value());
    }
    return CliResult<Output>::err({"invalid", "unknown command: " + std::string(cmd)});
}

}  // namespace dlxctl
