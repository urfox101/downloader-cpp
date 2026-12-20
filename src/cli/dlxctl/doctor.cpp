// dlxctl doctor: checks of the state folder, settings, token, endpoint, modules and binaries.
#include "dlxctl.hpp"

#include "dlcore/ipc.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/settings.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <utility>
#include <variant>

namespace dlxctl {

using namespace std::chrono_literals;

namespace {

struct Check {
    std::string id;
    std::string status;
    std::string message;
    std::optional<std::string> hint;

    Check&& with_hint(std::string h) && {
        hint = std::move(h);
        return std::move(*this);
    }
};

Check check(std::string id, std::string status, std::string message) {
    return Check{std::move(id), std::move(status), std::move(message), std::nullopt};
}

unsigned long current_pid() noexcept {
#ifdef _WIN32
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

std::optional<std::filesystem::path> current_exe_dir() {
    std::error_code ec;
#ifdef _WIN32
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0 || n >= buf.size()) return std::nullopt;
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
#else
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) return std::nullopt;
    return exe.parent_path();
#endif
}

// Creates and removes a probe file; the error carries the reason.
std::optional<std::string> not_writable(const std::filesystem::path& dir) {
    const auto probe = dir / (".dlx-doctor-" + std::to_string(current_pid()));
    {
        std::ofstream out(probe, std::ios::binary | std::ios::trunc);
        if (!out) return std::string("cannot create a file");
    }
    std::error_code ec;
    std::filesystem::remove(probe, ec);
    return std::nullopt;
}

Check state_dir_check(const std::filesystem::path& dir) {
    std::error_code ec;
    const std::string shown = dir.string();
    if (!std::filesystem::exists(dir, ec)) {
        return check("state-dir", "warn", shown + " does not exist yet")
            .with_hint("It is created on first use; set --data-dir or DOWNLOADER_STATE_DIR to "
                       "choose another.");
    }
    if (const auto e = not_writable(dir)) {
        return check("state-dir", "fail", shown + " is not writable: " + *e)
            .with_hint("Fix the permissions or point --data-dir / DOWNLOADER_STATE_DIR elsewhere.");
    }
    return check("state-dir", "ok", shown);
}

std::pair<Check, dlcore::Settings> settings_check(const std::filesystem::path& dir) {
    const auto path = dir / "settings.json";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return {check("settings", "ok", "settings.json readable (defaults when missing)"),
                dlcore::Settings::defaults()};
    }
    std::ifstream in(path, std::ios::binary);
    std::ostringstream oss;
    if (in) oss << in.rdbuf();
    const auto parsed = in ? json::parse(oss.str()) : json::ParseResult{};
    if (!parsed) {
        const std::string why = in ? parsed.error : std::string("cannot read the file");
        return {check("settings", "fail", "settings.json: " + why)
                    .with_hint("Repair or delete settings.json in the state directory."),
                dlcore::Settings::defaults()};
    }
    return {check("settings", "ok", "settings.json readable (defaults when missing)"),
            dlcore::Settings::from_json(*parsed.value)};
}

std::vector<Check> download_checks(std::filesystem::path folder) {
    if (folder.empty()) folder = dlcore::default_download_dir();
    std::vector<Check> out;
    std::error_code ec;
    const std::string shown = folder.string();
    if (!std::filesystem::exists(folder, ec)) {
        out.push_back(check("download-dir", "warn", shown + " does not exist yet")
                          .with_hint("It is created when the first download starts."));
    } else if (const auto e = not_writable(folder)) {
        out.push_back(check("download-dir", "fail", shown + " is not writable: " + *e)
                          .with_hint("Choose another folder with `dlxctl add --dir` or in the "
                                     "app settings."));
    } else {
        out.push_back(check("download-dir", "ok", shown));
    }
    constexpr std::uint64_t kLowSpace = 1ULL << 30U;
    if (const auto free_b = dlcore::free_space(folder)) {
        const std::string msg = dlcore::human_size(*free_b) + " free";
        if (*free_b < kLowSpace) {
            out.push_back(check("disk-space", "warn", msg)
                              .with_hint("Large downloads may be refused with `not enough disk "
                                         "space:`."));
        } else {
            out.push_back(check("disk-space", "ok", msg));
        }
    } else {
        out.push_back(check("disk-space", "ok", "free space unknown on this platform"));
    }
    return out;
}

