#include "dlcore/checksum.hpp"
#include "dlcore/engine.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/protocols/protocols.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/protocols/torrent.hpp"
#include "dlcore/util.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace {

std::stop_source g_stop;
std::atomic<bool> g_interrupted{false};

void handle_sigint(int) {
    g_interrupted.store(true, std::memory_order_release);
    g_stop.request_stop();
}

void emit_ndjson(const dlcore::json::Value& v) {
    std::cout << dlcore::json::dump_compact(v) << '\n';
    std::cout.flush();
}

std::string state_file_for_url(const std::filesystem::path& dir, std::string_view url) {
    std::ostringstream oss;
    oss << ".dlx-" << std::hex << std::setw(16) << std::setfill('0') << dlcore::fnv1a64(url) << ".json";
    return (dir / oss.str()).string();
}

void print_help() {
    std::cerr << "dlx " << dlcore::kAppVersion << " - Multi-connection C++20 downloader\n"
              << "Usage:\n"
              << "  dlx [OPTIONS] URL...\n"
              << "  dlx --tools [--json]\n"
              << "  dlx --schema\n\n"
              << "Options:\n"
              << "  -o, --dir DIR              Output directory (default: .)\n"
              << "  --out NAME                 Override output filename\n"
              << "  -c, --connections N        Connections per download, 1-32 (default: 8)\n"
              << "  -l, --limit SPEED          Speed limit, e.g. 500K, 2M (0 = unlimited)\n"
              << "  --verify auto|off|HASH     Integrity check (hex or b2:hex)\n"
              << "  --header \"NAME: VALUE\"     Extra HTTP header (max 16, 4 KiB)\n"
              << "  --user-agent TEXT          User-Agent header\n"
              << "  --referer URL              Referer header\n"
              << "  --on-conflict MODE         rename | overwrite | skip (default: rename)\n"
              << "  --mirror URL               HTTP(S) fallback mirror (max 8, single URL only)\n"
              << "  --proxy URL                HTTP/HTTPS proxy URL\n"
              << "  --retries N                Retries per connection (default: 5)\n"
              << "  --video / --audio          Media mode (mutually exclusive)\n"
              << "  --modules-dir DIR          Run approved external modules; DIR must be the state\n"
              << "                             folder's modules dir (see dlxctl modules)\n"
              << "  -q, --quiet                Suppress progress output\n"
              << "  --json                     Emit NDJSON events on stdout\n"
              << "  --tools                    List built-in engines\n"
              << "  --schema                   Print CLI JSON schema\n"
              << "  -h, --help                 Show this help\n";
}