Check remote_check(const std::string& endpoint, const std::optional<std::string>& token) {
    const auto base = parse_endpoint(endpoint);
    if (!base) return check("remote", "fail", base.error().message).with_hint("Fix --endpoint.");
    const auto resp = http_exchange("GET", base.value() + "/version", token, std::nullopt, 2s, false);
    if (!resp) {
        return check("remote", "warn", "no manager listening at " + endpoint)
            .with_hint("Start one with `dlxctl serve` (or enable remote control in the app).");
    }
    const int code = resp.value().status;
    if (code >= 200 && code < 300) {
        return check("remote", "ok",
                     endpoint + (token ? " reachable, token accepted" : " reachable"));
    }
    if (code == 401 || code == 403) {
        if (!token) {
            return check("remote", "warn", endpoint + " reachable; no token to test")
                .with_hint("Set DOWNLOADER_REMOTE_TOKEN.");
        }
        return check("remote", "fail", endpoint + " rejected the token")
            .with_hint("Use the token the manager was started with (DOWNLOADER_REMOTE_TOKEN).");
    }
    return check("remote", "warn", endpoint + " answered HTTP " + std::to_string(code));
}

Check native_host_check(const std::filesystem::path& state_dir) {
    using dlcore::browser::BrowserKind;
    struct Named {
        BrowserKind kind;
        std::string_view name;
    };
    static constexpr Named browsers[] = {
        {BrowserKind::Chrome, "Chrome"}, {BrowserKind::Brave, "Brave"}, {BrowserKind::Edge, "Edge"}};
    std::vector<std::string> registered;
    std::vector<std::string> issues;
    for (const auto& b : browsers) {
        const auto st = dlcore::browser::check_registration(state_dir, b.kind);
        std::error_code ec;
        if (st.registered) {
            registered.emplace_back(b.name);
        } else if (!st.manifest_path.empty() && std::filesystem::exists(st.manifest_path, ec)) {
            issues.push_back(std::string(b.name) + ": " +
                             (st.detail.empty() ? std::string("host path missing") : st.detail));
        }
    }
    const auto join = [](const std::vector<std::string>& parts, std::string_view sep) {
        std::string out;
        for (const auto& s : parts) {
            if (!out.empty()) out += sep;
            out += s;
        }
        return out;
    };
    if (!issues.empty()) {
        return check("native-host", "warn", join(issues, "; "))
            .with_hint("Register the connector again from the app's browser settings.");
    }
    if (registered.empty()) {
        return check("native-host", "warn", "no browser connector registered")
            .with_hint("Optional: register it from the app's browser settings.");
    }
    return check("native-host", "ok", "registered for " + join(registered, ", "));
}

Check binaries_check() {
    const auto dir = current_exe_dir();
    if (!dir) return check("binaries", "warn", "cannot locate this executable");
#ifdef _WIN32
    constexpr std::string_view kExeSuffix = ".exe";
#else
    constexpr std::string_view kExeSuffix;
#endif
    const auto found = [&](std::string_view base) {
        std::error_code ec;
        return std::filesystem::is_regular_file(*dir / (std::string(base) + std::string(kExeSuffix)),
                                                ec);
    };
    std::string message = "dlxctl " + std::string(dlcore::kAppVersion);
    std::string missing;
    for (const std::string_view base : {"dlx", "downloader-host"}) {
        if (found(base)) {
            message += ", " + std::string(base);
        } else {
            if (!missing.empty()) missing += ", ";
            missing += base;
        }
    }
    message += found("downloader-gui") ? ", downloader-gui (GUI)"
                                       : ", downloader-gui (GUI, not installed)";
    message += " in " + dir->string();
    if (missing.empty()) return check("binaries", "ok", message);
    return check("binaries", "warn", message + "; missing " + missing)
        .with_hint("Keep dlx, dlxctl and downloader-host in the same folder.");
}

Check site_check(std::string id, const std::string& url) {
    const auto resp = http_exchange("GET", url, std::nullopt, std::nullopt, 5s, true);
    if (!resp) {
        return check(std::move(id), "warn", url + " unreachable: " + resp.error().message)
            .with_hint("Check connectivity, DNS or the proxy settings.");
    }
    return check(std::move(id), "ok",
                 url + " reachable (HTTP " + std::to_string(resp.value().status) + ")");
}