void print_schema() {
    using namespace dlcore::json;
    Object s;
    s["name"] = "dlx";
    s["version"] = std::string(dlcore::kAppVersion);
    s["events"] = Array{"tools", "start", "progress", "done", "error", "summary"};
    Object codes;
    codes["0"] = "success";
    codes["1"] = "failed";
    codes["2"] = "invalid_usage";
    codes["3"] = "network";
    codes["4"] = "auth";
    codes["5"] = "verify";
    codes["6"] = "conflict";
    codes["7"] = "module";
    codes["130"] = "interrupted";
    s["exit_codes"] = std::move(codes);
    s["options"] = Array{"--dir", "--out", "--connections", "--limit", "--verify", "--header",
                         "--user-agent", "--referer", "--on-conflict", "--mirror", "--proxy",
                         "--retries", "--video", "--audio", "--modules-dir", "--quiet", "--json",
                         "--tools", "--schema", "--help"};
    Object mods;
    mods["option"] = "--modules-dir";
    const auto dir_u8 = dlcore::modules::modules_dir().u8string();
    mods["dir"] = std::string(dir_u8.begin(), dir_u8.end());
    mods["hook_events"] = Array{"completed", "failed"};
    mods["error_code"] = "module";
    s["modules"] = std::move(mods);
    std::cout << dump_pretty(Value(std::move(s))) << '\n';
}

}  // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, handle_sigint);
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // Arguments become paths and names, which the library treats as UTF-8; on Windows
    // argv is in the ANSI code page, where non-ASCII text made the path conversion throw.
    std::vector<std::string> args_utf8 = dlcore::utf8_args(argc, argv);
    std::vector<char*> argv_utf8;
    for (auto& a : args_utf8) argv_utf8.push_back(a.data());
    argv_utf8.push_back(nullptr);
    argv = argv_utf8.data();

    std::filesystem::path out_dir = ".";
    std::optional<std::string> out_name;
    std::uint32_t connections = 8;
    std::uint64_t speed_limit = 0;
    bool auto_verify = true;
    std::optional<dlcore::Checksum> explicit_checksum;
    dlcore::HeaderList headers;
    std::optional<std::string> user_agent;
    std::optional<std::string> referer;
    dlcore::ConflictPolicy conflict = dlcore::ConflictPolicy::Rename;
    std::vector<std::string> mirrors;
    std::string proxy;
    std::uint32_t retries = 5;
    bool video = false;
    bool audio = false;
    bool quiet = false;
    bool json_mode = false;
    bool show_tools = false;
    bool show_schema = false;
    std::vector<std::string> urls;
    std::optional<std::filesystem::path> modules_dir_arg;

    auto usage_error = [&](const std::string& msg) -> int {
        if (json_mode) {
            dlcore::json::Object e;
            e["event"] = "error";
            e["code"] = "invalid";
            e["message"] = msg;
            emit_ndjson(dlcore::json::Value(std::move(e)));
        } else {
            std::cerr << "error: " << msg << '\n';
        }
        return 2;
    };

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto next_arg = [&]() -> std::optional<std::string> {
            if (i + 1 >= argc) return std::nullopt;
            return std::string(argv[++i]);
        };
        if (arg == "-h" || arg == "--help") {
            print_help();
            return 0;
        } else if (arg == "--schema") {
            show_schema = true;
        } else if (arg == "--tools") {
            show_tools = true;
        } else if (arg == "--json") {
            json_mode = true;
        } else if (arg == "-q" || arg == "--quiet") {
            quiet = true;
        } else if (arg == "--video") {
            video = true;
        } else if (arg == "--audio") {
            audio = true;
        } else if (arg == "-o" || arg == "--dir") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --dir");
            out_dir = *v;
        } else if (arg == "--out") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --out");
            out_name = *v;
        } else if (arg == "-c" || arg == "--connections") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --connections");
            try {
                const int n = std::stoi(*v);
                if (n < 1 || n > 32) return usage_error("connections must be between 1 and 32");
                connections = static_cast<std::uint32_t>(n);
            } catch (...) {
                return usage_error("invalid --connections value");
            }
        } else if (arg == "-l" || arg == "--limit") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --limit");
            auto parsed = dlcore::parse_size(*v);
            if (!parsed) return usage_error("invalid --limit value: " + *v);
            speed_limit = *parsed;
        } else if (arg == "--verify" || arg == "--checksum") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --verify");
            const std::string low = dlcore::to_lower_ascii(*v);
            if (low == "auto") {
                auto_verify = true;
            } else if (low == "off") {
                auto_verify = false;
            } else {
                auto cs = dlcore::Checksum::guess(*v);
                if (!cs) return usage_error("invalid checksum: " + *v);
                explicit_checksum = *cs;
                auto_verify = true;
            }
        } else if (arg == "--header") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --header");
            const auto colon = v->find(':');
            if (colon == std::string::npos) return usage_error("header must be 'NAME: VALUE'");
            headers.emplace_back(
                dlcore::trim_ascii(std::string_view(*v).substr(0, colon)),
                dlcore::trim_ascii(std::string_view(*v).substr(colon + 1)));
        } else if (arg == "--user-agent") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --user-agent");
            user_agent = *v;
        } else if (arg == "--referer") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --referer");
            referer = *v;
        } else if (arg == "--on-conflict") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --on-conflict");
            const std::string low = dlcore::to_lower_ascii(*v);
            if (low == "rename") conflict = dlcore::ConflictPolicy::Rename;
            else if (low == "overwrite") conflict = dlcore::ConflictPolicy::Overwrite;
            else if (low == "skip") conflict = dlcore::ConflictPolicy::Skip;
            else return usage_error("invalid --on-conflict: " + *v);
        } else if (arg == "--mirror") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --mirror");
            mirrors.push_back(*v);
        } else if (arg == "--proxy") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --proxy");
            proxy = *v;
        } else if (arg == "--modules-dir") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --modules-dir");
            modules_dir_arg = std::filesystem::path(*v);
        } else if (arg == "--retries") {
            auto v = next_arg();
            if (!v) return usage_error("missing value for --retries");
            try { retries = static_cast<std::uint32_t>(std::stoul(*v)); }
            catch (...) { return usage_error("invalid --retries value"); }
        } else if (arg.starts_with("-")) {
            return usage_error("unknown option: " + std::string(arg));
        } else {
            urls.emplace_back(arg);
        }
    }

    if (show_schema) {
        print_schema();
        return 0;
    }

    if (show_tools) {
        const auto caps = dlcore::protocols::capabilities();
        if (json_mode) {
            dlcore::json::Object obj;
            obj["event"] = "tools";
            dlcore::json::Array arr;
            for (const auto& c : caps) {
                dlcore::json::Object item;
                item["name"] = c.name;
                item["available"] = c.available;
                arr.emplace_back(std::move(item));
            }
            obj["tools"] = std::move(arr);
            emit_ndjson(dlcore::json::Value(std::move(obj)));
        } else {
            for (const auto& c : caps) {
                std::cout << (c.available ? "[OK] " : "[--] ") << c.name << " — " << c.note << '\n';
            }
        }
        return 0;
    }

    if (video && audio) {
        return usage_error("--video and --audio cannot be used together");
    }
    if (urls.empty()) {
        return usage_error("at least one URL is required");
    }
    if (!mirrors.empty() && urls.size() > 1) {
        return usage_error("--mirror is allowed only with a single URL");
    }
    if (mirrors.size() > dlcore::kMaxMirrors) {
        return usage_error("at most 8 --mirror URLs are allowed");
    }
    for (const auto& m : mirrors) {
        const auto p = dlcore::parse_url(m);
        if (!p || (p->scheme != "http" && p->scheme != "https")) {
            return usage_error("mirror must be an http(s) URL: " + m);
        }
    }
    if (auto hv = dlcore::validate_headers(headers); !hv) {
        return usage_error(hv.error());
    }

    // Approvals bind a module id and manifest hash to the state directory's modules
    // folder, so another folder is refused, and the global enable switch is honoured.
    std::shared_ptr<const dlcore::modules::Registry> registry;
    if (modules_dir_arg) {
        const auto home = dlcore::modules::modules_dir();
        std::error_code ec1;
        std::error_code ec2;
        const auto a = std::filesystem::canonical(*modules_dir_arg, ec1);
        const auto b = std::filesystem::canonical(home, ec2);
        if (ec1 || ec2 || a != b) {
            return usage_error("--modules-dir must be the modules folder " + home.string() +
                               ": approvals are only valid there");
        }
        const auto settings = dlcore::Settings::load(dlcore::default_state_dir() / "settings.json");
        if (!settings.modules.enabled && !quiet) {
            std::cerr << "modules are disabled; run \"dlxctl modules enable\" to use them\n";
        }
        registry = dlcore::modules::Registry::load(settings.modules, home);
    }
    // Hook deliveries run beside the next download and are awaited before exit.
    std::vector<std::jthread> hook_runs;
    auto spawn_hook = [&](std::optional<dlcore::modules::HookEvent> event, const std::string& original_url) {
        if (!registry || !event || registry->hook_targets(event->event).empty()) return;
        event->url = original_url;
        event->id = 0;
        hook_runs.emplace_back([registry, ev = std::move(*event)] {
            registry->notify_wait(ev, g_stop.get_token());
        });
    };

    std::shared_ptr<dlcore::IHttpClient> http(dlcore::make_native_http_client());
    auto global_lim = std::make_shared<dlcore::RateLimiter>(speed_limit);

    int max_exit = 0;
    std::uint64_t completed = 0;
    std::uint64_t failed = 0;

    for (const auto& url : urls) {
        if (g_stop.stop_requested()) {
            max_exit = std::max(max_exit, 130);
            break;
        }
        if (auto vs = dlcore::validate_source(url); !vs) {
            ++failed;
            max_exit = std::max(max_exit, 2);
            if (json_mode) {
                dlcore::json::Object e;
                e["event"] = "error";
                e["url"] = url;
                e["code"] = "invalid";
                e["message"] = vs.error();
                emit_ndjson(dlcore::json::Value(std::move(e)));
            } else {
                std::cerr << "error (" << url << "): " << vs.error() << '\n';
            }
            continue;
        }

        const std::string st_path = state_file_for_url(out_dir, url);
        dlcore::Task task;
        std::uint64_t resumed_bytes = 0;
        {
            std::ifstream in(st_path);
            if (in) {
                std::ostringstream oss;
                oss << in.rdbuf();
                if (const auto parsed = dlcore::json::parse(oss.str()); parsed) {
                    task = dlcore::task_from_json(*parsed.value);
                    resumed_bytes = task.downloaded();
                }
            }
        }
        std::string effective_url = url;
        bool site_resolved = false;
        if (audio && !dlcore::protocols::sites::youtube_video_id(url)) {
            ++failed;
            max_exit = std::max(max_exit, 2);
            const std::string msg = "unsupported link for audio: audio download supports YouTube links only";
            if (json_mode) {
                dlcore::json::Object e;
                e["event"] = "error";
                e["url"] = url;
                e["code"] = "invalid";
                e["message"] = msg;
                emit_ndjson(dlcore::json::Value(std::move(e)));
            } else {
                std::cerr << "error: " << msg << '\n';
            }
            continue;
        }
        if (dlcore::protocols::sites::youtube_video_id(url)) {
            auto yt = dlcore::protocols::sites::resolve_youtube(*http, url, audio, "https://www.youtube.com/", g_stop.get_token(), proxy);
            if (!yt) {
                ++failed;
                const auto code = dlcore::error_code(yt.error());
                max_exit = std::max(max_exit, dlcore::exit_code_for_error(code));
                if (json_mode) {
                    dlcore::json::Object e;
                    e["event"] = "error"; e["url"] = url; e["code"] = std::string(code); e["message"] = yt.error();
                    emit_ndjson(dlcore::json::Value(std::move(e)));
                } else {
                    std::cerr << "Failed: " << yt.error() << '\n';
                }
                spawn_hook(dlcore::modules::HookEvent::failed(task, yt.error()), url);
                continue;
            }
            site_resolved = true;
            if (yt.value().progressive) effective_url = yt.value().progressive->url;
            else if (yt.value().audio) effective_url = yt.value().audio->url;
            else if (yt.value().video) effective_url = yt.value().video->url;
            if (!out_name && yt.value().title) {
                task.suggested_name = *yt.value().title + (audio ? ".m4a" : ".mp4");
            }
            if (!user_agent) task.user_agent = yt.value().user_agent;
        } else if (dlcore::protocols::sites::x_status_id(url)) {
            auto xv = dlcore::protocols::sites::resolve_x(*http, url, "https://cdn.syndication.twimg.com/", g_stop.get_token(), proxy);
            if (!xv) {
                ++failed;
                const auto code = dlcore::error_code(xv.error());
                max_exit = std::max(max_exit, dlcore::exit_code_for_error(code));
                if (json_mode) {
                    dlcore::json::Object e;
                    e["event"] = "error"; e["url"] = url; e["code"] = std::string(code); e["message"] = xv.error();
                    emit_ndjson(dlcore::json::Value(std::move(e)));
                } else {
                    std::cerr << "Failed: " << xv.error() << '\n';
                }
                spawn_hook(dlcore::modules::HookEvent::failed(task, xv.error()), url);
                continue;
            }
            site_resolved = true;
            effective_url = xv.value().url;
            if (!out_name && xv.value().title) {
                task.suggested_name = *xv.value().title + (xv.value().is_hls ? ".m3u8" : ".mp4");
            }
        } else if (dlcore::protocols::sites::facebook_reel_id(url)) {
            auto fb = dlcore::protocols::sites::resolve_facebook_reel(*http, url, std::nullopt, {}, g_stop.get_token(), proxy);
            if (!fb) {
                ++failed;
                const auto code = dlcore::error_code(fb.error());
                max_exit = std::max(max_exit, dlcore::exit_code_for_error(code));
                if (json_mode) {
                    dlcore::json::Object e;
                    e["event"] = "error"; e["url"] = url; e["code"] = std::string(code); e["message"] = fb.error();
                    emit_ndjson(dlcore::json::Value(std::move(e)));
                } else {
                    std::cerr << "Failed: " << fb.error() << '\n';
                }
                spawn_hook(dlcore::modules::HookEvent::failed(task, fb.error()), url);
                continue;
            }
            site_resolved = true;
            effective_url = fb.value().url;
            if (fb.value().sd_url) task.mirrors.push_back(*fb.value().sd_url);
            if (!out_name && fb.value().title) {
                task.suggested_name = *fb.value().title + ".mp4";
            }
            if (!user_agent) task.user_agent = fb.value().user_agent;
        }
        task.url = effective_url;
        task.dir = out_dir;
        task.connections = connections;
        task.speed_limit = speed_limit;
        task.conflict = conflict;
        task.headers = headers;
        task.user_agent = user_agent;
        task.referer = referer;
        task.mirrors = mirrors;
        if (out_name) task.suggested_name = *out_name;
        if (explicit_checksum) task.checksum = *explicit_checksum;

        if (json_mode) {
            dlcore::json::Object st;
            st["event"] = "start";
            st["url"] = url;
            st["resumed_bytes"] = resumed_bytes;
            emit_ndjson(dlcore::json::Value(std::move(st)));
        }

        std::mutex task_mu;
        dlcore::EngineCtx ctx;
        ctx.http = http;
        ctx.global_limiter = global_lim;
        ctx.retries = retries;
        ctx.auto_verify = auto_verify;
        ctx.proxy = proxy;
        ctx.stop = g_stop.get_token();
        // Built-in site resolvers take precedence over resolver modules.
        if (!site_resolved) ctx.modules = registry;

        const auto t0 = std::chrono::steady_clock::now();
        std::atomic<bool> done_flag{false};
        std::jthread reporter([&](std::stop_token st) {
            if (quiet) return;
            std::uint64_t last_b = resumed_bytes;
            while (!done_flag.load(std::memory_order_acquire) && !st.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                if (done_flag.load(std::memory_order_acquire)) break;
                std::uint64_t dl = 0;
                std::optional<std::uint64_t> tot;
                std::uint32_t active = 0;
                {
                    std::lock_guard lock(task_mu);
                    dl = task.downloaded();
                    tot = task.total;
                    for (const auto& s : task.segments) {
                        if (s.busy) ++active;
                    }
                }
                const std::uint64_t bps = dl > last_b ? (dl - last_b) : 0;
                last_b = dl;
                if (json_mode) {
                    dlcore::json::Object ev;
                    ev["event"] = "progress";
                    ev["url"] = url;
                    ev["downloaded"] = dl;
                    if (tot) ev["total"] = *tot; else ev["total"] = nullptr;
                    ev["bytes_per_sec"] = bps;
                    ev["connections"] = static_cast<std::uint64_t>(active);
                    emit_ndjson(dlcore::json::Value(std::move(ev)));
                } else {
                    std::cerr << "\r  " << dlcore::human_size(dl);
                    if (tot) std::cerr << " / " << dlcore::human_size(*tot);
                    std::cerr << " (" << dlcore::human_size(bps) << "/s, " << active << " conn)   " << std::flush;
                }
            }
        });

        const auto outcome = dlcore::download_task(task, task_mu, ctx);
        done_flag.store(true, std::memory_order_release);
        reporter.request_stop();
        if (reporter.joinable()) reporter.join();
        if (!quiet && !json_mode) std::cerr << '\n';

        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

        if (outcome == dlcore::Outcome::Completed) {
            ++completed;
            std::error_code ec;
            std::filesystem::remove(st_path, ec);
            if (json_mode) {
                dlcore::json::Object ev;
                ev["event"] = "done";
                ev["url"] = url;
                ev["path"] = task.final_path().string();
                ev["size"] = task.total.value_or(task.downloaded());
                ev["seconds"] = elapsed;
                if (task.verification) {
                    dlcore::json::Object vo;
                    vo["state"] = std::string(dlcore::verify_state_name(task.verification->state));
                    if (task.verification->algo) {
                        vo["algo"] = std::string(dlcore::algo_name(*task.verification->algo));
                    }
                    vo["expected"] = task.verification->expected;
                    vo["actual"] = task.verification->actual;
                    vo["source"] = task.verification->source;
                    ev["verification"] = std::move(vo);
                } else {
                    ev["verification"] = nullptr;
                }
                emit_ndjson(dlcore::json::Value(std::move(ev)));
            } else {
                std::cerr << "Done: " << task.final_path().string() << " ("
                          << dlcore::human_size(task.total.value_or(task.downloaded()))
                          << " in " << std::fixed << std::setprecision(2) << elapsed << "s)\n";
            }
            spawn_hook(dlcore::modules::HookEvent::completed(task), url);
        } else if (outcome == dlcore::Outcome::Paused || g_interrupted.load()) {
            // Save resume state
            std::ofstream out(st_path, std::ios::binary | std::ios::trunc);
            out << dlcore::json::dump_compact(dlcore::task_to_json(task, false));
            ++failed;
            max_exit = std::max(max_exit, 130);
            if (json_mode) {
                dlcore::json::Object e;
                e["event"] = "error";
                e["url"] = url;
                e["code"] = "interrupted";
                e["message"] = "interrupted by user; partial state saved";
                emit_ndjson(dlcore::json::Value(std::move(e)));
            } else {
                std::cerr << "Interrupted; partial state saved for resume.\n";
            }
        } else {
            ++failed;
            const std::string msg = task.error.value_or("download failed");
            const auto code = dlcore::error_code(msg);
            max_exit = std::max(max_exit, dlcore::exit_code_for_error(code));
            if (json_mode) {
                dlcore::json::Object e;
                e["event"] = "error";
                e["url"] = url;
                e["code"] = std::string(code);
                e["message"] = msg;
                emit_ndjson(dlcore::json::Value(std::move(e)));
            } else {
                std::cerr << "Failed (" << code << "): " << msg << '\n';
            }
            spawn_hook(dlcore::modules::HookEvent::failed(task, msg), url);
        }
    }

    // Each hook is bounded by its timeout (plus the kill grace); Ctrl+C kills them at once.
    for (auto& run : hook_runs) {
        if (run.joinable()) run.join();
    }
    if (g_interrupted.load(std::memory_order_acquire)) max_exit = std::max(max_exit, 130);

    if (json_mode) {
        dlcore::json::Object sum;
        sum["event"] = "summary";
        sum["completed"] = completed;
        sum["failed"] = failed;
        sum["exit_code"] = static_cast<std::int64_t>(max_exit);
        emit_ndjson(dlcore::json::Value(std::move(sum)));
    }
    return max_exit;
}