Check modules_check(const std::filesystem::path& state_dir, const dlcore::Settings& settings) {
    std::uint64_t approved = 0;
    std::uint64_t unapproved = 0;
    std::uint64_t broken = 0;
    for (const auto& m : dlcore::modules::list_modules(settings.modules,
                                                       dlcore::modules::modules_dir_for(state_dir))) {
        if (m.builtin) continue;
        if (m.problem) ++broken;
        else if (m.approved) ++approved;
        else ++unapproved;
    }
    const std::string msg = std::string(settings.modules.enabled ? "enabled" : "disabled") + ", " +
                            std::to_string(approved) + " approved, " + std::to_string(unapproved) +
                            " unapproved, " + std::to_string(broken) + " broken";
    if (broken > 0) {
        return check("modules", "warn", msg).with_hint("Run `dlxctl modules list` to see the problems.");
    }
    if (settings.modules.enabled && unapproved > 0) {
        return check("modules", "warn", msg)
            .with_hint("Unapproved modules do not run; `dlxctl modules approve ID` after reviewing them.");
    }
    return check("modules", "ok", msg);
}

}  // namespace

CliResult<Output> run_doctor(const Globals& g, const Parsed& p) {
    const auto dir = g.state_dir();
    std::vector<Check> checks;
    checks.push_back(state_dir_check(dir));
    auto [settings_result, settings] = settings_check(dir);
    checks.push_back(std::move(settings_result));
    for (auto& c : download_checks(settings.download_dir)) checks.push_back(std::move(c));
    checks.push_back(g.token ? check("token", "ok", "DOWNLOADER_REMOTE_TOKEN or --token present")
                             : check("token", "warn", "no token set")
                                   .with_hint("Set DOWNLOADER_REMOTE_TOKEN (`dlxctl generate-token` "
                                              "makes one)."));
    checks.push_back(remote_check(g.endpoint, g.token));
    checks.push_back(modules_check(dir, settings));
    checks.push_back(native_host_check(dir));
    checks.push_back(binaries_check());
    if (p.has("online")) {
        checks.push_back(site_check("net-youtube", "https://www.youtube.com"));
        checks.push_back(site_check("net-twitter-api", "https://api.x.com"));
        checks.push_back(site_check("net-twitter-syndication", "https://cdn.syndication.twimg.com"));
    }

    std::uint64_t ok = 0;
    std::uint64_t warn = 0;
    std::uint64_t fail = 0;
    for (const auto& c : checks) {
        if (c.status == "ok") ++ok;
        else if (c.status == "warn") ++warn;
        else ++fail;
    }
    if (g.json) {
        json::Array arr;
        for (const auto& c : checks) {
            json::Object o;
            o["id"] = c.id;
            o["status"] = c.status;
            o["message"] = c.message;
            if (c.hint) o["hint"] = *c.hint;
            arr.emplace_back(std::move(o));
        }
        json::Object summary;
        summary["ok"] = ok;
        summary["warn"] = warn;
        summary["fail"] = fail;
        json::Object data;
        data["version"] = std::string(dlcore::kAppVersion);
        data["checks"] = std::move(arr);
        data["summary"] = std::move(summary);
        if (fail == 0) {
            print_json(envelope_ok(json::Value(std::move(data))));
        } else {
            json::Value env =
                envelope_err({"doctor", std::to_string(fail) + " check(s) failed"});
            std::get<json::Object>(env.data)["data"] = json::Value(std::move(data));
            print_json(env);
        }
    } else {
        for (const auto& c : checks) {
            std::cout << std::left << std::setw(7) << ("[" + c.status + "]") << std::setw(17) << c.id
                      << ' ' << c.message << '\n';
            if (c.hint) std::cout << std::string(25, ' ') << "hint: " << *c.hint << '\n';
        }
        std::cout << ok << " ok, " << warn << " warn, " << fail << " fail\n" << std::flush;
    }
    return CliResult<Output>::ok(printed_output(fail > 0 ? kExitFailed : kExitOk));
}

}  // namespace dlxctl
